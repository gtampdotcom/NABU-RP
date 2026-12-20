/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            QDDrive.c
// Created:         Nov 2025
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - QD Drive Emulation for Sharp MZ-700
//                  Full Z80 SIO/2 emulation with exact QD save/verify behaviour
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "pico/time.h"
#include "intercore.h"
#include "Z80CPU.h"
#include "drivers/Sharp/QDDrive.h"
#include <pico/printf.h>
#include "debug.h"

#define SPIN_UP_US 100000ULL  // 100ms spin-up delay to match BIOS timeout

// Diagnostic tracing for QD SIO emulation. Remove once hang-after-reset is resolved.
#define QD_DIAG 0
#if QD_DIAG
#define qd_diag(fmt, ...) debugf(fmt, ##__VA_ARGS__)
static int qdDiagCtrlReadCount;   // Reset in qdReset to ensure diagnostics after Host Reset.
static int qdDiagDataReadCount;   // Reset in qdReset to ensure diagnostics after Host Reset.
#else
#define qd_diag(fmt, ...) ((void) 0)
#endif

// QD I/O trace ring buffer — enabled via debug shell "qdtrace on".
#define QD_DBG_SZ 64
static struct { uint8_t port; uint8_t rw; uint8_t val; uint32_t pos; } qdDbg[QD_DBG_SZ];
static int qdDbgHead = 0;
static int qdDbgCount = 0;
bool qdDbgEnabled = false;

static t_QdDrive *qdDbgInstance = NULL;  // Saved for dump function.

static void qdLog(uint8_t port, uint8_t rw, uint8_t val, uint32_t pos)
{
    if (!qdDbgEnabled) return;
    qdDbg[qdDbgHead] = (typeof(qdDbg[0])){port, rw, val, pos};
    qdDbgHead = (qdDbgHead + 1) % QD_DBG_SZ;
    qdDbgCount++;
}

// REAL deck mode paced passthrough for the QD SIO ports (F4-F7). The emulated Z80 at zero-wait ROM
// pace can issue back-to-back SIO accesses faster than a real MZ-700 (whose interface ROM ran with a
// wait state per M1 fetch), violating the Z80 SIO's access-recovery margin - the chip then wedges or
// returns stale status (proven on hardware: refresh-per-M1 or a ROM wait state both cure it). Rather
// than pad every Z80 code path, REAL mode installs this handler instead of NULLing the hooks: it
// forwards to the physical bus while enforcing a minimum inter-access gap, protecting TZFS, BASIC and
// monitor ROMs alike. Virtual mode is untouched.
#define QD_REAL_IO_GAP_US 10
uint8_t __not_in_flash_func(QD_IO_RealPaced)(struct Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    static uint64_t lastAccess = 0;
    uint64_t now = time_us_64();
    if (now - lastAccess < QD_REAL_IO_GAP_US)
        busy_wait_us(QD_REAL_IO_GAP_US - (uint32_t)(now - lastAccess));
    uint8_t result;
    if (read)
        result = Z80CPU_readPhysicalIO(cpu, addr);
    else
    {
        Z80CPU_writePhysicalIO(cpu, addr, data);
        result = data;
    }
    lastAccess = time_us_64();
    return result;
}

void QDDrive_dumpLog(void)
{
    debugf("QD log (%d entries, newest last):\r\n", qdDbgCount > QD_DBG_SZ ? QD_DBG_SZ : qdDbgCount);
    int start = qdDbgCount > QD_DBG_SZ ? qdDbgHead : 0;
    int count = qdDbgCount > QD_DBG_SZ ? QD_DBG_SZ : qdDbgCount;
    const char *portName[] = {"DATA  ", "DATA_W", "CTRL_A", "CTRL_B"};
    for (int i = 0; i < count; i++)
    {
        int idx = (start + i) % QD_DBG_SZ;
        int pn = qdDbg[idx].port;
        debugf("  %s %s %02X  pos=%d\r\n",
               pn < 4 ? portName[pn] : "???",
               qdDbg[idx].rw ? "RD" : "WR",
               qdDbg[idx].val, qdDbg[idx].pos);
    }
    if (qdDbgInstance)
    {
        t_QdDrive *qd = qdDbgInstance;
        debugf("QD state: pos=%d motor=%d hunt=%d rx=%d op=%d loaded=%d drq=%d inBlk=%d blkSz=%d\r\n",
               qd->currentPosition, qd->motorOn, qd->huntActive,
               qd->rxEnable, qd->currentOperation, qd->diskLoaded,
               qd->drq, qd->inBlock, qd->currentBlockSize);
    }
}

