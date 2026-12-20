/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            EinsteinFDC.c
// Created:         Jun 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Einstein TC-01 FDC Interface
//
//                  WD1770 FDC emulation for the Tatung Einstein TC-01.
//                  Ports 0x18-0x1B (WD1770 registers), port 0x23 (drive select + side).
//
//                  The WD1770 is register-compatible with the WD1773 but with non-inverted
//                  data bus (unlike the Sharp MZ machines which invert).
//
//                  FDC is polled only (no interrupt connection on the Einstein hardware).
//                  Drive select and side select are external to the FDC (port 0x23).
//
//                  Supports 2 virtual drives with per-drive disk images via web GUI changeDisk.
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
#include "hardware/watchdog.h"
#include "hardware/xip_cache.h"
#include "intercore.h"
#include "drivers/Tatung/WD1770.h"
#include "drivers/Tatung/EinsteinTC01.h"
#include "drivers/Tatung/EinsteinFDC.h"

// FDC trace flag (defined in WD1770.c, toggled via debug shell "fdctrace on/off").
extern bool fdc1770DbgEnabled;

// ---------------------------------------------------------------------------
// Module state
// ---------------------------------------------------------------------------
static t_EinsteinFDC *einsteinFdcCtrl = NULL;
static bool einsteinFdcIsPhysical = false;
static t_Z80CPU *einsteinFdcCpu = NULL;      // Saved for debug shell hook callbacks.

// ---------------------------------------------------------------------------
// I/O handler: WD1770 FDC registers (ports 0x18-0x1B)
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(EinsteinFDC_IO_WD1770)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    uint8_t reg = addr & 0x03;  // 0x18→0, 0x19→1, 0x1A→2, 0x1B→3

    if (read)
        return wd1770_read(&einsteinFdcCtrl->fdc, reg);

    wd1770_write(&einsteinFdcCtrl->fdc, reg, data);
    return data;
}

// ---------------------------------------------------------------------------
// Per-drive state save/restore — avoids SD card reload on drive switch.
// ---------------------------------------------------------------------------
static void einsteinFdc_saveDriveState(int drv)
{
    t_WD1770 *wd = &einsteinFdcCtrl->fdc;
    t_EinsteinDriveCache *c = &einsteinFdcCtrl->driveCache[drv];
    c->loaded       = wd->diskLoaded;
    c->diskSize     = wd->diskSize;
    c->isExtendedDsk = wd->isExtendedDsk;
    c->isD88        = wd->isD88;
    c->trackOffsets = wd->trackOffsets;
    c->trackSizes   = wd->trackSizes;
    c->d88PhysMap   = wd->d88PhysMap;
    c->totalTracks  = wd->totalTracks;
    c->cylinders    = wd->cylinders;
    c->heads        = wd->heads;
    c->writeProtect = wd->writeProtect;
}

static void einsteinFdc_restoreDriveState(int drv)
{
    t_WD1770 *wd = &einsteinFdcCtrl->fdc;
    t_EinsteinDriveCache *c = &einsteinFdcCtrl->driveCache[drv];

    // Point WD1770 at this drive's PSRAM buffer (with cache-through alias).
    wd->diskImage = PSRAM_UNCACHED(einsteinFdcCtrl->disk[drv]);

    if (c->loaded)
    {
        wd->diskLoaded   = true;
        wd->diskSize     = c->diskSize;
        wd->isExtendedDsk = c->isExtendedDsk;
        wd->isD88        = c->isD88;
        wd->trackOffsets = c->trackOffsets;
        wd->trackSizes   = c->trackSizes;
        wd->d88PhysMap   = c->d88PhysMap;
        wd->totalTracks  = c->totalTracks;
        wd->cylinders    = c->cylinders;
        wd->heads        = c->heads;
        wd->writeProtect = c->writeProtect;
    }
    else
    {
        wd->diskLoaded = false;
    }

    // Update the filename used for sector write-back.
    if (wd->filename) free((void *)wd->filename);
    wd->filename = einsteinFdcCtrl->diskName[drv] ? strdup(einsteinFdcCtrl->diskName[drv]) : NULL;
}

// ---------------------------------------------------------------------------
// I/O handler: Drive select + side (port 0x23)
//   Bits 0-3: drive select (active high, one-hot: bit0=drv0, bit1=drv1, etc.)
//   Bit 4:    side select (0=side 0, 1=side 1)
// Note: Einstein hardware inverts the written value before latching.
// ---------------------------------------------------------------------------
static uint8_t __func_in_RAM(EinsteinFDC_IO_DriveSel)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void)cpu;
    (void)addr;

    if (read)
        return einsteinFdcCtrl->driveSelect;

    // Drive select latch: bits 0-3 = drive (one-hot), bit 4 = side select.
    // No inversion — the MOS writes the value directly.
    einsteinFdcCtrl->driveSelect = data & 0x1F;

    // Decode drive number from one-hot encoding.
    int drv = 0;
    if (data & 0x02) drv = 1;
    else if (data & 0x04) drv = 2;
    else if (data & 0x08) drv = 3;

    // Set side.
    uint8_t head = (data >> 4) & 0x01;
    wd1770_setHead(&einsteinFdcCtrl->fdc, head);

    if (fdc1770DbgEnabled)
        debugf("FDC:DRVSEL raw=%02X drv=%d head=%d\r\n", data, drv, head);

    // Switch virtual drive: save current drive's state, restore new drive's state.
    // Uses per-drive PSRAM buffers and cached format data — no SD card reload needed.
    if (drv < EINSTEIN_MAX_DRIVES && drv != einsteinFdcCtrl->currentDrive)
    {
        einsteinFdc_saveDriveState(einsteinFdcCtrl->currentDrive);
        einsteinFdcCtrl->currentDrive = drv;
        einsteinFdc_restoreDriveState(drv);
    }

    return data;
}

