/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            MZ8BFI.c
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - MZ-8BFI / E0054PA Floppy Disk Controller
//                  This file contains setup and driver for the MZ-2000 Floppy Disk Interface
//                  (MZ-8BFI / E0054PA). Same FDC hardware as the MZ-1E05 but without a driver ROM
//                  (the FDC code resides in the MZ-2000 IPL ROM).
//
//                  I/O ports (directly from MB8866 datasheet / IPL source):
//                    0xD8 = FDC Command/Status Register
//                    0xD9 = FDC Track Register
//                    0xDA = FDC Sector Register
//                    0xDB = FDC Data Register
//                    0xDC = Drive Select + Motor Control
//                           D7 = Motor On (active high)
//                           D2:D0 = Drive select (active, 3-bit encoded)
//                    0xDD = Side Select (D0: 0=side 0, 1=side 1)
//                    0xDE = Double Density Enable (D0: 0=MFM/double, 1=FM/single)
//
//                  Both "MZ-8BFI" and "E0054PA" JSON interface names map to this driver.
//
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write based on MZ-1E05 driver.
//
// Notes:           See Makefile to enable/disable conditional components
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and#or modify
// it under the terms of the GNU General Public License as published
// by the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This source file is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "Z80CPU.h"
#include "Z80.h"
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "hardware/watchdog.h"
#include "hardware/xip_cache.h"
#include "intercore.h"
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"
#include "drivers/Sharp/MZ8BFI.h"

t_MZ8BFI *mz8bfiCtrl;  // Control structure for the MZ-8BFI Floppy Disk Interface.
int MZ8BFI_machineType = MZ_2000;  // Default machine type for FDC geometry.
static t_Z80CPU *mz8bfiCpu;  // Saved CPU pointer for the imaging hooks (called from the debug shell).

// -----------------------------------------------------------------------------------------------
// Multi-drive support. The WD1773 emulation holds a single disk image; to let drives C:/D:/... be
// independent we keep one cache entry per drive (mz8bfiCtrl->drive[]) carved from the heap disk
// block, and swap the active context in/out on drive-select. Mirrors the MZ80AFI implementation.
// -----------------------------------------------------------------------------------------------

// Save the live WD1773 context into drive[d]'s cache (call before switching the active drive away).
static void __func_in_RAM(MZ8BFI_saveDrive)(int d)
{
    if (!mz8bfiCtrl || d < 0 || d >= MAX_MZ8BFI_DISK_DRIVES)
        return;
    t_WD1773      *wd = &mz8bfiCtrl->fdc;
    t_MZ8BFIDrive *c  = &mz8bfiCtrl->drive[d];
    c->loaded          = wd->diskLoaded;
    c->diskImage       = wd->diskImage;
    c->diskSize        = wd->diskSize;
    c->cylinders       = wd->cylinders;
    c->heads           = wd->heads;
    c->sectorsPerTrack = wd->sectorsPerTrack;
    c->sectorSize      = wd->sectorSize;
    c->isExtendedDsk   = wd->isExtendedDsk;
    c->isD88           = wd->isD88;
    c->densityMfm      = wd->densityMfm;
    c->trackOffsets    = wd->trackOffsets;
    c->trackSizes      = wd->trackSizes;
    c->d88PhysMap      = wd->d88PhysMap;
    c->totalTracks     = wd->totalTracks;
}

// Load drive[d]'s cache into the live WD1773 context (call after switching to drive d). Points the
// controller at drive d's heap region and restores its geometry and format tables.
static void __func_in_RAM(MZ8BFI_restoreDrive)(int d)
{
    if (!mz8bfiCtrl || d < 0 || d >= MAX_MZ8BFI_DISK_DRIVES)
        return;
    t_WD1773      *wd = &mz8bfiCtrl->fdc;
    t_MZ8BFIDrive *c  = &mz8bfiCtrl->drive[d];
    wd->diskImage      = c->diskImage;
    wd->diskLoaded     = c->available ? c->loaded : false;   // Unbuffered drive always reads as no-disk.
    wd->diskSize       = c->diskSize;
    wd->cylinders      = c->cylinders;
    wd->heads          = c->heads;
    wd->sectorsPerTrack = c->sectorsPerTrack;
    wd->sectorSize     = c->sectorSize;
    wd->isExtendedDsk  = c->isExtendedDsk;
    wd->isD88          = c->isD88;
    wd->densityMfm     = c->densityMfm;
    wd->trackOffsets   = c->trackOffsets;
    wd->trackSizes     = c->trackSizes;
    wd->d88PhysMap     = c->d88PhysMap;
    wd->totalTracks    = c->totalTracks;
    // Filename drives sector write-back, so it must follow the active drive's image.
    if (wd->filename) { free((void *) wd->filename); wd->filename = NULL; }
    if (mz8bfiCtrl->diskName[d]) wd->filename = strdup(mz8bfiCtrl->diskName[d]);
}

#ifdef INCLUDE_DBGSH
// ===============================================================================================
// Physical floppy <-> D88 disk imaging (dskimage debug-shell command).
//
// On real MZ-2000/2500 hardware the MB8877 (WD1773-compatible) FDC is at ports 0xD8-0xDE on the host
// bus. We drive it directly via Z80CPU_read/writePhysicalIO to image the physical disk to a .d88
// file on the SD card, or write a .d88 back. The MZ8BFI board INVERTS the WD1773 data bus, so every
// FDC register access (0xD8-0xDB) is complemented; the drive/side/density latches (0xDC-0xDE) are
// not inverted. D88 stores the FDC's raw (inverted) bytes, so bytes read here are stored as-is.
// ===============================================================================================
#define MZ8_PORT_CMD     0xD8   // Command (write) / Status (read).
#define MZ8_PORT_TRACK   0xD9
#define MZ8_PORT_SECTOR  0xDA
#define MZ8_PORT_DATA    0xDB
#define MZ8_PORT_DRVSEL  0xDC   // D7=motor, D2:D0=drive.
#define MZ8_PORT_SIDE    0xDD   // D0=side.
#define MZ8_PORT_DDEN    0xDE   // D0: 0=MFM, 1=FM.