//  SIO Control Write (ports 0xF6 / 0xF7)
//  Channel A = data channel (spiral track)
//  Channel B = motor/status channel
void __not_in_flash_func(qdSioWriteControl)(t_QdDrive *qd, t_sioChannel *ch, uint8_t val, bool isChannelB)
{
    // First write after reset = WR0 (command or pointer)
    if (ch->pointer == 0)
    {
        uint8_t newPointer = val & 0x07;
        uint8_t cmd = (val >> 3) & 0x07;

        if (newPointer == 0)
        {
            // Hardware command
            switch (cmd)
            {
            case 3:  // Channel Reset (WR0 bits 5:3 = 011, e.g. 0x18/0x58)
                memset(ch->wr, 0, sizeof(ch->wr));
                memset(ch->rr, 0, sizeof(ch->rr));
                ch->pointer = 0;
                if (isChannelB)
                {
                    qd->motorOn = false;
                    qd->currentPosition = 0;
                }
                break;

            case 2:                  // Reset External/Status Interrupts
                ch->rr[0] &= ~0xB8;  // Clear Break, Tx Underrun, CTS, DCD, Sync/Hunt
                break;

            case 6:  // Reset Tx Underrun/EOM latch (command 0x30)
                if (!isChannelB)
                {
                    qd->chA.rr[0] &= ~0x40;  // Clear RR0 bit 6 (EOM)
                }
                break;
            }
        }
        else
        {
            ch->pointer = newPointer;  // Select register for next write
        }
    }
    else
    {
        // Write to selected register
        uint8_t reg = ch->pointer;
        ch->wr[reg] = val;

        // WR5 Channel A – Tx Enable = enter write mode
        if (reg == 5 && !isChannelB)
        {
            if ((val & 0x08))  // Bit 3 = Tx Enable
            {
                if (qd->currentOperation != QD_OP_WRITE)
                {
                    qd->currentOperation = QD_OP_WRITE;
                    qd->huntActive = false;
                    qd->drq = false;
                    qd->inBlock = false;
                    qd->writeStartPos = 0;
                    qd->bytesWritten = 0;
                    qd->trackEnded = false;
                }
            }
        }

        // WR5 Channel B – motor control via RTSB
        if (reg == 5 && isChannelB)
        {
            if ((val & 0x80) != 0 && !qd->motorOn)
            {
                qd->currentPosition = 0;
                qd->inBlock = false;
                qd->bytesReadInBlock = 0;
                qd->crcBytesRead = 0;
                qd->currentBlockSize = 0;
                qd->huntActive = false;
                qd->drq = false;
                qd->currentOperation = QD_OP_NONE;
                qd->trackEnded = false;
                qd->writeStartPos = 0;
                qd->bytesWritten = 0;
            }
            {
                bool wasOn = qd->motorOn;
                qd->motorOn = (val & 0x80) != 0;
                if (qd->motorOn && !wasOn)
                {
                    qd->motorStartTime = get_absolute_time();
                    qd->lastRotation = get_absolute_time();
                    qd_diag("QD: MOTOR ON pos=%d loaded=%d\r\n", qd->currentPosition, qd->diskLoaded);
                }
                else if (!qd->motorOn && wasOn)
                {
                    qd_diag("QD: MOTOR OFF\r\n");
                }
            }
        }

        // WR2 Channel B – interrupt vector
        if (reg == 2 && isChannelB)
        {
            qd->chA.rr[2] = val;
        }

        // WR3 Channel A – Rx control + Hunt
        if (reg == 3 && !isChannelB)
        {
            qd->rxEnable = (val & 0x01) != 0;
            qd->inhibit = (val & 0x02) != 0;

            if (val & 0x08)
                qd->crcEnable = true;

            if ((val & 0x10) && (val & 0x01))  // Enter Hunt Phase
            {
                qd->huntActive = true;
                qd->drq = false;
                qd->huntStartTime = get_absolute_time();
                qd_diag("QD: HUNT pos=%d ended=%d 16bit=%d sync=%02X inBlk=%d op=%d rxEn=%d inh=%d"
#if QD_DIAG
                         " cRC=%d dRC=%d"
#endif
                         "\r\n",
                         qd->currentPosition, qd->trackEnded, qd->sync16bit,
                         qd->syncChar1, qd->inBlock, qd->currentOperation, qd->rxEnable, qd->inhibit
#if QD_DIAG
                         , qdDiagCtrlReadCount, qdDiagDataReadCount
#endif
                         );

                if (qd->trackEnded)
                    return;
                /*
                if(!qd->inBlock && qd->currentPosition < 100) 
                {
                    qd->currentPosition = 0;
                }
*/
                uint32_t pos = qd->currentPosition;
                bool found = false;

                // Hunt for sync pattern: look for the mark byte (0x00) followed by sync char (0x16).
                // The 0x00 mark always precedes a new block's sync preamble in both compact and
                // QDF formats. This ensures we skip past any trailing sync bytes from the previous
                // block (which are preceded by CRC bytes, not 0x00).
                {
                    while (pos + 1 < qd->diskSize)
                    {
                        if (qd->diskImage[pos] == QD_MARK_FLAG && qd->diskImage[pos + 1] == qd->syncChar1)
                        {
                            qd->currentPosition = pos + 2;  // Past the 00 16
                            found = true;
                            break;
                        }
                        pos++;
                    }
                }
                if (!found)
                {
                    // Fallback: scan for just sync char (for edge cases at track boundaries).
                    pos = qd->currentPosition;
                    while (pos < qd->diskSize)
                    {
                        if (qd->diskImage[pos] == qd->syncChar1)
                        {
                            qd->currentPosition = pos + 1;
                            found = true;
                            break;
                        }
                        pos++;
                    }
                }

                if (found)
                {
                    qd->huntActive = false;
                    qd->drq = true;
                    qd->currentOperation = QD_OP_READ;
                    qd->inBlock = true;
                    qd->bytesReadInBlock = 0;
                    qd->chA.rr[1] &= ~0x40;
                    // debugf("QD: SYNC@%d nxt=%02X s16=%d ds=%d\r\n", qd->currentPosition,
                    //        qd->currentPosition < qd->diskSize ? qd->diskImage[qd->currentPosition] : 0xFF,
                    //        qd->sync16bit, qd->diskSize);
                }
                else
                {
                    // debugf("QD: SYNC NOT FOUND from pos=%d diskSize=%d\r\n", pos, qd->diskSize);
                }
            }
        }

        // WR4 – sync mode
        if (reg == 4 && !isChannelB)
        {
            qd->sync16bit = (val & 0x20) != 0;
        }

        // WR6 / WR7 – sync characters
        if (reg == 6 && !isChannelB)
            qd->syncChar1 = val;
        if (reg == 7 && !isChannelB)
            qd->syncChar2 = val;

        ch->pointer = 0;
    }
}