// ===========================================================================
// Physical disk imaging: read/write floppy ↔ CPC DSK file on SD card.
//
// Uses Z80CPU_readPhysicalIO / Z80CPU_writePhysicalIO to drive the real
// WD1770 on the Einstein motherboard via Z80 bus cycles.
// ===========================================================================

// WD1770 physical I/O helpers.
#define WD_RD_STATUS()   Z80CPU_readPhysicalIO(cpu, EINSTEIN_IO_FDC_CMD)
#define WD_WR_CMD(v)     Z80CPU_writePhysicalIO(cpu, EINSTEIN_IO_FDC_CMD, (v))
#define WD_RD_DATA()     Z80CPU_readPhysicalIO(cpu, EINSTEIN_IO_FDC_DATA)
#define WD_WR_DATA(v)    Z80CPU_writePhysicalIO(cpu, EINSTEIN_IO_FDC_DATA, (v))
#define WD_WR_TRACK(v)   Z80CPU_writePhysicalIO(cpu, EINSTEIN_IO_FDC_TRACK, (v))
#define WD_WR_SECTOR(v)  Z80CPU_writePhysicalIO(cpu, EINSTEIN_IO_FDC_SECTOR, (v))
#define WD_WR_DRVSEL(v)  Z80CPU_writePhysicalIO(cpu, EINSTEIN_IO_DRIVESEL, (v))

// Wait for BUSY (bit 0) to clear.  Returns final status or 0xFF on timeout.
static uint8_t einsteinFdc_waitNotBusy(t_Z80CPU *cpu, int timeoutMs)
{
    for (int ms = 0; ms < timeoutMs; ms++)
    {
        uint8_t st = WD_RD_STATUS();
        if (!(st & 0x01))
            return st;
        busy_wait_ms(1);
        if ((ms & 0x3F) == 0) watchdog_update();
    }
    return 0xFF;
}

// Issue RESTORE (seek to track 0) and wait for completion.
static bool einsteinFdc_restore(t_Z80CPU *cpu)
{
    WD_WR_CMD(0x0B);  // RESTORE, h=1 (head load), V=0, step rate 11 (slowest)
    busy_wait_ms(5);
    uint8_t st = einsteinFdc_waitNotBusy(cpu, 5000);
    if (st == 0xFF)
    {
        debugf("DSKIMG: RESTORE timeout\r\n");
        return false;
    }
    if (st & 0x10)
    {
        debugf("DSKIMG: RESTORE seek error (st=%02X)\r\n", st);
        return false;
    }
    debugf("DSKIMG: RESTORE OK st=%02X\r\n", st);
    return true;
}

// Issue SEEK to target track and wait for completion.
static bool einsteinFdc_seek(t_Z80CPU *cpu, uint8_t track)
{
    WD_WR_DATA(track);     // Data register = target track
    WD_WR_CMD(0x1B);       // SEEK, h=1 (head load), V=0, step rate 11
    busy_wait_ms(2);
    uint8_t st = einsteinFdc_waitNotBusy(cpu, 3000);
    if (st == 0xFF || (st & 0x10))
    {
        debugf("DSKIMG: SEEK T%d fail st=%02X\r\n", track, st);
        return false;
    }
    return true;
}

// Read one sector from physical FDC into buffer.  Returns bytes read.
static int einsteinFdc_readSector(t_Z80CPU *cpu, uint8_t sector, uint8_t *buf, int sectorSize)
{
    WD_WR_CMD(0xD0);       // FORCE INTERRUPT — clean state before new command.
    busy_wait_us(100);

    WD_WR_SECTOR(sector);
    WD_WR_CMD(0x80);       // READ SECTOR
    busy_wait_us(100);     // Let WD1770 latch command and set BUSY.

    int bytesRead = 0;
    for (int i = 0; i < sectorSize; i++)
    {
        uint8_t st;
        int timeout = 500000;
        do { st = WD_RD_STATUS(); } while ((st & 0x01) && !(st & 0x02) && --timeout);
        if (!(st & 0x02)) break;  // No DRQ
        buf[i] = WD_RD_DATA();
        bytesRead++;
    }

    // Wait for command to complete.
    einsteinFdc_waitNotBusy(cpu, 1000);
    return bytesRead;
}