// Inverting accessors for the WD1773 register bus (0xD8-0xDB).
static inline uint8_t mz8_rd(t_Z80CPU *cpu, uint8_t port)            { return (uint8_t) ~Z80CPU_readPhysicalIO(cpu, port); }
static inline void    mz8_wr(t_Z80CPU *cpu, uint8_t port, uint8_t v) { Z80CPU_writePhysicalIO(cpu, port, (uint8_t) ~v); }
// Non-inverting drive/side/density latches.
// 0xDC bit layout (MZ-2500 I/O map): D7=M-ON (motor), D2=DSEN (drive-select ENABLE — without this the
// drive is NOT selected: motor spins but no LED/ready), D1:D0=DS (drive number 0-3). Motor-on selects
// + enables + spins the chosen drive; motor-off writes 0x00 to fully deselect.
#define MZ8_DC_MOTOR   0x80
#define MZ8_DC_DSEN    0x04
static inline void mz8_selectDrive(t_Z80CPU *cpu, int drive, bool motor) { Z80CPU_writePhysicalIO(cpu, MZ8_PORT_DRVSEL, (uint8_t)(motor ? (MZ8_DC_MOTOR | MZ8_DC_DSEN | (drive & 0x03)) : 0x00)); }
static inline void mz8_selectSide(t_Z80CPU *cpu, int side)               { Z80CPU_writePhysicalIO(cpu, MZ8_PORT_SIDE, (uint8_t)(side & 1)); }
static inline void mz8_selectDensity(t_Z80CPU *cpu, bool mfm)            { Z80CPU_writePhysicalIO(cpu, MZ8_PORT_DDEN, (uint8_t)(mfm ? 0 : 1)); }

// Sector-size code: 128->0, 256->1, 512->2, 1024->3.
static int mz8_sizeCode(int secSize) { int n = 0, s = 128; while (s < secSize && n < 3) { s <<= 1; n++; } return n; }

// Watchdog-fed millisecond delay (long spins must not starve the watchdog on core 1).
static void mz8_delayMs(int ms) { for (int i = 0; i < ms; i++) { busy_wait_ms(1); if ((i & 0x3F) == 0) watchdog_update(); } }

// Verify the host CLK (GPIO 35) is toggling. Physical bus cycles wait on CLK edges, so if the
// machine's clock is gated (e.g. just after an IPL reset, or held in reset) any Z80CPU_*PhysicalIO
// would block forever -> watchdog. Returns true only if both clock levels are seen.
#define MZ8_PIN_CLK    35
static bool mz8_clockAlive(t_Z80CPU *cpu)
{
    (void) cpu;
    int hi = 0, lo = 0;
    for (int i = 0; i < 4000 && (hi == 0 || lo == 0); i++)
    {
        if (gpio_get(MZ8_PIN_CLK)) hi++; else lo++;
        busy_wait_us(1);
    }
    return (hi > 0 && lo > 0);
}

// Wait for FDC BUSY (status bit 0) to clear; returns status or 0xFF on timeout.
static uint8_t mz8_waitNotBusy(t_Z80CPU *cpu, int timeoutMs)
{
    for (int ms = 0; ms < timeoutMs; ms++)
    {
        uint8_t st = mz8_rd(cpu, MZ8_PORT_CMD);
        if (!(st & 0x01)) return st;
        busy_wait_ms(1);
        if ((ms & 0x3F) == 0) watchdog_update();
    }
    return 0xFF;
}

// Wait for DRQ (status bit1) during a data transfer. Returns true when DRQ is asserted (transfer the
// byte), false when the command finished (BUSY cleared) or it timed out. Feeds the watchdog while
// waiting so a slow/stalled byte can't starve it (the per-byte spin can otherwise run ~0.5s+).
static bool mz8_waitDRQ(t_Z80CPU *cpu)
{
    for (int to = 0; to < 200000; to++)
    {
        uint8_t st = mz8_rd(cpu, MZ8_PORT_CMD);
        if (st & 0x02) return true;        // DRQ asserted.
        if (!(st & 0x01)) return false;    // BUSY cleared -> transfer done/aborted.
        if ((to & 0x1FFF) == 0) watchdog_update();
    }
    return false;                          // Timeout (no DRQ) — abort this byte/sector.
}

static bool mz8_restore(t_Z80CPU *cpu)
{
    // Issue RESTORE and confirm the head actually reached track 0 (status S2/TR00). Just checking
    // "no seek error" isn't enough — a flaky TR00 / disturbed FDC state has been seen to report done
    // with the head NOT at track 0, which then makes every sector write/verify RNF on the wrong
    // track. Retry a few times; fail (abort the operation) if TR00 never asserts.
    for (int attempt = 0; attempt < 3; attempt++)
    {
        mz8_wr(cpu, MZ8_PORT_CMD, 0x08);   // RESTORE (seek track 0), head load, fast step (rate 00 ~6ms).
        busy_wait_ms(5);
        uint8_t st = mz8_waitNotBusy(cpu, 5000);
        if (st == 0xFF) { debugf("MZ8DSK: RESTORE timeout\r\n"); continue; }
        if (st & 0x04) return true;        // TR00 set — head confirmed at track 0.
        debugf("MZ8DSK: RESTORE st=%02X (TR00 not set) — retry %d\r\n", st, attempt);
        busy_wait_ms(50);
    }
    debugf("MZ8DSK: RESTORE failed — head not at track 0\r\n");
    return false;
}

static bool mz8_seek(t_Z80CPU *cpu, uint8_t track)
{
    mz8_wr(cpu, MZ8_PORT_DATA, track);
    mz8_wr(cpu, MZ8_PORT_CMD, 0x18);   // SEEK, head load, fast step (rate 00 ~6ms).
    busy_wait_ms(2);
    uint8_t st = mz8_waitNotBusy(cpu, 3000);
    if (st == 0xFF || (st & 0x10)) { debugf("MZ8DSK: SEEK T%d fail st=%02X\r\n", track, st); return false; }
    return true;
}