// Forward declaration.
void qdUpdateStatus(t_QdDrive *qd);

// SIO Control Read
uint8_t __not_in_flash_func(qdSioReadControl)(t_QdDrive *qd, t_sioChannel *ch, bool isChannelB)
{
    qdUpdateStatus(qd);
    uint8_t reg = ch->pointer;
    uint8_t value = 0xFF;

    if (reg == 0)
        value = ch->rr[0];
    else if (reg == 1)
        value = ch->rr[1];
    else if (reg == 2)
        value = isChannelB ? ch->wr[2] : ch->rr[2];
    else if (reg == 3)
        value = 0xFF;

#if QD_DIAG
    if (qd->motorOn && qdDiagCtrlReadCount < 5)
    {
        qd_diag("QD: RD_CTRL %s RR%d=%02X motor=%d hunt=%d drq=%d op=%d pos=%d\r\n",
                 isChannelB ? "B" : "A", reg, value, qd->motorOn, qd->huntActive, qd->drq, qd->currentOperation, qd->currentPosition);
        qdDiagCtrlReadCount++;
    }
    if (!qd->motorOn)
        qdDiagCtrlReadCount = 0;
    // Post-END_BLK diagnostic: log ctrl reads immediately after a block ends to diagnose QDRT_WAIT hang.
    if (qd->postEndBlkDiag > 0)
    {
        qd_diag("QD: POST_END RR%d=%02X hunt=%d drq=%d inBlk=%d op=%d pos=%d ended=%d\r\n",
                 reg, value, qd->huntActive, qd->drq, qd->inBlock, qd->currentOperation, qd->currentPosition, qd->trackEnded);
        qd->postEndBlkDiag--;
    }
#endif

    if (reg != 0)
        ch->pointer = 0;

    return value;
}

// Get next intercore request Id.
uint32_t qdGetNextRequestId(t_QdDrive *qd)
{
    uint32_t id = qd->nextRequestId++;
    if (qd->nextRequestId == 0)
        qd->nextRequestId = 1;
    return id;
}

// Get size of the QD Image buffer. Must be large enough for the Japanese
// QDF format (81936 bytes = 16-byte header + 81920 bytes track data).
int qdGetDiskSize(t_QdDrive *qd, int machineType)
{
    (void)qd;
    (void)machineType;
    return QDF_FILE_SIZE;  // 81936 — large enough for both compact QD and QDF formats.
}