// Write one sector to physical FDC from buffer.  Returns bytes written.
// If verifyBuf is non-NULL, reads the sector back and compares.
static int einsteinFdc_writeSector(t_Z80CPU *cpu, uint8_t sector, const uint8_t *buf, int sectorSize, uint8_t *verifyBuf)
{
    // Force Interrupt to cleanly reset the FDC state from any previous command.
    WD_WR_CMD(0xD0);
    busy_wait_us(100);

    WD_WR_SECTOR(sector);
    WD_WR_CMD(0xA0);       // WRITE SECTOR

    // Wait for the WD1770 to latch the command and set BUSY before polling.
    busy_wait_us(100);

    int bytesWritten = 0;
    for (int i = 0; i < sectorSize; i++)
    {
        uint8_t st;
        int timeout = 500000;
        do { st = WD_RD_STATUS(); } while ((st & 0x01) && !(st & 0x02) && --timeout);
        if (!(st & 0x02)) break;  // No DRQ
        WD_WR_DATA(buf[i]);
        bytesWritten++;
    }

    // Wait for command to complete (WD1770 finishes writing CRC to disk).
    uint8_t finalSt = einsteinFdc_waitNotBusy(cpu, 1000);

    // Check for write errors in final status.
    if (finalSt & 0x04)
        debugf("DSKIMG: WR S%d LOST_DATA st=%02X\r\n", sector, finalSt);
    if (finalSt & 0x40)
        debugf("DSKIMG: WR S%d WRITE_PROTECT st=%02X\r\n", sector, finalSt);
    if (finalSt & 0x10)
        debugf("DSKIMG: WR S%d RNF st=%02X\r\n", sector, finalSt);

    // Verify: read the sector back and compare.
    if (verifyBuf && bytesWritten == sectorSize)
    {
        int readBack = einsteinFdc_readSector(cpu, sector, verifyBuf, sectorSize);
        if (readBack != sectorSize)
        {
            debugf("DSKIMG: VERIFY S%d read-back failed (%d/%d)\r\n", sector, readBack, sectorSize);
            return -1;  // Verify failed.
        }
        if (memcmp(buf, verifyBuf, sectorSize) != 0)
        {
            // Find first differing byte for diagnostic.
            int diffAt = 0;
            for (int i = 0; i < sectorSize; i++) { if (buf[i] != verifyBuf[i]) { diffAt = i; break; } }
            debugf("DSKIMG: VERIFY S%d MISMATCH at byte %d: wrote=%02X read=%02X\r\n",
                   sector, diffAt, buf[diffAt], verifyBuf[diffAt]);
            return -2;  // Data mismatch.
        }
    }

    return bytesWritten;
}

// Format and write an entire track using WRITE TRACK (0xF0).
// Lays down sector headers, gaps, and data in one pass — refreshes the
// magnetic transitions, which can recover marginal spots on the media.
// sectorIds[]: array of sector IDs in the order they should be formatted.
// sectorData[]: array of pointers to 512-byte data for each sector.
static bool einsteinFdc_formatAndWriteTrack(t_Z80CPU *cpu, uint8_t cyl, uint8_t head,
                                            int spt, int secSz,
                                            const uint8_t *sectorIds, const uint8_t **sectorData)
{
    WD_WR_CMD(0xD0);       // Force Interrupt — clean state.
    busy_wait_us(100);

    WD_WR_CMD(0xF0);       // WRITE TRACK (format)
    busy_wait_us(100);

    // Helper: feed one byte to the WD1770 via DRQ polling.
    // Returns false on timeout (index pulse arrived → track complete).
    #define FMT_BYTE(val) do {                                                  \
        uint8_t _st;                                                            \
        int _to = 500000;                                                       \
        do { _st = WD_RD_STATUS(); } while ((_st & 0x01) && !(_st & 0x02) && --_to); \
        if (!(_st & 0x02)) goto fmt_done;                                       \
        WD_WR_DATA(val);                                                        \
    } while(0)

    #define FMT_FILL(val, cnt) do { for (int _i = 0; _i < (cnt); _i++) FMT_BYTE(val); } while(0)

    // --- Track preamble ---
    FMT_FILL(0x4E, 40);   // GAP4a: post-index gap
    FMT_FILL(0x00, 6);    // Sync
    FMT_BYTE(0xFC);       // Index mark (optional, some formats include it)
    FMT_FILL(0x4E, 26);   // GAP1

    // --- Sectors ---
    for (int s = 0; s < spt; s++)
    {
        FMT_FILL(0x00, 12);   // Sync field
        FMT_BYTE(0xF5);       // Write A1 with missing clock (3 times)
        FMT_BYTE(0xF5);
        FMT_BYTE(0xF5);
        FMT_BYTE(0xFE);       // ID Address Mark
        FMT_BYTE(cyl);        // C — cylinder
        FMT_BYTE(head);       // H — head
        FMT_BYTE(sectorIds[s]); // R — sector ID
        FMT_BYTE(0x02);       // N — size code (512 bytes)
        FMT_BYTE(0xF7);       // Generate CRC (2 bytes auto-written)
        FMT_FILL(0x4E, 22);   // GAP2
        FMT_FILL(0x00, 12);   // Sync field
        FMT_BYTE(0xF5);       // Write A1 with missing clock (3 times)
        FMT_BYTE(0xF5);
        FMT_BYTE(0xF5);
        FMT_BYTE(0xFB);       // Data Address Mark
        // Data field
        for (int b = 0; b < secSz; b++)
            FMT_BYTE(sectorData[s][b]);
        FMT_BYTE(0xF7);       // Generate CRC
        FMT_FILL(0x4E, 42);   // GAP3
    }

    // --- Track postamble: fill with 0x4E until index pulse terminates the write ---
    for (int i = 0; i < 400; i++)
    {
        uint8_t st;
        int to = 10000;
        do { st = WD_RD_STATUS(); } while ((st & 0x01) && !(st & 0x02) && --to);
        if (!(st & 0x02)) break;  // No more DRQ — index pulse arrived, write done.
        WD_WR_DATA(0x4E);
    }

fmt_done:
    {
        uint8_t finalSt = einsteinFdc_waitNotBusy(cpu, 2000);
        if (finalSt & 0x04)
            debugf("DSKIMG: FORMAT C%d H%d LOST_DATA st=%02X\r\n", cyl, head, finalSt);
        if (finalSt & 0x40)
            debugf("DSKIMG: FORMAT C%d H%d WRITE_PROTECT st=%02X\r\n", cyl, head, finalSt);
    }

    #undef FMT_BYTE
    #undef FMT_FILL

    return true;
}