// Prepare the drive for a long FDC operation: idle the FDC, then poll for READY. The MB8877 gates
// READ/WRITE SECTOR (type II) on READY, and on the MZ-2500 the drive's READY can take a couple of
// seconds to assert after motor-on (and is only valid once the disk is up to speed + indexing). We
// therefore wait up to ~3s for S7 (NOT READY) to clear. If it never clears (some 3.5" drives don't
// wire READY at all) we still proceed — RESTORE/SEEK run regardless, and a genuinely dead drive
// then surfaces as a seek-error / RNF. Returns false only if the FDC doesn't respond at all.
static bool mz8_checkReady(t_Z80CPU *cpu, int drive)
{
    watchdog_update();
    debugf("MZ8DSK: drive %d — force-interrupt, polling READY\r\n", drive);
    mz8_wr(cpu, MZ8_PORT_CMD, 0xD0);   // Force Interrupt -> type-I idle (status reflects drive lines).
    busy_wait_us(200);

    uint8_t raw = 0, st = 0;
    bool ready = false;
    for (int i = 0; i < 300; i++)      // up to ~3 seconds.
    {
        raw = Z80CPU_readPhysicalIO(cpu, MZ8_PORT_CMD);
        st  = (uint8_t) ~raw;
        if (raw != 0x00 && !(st & 0x80)) { ready = true; break; }
        busy_wait_ms(10);
        if ((i & 0x0F) == 0) watchdog_update();
    }

    debugf("MZ8DSK: drive %d status raw=%02X true=%02X (TR00=%d index=%d ready=%d)\r\n",
           drive, raw, st, !!(st & 0x04), !!(st & 0x02), ready);

    if (raw == 0x00)
    {
        debugf("MZ8DSK: drive %d — FDC not responding (check the floppy interface is present/enabled).\r\n", drive);
        return false;
    }
    if (!ready)
        debugf("MZ8DSK: drive %d S7=NOT READY after wait (READY line may not be wired) — proceeding; reads may RNF.\r\n", drive);
    return true;
}

// Read one sector (FDC raw/inverted bytes, as stored in D88). Returns bytes read.
static int mz8_readSector(t_Z80CPU *cpu, uint8_t sector, uint8_t *buf, int sectorSize)
{
    mz8_wr(cpu, MZ8_PORT_CMD, 0xD0); busy_wait_us(100);   // Force interrupt — clean state.
    mz8_wr(cpu, MZ8_PORT_SECTOR, sector);
    mz8_wr(cpu, MZ8_PORT_CMD, 0x80); busy_wait_us(100);   // READ SECTOR.
    int n = 0;
    for (int i = 0; i < sectorSize; i++)
    {
        if (!mz8_waitDRQ(cpu)) break;                      // No DRQ (done/timeout).
        buf[i] = mz8_rd(cpu, MZ8_PORT_DATA);
        n++;
    }
    mz8_waitNotBusy(cpu, 1000);
    return n;
}

// Write one sector (D88 raw bytes). Returns bytes written, -1 on verify failure, or -2 if the FDC
// stopped responding (st=FF — drive absent/not selected; caller should give up on this drive).
static int mz8_writeSector(t_Z80CPU *cpu, uint8_t sector, const uint8_t *buf, int sectorSize, uint8_t *verifyBuf)
{
    mz8_wr(cpu, MZ8_PORT_CMD, 0xD0); busy_wait_us(100);
    mz8_wr(cpu, MZ8_PORT_SECTOR, sector);
    mz8_wr(cpu, MZ8_PORT_CMD, 0xA0); busy_wait_us(100);   // WRITE SECTOR.
    int n = 0;
    for (int i = 0; i < sectorSize; i++)
    {
        if (!mz8_waitDRQ(cpu)) break;
        mz8_wr(cpu, MZ8_PORT_DATA, buf[i]);
        n++;
    }
    uint8_t fin = mz8_waitNotBusy(cpu, 1000);
    if (fin == 0xFF)     { debugf("MZ8DSK: WR S%d — FDC not responding (st=FF; drive absent/not selected?)\r\n", sector); return -2; }
    else if (fin & 0x40) debugf("MZ8DSK: WR S%d WRITE_PROTECT\r\n", sector);
    else if (fin & 0x10) debugf("MZ8DSK: WR S%d RNF st=%02X\r\n", sector, fin);
    if (verifyBuf && n == sectorSize)
    {
        int rb = mz8_readSector(cpu, sector, verifyBuf, sectorSize);
        if (rb != sectorSize || memcmp(buf, verifyBuf, sectorSize) != 0) return -1;
    }
    return n;
}

// Format one track via WRITE TRACK (MFM) laying down sector headers + data, then return.
static void mz8_formatTrack(t_Z80CPU *cpu, uint8_t cyl, uint8_t head, int spt, int secSize,
                            const uint8_t *ids, const uint8_t **secData)
{
    int nCode = mz8_sizeCode(secSize);
    mz8_wr(cpu, MZ8_PORT_CMD, 0xD0); busy_wait_us(100);
    mz8_wr(cpu, MZ8_PORT_CMD, 0xF0); busy_wait_us(100);   // WRITE TRACK (format).

    #define MZ8_FMT(val) do { if (!mz8_waitDRQ(cpu)) goto fmt_done; mz8_wr(cpu, MZ8_PORT_DATA, (val)); } while (0)
    #define MZ8_FMTN(val, cnt) do { for (int _i = 0; _i < (cnt); _i++) MZ8_FMT(val); } while (0)

    MZ8_FMTN(0x4E, 40); MZ8_FMTN(0x00, 6); MZ8_FMT(0xFC); MZ8_FMTN(0x4E, 26);  // GAP4a, sync, index, GAP1
    for (int s = 0; s < spt; s++)
    {
        MZ8_FMTN(0x00, 12); MZ8_FMT(0xF5); MZ8_FMT(0xF5); MZ8_FMT(0xF5); MZ8_FMT(0xFE);   // sync, A1x3, IDAM
        MZ8_FMT(cyl); MZ8_FMT(head); MZ8_FMT(ids[s]); MZ8_FMT((uint8_t) nCode); MZ8_FMT(0xF7); // C H R N + CRC
        MZ8_FMTN(0x4E, 22); MZ8_FMTN(0x00, 12); MZ8_FMT(0xF5); MZ8_FMT(0xF5); MZ8_FMT(0xF5); MZ8_FMT(0xFB); // GAP2, sync, A1x3, DAM
        for (int b = 0; b < secSize; b++) MZ8_FMT(secData[s][b]);   // data (D88 raw bytes)
        MZ8_FMT(0xF7);             // data CRC
        MZ8_FMTN(0x4E, 42);        // GAP3
        watchdog_update();
    }
    for (int i = 0; i < 1200; i++)   // GAP4b: fill to index pulse.
    {
        if (!mz8_waitDRQ(cpu)) break;
        mz8_wr(cpu, MZ8_PORT_DATA, 0x4E);
    }
fmt_done:
    mz8_waitNotBusy(cpu, 2000);
    #undef MZ8_FMT
    #undef MZ8_FMTN
}