// Process intercore message response.
int __not_in_flash_func(qdProcessDeviceResponses)(t_QdDrive *qd, queue_t *responseQueue)
{
    int processedCount = 0;
    int skipped = 0;

    while (true)
    {
        t_CoreMsg response;
        if (!queue_try_remove(responseQueue, &response))
        {
            break;
        }

        if (response.context != (void *) qd)
        {
            // Not our response — put it back and keep looking.
            // Limit to avoid infinite loop if queue only has non-matching entries.
            queue_try_add(responseQueue, &response);
            skipped++;
            if (skipped > 16)
                break;
            continue;
        }

        switch (response.type)
        {
            case MSG_LOAD_COMPLETE:
                qd->opState.loadPending = false;
                qd->diskLoaded = response.response.success;
                if (response.response.success)
                {
                    // Detect QDF format: 16-byte header "-QD format-" + 81920 bytes track data.
                    // If found, adjust diskImage pointer past the header (no memmove needed).
                    // Data is always loaded to diskBuf; diskImage points to track start.
                    qd->diskImage = qd->diskBuf;  // Reset to base.
                    if (response.response.size >= QDF_FILE_SIZE &&
                        memcmp(qd->diskBuf, QDF_SIGNATURE, 11) == 0)
                    {
                        qd->diskImage = qd->diskBuf + QDF_HEADER_SIZE;
                        qd->diskSize = MAX_QDF_SIZE;
                        debugf("QD: QDF format detected, diskSize=%lu\r\n", (unsigned long)qd->diskSize);
                    }
                    else if (response.response.size <= MAX_QD_FORMAT_SIZE)
                    {
                        // Standard compact QD format.
                        qd->diskSize = (response.response.size > MAX_QD_SIZE) ? response.response.size : MAX_QD_SIZE;
                    }
                    else
                    {
                        // Unknown size — use what we got, cap at buffer.
                        qd->diskSize = (response.response.size > MAX_QDF_SIZE) ? MAX_QDF_SIZE : response.response.size;
                        debugf("QD: Non-standard size=%lu\r\n", (unsigned long)qd->diskSize);
                    }
                }
                else
                {
                    qdSetStatusFlag(qd, QD_CRC_ERROR_BIT);
                }
                qd->currentPosition = 0;
                qd->intrq = true;
                break;

            case MSG_WRITE_COMPLETE:
                if (response.requestId == qd->opState.pendingWriteId)
                {
                    qd->opState.writePending = false;
                    if (!response.response.success)
                        qdSetStatusFlag(qd, QD_CRC_ERROR_BIT);
                    qd->intrq = true;
                }
                break;

            default:
                break;
        }
        processedCount++;
    }
    return processedCount;
}

// Process all intercore message responses.
// Only call qdProcessDeviceResponses when a response is actually expected.
// This prevents non-deterministic timing from SDK queue functions (in flash)
// being called on the Z80 emulation hot path when no operations are pending.
void __not_in_flash_func(qdProcessResponses)(t_QdDrive *qd)
{
    if (qd->opState.loadPending || qd->opState.writePending)
    {
        qdProcessDeviceResponses(qd, qd->responseQueue);
    }
}

// Status Register (RR0/RR1) update.
void __not_in_flash_func(qdUpdateStatus)(t_QdDrive *qd)
{
    // Locals.
    absolute_time_t now = get_absolute_time();
    bool diskReady = qd->diskLoaded && !qd->opState.loadPending;
    bool spinUpOk = qd->motorOn && (absolute_time_diff_us(qd->motorStartTime, now) >= SPIN_UP_US);
    bool homeReady;

    if (qd->currentOperation == QD_OP_WRITE)
    {
        homeReady = diskReady && spinUpOk;
    }
    else
    {
        homeReady = diskReady && spinUpOk && (qd->currentPosition < qd->diskSize - 256);
    }
    (void)homeReady;

    // Allow a fixed time to elapse from Hunt start to hunt found, the BIOS has a max 220ms timer so
    // we keep under this value.
    if (qd->huntActive && absolute_time_diff_us(qd->huntStartTime, now) > MAX_HUNT_TIME_US)
    {
        qd->huntActive = false;
        qd->drq = false;
    }

    // Setup Read Register 0.
    uint8_t rr0 = 0;
    rr0 |= 0x04;  // All Sent (bit 2)
    if (qd->huntActive)
        rr0 |= 0x10;  // Hunt active (bit 4)
    else
        rr0 &= ~0x10;

    qd->chA.rr[0] = rr0 | (diskReady ? 0x08 : 0);
    if (!qd->writeProtect)
        qd->chA.rr[0] |= 0x20;

    qd->chB.rr[0] = rr0;
    if (qd->currentOperation == QD_OP_WRITE)
    {
        qd->chB.rr[0] |= 0x08;
    }
    else
    {
        if (diskReady && spinUpOk && qd->currentPosition < qd->diskSize - 256)
        {
            qd->chB.rr[0] |= 0x08;
        }
    }

    if (qd->currentOperation == QD_OP_WRITE && !qd->inBlock && qd->bytesWritten == 0)
    {
        qd->chA.rr[0] |= 0x40;  // EOM
    }

    // Sync stripping — strip ALL leading sync bytes after hunt finds sync, before first data byte.
    // Real Z80 SIO automatically strips sync characters after entering sync mode.
    // QDF format tracks have long sync preambles (9+ bytes of 0x16 before the A5 flag).
    // Always strip individual sync bytes regardless of 16-bit mode — handles any count correctly.
    if (qd->rxEnable && !qd->huntActive && qd->inBlock && qd->currentOperation == QD_OP_READ
        && qd->currentPosition < qd->diskSize && qd->bytesReadInBlock == 0)
    {
        uint32_t stripStart = qd->currentPosition;
        while (qd->currentPosition < qd->diskSize &&
               (qd->diskImage[qd->currentPosition] == qd->syncChar1 ||
                qd->diskImage[qd->currentPosition] == qd->syncChar2))
        {
            qd->currentPosition++;
        }
        // if (qd->currentPosition != stripStart)
        //     debugf("QD: STRIP %d->%d nxt=%02X\r\n", stripStart, qd->currentPosition,
        //            qd->currentPosition < qd->diskSize ? qd->diskImage[qd->currentPosition] : 0xFF);
    }

    qd->drq = false;
    if (!qd->huntActive && qd->currentOperation == QD_OP_READ)
    {
        if (qd->currentPosition < qd->diskSize || !qd->inBlock)
        {
            qd->drq = true;
        }
    }

    if (qd->drq)
        qd->chA.rr[0] |= 0x01;
    else
        qd->chA.rr[0] &= ~0x01;

    // Hunt sync search is handled ONLY in the WR3 handler (qdSioWriteControl) when the Z80
    // explicitly enters hunt mode. Do NOT search here — calling qdUpdateStatus from control
    // reads would advance currentPosition past sync bytes before the Z80 is ready, causing
    // the subsequent QDHUNT_SYNC to miss the sync area and hang.

    qd->chA.rr[1] &= ~0x40;

    if (qd->currentOperation == QD_OP_WRITE && !qd->inBlock && qd->bytesWritten == 0 && (qd->chA.rr[0] & 0x40))
    {
        qd->chA.rr[0] &= ~0x40;
    }
}