// Build Track-Info header for a CPC DSK track.
static void einsteinFdc_buildTrackInfo(uint8_t *trkBuf, uint8_t cyl, uint8_t head,
                                       int spt, int sectorSize, int sectorStart)
{
    memset(trkBuf, 0, EDSK_TRACK_HDR_SIZE);
    memcpy(trkBuf, "Track-Info\r\n", 12);
    trkBuf[0x10] = cyl;
    trkBuf[0x11] = head;
    trkBuf[0x14] = (sectorSize == 128) ? 0 : (sectorSize == 256) ? 1 : (sectorSize == 512) ? 2 : 3;
    trkBuf[0x15] = spt;
    trkBuf[0x16] = 0x2A;   // Gap3 length
    trkBuf[0x17] = 0xE5;   // Filler byte

    for (int s = 0; s < spt; s++)
    {
        uint8_t *si = &trkBuf[0x18 + s * 8];
        si[0] = cyl;
        si[1] = head;
        si[2] = (uint8_t)(sectorStart + s);  // R — sector ID
        si[3] = trkBuf[0x14];                // N — size code
    }
}

// ---------------------------------------------------------------------------
// Read physical floppy → CPC DSK file on SD card.
// ---------------------------------------------------------------------------
static void einsteinFdc_doDiskRead(t_Z80CPU *cpu)
{
    t_EinsteinFDC *ctrl = einsteinFdcCtrl;
    t_EinsteinDskImg *img = &ctrl->dskImg;

    int cyls  = img->cylinders ? img->cylinders : EINSTEIN_DISK_CYLS;
    int heads = img->heads     ? img->heads     : EINSTEIN_DISK_HEADS;
    int spt   = EINSTEIN_DISK_SPT;
    int secSz = EINSTEIN_DISK_SECSZ;

    debugf("DSKIMG: READ starting %d cyl x %d heads x %d spt\r\n", cyls, heads, spt);

    // Select drive 0, side 0.
    WD_WR_DRVSEL(0x01);
    busy_wait_ms(500);  // Motor spin-up time.
    watchdog_update();

    // RESTORE to track 0.
    if (!einsteinFdc_restore(cpu))
    {
        img->active = false;
        return;
    }

    uint8_t *buf = ctrl->disk[0];
    int totalTracks = cyls * heads;
    int goodTracks = 0;

    // Read each track.
    for (int trk = 0; trk < totalTracks; trk++)
    {
        int cyl  = trk / heads;
        int head = trk % heads;

        // SEEK to cylinder (only when cylinder changes).
        if (cyl > 0 && head == 0)
        {
            if (!einsteinFdc_seek(cpu, cyl))
                continue;
            busy_wait_ms(15);  // Head settle.
        }

        // Select side.
        WD_WR_DRVSEL(0x01 | (head << 4));

        // Build Track-Info header.
        uint32_t trkOff = EDSK_HEADER_SIZE + (uint32_t)trk * EDSK_TRACK_SIZE;
        uint8_t *trkBuf = buf + trkOff;
        einsteinFdc_buildTrackInfo(trkBuf, cyl, head, spt, secSz, 0);

        int goodSectors = 0;

        // Disable DRAM refresh during tight data loops.
        bool savedRefresh = cpu->refreshEnable;
        cpu->refreshEnable = false;

        for (int s = 0; s < spt; s++)
        {
            uint8_t *secBuf = trkBuf + EDSK_TRACK_HDR_SIZE + s * secSz;
            bool secOk = false;

            for (int retry = 0; retry < EDSK_MAX_RETRIES; retry++)
            {
                int bytesRead = einsteinFdc_readSector(cpu, s, secBuf, secSz);
                if (bytesRead == secSz)
                {
                    secOk = true;
                    break;
                }
                memset(secBuf, 0, secSz);
                watchdog_update();
            }

            if (secOk) goodSectors++;
            else       debugf("DSKIMG: C%d H%d S%d FAIL after %d retries\r\n", cyl, head, s, EDSK_MAX_RETRIES);
        }

        cpu->refreshEnable = savedRefresh;

        if (goodSectors == spt) goodTracks++;
        debugf("DSKIMG: T%d C%d H%d: %d/%d sectors\r\n", trk, cyl, head, goodSectors, spt);
        watchdog_update();
    }

    debugf("DSKIMG: READ done, %d/%d tracks OK\r\n", goodTracks, totalTracks);

    // Build DSK header and save.
    memset(buf, 0, EDSK_HEADER_SIZE);
    memcpy(buf, "MV - CPCEMU Disk-File\r\nDisk-Info\r\n", 34);
    buf[0x30] = cyls;
    buf[0x31] = heads;
    buf[0x32] = (uint8_t)(EDSK_TRACK_SIZE & 0xFF);
    buf[0x33] = (uint8_t)((EDSK_TRACK_SIZE >> 8) & 0xFF);

    uint32_t fileSize = EDSK_HEADER_SIZE + (uint32_t)totalTracks * EDSK_TRACK_SIZE;
    debugf("DSKIMG: Saving %d bytes as '%s'\r\n", fileSize, img->filename);

    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = MSG_WRITE_FILE;
    strncpy(msg.fileOp.filename, img->filename, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = buf;
    msg.fileOp.size = fileSize;
    queue_add_blocking(&cpu->requestQueue, &msg);

    img->active = false;
}

// ---------------------------------------------------------------------------
// Write CPC DSK file from SD card → physical floppy.
// ---------------------------------------------------------------------------
static void einsteinFdc_doDiskWrite(t_Z80CPU *cpu)
{
    t_EinsteinFDC *ctrl = einsteinFdcCtrl;
    t_EinsteinDskImg *img = &ctrl->dskImg;

    // The DSK image was loaded into disk[1] by DMA (bypasses XIP cache).
    // Flush and invalidate the cache so we read the fresh data.
    xip_cache_clean_all();
    xip_cache_invalidate_all();
    uint8_t *dskBuf = PSRAM_UNCACHED(ctrl->disk[1]);  // Cache-through alias.

    // Parse DSK format: standard or extended.
    bool isExtended = (strncmp((char *)dskBuf, "EXTENDED CPC DSK File", 21) == 0);
    bool isStandard = (strncmp((char *)dskBuf, "MV - CPC", 8) == 0);

    if (!isExtended && !isStandard)
    {
        debugf("DSKIMG: WRITE failed — not a CPC DSK file\r\n");
        img->active = false;
        return;
    }

    int cyls  = dskBuf[0x30];
    int heads = dskBuf[0x31];
    int totalTracks = cyls * heads;
    uint32_t stdTrackSize = dskBuf[0x32] | (dskBuf[0x33] << 8);

    debugf("DSKIMG: WRITE starting %s, %d cyl x %d heads\r\n",
           isExtended ? "ExtDSK" : "StdDSK", cyls, heads);

    // Select drive 0, side 0.
    WD_WR_DRVSEL(0x01);
    busy_wait_ms(500);  // Motor spin-up.
    watchdog_update();

    // RESTORE to track 0.
    if (!einsteinFdc_restore(cpu))
    {
        img->active = false;
        return;
    }

    // Diagnostic: dump first track's sector IDs and first data bytes.
    {
        uint8_t *t0 = dskBuf + EDSK_HEADER_SIZE;
        if (strncmp((char *)t0, "Track-Info\r\n", 12) == 0)
        {
            int nsec = t0[0x15];
            uint32_t dOfs = EDSK_HEADER_SIZE + EDSK_TRACK_HDR_SIZE;
            debugf("DSKIMG: SRC T0 %d sectors:", nsec);
            for (int s = 0; s < nsec && s < 16; s++)
            {
                uint8_t *si = t0 + 0x18 + s * 8;
                uint32_t sl = (si[7] << 8) | si[6];
                if (sl == 0) sl = 128 << (si[3] & 7);
                debugf(" R%d[%02X]", si[2], dskBuf[dOfs]);
                dOfs += sl;
            }
            debugf("\r\n");
        }
    }

    int goodTracks = 0;
    uint32_t trkOffset = EDSK_HEADER_SIZE;

    for (int trk = 0; trk < totalTracks; trk++)
    {
        int cyl  = trk / heads;
        int head = trk % heads;

        // Determine track offset and size.
        uint32_t thisTrackSize;
        if (isExtended)
            thisTrackSize = (uint32_t)dskBuf[0x34 + trk] * 256;
        else
            thisTrackSize = stdTrackSize;

        if (thisTrackSize == 0)
        {
            debugf("DSKIMG: T%d empty (size=0), skipping\r\n", trk);
            if (!isExtended) trkOffset += stdTrackSize;
            continue;
        }

        uint8_t *tib = dskBuf + trkOffset;
        if (strncmp((char *)tib, "Track-Info\r\n", 12) != 0)
        {
            debugf("DSKIMG: T%d bad Track-Info header, skipping\r\n", trk);
            trkOffset += thisTrackSize;
            continue;
        }

        int spt = tib[0x15];

        // SEEK to cylinder (only when cylinder changes).
        if (cyl > 0 && head == 0)
        {
            if (!einsteinFdc_seek(cpu, cyl))
            {
                trkOffset += thisTrackSize;
                continue;
            }
            busy_wait_ms(15);  // Head settle.
        }

        // Select side.
        WD_WR_DRVSEL(0x01 | (head << 4));

        // Disable DRAM refresh during tight data loops.
        bool savedRefresh = cpu->refreshEnable;
        cpu->refreshEnable = false;

        // Collect sector IDs and data pointers for this track.
        uint8_t sectorIds[16];
        const uint8_t *secPtrs[16];
        int secSizes[16];
        uint32_t dataOff = trkOffset + EDSK_TRACK_HDR_SIZE;
        for (int s = 0; s < spt && s < 16; s++)
        {
            uint8_t *si = tib + 0x18 + s * 8;
            sectorIds[s] = si[2];
            uint32_t secLen = (si[7] << 8) | si[6];
            if (secLen == 0) secLen = 128 << (si[3] & 0x07);
            secSizes[s] = (secLen > 1024) ? 1024 : secLen;
            secPtrs[s] = dskBuf + dataOff;
            dataOff += secLen;
        }

        int goodSectors = 0;
        int verifyFails = 0;
        uint8_t verifyBuf[1024];

        // Write entire track using WRITE TRACK — writes sector headers + data
        // in one pass.  This is the most reliable method as it refreshes all
        // magnetic transitions and works on both formatted and blank disks.
        for (int attempt = 0; attempt < 3; attempt++)
        {
            einsteinFdc_formatAndWriteTrack(cpu, cyl, head, spt, EINSTEIN_DISK_SECSZ,
                                            sectorIds, secPtrs);

            // Verify all sectors.
            goodSectors = 0;
            verifyFails = 0;
            for (int s = 0; s < spt; s++)
            {
                int readBack = einsteinFdc_readSector(cpu, sectorIds[s], verifyBuf, secSizes[s]);
                if (readBack == secSizes[s] && memcmp(secPtrs[s], verifyBuf, secSizes[s]) == 0)
                    goodSectors++;
                else
                    verifyFails++;
                watchdog_update();
            }

            if (verifyFails == 0) break;
            debugf("DSKIMG: C%d H%d format attempt %d: %d/%d verified\r\n", cyl, head, attempt + 1, goodSectors, spt);
        }

        // Any sectors that still fail: try individual sector rewrites.
        if (verifyFails > 0)
        {
            for (int s = 0; s < spt; s++)
            {
                int readBack = einsteinFdc_readSector(cpu, sectorIds[s], verifyBuf, secSizes[s]);
                if (readBack == secSizes[s] && memcmp(secPtrs[s], verifyBuf, secSizes[s]) == 0)
                    continue;  // This sector is OK.

                bool fixed = false;
                for (int retry = 0; retry < EDSK_MAX_RETRIES; retry++)
                {
                    int result = einsteinFdc_writeSector(cpu, sectorIds[s], secPtrs[s], secSizes[s], verifyBuf);
                    if (result == secSizes[s]) { fixed = true; break; }
                    watchdog_update();
                }
                if (fixed)
                {
                    verifyFails--;
                    goodSectors++;
                    debugf("DSKIMG: C%d H%d S%d fixed by sector rewrite\r\n", cyl, head, sectorIds[s]);
                }
                else
                    debugf("DSKIMG: C%d H%d S%d FAILED (bad media)\r\n", cyl, head, sectorIds[s]);
            }
        }

        cpu->refreshEnable = savedRefresh;

        if (goodSectors == spt && verifyFails == 0) goodTracks++;
        debugf("DSKIMG: T%d C%d H%d: %d/%d written, %d verify fail\r\n", trk, cyl, head, goodSectors, spt, verifyFails);
        trkOffset += thisTrackSize;
        watchdog_update();
    }

    debugf("DSKIMG: WRITE done, %d/%d tracks OK\r\n", goodTracks, totalTracks);
    img->active = false;
}

// ---------------------------------------------------------------------------
// Arm disk read (physical floppy → SD card).  Called from debug shell hook.
// ---------------------------------------------------------------------------
static bool EinsteinFDC_armDiskRead(const char *filename, int drive, int cylinders, int heads, int spt, int secSize, int density)
{
    (void) density;   // The Einstein's WD1770 images MFM only.
    (void) drive; (void) spt; (void) secSize;   // Einstein images drive 0, fixed CPC geometry.
    if (!einsteinFdcCtrl) return false;
    t_EinsteinDskImg *img = &einsteinFdcCtrl->dskImg;
    if (img->active) return false;

    strncpy(img->filename, filename, sizeof(img->filename) - 1);
    img->filename[sizeof(img->filename) - 1] = '\0';
    img->cylinders = cylinders;
    img->heads = heads;
    img->readArmed = true;
    img->writeArmed = false;
    img->active = false;
    return true;
}

// ---------------------------------------------------------------------------
// Arm disk write (SD card → physical floppy).  Called from debug shell hook.
// ---------------------------------------------------------------------------
static bool EinsteinFDC_armDiskWrite(const char *filename, int drive, int cylinders, int heads, int spt, int secSize, int density)
{
    (void) density;   // The Einstein's WD1770 images MFM only.
    (void) drive; (void) spt; (void) secSize;   // Einstein images drive 0, geometry from the CPC DSK header.
    if (!einsteinFdcCtrl || !einsteinFdcCpu) return false;
    t_EinsteinDskImg *img = &einsteinFdcCtrl->dskImg;
    if (img->active) return false;

    strncpy(img->filename, filename, sizeof(img->filename) - 1);
    img->filename[sizeof(img->filename) - 1] = '\0';
    img->cylinders = cylinders;
    img->heads = heads;
    img->writeArmed = true;
    img->readArmed = false;
    img->active = false;

    // Queue async load of the DSK file into disk[1] (separate from virtual FDC's disk[0]).
    // Use MSG_LOAD_FLOPPYDISK (well-tested SPI/SD path) with a unique context sentinel
    // so the WD1770 response handler (which checks context == &fdc) ignores it.
    img->writeLoadPending = true;
    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = MSG_LOAD_FLOPPYDISK;
    msg.context = &einsteinFdcCtrl->dskImg;  // Unique sentinel — not &fdc, not einsteinFdcCtrl.
    strncpy(msg.fileOp.filename, filename, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = einsteinFdcCtrl->disk[1];  // Use disk[1] to avoid virtual FDC conflict.
    msg.fileOp.size = EINSTEIN_DISK_BUF_SIZE;
    msg.fileOp.diskNo = 1;
    queue_add_blocking(&einsteinFdcCpu->requestQueue, &msg);
    debugf("DSKIMG: Queued load of '%s' for write-to-floppy\r\n", filename);

    return true;
}

// ---------------------------------------------------------------------------
// Init
// ---------------------------------------------------------------------------
uint8_t EinsteinFDC_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    uint8_t result = 0;

    einsteinFdcIsPhysical = config->isPhysical;
    einsteinFdcCpu = cpu;

    if (einsteinFdcCtrl != NULL)
        return 0;  // Already initialised.

    einsteinFdcCtrl = (t_EinsteinFDC *)calloc(1, sizeof(t_EinsteinFDC));
    if (!einsteinFdcCtrl)
        return 0;

    // Allocate PSRAM buffers for each drive (used for virtual mode AND disk imaging).
    // Bank 0 = Z80 RAM, bank 1 = ROM mirror, so drives start at bank 2.
    einsteinFdcCtrl->disk[0] = &cpu->_z80PSRAM->RAM[2 * MEMORY_PAGE_SIZE];
    einsteinFdcCtrl->disk[1] = &cpu->_z80PSRAM->RAM[9 * MEMORY_PAGE_SIZE];

    // Register disk imaging hooks (available in both physical and virtual modes).
#ifdef INCLUDE_DBGSH
    cpu->dbgHooks.diskImagingStart = EinsteinFDC_armDiskRead;
    cpu->dbgHooks.diskWriteStart = EinsteinFDC_armDiskWrite;
#endif

    if (config->isPhysical)
    {
        debugf("EinsteinFDC: Physical mode, disk imaging available\r\n");
        return 1;  // Success — physical mode with imaging support.
    }

    // --- Virtual mode setup ---

    // Get raw disk image size with headroom for D88/ExtDSK.
    int diskSize = wd1770_getDiskSize(&einsteinFdcCtrl->fdc, EINSTEIN_TC01);
    int bufSize = diskSize + diskSize / 2;
    if (bufSize < EINSTEIN_DISK_BUF_SIZE)
        bufSize = EINSTEIN_DISK_BUF_SIZE;

    // Read disk filenames from config parameters.
    for (int d = 0; d < EINSTEIN_MAX_DRIVES; d++)
    {
        if (d < config->ifParamCount && config->ifParam != NULL &&
            config->ifParam[d].file != NULL && strlen(config->ifParam[d].file) > 0)
        {
            einsteinFdcCtrl->diskName[d] = strdup(config->ifParam[d].file);
        }
        else
        {
            einsteinFdcCtrl->diskName[d] = NULL;
        }
    }

    einsteinFdcCtrl->currentDrive = 0;

    // Initialise WD1770 with drive 0's disk.
    if (wd1770_init(&einsteinFdcCtrl->fdc, &cpu->requestQueue, &cpu->responseQueue,
                    einsteinFdcCtrl->diskName[0] ? einsteinFdcCtrl->diskName[0] : "",
                    einsteinFdcCtrl->disk[0], bufSize, EINSTEIN_TC01))
    {
        result = 1;

        // Report drive count to the host (ESP32 INF) so the web GUI shows the right slots.
        cpu->floppyDriveCount = EINSTEIN_MAX_DRIVES;

        // Queue load for drive 1 into its own buffer (if configured).
        if (einsteinFdcCtrl->diskName[1] != NULL && strlen(einsteinFdcCtrl->diskName[1]) > 0)
        {
            t_CoreMsg msg = {.type = MSG_LOAD_FLOPPYDISK, .context = &einsteinFdcCtrl->driveCache[1]};
            snprintf(msg.fileOp.filename, MAX_IC_FILENAME_LEN, "%s", einsteinFdcCtrl->diskName[1]);
            msg.fileOp.buffer = einsteinFdcCtrl->disk[1];
            msg.fileOp.size = bufSize;
            msg.fileOp.diskNo = 1;
            queue_add_blocking(&cpu->requestQueue, &msg);
        }

        // Install I/O handlers for virtual FDC.
        for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
        {
            uint8_t port = idx & 0xFF;
            if (port >= EINSTEIN_IO_FDC_CMD && port <= EINSTEIN_IO_FDC_DATA)
                cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)EinsteinFDC_IO_WD1770;
            if (port == EINSTEIN_IO_DRIVESEL)
                cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)EinsteinFDC_IO_DriveSel;
        }

        debugf("EinsteinFDC: Initialised, drive 0=%s, drive 1=%s\r\n",
               einsteinFdcCtrl->diskName[0] ? einsteinFdcCtrl->diskName[0] : "(none)",
               einsteinFdcCtrl->diskName[1] ? einsteinFdcCtrl->diskName[1] : "(none)");
    }

    if (!result)
    {
        free(einsteinFdcCtrl);
        einsteinFdcCtrl = NULL;
    }

    return result;
}

