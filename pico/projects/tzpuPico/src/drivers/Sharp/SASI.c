/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            SASI.c
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     SASI Bus Controller Emulation
//
//                  Reusable SASI (Shugart Associates System Interface) bus controller emulation.
//                  Implements the SASI bus phase state machine, command decoding, and data transfer
//                  for virtual hard disk targets. Designed to be paired with a board-level wrapper
//                  (e.g., MZ1E30.c) that handles I/O port routing and ROM access.
//
//                  Disk images are NOT loaded into PSRAM (22MB+ per target). Instead, sectors are
//                  read/written on demand via MSG_READ_SECTOR/MSG_WRITE_SECTOR through the inter-core
//                  queue to ESP32 SD card. The Z80 spins polling REQ while the sector is fetched
//                  (~1-10ms round trip), which is well within SASI timeout limits.
//
//                  Supports: READ(6), WRITE(6), SEEK(6), TEST UNIT READY, REQUEST SENSE, INQUIRY.
//                  Block size: 256 bytes. Up to 4 targets.
//
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "intercore.h"
#include "drivers/Sharp/SASI.h"
#include "debug.h"

bool sasiDbgEnabled = false;

// ========================================================================================
// Debug Trace
// ========================================================================================

// Pack a trace entry: [phase(4) | rw(1) | port(3) | data(8) | extra(16)]
static inline void sasiTraceLog(t_SASI *sasi, uint8_t phase, bool isRead, uint8_t port, uint8_t data, uint16_t extra)
{
    if (!sasiDbgEnabled)
        return;
    uint32_t entry = ((uint32_t)(phase & 0x0F) << 28) |
                     ((uint32_t)(isRead ? 1 : 0) << 27) |
                     ((uint32_t)(port & 0x07) << 24) |
                     ((uint32_t)data << 16) |
                     (uint32_t)extra;
    sasi->trace.entries[sasi->trace.head] = entry;
    sasi->trace.head = (sasi->trace.head + 1) % SASI_TRACE_SIZE;
    if (sasi->trace.count < SASI_TRACE_SIZE)
        sasi->trace.count++;
}

// Global pointer for dump function (set during init, like WD1773 pattern).
static t_SASI *g_sasiForTrace = NULL;

static const char *sasiPhaseName(t_SASIPhase phase)
{
    switch (phase)
    {
    case SASI_PHASE_BUS_FREE:   return "FREE";
    case SASI_PHASE_SELECTION:  return "SEL";
    case SASI_PHASE_COMMAND:    return "CMD";
    case SASI_PHASE_DATA_IN:    return "DIN";
    case SASI_PHASE_DATA_OUT:   return "DOUT";
    case SASI_PHASE_STATUS_IN:  return "STAT";
    case SASI_PHASE_MESSAGE_IN: return "MSG";
    default:                    return "???";
    }
}

void sasiTraceDump(void)
{
    if (!g_sasiForTrace || g_sasiForTrace->trace.count == 0)
    {
        debugf("SASI: no trace data\r\n");
        return;
    }

    t_SASI *sasi = g_sasiForTrace;
    int start = (sasi->trace.count < SASI_TRACE_SIZE)
                    ? 0
                    : sasi->trace.head;
    int count = sasi->trace.count;

    debugf("SASI trace (%d entries):\r\n", count);
    for (int i = 0; i < count; i++)
    {
        int idx = (start + i) % SASI_TRACE_SIZE;
        uint32_t e = sasi->trace.entries[idx];
        uint8_t phase = (e >> 28) & 0x0F;
        bool isRead   = (e >> 27) & 1;
        uint8_t port  = (e >> 24) & 0x07;
        uint8_t data  = (e >> 16) & 0xFF;
        uint16_t extra = e & 0xFFFF;
        debugf("  %s %s P%d D=%02X x=%04X\r\n",
               sasiPhaseName((t_SASIPhase)phase),
               isRead ? "RD" : "WR", port, data, extra);
    }
}

// ========================================================================================
// Internal Helpers
// ========================================================================================