// Read the physical floppy into a D88 image and write it to the SD card.
static void mz8_doDiskRead(t_Z80CPU *cpu)
{
    t_MZ8BFIDskImg *img = &mz8bfiCtrl->dskImg;
    int defCyls = (MZ8BFI_machineType == MZ_2500) ? 80 : 40;
    int cyls    = img->cylinders ? img->cylinders : defCyls;
    int heads   = img->heads     ? img->heads     : 2;
    int spt     = img->spt       ? img->spt       : 16;
    int secSize = img->secSize   ? img->secSize   : 256;
    int nCode   = mz8_sizeCode(secSize);
    int totalTracks = cyls * heads;
    uint8_t *buf = img->buf;

    uint32_t need = 0x2B0 + (uint32_t) totalTracks * spt * (16 + secSize);
    if (totalTracks > 164 || need > img->bufSize)
    {
        debugf("MZ8DSK: geometry too large (%lu B > %lu buf, %d tracks)\r\n",
               (unsigned long) need, (unsigned long) img->bufSize, totalTracks);
        img->active = false; return;
    }

    debugf("MZ8DSK: READ drive %d, %d cyl x %d head x %d spt x %d B -> '%s'\r\n",
           img->drive, cyls, heads, spt, secSize, img->filename);

    // D88 header.
    memset(buf, 0, 0x2B0);
    buf[0x1B] = (secSize >= 1024) ? 0x20 : 0x10;   // media: 2HD : 2DD.

    // Guard: the host CLK must run before ANY physical bus cycle, or they hang forever.
    if (!mz8_clockAlive(cpu))
    {
        debugf("MZ8DSK: host CLK not toggling — is the MZ-2500 running (not held in reset)?\r\n");
        img->active = false; return;
    }
    debugf("MZ8DSK: READ drive %d — select + motor on\r\n", img->drive);
    mz8_selectDrive(cpu, img->drive, true);
    mz8_delayMs(500);                              // Motor spin-up (watchdog-fed).
    debugf("MZ8DSK: READ — side/density\r\n");
    mz8_selectSide(cpu, 0);
    mz8_selectDensity(cpu, true);
    if (!mz8_checkReady(cpu, img->drive) || !mz8_restore(cpu))
    { mz8_selectDrive(cpu, img->drive, false); img->active = false; return; }

    uint32_t off = 0x2B0;
    int goodTracks = 0;
    for (int trk = 0; trk < totalTracks; trk++)
    {
        int cyl = trk / heads, head = trk % heads;
        if (head == 0 && cyl > 0) { mz8_seek(cpu, (uint8_t) cyl); busy_wait_ms(15); }
        mz8_selectSide(cpu, head);

        buf[0x20 + trk * 4 + 0] = off & 0xFF;
        buf[0x20 + trk * 4 + 1] = (off >> 8) & 0xFF;
        buf[0x20 + trk * 4 + 2] = (off >> 16) & 0xFF;
        buf[0x20 + trk * 4 + 3] = (off >> 24) & 0xFF;

        bool savedRefresh = cpu->refreshEnable;
        cpu->refreshEnable = false;
        int good = 0;
        for (int s = 0; s < spt; s++)
        {
            uint8_t *sec = buf + off;
            sec[0] = (uint8_t) cyl; sec[1] = (uint8_t) head; sec[2] = (uint8_t)(s + 1); sec[3] = (uint8_t) nCode;
            sec[4] = spt & 0xFF; sec[5] = (spt >> 8) & 0xFF;
            sec[6] = 0x00;        // density: double (MFM)
            sec[7] = 0x00;        // not deleted
            sec[8] = 0x00;        // status OK
            sec[14] = secSize & 0xFF; sec[15] = (secSize >> 8) & 0xFF;
            uint8_t *data = sec + 16;
            int got = mz8_readSector(cpu, (uint8_t)(s + 1), data, secSize);
            if (got != secSize) { memset(data, 0, secSize); sec[8] = 0x10; }  // RNF -> mark in status, blank data.
            else good++;
            off += 16 + secSize;
            watchdog_update();
        }
        cpu->refreshEnable = savedRefresh;
        if (good == spt) goodTracks++;
        else debugf("MZ8DSK: T%d C%d H%d %d/%d sectors\r\n", trk, cyl, head, good, spt);
        watchdog_update();
    }

    buf[0x1C] = off & 0xFF; buf[0x1D] = (off >> 8) & 0xFF;
    buf[0x1E] = (off >> 16) & 0xFF; buf[0x1F] = (off >> 24) & 0xFF;

    mz8_selectDrive(cpu, img->drive, false);   // Motor off.
    debugf("MZ8DSK: READ done %d/%d tracks, saving %lu B\r\n", goodTracks, totalTracks, (unsigned long) off);

    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = MSG_WRITE_FILE;
    strncpy(msg.fileOp.filename, img->filename, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = buf;
    msg.fileOp.size = off;
    queue_add_blocking(&cpu->requestQueue, &msg);

    // NOTE: the machine's DRAM was not refreshed during the multi-second imaging, so its running
    // program is now corrupt. We do NOT auto-reset (so you can image several disks in a row) — IPL
    // Reset the MZ-2500 (web GUI "IPL Reset" or the dbgsh reset) when you're done, before using it.
    debugf("MZ8DSK: imaging complete — IPL Reset (web GUI) before using the machine (RAM corrupt after imaging).\r\n");
    img->active = false;
}

// Write a (previously loaded) D88 image from the scratch buffer to the physical floppy.
static void mz8_doDiskWrite(t_Z80CPU *cpu)
{
    t_MZ8BFIDskImg *img = &mz8bfiCtrl->dskImg;

    debugf("MZ8DSK: WRITE begin (D88 loaded)\r\n");
    watchdog_update();
    // Read the D88 through the cache-through (uncached) PSRAM alias (| 0x04000000) so we always see
    // the freshly DMA-loaded bytes directly. No XIP-cache maintenance is needed — and we must NOT
    // call xip_cache_clean_all()/invalidate_all() here: on the RP2350 PSRAM they're unnecessary AND
    // have been observed to stall (watchdog reset right after "WRITE begin"). The uncached alias is
    // sufficient for coherency.
    uint8_t *d = PSRAM_UNCACHED(img->buf);   // Cache-through (uncached) alias.

    uint32_t firstOfs = d[0x20] | (d[0x21] << 8) | (d[0x22] << 16) | (d[0x23] << 24);
    if (firstOfs != 0x2B0)
    {
        debugf("MZ8DSK: '%s' is not a D88 file (firstOfs=%lX)\r\n", img->filename, (unsigned long) firstOfs);
        img->active = false; return;
    }

    // Guard: the host CLK must run before ANY physical bus cycle, or they hang forever.
    if (!mz8_clockAlive(cpu))
    {
        debugf("MZ8DSK: host CLK not toggling — is the MZ-2500 running (not held in reset)?\r\n");
        img->active = false; return;
    }
    debugf("MZ8DSK: WRITE drive %d — select + motor on\r\n", img->drive);
    mz8_selectDrive(cpu, img->drive, true);
    mz8_delayMs(500);                              // Motor spin-up (watchdog-fed).
    debugf("MZ8DSK: WRITE — side/density\r\n");
    mz8_selectSide(cpu, 0);
    mz8_selectDensity(cpu, true);
    if (!mz8_checkReady(cpu, img->drive) || !mz8_restore(cpu))
    { mz8_selectDrive(cpu, img->drive, false); img->active = false; return; }

    // Find the last formatted track. D88 marks unformatted tracks with a 0 offset, which can appear
    // BEFORE the end (e.g. black_onyx track 37, alion track 80) — so do NOT stop at the first 0; scan
    // to the last non-zero entry and skip any 0-offset tracks in between (left unformatted on target).
    int lastTrk = -1;
    for (int t = 0; t < 164; t++)
        if (d[0x20 + t * 4] | (d[0x20 + t * 4 + 1] << 8) | (d[0x20 + t * 4 + 2] << 16) | (d[0x20 + t * 4 + 3] << 24))
            lastTrk = t;

    int goodTracks = 0, totalTracks = 0, curCyl = 0;   // RESTORE left the head at cylinder 0.
    for (int trk = 0; trk <= lastTrk; trk++)
    {
        uint32_t tOfs = d[0x20 + trk * 4] | (d[0x20 + trk * 4 + 1] << 8) |
                        (d[0x20 + trk * 4 + 2] << 16) | (d[0x20 + trk * 4 + 3] << 24);
        if (tOfs == 0) { debugf("MZ8DSK: T%d unformatted (skip)\r\n", trk); continue; }
        totalTracks++;

        uint8_t *sh = d + tOfs;
        int cyl = sh[0], head = sh[1];
        int nsec = sh[4] | (sh[5] << 8);
        if (nsec <= 0 || nsec > 32) { debugf("MZ8DSK: T%d bad nsec=%d\r\n", trk, nsec); continue; }

        static uint8_t        ids[32];
        static const uint8_t *secData[32];
        int secSize = 0;
        uint8_t *p = sh;
        for (int s = 0; s < nsec; s++)
        {
            int ssz = p[14] | (p[15] << 8);
            if (ssz == 0) ssz = 128 << (p[3] & 3);
            ids[s] = p[2];
            secData[s] = p + 16;
            if (s == 0) secSize = ssz;
            p += 16 + ssz;
        }
        if (secSize <= 0 || secSize > 1024) { debugf("MZ8DSK: T%d bad secSize=%d\r\n", trk, secSize); continue; }

        if (cyl != curCyl) { mz8_seek(cpu, (uint8_t) cyl); busy_wait_ms(15); curCyl = cyl; }
        mz8_selectSide(cpu, head);

        bool savedRefresh = cpu->refreshEnable;
        cpu->refreshEnable = false;
        mz8_formatTrack(cpu, (uint8_t) cyl, (uint8_t) head, nsec, secSize, ids, secData);

        static uint8_t vbuf[1024];
        int good = 0;
        bool fdcDead = false;
        for (int s = 0; s < nsec; s++)
        {
            int rb = mz8_readSector(cpu, ids[s], vbuf, secSize);
            if (rb == secSize && memcmp(vbuf, secData[s], secSize) == 0) { good++; continue; }
            int wr = mz8_writeSector(cpu, ids[s], secData[s], secSize, vbuf);
            if (wr == secSize) { good++; }
            else
            {
                debugf("MZ8DSK: WR C%d H%d S%d failed\r\n", cyl, head, ids[s]);
                if (wr == -2) { fdcDead = true; break; }   // FDC stopped responding — give up now.
            }
            watchdog_update();
        }
        cpu->refreshEnable = savedRefresh;
        if (good == nsec) goodTracks++;
        debugf("MZ8DSK: T%d C%d H%d %d/%d\r\n", trk, cyl, head, good, nsec);
        watchdog_update();

        // Abort fast if the FDC stopped responding (drive absent/not selected) — no point trying the
        // remaining sectors/tracks.
        if (fdcDead)
        {
            debugf("MZ8DSK: FDC not responding — aborting write (drive %d absent/not selected?).\r\n", img->drive);
            break;
        }
        // If the very first written track produced no good sectors, the disk isn't being written
        // (write-protected, not actually at track 0, or the drive/disk is in a bad state) — abort
        // now rather than grind through ~160 failing tracks.
        if (good == 0 && totalTracks == 1)
        {
            debugf("MZ8DSK: first track wrote 0 sectors — aborting write (disk write-protected / not ready / bad state?).\r\n");
            break;
        }
    }

    mz8_selectDrive(cpu, img->drive, false);   // Motor off.
    debugf("MZ8DSK: WRITE done %d/%d tracks\r\n", goodTracks, totalTracks);

    // NOTE: the machine's DRAM was not refreshed during imaging, so its running program is corrupt.
    // We do NOT auto-reset (so you can write several disks in a row) — IPL Reset the MZ-2500 (web GUI
    // "IPL Reset" or the dbgsh reset) when done, then it boots the freshly-written disk.
    debugf("MZ8DSK: imaging complete — IPL Reset (web GUI) to boot the written disk (RAM corrupt after imaging).\r\n");
    img->active = false;
}

// Arm read (physical floppy -> D88 file). Debug-shell hook.
static bool MZ8BFI_armDiskRead(const char *filename, int drive, int cylinders, int heads, int spt, int secSize, int density)
{
    (void) density;   // The MZ-8BFI board has no software density select — MFM only.
    if (!mz8bfiCtrl || !mz8bfiCpu) return false;
    t_MZ8BFIDskImg *img = &mz8bfiCtrl->dskImg;
    if (img->active || !img->buf) return false;
    strncpy(img->filename, filename, sizeof(img->filename) - 1);
    img->filename[sizeof(img->filename) - 1] = '\0';
    img->drive = (drive >= 0 && drive <= 3) ? drive : 0;
    img->cylinders = cylinders; img->heads = heads; img->spt = spt; img->secSize = secSize;
    img->readArmed = true; img->writeArmed = false; img->active = false;
    return true;
}

// Arm write (D88 file -> physical floppy). Geometry comes from the D88 header.
static bool MZ8BFI_armDiskWrite(const char *filename, int drive, int cylinders, int heads, int spt, int secSize, int density)
{
    (void) density;   // The MZ-8BFI board has no software density select — MFM only.
    (void) cylinders; (void) heads; (void) spt; (void) secSize;   // Geometry comes from the D88 header.
    if (!mz8bfiCtrl || !mz8bfiCpu) return false;
    t_MZ8BFIDskImg *img = &mz8bfiCtrl->dskImg;
    if (img->active || !img->buf) return false;
    strncpy(img->filename, filename, sizeof(img->filename) - 1);
    img->filename[sizeof(img->filename) - 1] = '\0';
    img->drive = (drive >= 0 && drive <= 3) ? drive : 0;
    img->writeArmed = true; img->readArmed = false; img->active = false;

    // Queue an async load of the D88 file into the imaging buffer (well-tested SD/SPI path). The
    // unique context sentinel (&dskImg) lets the WD1773 response handler ignore this completion.
    img->writeLoadPending = true;
    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = MSG_LOAD_FLOPPYDISK;
    msg.context = &mz8bfiCtrl->dskImg;
    strncpy(msg.fileOp.filename, filename, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = img->buf;
    msg.fileOp.size = img->bufSize;
    msg.fileOp.diskNo = 0;
    queue_add_blocking(&mz8bfiCpu->requestQueue, &msg);
    debugf("MZ8DSK: queued load of '%s' for write-to-floppy\r\n", filename);
    return true;
}
#endif  // INCLUDE_DBGSH

// -----------------------------------------------------------------------------------------------
// Interface: Sharp MZ-8BFI / E0054PA Floppy Disk Interface Board (MZ-2000).
// Description: A Floppy Drive interface (no driver ROM — FDC code is in the MZ-2000 IPL ROM).
// -----------------------------------------------------------------------------------------------

// Method to initialise the CPU state to support an MZ-8BFI Floppy Disk Interface.
// Runtime deck mode: true = REAL physical passthrough (web GUI Virtual<->Real toggle). Only available once
// the full virtual FDC was set up (mz8bfiVirtualReady) - a physical-configured interface allocates the control
// struct for the imaging hooks but never the emulation, so the toggle stays inert there.
static bool mz8bfiReal = false;
static bool mz8bfiVirtualReady = false;

// Install (or remove) the virtual FDC's I/O-port handlers. Removing sets the entries back to NULL, which
// makes Z80CPU_read/writeIO fall through to the physical bus - i.e. the REAL MB8866 decodes the ports.
// MB8866     0xD8 Status/Command
//            0xD9 Track
//            0xDA Sector
//            0xDB Data
// Drive Sel  0xDC D2:D0 = Drive select, D7 = Motor On
// Side  Sel  0xDD D0 = Side
// DDEN Mode  0xDE D0 = Density (0 = MFM, 1 = FM)
static void mz8bfi_installIOHooks(t_Z80CPU *cpu, bool install)
{
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        if ((idx & 0xff) >= 0xd8 && (idx & 0xff) < 0xdc)
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ8BFI_IO_WD1773 : NULL;
        if ((idx & 0xff) == 0xdc)
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ8BFI_IO_DriveSel : NULL;
        if ((idx & 0xff) == 0xdd)
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ8BFI_IO_SideSel : NULL;
        if ((idx & 0xff) == 0xde)
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) MZ8BFI_IO_DDENSel : NULL;
    }
}