// QD Reset.
// Resets all operational SIO/QD state to post-init defaults, preserving disk image, filename, queues,
// and loaded status. Called on Host Reset / RP2350 reset to ensure clean QD state for the MZ-1E14 ROM.
void qdReset(t_QdDrive *qd)
{
    // debugf("QD: RESET diskLoaded=%d pos=%d ended=%d op=%d\r\n", qd->diskLoaded, qd->currentPosition, qd->trackEnded, qd->currentOperation);

    // Reset motor and position.
    qd->motorOn = false;
    qd->currentPosition = 0;

    // Reset SIO channels.
    memset(&qd->chA, 0, sizeof(t_sioChannel));
    memset(&qd->chB, 0, sizeof(t_sioChannel));

    // Reset operational state.
    qd->currentOperation = QD_OP_NONE;
    qd->huntActive = false;
    qd->rxEnable = false;
    qd->crcEnable = false;
    qd->inhibit = false;
    qd->drq = false;
    qd->intrq = false;
    qd->busy = false;
    qd->trackEnded = false;
    qd->inBlock = false;

#if QD_DIAG
    // Reset diagnostic counters so QD I/O tracing fires again after Host Reset.
    qdDiagCtrlReadCount = 0;
    qdDiagDataReadCount = 0;
#endif

    // Reset sync mode to defaults.
    qd->syncChar1 = QD_SYNC_FLAG;
    qd->syncChar2 = QD_SYNC_FLAG;
    qd->syncCount = 0;
    qd->sync16bit = false;

    // Reset block tracking.
    qd->currentBlockType = 0;
    qd->currentBlockSize = 0;
    qd->crcBytesRead = 0;
    qd->bytesReadInBlock = 0;
    qd->postEndBlkDiag = 0;

    // Reset write tracking.
    qd->writeStartPos = 0;
    qd->bytesWritten = 0;
    qd->writeProtect = false;

    // Reset status and debug registers.
    qd->statusFlags = 0;
    qd->dataReg = 0;
    qd->controlA = 0;
    qd->controlB = 0;

    // Reset timing.
    qd->motorStartTime = get_absolute_time();
    qd->lastRotation = 0;
    qd->huntStartTime = get_absolute_time();

    // Preserve loadPending/writePending — in-flight intercore responses must still
    // be consumed by qdProcessDeviceResponses.  Clearing them here causes the guard
    // to block queue processing, leaving responses (and those of other devices sharing
    // the queue) unprocessed, eventually filling the queue and stalling Core 0.
}