static uint32_t sasiGetNextRequestId(t_SASI *sasi)
{
    return sasi->nextRequestId++;
}

// Return the bus phase signal bits for port 0xA5 read based on current phase.
// MSG(4) | C/D(3) | I/O(2)
static uint8_t sasiPhaseSignals(t_SASIPhase phase)
{
    switch (phase)
    {
    case SASI_PHASE_COMMAND:    return SASI_STAT_CD;                                 // C/D=1, I/O=0
    case SASI_PHASE_DATA_IN:   return SASI_STAT_IO;                                 // C/D=0, I/O=1
    case SASI_PHASE_DATA_OUT:  return 0;                                             // C/D=0, I/O=0
    case SASI_PHASE_STATUS_IN: return SASI_STAT_CD | SASI_STAT_IO;                  // C/D=1, I/O=1
    case SASI_PHASE_MESSAGE_IN: return SASI_STAT_MSG | SASI_STAT_CD | SASI_STAT_IO; // MSG=1, C/D=1, I/O=1
    default:                   return 0;
    }
}

// Decode LBA from CDB6: [opcode, LUN(7:5)|LBA2(4:0), LBA1, LBA0, NOB, CTRL]
static uint32_t sasiCdbLBA(const uint8_t *cdb)
{
    return ((uint32_t)(cdb[1] & 0x1F) << 16) | ((uint32_t)cdb[2] << 8) | cdb[3];
}

static uint8_t sasiCdbBlockCount(const uint8_t *cdb)
{
    return cdb[4];
}

// ========================================================================================
// Sector-Level I/O (on-demand from SD via ESP32)
// ========================================================================================

// Queue an async sector read from SD card for the current LBA.
// Sets readPending=true, REQ stays deasserted until sasiProcessResponses gets the data.
static void sasiQueueReadBlock(t_SASI *sasi)
{
    int tid = sasi->selectedTarget;
    if (tid < 0 || !sasi->target[tid].ready)
        return;

    uint32_t offset = sasi->lba * SASI_BLOCK_SIZE;

    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = MSG_READ_SECTOR;
    msg.context = sasi;
    msg.requestId = sasiGetNextRequestId(sasi);
    strncpy(msg.sectorOp.filename, sasi->target[tid].filename, MAX_IC_FILENAME_LEN - 1);
    msg.sectorOp.offset = offset;
    msg.sectorOp.size = SASI_BLOCK_SIZE;
    msg.sectorOp.buffer = sasi->buffer;

    sasi->readPending = true;
    sasi->readRequestId = msg.requestId;
    sasi->req = false;  // Z80 polls status; REQ stays low until sector arrives.

    queue_try_add(sasi->requestQueue, &msg);
}

// Queue an async sector write to SD card from the buffer at current LBA.
static void sasiQueueWriteBlock(t_SASI *sasi)
{
    int tid = sasi->selectedTarget;
    if (tid < 0 || !sasi->target[tid].ready)
        return;

    uint32_t offset = sasi->lba * SASI_BLOCK_SIZE;

    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = MSG_WRITE_SECTOR;
    msg.context = sasi;
    msg.requestId = sasiGetNextRequestId(sasi);
    strncpy(msg.sectorOp.filename, sasi->target[tid].filename, MAX_IC_FILENAME_LEN - 1);
    msg.sectorOp.offset = offset;
    msg.sectorOp.size = SASI_BLOCK_SIZE;
    msg.sectorOp.buffer = sasi->buffer;

    sasi->writePending = true;
    sasi->writeRequestId = msg.requestId;

    queue_try_add(sasi->requestQueue, &msg);
}

// ========================================================================================
// Command Processing
// ========================================================================================