// ---------------------------------------------------------------------------
// Reset
// ---------------------------------------------------------------------------
uint8_t EinsteinFDC_Reset(t_Z80CPU *cpu)
{
    (void)cpu;
    if (einsteinFdcCtrl)
        einsteinFdcCtrl->driveSelect = 0;
    return 0;
}

// ---------------------------------------------------------------------------
// Poll callback — drain async disk I/O responses + trigger disk imaging
// ---------------------------------------------------------------------------
uint8_t __func_in_RAM(EinsteinFDC_PollCB)(t_Z80CPU *cpu)
{
    if (!einsteinFdcCtrl) return 0;

    // Virtual mode: drain async responses and cache drive state after loads.
    if (!einsteinFdcIsPhysical)
    {
        bool wasLoadPending = einsteinFdcCtrl->fdc.opState.loadPending;
        if (wasLoadPending || einsteinFdcCtrl->fdc.opState.writePending)
            wd1770_processResponses(&einsteinFdcCtrl->fdc);

        // After a load completes, cache the parsed format state for the current drive.
        if (wasLoadPending && !einsteinFdcCtrl->fdc.opState.loadPending && einsteinFdcCtrl->fdc.diskLoaded)
            einsteinFdc_saveDriveState(einsteinFdcCtrl->currentDrive);

        // Handle drive 1's initial async load (queued in Init, uses driveCache[1] as context).
        t_CoreMsg msg;
        if (queue_try_peek(&cpu->responseQueue, &msg) &&
            msg.type == MSG_LOAD_COMPLETE && msg.context == &einsteinFdcCtrl->driveCache[1])
        {
            queue_try_remove(&cpu->responseQueue, &msg);
            if (msg.response.success)
            {
                // Temporarily point WD1770 at drive 1's buffer to parse the format.
                t_WD1770 *wd = &einsteinFdcCtrl->fdc;
                uint8_t *savedImg = wd->diskImage;
                wd->diskImage = PSRAM_UNCACHED(einsteinFdcCtrl->disk[1]);
                wd->diskSize = msg.response.size;
                xip_cache_clean_all();
                xip_cache_invalidate_all();

                // Free any stale drive 1 format arrays before parsing.
                t_EinsteinDriveCache *c1 = &einsteinFdcCtrl->driveCache[1];
                if (c1->trackOffsets) { free(c1->trackOffsets); c1->trackOffsets = NULL; }
                if (c1->trackSizes)   { free(c1->trackSizes);   c1->trackSizes   = NULL; }
                if (c1->d88PhysMap)   { free(c1->d88PhysMap);   c1->d88PhysMap   = NULL; }

                // Parse and cache.
                wd->isExtendedDsk = wd1770_parseExtendedDsk(wd);
                if (!wd->isExtendedDsk) wd->isExtendedDsk = wd1770_parseStandardDsk(wd);
                if (!wd->isExtendedDsk) wd1770_parseD88(wd);
                wd->diskLoaded = true;
                einsteinFdc_saveDriveState(1);

                // Restore WD1770 to current drive's state.
                wd->diskImage = savedImg;
                einsteinFdc_restoreDriveState(einsteinFdcCtrl->currentDrive);
                debugf("EinsteinFDC: Drive 1 loaded (%d bytes)\r\n", msg.response.size);
            }
        }
    }

    // Disk imaging: check for armed read.
    t_EinsteinDskImg *img = &einsteinFdcCtrl->dskImg;
    if (img->readArmed && !img->active)
    {
        img->readArmed = false;
        img->active = true;
        einsteinFdc_doDiskRead(cpu);
    }

    // Disk imaging: check for write-load completion.
    if (img->writeArmed && img->writeLoadPending)
    {
        // Poll for load completion from Core 0.
        t_CoreMsg msg;
        if (queue_try_remove(&cpu->responseQueue, &msg))
        {
            if (msg.type == MSG_LOAD_COMPLETE && msg.context == &einsteinFdcCtrl->dskImg)
            {
                img->writeLoadPending = false;
                if (msg.response.success)
                {
                    debugf("DSKIMG: DSK file loaded (%d bytes), starting write\r\n", msg.response.size);
                    img->active = true;
                    einsteinFdc_doDiskWrite(cpu);
                    img->writeArmed = false;
                }
                else
                {
                    debugf("DSKIMG: Failed to load DSK file '%s'\r\n", img->filename);
                    img->writeArmed = false;
                }
            }
            else
            {
                // Not our message — put it back.
                queue_add_blocking(&cpu->responseQueue, &msg);
            }
        }
    }

    return 0;
}