// Switch the FDC between VIRTUAL (emulated MB8866/WD1773 over SD disk images) and REAL (physical passthrough
// to the mainboard MB8866) at runtime - the web GUI Floppy-menu toggle. The emulated controller is parked
// (in-flight command aborted) but keeps its disk images for switching back.
static void mz8bfi_setDeckMode(t_Z80CPU *cpu, bool real)
{
    if (mz8bfiCtrl == NULL || !mz8bfiVirtualReady || mz8bfiReal == real)
        return;
    mz8bfiReal = real;
    cpu->floppyReal = real;
    mz8bfi_installIOHooks(cpu, !real);

    t_WD1773 *fdc = &mz8bfiCtrl->fdc;
    fdc->busy = false;
    fdc->drq = false;
    fdc->currentOperation = OP_NONE;
    debugf("MZ8BFI: deck mode -> %s\r\n", real ? "REAL" : "VIRTUAL");
}

uint8_t MZ8BFI_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    mz8bfiCpu = cpu;

    // Allocate the control structure (one instance) for BOTH physical and virtual modes — physical
    // mode still needs it for the dskimage hooks that image the real MB8877 floppy.
    if (mz8bfiCtrl == NULL)
    {
        mz8bfiCtrl = (t_MZ8BFI *) calloc(1, sizeof(t_MZ8BFI));
        if (!mz8bfiCtrl)
        {
            return (0);
        }
    }
    else
    {
        // Only one instance of this board allowed.
        return (0);
    }

    // Register physical floppy<->D88 imaging hooks (dskimage command), available in both modes. The
    // D88 assembly scratch lives in the high PSRAM bank pool (banks 32-63 = 2MB), which is free —
    // none of it serves the Z80 in physical mode, and the MZ-2000/2500 uses far fewer banks virtually.