// Process a complete CDB and transition to the appropriate phase.
static void sasiProcessCommand(t_SASI *sasi)
{
    uint8_t opcode = sasi->cdb[0];
    uint32_t lba = sasiCdbLBA(sasi->cdb);
    uint8_t nob = sasiCdbBlockCount(sasi->cdb);
    int tid = sasi->selectedTarget;

    if (sasiDbgEnabled)
        debugf("SASI:CMD op=%02X lba=%06X nob=%d tgt=%d\r\n", opcode, lba, nob, tid);

    sasi->senseKey = SASI_SENSE_NO_SENSE;
    sasi->statusByte = SASI_STATUS_GOOD;
    sasi->messageByte = SASI_MSG_COMPLETE;

    switch (opcode)
    {
    case SASI_CMD_TEST_UNIT_READY:
        if (tid < 0 || !sasi->target[tid].ready)
        {
            sasi->statusByte = SASI_STATUS_CHECK;
            sasi->senseKey = SASI_SENSE_NOT_READY;
        }
        sasi->phase = SASI_PHASE_STATUS_IN;
        sasi->req = true;
        break;

    case SASI_CMD_REQUEST_SENSE:
    {
        memset(sasi->buffer, 0, SASI_BLOCK_SIZE);
        sasi->buffer[0] = sasi->senseKey;
        sasi->bufferPos = 0;
        sasi->bufferSize = 4;
        sasi->phase = SASI_PHASE_DATA_IN;
        sasi->req = true;
        break;
    }

    case SASI_CMD_READ6:
        if (nob == 0) nob = 1;
        sasi->lba = lba;
        sasi->blocksRemaining = nob;
        sasi->totalBlocks = nob;

        if (tid < 0 || !sasi->target[tid].ready)
        {
            sasi->statusByte = SASI_STATUS_CHECK;
            sasi->senseKey = SASI_SENSE_NOT_READY;
            sasi->phase = SASI_PHASE_STATUS_IN;
            sasi->req = true;
        }
        else if ((uint64_t)(lba + nob) * SASI_BLOCK_SIZE > sasi->target[tid].diskSize)
        {
            sasi->statusByte = SASI_STATUS_CHECK;
            sasi->senseKey = SASI_SENSE_ILLEGAL_REQ;
            sasi->phase = SASI_PHASE_STATUS_IN;
            sasi->req = true;
        }
        else
        {
            // Enter DATA_IN phase but with REQ=0 — sector read is async.
            sasi->phase = SASI_PHASE_DATA_IN;
            sasi->bufferPos = 0;
            sasi->bufferSize = SASI_BLOCK_SIZE;
            sasiQueueReadBlock(sasi);
            // REQ will be asserted by sasiProcessResponses when sector arrives.
        }
        break;

    case SASI_CMD_WRITE6:
        if (nob == 0) nob = 1;
        sasi->lba = lba;
        sasi->blocksRemaining = nob;
        sasi->totalBlocks = nob;

        if (tid < 0 || !sasi->target[tid].ready)
        {
            sasi->statusByte = SASI_STATUS_CHECK;
            sasi->senseKey = SASI_SENSE_NOT_READY;
            sasi->phase = SASI_PHASE_STATUS_IN;
            sasi->req = true;
        }
        else
        {
            sasi->bufferPos = 0;
            sasi->bufferSize = SASI_BLOCK_SIZE;
            sasi->phase = SASI_PHASE_DATA_OUT;
            sasi->req = true;
        }
        break;

    case SASI_CMD_SEEK6:
        sasi->phase = SASI_PHASE_STATUS_IN;
        sasi->req = true;
        break;

    case SASI_CMD_INQUIRY:
    {
        memset(sasi->buffer, 0, SASI_BLOCK_SIZE);
        sasi->buffer[0] = 0x00;  // Direct access device
        sasi->buffer[1] = 0x00;  // Not removable
        sasi->buffer[2] = 0x01;  // SASI compliance
        sasi->buffer[3] = 0x00;  // Response format
        sasi->buffer[4] = 31;    // Additional length
        memcpy(&sasi->buffer[8], "SHARP   ", 8);
        memcpy(&sasi->buffer[16], "MZ-1E30 HDD     ", 16);
        memcpy(&sasi->buffer[32], "1.0 ", 4);
        sasi->bufferPos = 0;
        sasi->bufferSize = 36;
        sasi->phase = SASI_PHASE_DATA_IN;
        sasi->req = true;
        break;
    }

    default:
        debugf("SASI:CMD unknown op=%02X\r\n", opcode);
        sasi->statusByte = SASI_STATUS_CHECK;
        sasi->senseKey = SASI_SENSE_ILLEGAL_REQ;
        sasi->phase = SASI_PHASE_STATUS_IN;
        sasi->req = true;
        break;
    }
}