// ---------------------------------------------------------------------------
// Task processor — handle disk change from web GUI
// ---------------------------------------------------------------------------
uint8_t EinsteinFDC_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    (void)cpu;
    uint8_t result = 0;

    switch (task)
    {
    case FLOPPY_DISK_CHANGE:
        if (einsteinFdcCtrl)
        {
            int diskNo = atoi(strtok(param, ","));
            char *fileName = strtok(NULL, ",");
            if (fileName != NULL && diskNo >= 0 && diskNo < EINSTEIN_MAX_DRIVES)
            {
                // Update stored filename.
                if (einsteinFdcCtrl->diskName[diskNo])
                    free(einsteinFdcCtrl->diskName[diskNo]);
                einsteinFdcCtrl->diskName[diskNo] = strdup(fileName);

                // Invalidate the drive cache so the new image is loaded.
                einsteinFdcCtrl->driveCache[diskNo].loaded = false;

                // If this is the currently selected drive, load into the correct buffer.
                if (diskNo == einsteinFdcCtrl->currentDrive)
                {
                    wd1770_changeDisk(&einsteinFdcCtrl->fdc, fileName, diskNo);
                }
                else
                {
                    // Not the current drive — queue a load into that drive's buffer.
                    t_CoreMsg msg = {.type = MSG_LOAD_FLOPPYDISK, .context = &einsteinFdcCtrl->driveCache[diskNo]};
                    snprintf(msg.fileOp.filename, MAX_IC_FILENAME_LEN, "%s", fileName);
                    msg.fileOp.buffer = einsteinFdcCtrl->disk[diskNo];
                    msg.fileOp.size = EINSTEIN_DISK_BUF_SIZE;
                    msg.fileOp.diskNo = diskNo;
                    queue_add_blocking(&cpu->requestQueue, &msg);
                }
                debugf("EinsteinFDC: Disk change drive %d → %s\r\n", diskNo, fileName);
            }
        }
        break;

    default:
        result = 1;
        break;
    }

    return result;
}