#ifdef INCLUDE_DBGSH
    mz8bfiCtrl->dskImg.buf     = &cpu->_z80PSRAM->RAM[32u * MEMORY_PAGE_SIZE];
    mz8bfiCtrl->dskImg.bufSize = 32u * MEMORY_PAGE_SIZE;
    cpu->dbgHooks.diskImagingStart = MZ8BFI_armDiskRead;
    cpu->dbgHooks.diskWriteStart   = MZ8BFI_armDiskWrite;
#endif

    // The interface initialises its virtual machinery in BOTH configurations so the web GUI Floppy menu +
    // Virtual/Real toggle are available either way (drive buffers auto-cap to free heap, same as a virtual
    // config). A physical-configured interface simply starts in REAL deck mode: the FDC ports are left
    // unhooked so the mainboard MB8866 decodes them (the control struct + imaging hooks above stay active
    // for dskimage in both modes).
    mz8bfiReal = config->isPhysical;

    // Get size of a raw disk image.
    int diskSize = wd1773_getDiskSize(&mz8bfiCtrl->fdc, MZ8BFI_machineType);
    // D88/ExtDSK files are kept in native format and can be larger than raw.
    // D88 overhead: 688-byte header + 16-byte per-sector headers + potential
    // non-standard sector counts on copy-protected disks.
    // Use 15% over raw as minimum headroom to avoid needing realloc.
    int d88Overhead = 688 + mz8bfiCtrl->fdc.cylinders * mz8bfiCtrl->fdc.heads * mz8bfiCtrl->fdc.sectorsPerTrack * 16;
    int minHeadroom = diskSize / 7;  // ~15%
    if (d88Overhead < minHeadroom) d88Overhead = minHeadroom;
    int bufSize = diskSize + d88Overhead;
    // Allocate one full per-drive image region from the heap; cap to as many as fit (extra drives
    // are marked unavailable and return a disk error on CHGD/access).
    int nDrives = MAX_MZ8BFI_DISK_DRIVES;
    if (bufSize > 0)
    {
        while (nDrives > 0)
        {
            mz8bfiCtrl->disk = (uint8_t *) calloc(nDrives, bufSize);
            if (mz8bfiCtrl->disk != NULL)
                break;
            nDrives--;   // Heap short — retry with fewer drives.
        }
    }
    if (mz8bfiCtrl->disk != NULL)
    {
        mz8bfiCtrl->numDrivesAvail  = nDrives;
        mz8bfiCtrl->bufSizePerDrive = (uint32_t) bufSize;
        mz8bfiCtrl->currentDrive    = 0;
        mz8bfiCtrl->loadingDrive    = 0;   // wd1773_init queues drive 0's initial load below.
        if (nDrives < MAX_MZ8BFI_DISK_DRIVES)
            debugf("MZ8BFI: heap fits %d of %d drives; extra drives report disk error.\r\n",
                   nDrives, MAX_MZ8BFI_DISK_DRIVES);

        // Initialise the per-drive cache: each drive points at its own region of the heap block.
        for (int d = 0; d < MAX_MZ8BFI_DISK_DRIVES; d++)
        {
            t_MZ8BFIDrive *c = &mz8bfiCtrl->drive[d];
            c->available = (d < nDrives);
            c->loaded    = false;
            c->diskImage = c->available ? (mz8bfiCtrl->disk + (uint32_t) d * (uint32_t) bufSize) : NULL;
        }

        // Go through the config parameters to obtain any predefined FDC disk file names.
        for (int idx = 0; idx < MAX_MZ8BFI_DISK_DRIVES; idx++)
        {
            if (idx < config->ifParamCount)
            {
                // Index the entry for THIS drive - ifParam is an array, and ifParam->file is only ever
                // entry 0, so every drive was given drive 0's image.  The key is also optional: a param
                // entry may carry only a port or an ip, and the JSON parser leaves .file NULL for an
                // empty or absent "file", so it cannot be handed to strdup unchecked.
                const char *imageName = config->ifParam[idx].file;
                mz8bfiCtrl->diskName[idx] = (imageName != NULL) ? strdup(imageName) : NULL;
                mz8bfiCtrl->diskctl = MZ8BFI_FDC_FILE_NOT_LOADED;
            }
            else
            {
                mz8bfiCtrl->diskName[idx] = NULL;
                mz8bfiCtrl->diskctl = MZ8BFI_FDC_NO_FILE;
            }
        }
        if (wd1773_init(&mz8bfiCtrl->fdc, &cpu->requestQueue, &cpu->responseQueue, mz8bfiCtrl->diskName[0], mz8bfiCtrl->disk, bufSize, MZ8BFI_machineType))
        {
            result = 1;

            // An empty drive (no image name) must report "not ready".  wd1773_init marks a file-less
            // drive as LOADED, which is right where an image is simply not named yet, but here it would
            // tell the FDC a disk is present over an empty buffer.  Same correction T3444M already
            // makes for its drives.  Reachable only since wd1773_init stopped crashing on a NULL name.
            if (mz8bfiCtrl->diskName[0] == NULL || mz8bfiCtrl->diskName[0][0] == '\0')
                mz8bfiCtrl->fdc.diskLoaded = false;

            // Install I/O handlers for the MZ-2000 FDC (see mz8bfi_installIOHooks for the register map) -
            // only when starting VIRTUAL; a physical-configured interface leaves the ports to the real
            // MB8866 until toggled.
            mz8bfi_installIOHooks(cpu, !mz8bfiReal);
            mz8bfiVirtualReady = true;   // Full virtual FDC is up - the Virtual<->Real deck toggle is available.
            cpu->floppyReal = mz8bfiReal;
        }
    }

    // Any errors allocating the disk images then we cant activate the interface, free memory and exit.
    if (!result)
    {
        if (mz8bfiCtrl->disk != NULL)
            free(mz8bfiCtrl->disk);
        if (mz8bfiCtrl != NULL)
            free(mz8bfiCtrl);
        mz8bfiCtrl = NULL;
    }
    else
    {
        // Report drive count to the host (ESP32 INF) so the web GUI shows the right slots.
        cpu->floppyDriveCount = mz8bfiCtrl->numDrivesAvail;

        // Register FDC debug shell hooks.
#ifdef INCLUDE_DBGSH
        extern void WD1773_dumpLog(void);
        extern bool fdcDbgEnabled;
        cpu->dbgHooks.fdcName         = "WD1773";
        cpu->dbgHooks.fdcTraceDump    = WD1773_dumpLog;
        cpu->dbgHooks.fdcTraceEnabled = &fdcDbgEnabled;
#endif
    }

    return (result);
}