// ========================================================================================
// Public API — Bus Operations
// ========================================================================================

bool sasiInit(t_SASI *sasi, queue_t *requestQueue, queue_t *responseQueue)
{
    memset(sasi, 0, sizeof(t_SASI));
    sasi->requestQueue = requestQueue;
    sasi->responseQueue = responseQueue;
    sasi->selectedTarget = -1;
    sasi->phase = SASI_PHASE_BUS_FREE;
    sasi->nextRequestId = 1;
    g_sasiForTrace = sasi;
    return true;
}

void sasiReset(t_SASI *sasi)
{
    sasi->phase = SASI_PHASE_BUS_FREE;
    sasi->selectedTarget = -1;
    sasi->selAsserted = false;
    sasi->rstAsserted = false;
    sasi->req = false;
    sasi->ack = false;
    sasi->bsy = false;
    sasi->cdbPos = 0;
    sasi->bufferPos = 0;
    sasi->bufferSize = 0;
    sasi->blocksRemaining = 0;
    sasi->readPending = false;
    sasi->statusByte = SASI_STATUS_GOOD;
    sasi->messageByte = SASI_MSG_COMPLETE;
    sasi->senseKey = SASI_SENSE_NO_SENSE;
    if (sasiDbgEnabled)
        debugf("SASI:RST\r\n");
}

void sasiWriteData(t_SASI *sasi, uint8_t val)
{
    sasiTraceLog(sasi, sasi->phase, false, 0xA4 & 0x07, val, 0);

    sasi->dataOut = val;

    switch (sasi->phase)
    {
    case SASI_PHASE_BUS_FREE:
    case SASI_PHASE_SELECTION:
        break;

    case SASI_PHASE_COMMAND:
        if (sasi->cdbPos < SASI_CDB_SIZE)
        {
            sasi->cdb[sasi->cdbPos++] = val;

            sasi->ack = true;
            sasi->req = false;

            if (sasi->cdbPos >= SASI_CDB_SIZE)
            {
                sasi->ack = false;
                sasiProcessCommand(sasi);
            }
            else
            {
                sasi->ack = false;
                sasi->req = true;
            }
        }
        break;

    case SASI_PHASE_DATA_OUT:
        if (sasi->bufferPos < sasi->bufferSize)
        {
            sasi->buffer[sasi->bufferPos++] = val;

            sasi->ack = true;
            sasi->req = false;
            sasi->ack = false;

            if (sasi->bufferPos >= sasi->bufferSize)
            {
                // Block complete — queue write to SD card.
                sasiQueueWriteBlock(sasi);

                sasi->lba++;
                sasi->blocksRemaining--;

                if (sasi->blocksRemaining > 0)
                {
                    sasi->bufferPos = 0;
                    sasi->bufferSize = SASI_BLOCK_SIZE;
                    sasi->req = true;
                }
                else
                {
                    sasi->phase = SASI_PHASE_STATUS_IN;
                    sasi->req = true;
                }
            }
            else
            {
                sasi->req = true;
            }
        }
        break;

    default:
        break;
    }
}