// QD Initialisation.
// If an initial QD disk image is given, send an intercore message to request a read from SD via ESP32.
bool qdInit(t_QdDrive *qd, queue_t *requestQueue, queue_t *responseQueue, const char *filename, uint8_t *diskImage, uint32_t bufferSize, int machineType)
{
    memset(qd, 0, sizeof(t_QdDrive));
    qdDbgInstance = qd;  // Save for QDDrive_dumpLog.
    qd->requestQueue = requestQueue;
    qd->responseQueue = responseQueue;
    qd->diskImage = diskImage;
    qd->diskBuf = diskImage;   // Save original base for reloads.
    qd->diskBufSize = bufferSize;
    qd->currentPosition = 0;
    qd->motorOn = false;
    qd->diskLoaded = false;
    qd->motorStartTime = get_absolute_time();
    qd->lastRotation = 0;
    qd->nextRequestId = 1;
    qd->opState.loadPending = false;
    qd->opState.writePending = false;
    qd->filename = (filename != NULL) ? strdup(filename) : NULL;
    qd->diskSize = MAX_QD_SIZE;  // Default; updated to MAX_QDF_SIZE on QDF format detection.
    qd->machineType = machineType;
    qd->chA.pointer = 0;
    qd->chB.pointer = 0;
    qd->huntActive = false;
    qd->rxEnable = false;
    qd->crcEnable = false;
    qd->inhibit = false;
    qd->syncChar1 = QD_SYNC_FLAG;
    qd->syncChar2 = QD_SYNC_FLAG;
    qd->syncCount = 0;
    qd->currentBlockSize = 0;
    qd->currentBlockType = 0;
    qd->inBlock = false;
    qd->crcBytesRead = 0;
    qd->bytesReadInBlock = 0;
    qd->trackEnded = false;
    qd->sync16bit = false;
    qd->writeStartPos = 0;
    qd->bytesWritten = 0;

    if (bufferSize < qd->diskSize)
        return false;

    if (filename != NULL && strlen(filename) > 0)
    {
        // Queue up request to load disk 0 with default.
        qd->opState.loadPending = true;
        t_CoreMsg msg = {.type = MSG_LOAD_QUICKDISK, .context = qd};
        strncpy(msg.fileOp.filename, filename, MAX_IC_FILENAME_LEN - 1);
        msg.fileOp.buffer = qd->diskBuf;
        msg.fileOp.size = qd->diskBufSize;
        msg.fileOp.diskNo = 0;
        queue_try_add(qd->requestQueue, &msg);
    }

    return true;
}