// Reset handler for the MZ-8BFI Floppy Disk Interface.
uint8_t MZ8BFI_Reset(t_Z80CPU *cpu)
{
    return (0);
}

// Poll handler for the MZ-8BFI Floppy Disk Interface.
uint8_t __func_in_RAM(MZ8BFI_PollCB)(t_Z80CPU *cpu)
{
    // Drain any pending WD1773 responses from the shared intercore queue.
    if (mz8bfiCtrl && (mz8bfiCtrl->fdc.opState.loadPending || mz8bfiCtrl->fdc.opState.writePending))
    {
        bool wasLoading = mz8bfiCtrl->fdc.opState.loadPending;
        wd1773_processResponses(&mz8bfiCtrl->fdc);

        // When a disk load completes, persist the parsed geometry/format into the drive the load
        // targeted (active context during the load) so it survives a later drive switch.
        if (wasLoading && !mz8bfiCtrl->fdc.opState.loadPending && mz8bfiCtrl->fdc.diskLoaded)
        {
            int ld = (mz8bfiCtrl->loadingDrive >= 0) ? mz8bfiCtrl->loadingDrive : mz8bfiCtrl->currentDrive;
            MZ8BFI_saveDrive(ld);
            mz8bfiCtrl->loadingDrive = -1;
        }
    }

#ifdef INCLUDE_DBGSH
    // Physical floppy <-> D88 imaging (dskimage command), driven once a read/write is armed.
    if (mz8bfiCtrl)
    {
        t_MZ8BFIDskImg *img = &mz8bfiCtrl->dskImg;
        if (img->readArmed && !img->active)
        {
            img->readArmed = false;
            img->active = true;
            mz8_doDiskRead(cpu);
        }
        else if (img->writeArmed && img->writeLoadPending)
        {
            // Wait for the async D88 load to complete, then write it to the physical floppy.
            t_CoreMsg msg;
            if (queue_try_remove(&cpu->responseQueue, &msg))
            {
                if (msg.type == MSG_LOAD_COMPLETE && msg.context == &mz8bfiCtrl->dskImg)
                {
                    img->writeLoadPending = false;
                    img->writeArmed = false;
                    if (msg.response.success)
                    {
                        img->active = true;
                        mz8_doDiskWrite(cpu);
                    }
                    else
                        debugf("MZ8DSK: load of '%s' failed\r\n", img->filename);
                }
                else
                    queue_add_blocking(&cpu->responseQueue, &msg);  // Not ours — put back.
            }
        }
    }
#endif

    return (0);
}