uint8_t sasiReadData(t_SASI *sasi)
{
    uint8_t result = 0xFF;

    switch (sasi->phase)
    {
    case SASI_PHASE_DATA_IN:
        if (sasi->bufferPos < sasi->bufferSize)
        {
            result = sasi->buffer[sasi->bufferPos++];

            sasi->ack = true;
            sasi->req = false;
            sasi->ack = false;

            if (sasi->bufferPos >= sasi->bufferSize)
            {
                sasi->lba++;
                sasi->blocksRemaining--;

                if (sasi->blocksRemaining > 0)
                {
                    // Queue next block read — REQ stays low until it arrives.
                    sasi->bufferPos = 0;
                    sasi->bufferSize = SASI_BLOCK_SIZE;
                    sasiQueueReadBlock(sasi);
                }
                else
                {
                    sasi->phase = SASI_PHASE_STATUS_IN;
                    sasi->req = true;
                }
            }
            else
            {
                sasi->req = true;
            }
        }
        break;

    case SASI_PHASE_STATUS_IN:
        result = sasi->statusByte;

        sasi->ack = true;
        sasi->req = false;
        sasi->ack = false;
        sasi->phase = SASI_PHASE_MESSAGE_IN;
        sasi->req = true;
        break;

    case SASI_PHASE_MESSAGE_IN:
        result = sasi->messageByte;

        sasi->ack = true;
        sasi->req = false;
        sasi->ack = false;
        sasi->bsy = false;
        sasi->phase = SASI_PHASE_BUS_FREE;
        sasi->selectedTarget = -1;
        sasi->req = false;
        break;

    default:
        break;
    }

    sasiTraceLog(sasi, sasi->phase, true, 0xA4 & 0x07, result, 0);
    return result;
}

void sasiWriteControl(t_SASI *sasi, uint8_t val)
{
    sasiTraceLog(sasi, sasi->phase, false, 0xA5 & 0x07, val, 0);

    bool newSel = (val & SASI_CTRL_SEL) != 0;
    bool newRst = (val & SASI_CTRL_RST) != 0;

    // Handle RST — full bus reset.
    if (newRst && !sasi->rstAsserted)
    {
        sasiReset(sasi);
        sasi->rstAsserted = true;
        return;
    }
    if (!newRst && sasi->rstAsserted)
    {
        sasi->rstAsserted = false;
    }

    // Handle SEL assertion/deassertion for target selection.
    // SASI protocol: Host asserts SEL + target ID on data bus. Target sees its ID
    // and asserts BSY (while SEL is still active). Host polls for BSY=1, then
    // deasserts SEL. Command phase begins.
    if (newSel && !sasi->selAsserted)
    {
        sasi->selAsserted = true;
        sasi->selectedTarget = -1;
        for (int i = 0; i < SASI_MAX_TARGETS; i++)
        {
            if (sasi->dataOut & (1 << i))
            {
                sasi->selectedTarget = i;
                break;
            }
        }

        // Target responds to SEL by asserting BSY immediately (while SEL is still active).
        // The Z80 polls status waiting for BSY=1 before deasserting SEL.
        if (sasi->selectedTarget >= 0 && sasi->selectedTarget < SASI_MAX_TARGETS &&
            sasi->target[sasi->selectedTarget].ready)
        {
            sasi->bsy = true;
            sasi->phase = SASI_PHASE_SELECTION;
            if (sasiDbgEnabled)
                debugf("SASI:SEL tgt=%d data=%02X → BSY\r\n", sasi->selectedTarget, sasi->dataOut);
        }
        else
        {
            if (sasiDbgEnabled)
                debugf("SASI:SEL tgt=%d data=%02X → no target\r\n", sasi->selectedTarget, sasi->dataOut);
        }
    }
    else if (!newSel && sasi->selAsserted)
    {
        // SEL deasserted — if BSY is active, transition to COMMAND phase.
        sasi->selAsserted = false;

        if (sasi->bsy && sasi->selectedTarget >= 0)
        {
            sasi->phase = SASI_PHASE_COMMAND;
            sasi->cdbPos = 0;
            sasi->req = true;
            if (sasiDbgEnabled)
                debugf("SASI:CMD phase tgt=%d\r\n", sasi->selectedTarget);
        }
        else
        {
            // No valid target — remain BUS_FREE.
            sasi->selectedTarget = -1;
            sasi->phase = SASI_PHASE_BUS_FREE;
        }
    }
}