// QD Disk Change.
// Void the current image and send an intercore request to read image from the ESP32.
void qdChangeDisk(t_QdDrive *qd, const char *newFilename, int diskNo)
{
    (void) diskNo;

    // An empty (or NULL) name means EJECT: unmount the QD (report no disk) without queuing a load (the web GUI's
    // QD-menu Eject sends a change with an empty path).
    if (newFilename == NULL || newFilename[0] == '\0')
    {
        if (qd->filename) { free((void *) qd->filename); qd->filename = NULL; }
        qd->diskLoaded          = false;
        qd->opState.loadPending = false;
        qd->currentPosition     = 0;
        return;
    }

    if (qd->filename)
        free((void *) qd->filename);
    qd->filename = strdup(newFilename);
    qd->diskLoaded = false;
    qd->opState.loadPending = true;
    qd->currentPosition = 0;
    qd->formatFill = false;

    // Reset diskImage to buffer base (in case it was offset for QDF header).
    qd->diskImage = qd->diskBuf;
    qd->diskSize = MAX_QD_SIZE;

    // Only 1 QD drive can be configured at a time, so set diskNo to 0 for all change requests.
    t_CoreMsg msg = {.type = MSG_LOAD_QUICKDISK, .context = qd};
    strncpy(msg.fileOp.filename, newFilename, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = qd->diskBuf;  // Always load to base buffer.
    msg.fileOp.size = qd->diskBufSize;
    msg.fileOp.diskNo = 0;
    queue_try_add(qd->requestQueue, &msg);
}

// Set status flag.
void __not_in_flash_func(qdSetStatusFlag)(t_QdDrive *qd, uint8_t flag)
{
    qd->statusFlags |= flag;
}

// Clear status flag.
void qdClearStatusFlags(t_QdDrive *qd)
{
    qd->statusFlags = 0;
}

// SIO Data Read.
uint8_t __not_in_flash_func(qdRead)(t_QdDrive *qd, uint8_t offset)
{
    uint8_t value = 0xFF;

    // Process any intercore responses and update status prior to processing incase of async updates.
    qdProcessResponses(qd);
    qdUpdateStatus(qd);

    if (offset != 0)
    {
        switch (offset)
        {
        case 2:
            value = qdSioReadControl(qd, &qd->chA, false);
            break;

        case 3:
            value = qdSioReadControl(qd, &qd->chB, true);
            break;
        }
        qdLog(offset, 1, value, qd->currentPosition);
        return value;
    }

    // Receive not enabled, disk not loaded or in hunt mode, exit as no data available.
    if (!qd->rxEnable || !qd->diskLoaded || qd->huntActive)
    {
        return 0xFF;
    }

    // If where not in READ mode, exit.
    if (qd->currentOperation != QD_OP_READ)
    {
        qdSetStatusFlag(qd, QD_LOST_DATA_BIT);
        return 0xFF;
    }

    // If we've gone past end of disk, we shouldnt occur, just send back 0.
    if (qd->currentPosition >= qd->diskSize)
    {
        return 0x00;
    }

    // Retrieve value from image at current position.
    value = qd->diskImage[qd->currentPosition++];

#if QD_DIAG
    if (qdDiagDataReadCount < 10)
    {
        qd_diag("QD: D[%d]=%02X blk=%d bRd=%d pos=%d\r\n", qd->currentPosition - 1, value, qd->inBlock, qd->bytesReadInBlock, qd->currentPosition);
        qdDiagDataReadCount++;
    }
    if (!qd->motorOn)
        qdDiagDataReadCount = 0;
#endif

    // If we are not within a data block and we encounter the block addr flag, then commence data read.
    if (!qd->inBlock && value == QD_ADDR_FLAG)
    {
        qd->inBlock = true;
        qd->bytesReadInBlock = 1;
        qd->currentBlockType = QD_ADDR_FLAG;
        qdUpdateStatus(qd);
        return value;
    }

    // We are in the data block, so process according to position.
    if (qd->inBlock)
    {
        // First byte adter address is the Block Type.
        if (qd->bytesReadInBlock == 1)
        {
            qd->currentBlockType = value;
        }
        // Second and third bytes are the block size.
        else if (qd->bytesReadInBlock == 2)
        {
            qd->currentBlockSize = value;
        }
        else if (qd->bytesReadInBlock == 3)
        {
            qd->currentBlockSize |= (value << 8);
        }

        qd->bytesReadInBlock++;

        // At end of block?
        if (qd->bytesReadInBlock == qd->currentBlockSize + 7)
        {
            // Do NOT set trackEnded here based on block size. The MZ QD header block is always
            // 64 bytes but is NOT the last block — the data block follows it. Setting trackEnded
            // after the header caused the data block hunt to abort immediately (WR3 handler returns
            // on trackEnded=true), preventing the program from loading.
            // trackEnded is only set when currentPosition genuinely reaches end of disk.

            // debugf("QD: END_BLK pos=%d blkSz=%d type=%02X inBlk=%d hunt=%d drq=%d\r\n", qd->currentPosition, qd->currentBlockSize, qd->currentBlockType, qd->inBlock, qd->huntActive, qd->drq);
            qd->inBlock = false;
            qd->bytesReadInBlock = 0;
            qd->currentBlockSize = 0;
            qd->postEndBlkDiag = 5;
            // Do NOT set huntActive here — the Z80 explicitly enters hunt mode via WR3.
            // Setting it here caused drq=false (no Rx available), hanging QDREAD_TRAILING's
            // Rx poll, and triggered the qdUpdateStatus hunt which consumed sync bytes from
            // the inter-block gap before the Z80 was ready.
        }
    }

    // Update status with new values.
    qdUpdateStatus(qd);

    // Return read data or status.
    qdLog(0, 1, value, qd->currentPosition);
    return value;
}

// SIO Data port write.
void __not_in_flash_func(qdWrite)(t_QdDrive *qd, uint8_t offset, uint8_t val)
{
    qdLog(offset, 0, val, qd->currentPosition);
    qdProcessResponses(qd);

    if (offset == 2)
        qdSioWriteControl(qd, &qd->chA, val, false);
    if (offset == 3)
        qdSioWriteControl(qd, &qd->chB, val, true);
    if (offset != 0)
        return;

    if (!qd->motorOn || !qd->diskLoaded || qd->huntActive)
        return;
    if (qd->currentOperation != QD_OP_WRITE)
    {
        qdSetStatusFlag(qd, QD_LOST_DATA_BIT);
        return;
    }
    if (qd->currentPosition >= qd->diskSize)
    {
        qd->trackEnded = true;
        return;
    }

    // New block
    if (!qd->inBlock)
    {
        qd->inBlock = true;
        qd->bytesWritten = 0;

        // Encounter valid address whilst not in block?
        if (val == QD_ADDR_FLAG)
        {
            // Insert sync bytes if not at end of disk and sync not previously inserted (case where previous write failed).
            if (qd->currentPosition + 3 < qd->diskSize && (qd->currentPosition > 3 && !(qd->diskImage[qd->currentPosition - 3] == QD_MARK_FLAG &&
                                                                                        qd->diskImage[qd->currentPosition - 2] == QD_SYNC_FLAG &&
                                                                                        qd->diskImage[qd->currentPosition - 1] == QD_SYNC_FLAG)))
            {
                qd->diskImage[qd->currentPosition++] = QD_MARK_FLAG;
                qd->diskImage[qd->currentPosition++] = QD_SYNC_FLAG;
                qd->diskImage[qd->currentPosition++] = QD_SYNC_FLAG;
            }
            else
                // If in FNBLK skip past the sync.
                if (qd->currentPosition == 0)
                {
                    qd->currentPosition = 3;
                }
        }
    }

    // Write the CPU's byte
    qd->diskImage[qd->currentPosition++] = val;
    qd->bytesWritten++;

    // Parse block header: byte 1 = addr mark (A5), byte 2 = block type,
    // bytes 3-4 = block size (16-bit LE).
    // Format fill (after FNBLK count=0) fills the entire disk with a
    // repeating pattern — bytes 3-4 are pattern data, not a real size.
    // Normal file blocks have a real 16-bit size in bytes 3-4.
    if (qd->bytesWritten == 2)
        qd->currentBlockType = val;
    if (qd->bytesWritten == 3)
    {
        if (!qd->formatFill)
            qd->currentBlockSize = val;
        else
            qd->currentBlockSize = MAX_QD_FORMAT_SIZE;
    }
    if (qd->bytesWritten == 4)
    {
        if (!qd->formatFill)
            qd->currentBlockSize |= (val << 8);
        // formatFill is consumed — clear it. It was only valid for the one
        // block immediately after FNBLK with count=0 (the format fill).
        // Must clear after use so subsequent SAVE blocks parse sizes normally.
        qd->formatFill = false;
    }

    // Debug: trace first bytes of each block write for QD format debugging.
    if (qd->bytesWritten <= 6)
        debugf("W%d:%02X@%d ", qd->bytesWritten, val, qd->currentPosition - 1);

    // Block complete
    if (qd->bytesWritten == qd->currentBlockSize + 4 || qd->currentPosition == 5)
    {
        // Tag on the CRC which the SIO normally does. The actual CRC value is not used in the QDBIOS/BASIC
        // so we use a visual marker.
        qd->diskImage[qd->currentPosition++] = 'C';
        qd->diskImage[qd->currentPosition++] = 'R';
        qd->diskImage[qd->currentPosition++] = 'C';

        // Clear EOM and tidy up.
        debugf("BLK_DONE@%d type=%02X sz=%d\r\n", qd->currentPosition, qd->currentBlockType, qd->currentBlockSize);
        qd->inBlock = false;
        qd->bytesWritten = 0;
        qd->currentBlockSize = 0;
        qd->chA.rr[0] &= ~0x40;  // Clear EOM
        qdUpdateStatus(qd);

        // If FNBLK just completed (position == 8, after sync+A5+count+CRC) and
        // the file count is 0, the next block is a format fill — not a normal
        // file block. Set formatFill so the size parser uses MAX_QD_FORMAT_SIZE.
        if (qd->currentPosition == 8)
        {
            qd->formatFill = (qd->diskImage[4] == 0);
        }

        // Normal QD operation is to write the Header -> Data -> FNBLK.
        // When the write of block count to FNBLK is made, save the image as all writes are complete.
        // Format command will set FNBLK to 0, and then commence initialising the track, so we dont save
        // for format here.
        if (qd->currentPosition == 8 && qd->diskImage[4] != 0)
        {
            qdWriteDisk(qd);
        }
    }

    // If the position has gone past the end of disk, set track end.
    if (qd->currentPosition >= qd->diskSize)
    {
        if (!qd->trackEnded)
            debugf("TRACK_END@%d bw=%d sz=%d\r\n", qd->currentPosition, qd->bytesWritten, qd->currentBlockSize);
        qd->trackEnded = true;
    }
}

// Status register read.
uint8_t qdGetStatus(t_QdDrive *qd)
{
    qdProcessResponses(qd);

    uint8_t st = qd->statusFlags;

    if (qd->busy)
        st |= QD_BUSY_BIT;
    if (qd->writeProtect)
        st |= QD_WRITE_PROTECT_BIT;
    if (qd->drq)
        st |= QD_DRQ_BIT;

    bool diskReady = qd->diskLoaded && !qd->opState.loadPending && !qd->opState.writePending;
    if (!diskReady)
    {
        st |= QD_NOT_READY_BIT;
    }

    absolute_time_t now = get_absolute_time();
    uint64_t sinceLast = absolute_time_diff_us(qd->lastRotation, now);
    if (sinceLast >= ROTATION_US)
    {
        qd->lastRotation = now;
        sinceLast = 0;
    }
    if ((sinceLast < PULSE_WIDTH_US) && diskReady)
        st |= QD_DRQ_BIT;

    return st;
}

// Disk Write to SD.
// Write the entire QD image to SD in one go. Potentially quicker than multiple small sector writes.
void qdWriteDisk(t_QdDrive *qd)
{
    // If the disk has been unloaded, but image is in memory (shouldnt happen), exit, we dont know the filename.
    if (!qd->diskLoaded)
        return;

    // Create a ic record to request image write.
    qd->opState.writePending = true;
    qd->opState.pendingWriteId = qdGetNextRequestId(qd);

    t_CoreMsg msg = {.type = MSG_WRITE_FILE, .context = qd, .requestId = qd->opState.pendingWriteId};
    strncpy(msg.fileOp.filename, qd->filename, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = qd->diskImage;
    msg.fileOp.size = qd->diskSize;
    msg.fileOp.diskNo = 0;

    // Add to queue, core 0 will pick up and process.
    queue_add_blocking(qd->requestQueue, &msg);
}