// Task processor, called by external events to influence/update the driver.
uint8_t MZ8BFI_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    // Locals.
    uint8_t result = 0;

    // Process according to requested task.
    switch (task)
    {
    case DRIVE_MODE_CHANGE:   // Web GUI Virtual<->Real deck toggle ("F:<0|1>"; 'Q' params are for the QD interface).
        if (param && param[0] == 'F' && param[1] == ':')
            mz8bfi_setDeckMode(cpu, param[2] == '1');
        break;

    case FLOPPY_DISK_CHANGE:
        int diskNo = atoi(strtok(param, ","));
        char *fileName = strtok(NULL, ",");
        if (fileName != NULL)
        {
            if (diskNo < 0 || diskNo >= MAX_MZ8BFI_DISK_DRIVES || !mz8bfiCtrl->drive[diskNo].available)
            {
                debugf("MZ8BFI: CHGD drive %d unavailable (only %d buffered) - disk error.\r\n",
                       diskNo, mz8bfiCtrl->numDrivesAvail);
                result = 1;
                break;
            }
            // Make the target drive the active context so the async load + format parse land in
            // that drive's own heap region (not drive 0's), then queue the load.
            MZ8BFI_saveDrive(mz8bfiCtrl->currentDrive);
            MZ8BFI_restoreDrive(diskNo);
            mz8bfiCtrl->currentDrive = diskNo;
            mz8bfiCtrl->loadingDrive = diskNo;
            if (mz8bfiCtrl->diskName[diskNo])
                free(mz8bfiCtrl->diskName[diskNo]);
            mz8bfiCtrl->diskName[diskNo] = strdup(fileName);
            wd1773_changeDisk(&mz8bfiCtrl->fdc, fileName, diskNo);   // Loads into drive diskNo's region.
        }
        else
        {
            // Empty path -> EJECT drive diskNo (web GUI Floppy-menu Eject): unmount so the FDC reports no disk.
            if (diskNo >= 0 && diskNo < MAX_MZ8BFI_DISK_DRIVES && mz8bfiCtrl->drive[diskNo].available)
            {
                MZ8BFI_saveDrive(mz8bfiCtrl->currentDrive);
                MZ8BFI_restoreDrive(diskNo);
                mz8bfiCtrl->currentDrive = diskNo;
                if (mz8bfiCtrl->diskName[diskNo])
                {
                    free(mz8bfiCtrl->diskName[diskNo]);
                    mz8bfiCtrl->diskName[diskNo] = NULL;
                }
                wd1773_changeDisk(&mz8bfiCtrl->fdc, "", diskNo);
                MZ8BFI_saveDrive(diskNo);   // Persist the unmounted state to this drive's region.
            }
        }
        break;

    case QUICK_DISK_CHANGE:
        break;

    default:
        result = 1;
        break;
    }

    return (result);
}

uint8_t __func_in_RAM(MZ8BFI_IO_WD1773)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t result = 0;

    if (read)
        result = wd1773_read(&mz8bfiCtrl->fdc, addr & 0x03);
    else
        wd1773_write(&mz8bfiCtrl->fdc, addr & 0x03, data);

    return (result);
}

uint8_t __func_in_RAM(MZ8BFI_IO_DriveSel)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Drive-select: D2:D0 choose the active drive (D7=motor). Swap the single WD1773 context to the
    // selected drive's cached image so C:/D: stay independent. A drive with no heap buffer restores
    // as "no disk" (reads return RNF) rather than clobbering another drive. (D2:D0 is binary-encoded
    // per the MZ-2000 IPL; if a one-hot encoding is found, change the mask/decoding here.)
    int drv = data & 0x07;
    if (drv < MAX_MZ8BFI_DISK_DRIVES && drv != mz8bfiCtrl->currentDrive)
    {
        MZ8BFI_saveDrive(mz8bfiCtrl->currentDrive);
        MZ8BFI_restoreDrive(drv);
        mz8bfiCtrl->currentDrive = drv;
    }

    // Check if motor already spinning, if it isnt, preset the spin up time.
    bool oldMotor = mz8bfiCtrl->fdc.motorOn;
    mz8bfiCtrl->fdc.motorOn = (data & 0x80) != 0;
    if (mz8bfiCtrl->fdc.motorOn && !oldMotor)
        mz8bfiCtrl->fdc.motorStartTime = get_absolute_time();
    WD1773_logDriveSel(data);
    return (0);
}

uint8_t __func_in_RAM(MZ8BFI_IO_SideSel)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    // Side select is external TTL logic, NOT through the MB8866 inverting data bus.
    wd1773_setHead(&mz8bfiCtrl->fdc, data & 0x01);
    WD1773_logSideSel(data);
    return (0);
}

// DDEN select (0 = MFM, 1 = FM) — also through the inverting buffer.
uint8_t __func_in_RAM(MZ8BFI_IO_DDENSel)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    wd1773_setDensity(&mz8bfiCtrl->fdc, data & 0x01);
    WD1773_logDDENSel(data);
    return (0);
}