uint8_t sasiReadStatus(t_SASI *sasi)
{
    // If a sector read is pending, check the response queue inline.
    // The Z80 polls status in a tight loop; PollCB only runs between Z80_run batches
    // which may not be frequent enough. Checking here ensures the response is picked
    // up as soon as it arrives from Core 0's ESP32 SPI transaction.
    if (sasi->readPending)
    {
        sasiProcessResponses(sasi);
    }

    uint8_t result = 0;

    if (sasi->bsy)
        result |= SASI_STAT_BSY;

    if (sasi->req)
        result |= SASI_STAT_REQ;

    if (sasi->ack)
        result |= SASI_STAT_ACK;

    if (sasi->phase != SASI_PHASE_BUS_FREE && sasi->phase != SASI_PHASE_SELECTION)
        result |= sasiPhaseSignals(sasi->phase);

    sasiTraceLog(sasi, sasi->phase, true, 0xA5 & 0x07, result, 0);
    return result;
}

// ========================================================================================
// Target Configuration (no RAM allocation — sector I/O is on-demand)
// ========================================================================================

void sasiSetTarget(t_SASI *sasi, int targetId, const char *filename, uint32_t diskSize)
{
    if (targetId < 0 || targetId >= SASI_MAX_TARGETS)
        return;

    t_SASITarget *tgt = &sasi->target[targetId];
    tgt->filename = filename ? strdup(filename) : NULL;
    tgt->diskSize = diskSize;
    tgt->ready = (filename != NULL && diskSize > 0);

    debugf("SASI:TGT %d file=%s size=%u ready=%d\r\n",
           targetId, filename ? filename : "(none)", diskSize, tgt->ready);
}

void sasiChangeDisk(t_SASI *sasi, int targetId, const char *newFilename)
{
    if (targetId < 0 || targetId >= SASI_MAX_TARGETS)
        return;

    t_SASITarget *tgt = &sasi->target[targetId];

    if (tgt->filename)
    {
        free(tgt->filename);
        tgt->filename = NULL;
    }
    tgt->ready = false;

    if (newFilename)
    {
        tgt->filename = strdup(newFilename);
        tgt->ready = true;
    }
}

// ========================================================================================
// Async Response Processing (called from PollCB on Core 1)
// ========================================================================================

void sasiProcessResponses(t_SASI *sasi)
{
    t_CoreMsg msg;

    while (queue_try_remove(sasi->responseQueue, &msg))
    {
        // Only process messages targeted at this controller.
        if (msg.context != sasi)
        {
            queue_try_add(sasi->responseQueue, &msg);
            break;
        }

        switch (msg.type)
        {
        case MSG_READ_COMPLETE:
            if (sasi->readPending && sasi->readRequestId == msg.requestId)
            {
                sasi->readPending = false;
                if (msg.response.success)
                {
                    sasi->req = true;
                }
                else
                {
                    debugf("SASI:RD FAIL lba=%u\r\n", sasi->lba);
                    sasi->statusByte = SASI_STATUS_CHECK;
                    sasi->senseKey = SASI_SENSE_NOT_READY;
                    sasi->phase = SASI_PHASE_STATUS_IN;
                    sasi->req = true;
                }
            }
            break;

        case MSG_WRITE_COMPLETE:
            if (sasi->writePending && sasi->writeRequestId == msg.requestId)
            {
                sasi->writePending = false;
                if (!msg.response.success)
                    debugf("SASI:WR FAIL id=%u\r\n", msg.requestId);
            }
            break;

        default:
            break;
        }
    }
}

// ========================================================================================
// ROM Access
// ========================================================================================

void sasiWriteRomAddr(t_SASI *sasi, uint8_t val)
{
    // Data bus bits 6-0 → ROM address A14-A8. Bit 7 is invalid/unused.
    sasi->romAddrHigh = val & 0x7F;
    sasiTraceLog(sasi, sasi->phase, false, 0, val, (uint16_t)sasi->romAddrHigh << 8);
}

uint8_t sasiReadRomData(t_SASI *sasi, uint8_t addrLow)
{
    if (!sasi->romData)
        return 0xFF;

    uint32_t addr = ((uint32_t)sasi->romAddrHigh << 8) | addrLow;
    if (addr >= sasi->romSize)
        return 0xFF;

    uint8_t result = sasi->romData[addr];
    sasiTraceLog(sasi, sasi->phase, true, 1, result, (uint16_t)addr);
    return result;
}
