/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            X1FDC.c
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - Sharp X1 / X1 Turbo built-in Floppy Disk Controller.
//                  Virtual MB8877A (WD1793-compatible) 5.25" FDC. Presents SD-card disk images to a
//                  physical (or virtual) Sharp X1 through the built-in FDC ports 0xFF8-0xFFF.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write. Reuses the WD1773 engine (as MZ80AFI/MZ-1E05); adapted to
//                                   the X1 port map (FF8-FFB registers + FFC motor/side/drive latch + FFC-FFF
//                                   density-select reads) and the X1's TRUE (non-inverted) FDC data bus.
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
#include <unistd.h>            // sbrk() - used to measure free PSRAM heap for drive auto-sizing.
#include "pico/util/queue.h"
#include "pico/multicore.h"
#include "hardware/watchdog.h"  // watchdog_update() - the imaging loops must feed it while they spin.
#include "intercore.h"
#include "drivers/Sharp/MZ.h"
#include "drivers/Sharp/WD1773.h"
#include "drivers/Sharp/X1FDC.h"
#include "devices.h"
#include "debug.h"

t_X1FDC *x1fdcCtrl = NULL;          // Control structure for the X1 built-in FDC.
static bool x1fdcReal = false;      // Runtime deck mode: true = REAL physical MB8877 passthrough (web GUI toggle).
// This card's wires, published into the interlink signal table.  DRQ is the one that matters on a turbo:
// the machine's floppy transfers are done by a Z80-DMA whose RDY input this drives.
// The DRQ line is published ACTIVE LOW, which is what the machine's own hardware presents.  The turbo's IPL
// programs the DMA with WR5 = 0x92, and bit 3 of WR5 is the RDY active-level select: 0 = active LOW.  So the
// wire from the FDC to the DMA's RDY pin idles HIGH and pulls LOW when a byte is waiting.  (CSP hits the same
// thing from the other side and flips its comparison instead, with the comment "DRQ active is really L, but
// FDC class sends H" - our Z80DMA follows the manual, so the correction belongs here, on the wire.)
static const t_devSignalDecl x1fdcSignals[] = {
    { "DRQ",    "Data request - a sector byte is ready (read) or wanted (write)", SIG_OUT, true,  1, false },
    { "INTRQ",  "Command complete or aborted",                                    SIG_OUT, false, 0, false },
};

// CPU saved at Init.  Needed by the debug shell's imaging hooks (which are called with no context) and by the
// virtual DMA, whose transfers are plain memory accesses made on the host's behalf - so it is NOT gated on
// INCLUDE_DBGSH any more.
static t_Z80CPU *x1fdcCpu = NULL;
// I/O dispatch of the persona's Z80DMA, saved so REAL deck mode can unhook the device (the machine's own DMA
// and MB8877 belong together) and VIRTUAL mode can put it back.
static t_MemoryFunc x1fdcDmaIoPtr = NULL;

// The X1 MB8877A presents TRUE data/status on its bus, but the shared WD1773 engine inverts every register
// access internally (~val) for the Sharp-MZ inverting FDC cards. So the X1 handlers CANCEL that inversion on
// both directions: read returns wd1773_read()^0xFF (true), write feeds wd1773_write(data^0xFF) (pre-inverted).
// NB: if a future X1 board variant is found to invert the bus, flip X1FDC_INVERT to 1 to pass through as-is.
// Media-select lines to log before going quiet - X1FDC_IO_Latch is a hot path.
#define X1FDC_MEDIA_TRACE_LINES  6

#define X1FDC_INVERT            0

// -----------------------------------------------------------------------------------------------
// Per-drive context caching. The single WD1773 controller is swapped to/from a drive's cache on
// drive-select so every drive keeps its own image + parsed geometry (mirrors MZ80AFI).
// -----------------------------------------------------------------------------------------------

// Snapshot the live WD1773 context back into drive[d]'s cache.
static void __func_in_RAM(x1fdc_saveDrive)(int d)
{
    if (!x1fdcCtrl || d < 0 || d >= MAX_X1FDC_DISK_DRIVES)
        return;
    t_WD1773     *wd = &x1fdcCtrl->fdc;
    t_X1FDCDrive *c  = &x1fdcCtrl->drive[d];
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

// Load drive[d]'s cache into the live WD1773 context (call after switching to drive d).
static void __func_in_RAM(x1fdc_restoreDrive)(int d)
{
    if (!x1fdcCtrl || d < 0 || d >= MAX_X1FDC_DISK_DRIVES)
        return;
    t_WD1773     *wd = &x1fdcCtrl->fdc;
    t_X1FDCDrive *c  = &x1fdcCtrl->drive[d];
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
    if (x1fdcCtrl->diskName[d]) wd->filename = strdup(x1fdcCtrl->diskName[d]);
}

#ifdef INCLUDE_DBGSH
// ===============================================================================================
// Physical floppy <-> disk image (the `dskimage` debug-shell command).
//
// The X1's own MB8877A is driven directly through Z80CPU_read/writePhysicalIO at 0FF8H-0FFFH, so a real
// disk can be archived to an image on SD, or - the case that actually matters on an X1 - an image can be
// written to a real disk to make something bootable. Most X1 software circulates as images while the
// machines themselves have no way to produce a floppy from one; the virtual FDC covers most of that need,
// but a real boot disk still has to come from somewhere. Works in either deck mode: it talks to the
// physical controller, not the emulated one.
//
// Two differences from the MZ-8BFI implementation this is modelled on:
//   - the X1's FDC bus is TRUE data (the MZ boards invert it), so no complement anywhere here;
//   - the X1 selects recording density and media type by READING ports 0FFCH-0FFFH, and packs motor,
//     side and drive into one latch WRITTEN to that same range.
//
//   0FF8H R/W  status / command      0FF9H R/W  track      0FFAH R/W  sector      0FFBH R/W  data
//   0FFCH-0FFFH  W   b7 MON (motor + drive-select active), b4 SIDE1, b1:0 DRVSEL
//   0FFCH R  FM      0FFDH R  MFM      0FFEH R  1.6M (2HD)      0FFFH R  500K (2D) / 1M (2DD)
// ===============================================================================================
#define X1D_PORT_CMD      0x0FF8   // Command (write) / Status (read).
#define X1D_PORT_TRACK    0x0FF9
#define X1D_PORT_SECTOR   0x0FFA
#define X1D_PORT_DATA     0x0FFB
#define X1D_LATCH_MON     0x80     // Motor on + drive select active.
#define X1D_LATCH_SIDE1   0x10     // Side 1 select.
#define X1D_PIN_CLK       35       // Host CLK on GPIO 35 - physical bus cycles wait on its edges.

// The X1 presents TRUE FDC data (X1FDC_INVERT == 0 cancels the shared WD1773 engine's Sharp-MZ inversion),
// so the imaging accessors are plain physical reads and writes.
static inline uint8_t x1d_rd(t_Z80CPU *cpu, uint16_t port)            { return Z80CPU_readPhysicalIO(cpu, port); }
static inline void    x1d_wr(t_Z80CPU *cpu, uint16_t port, uint8_t v) { Z80CPU_writePhysicalIO(cpu, port, v); }

// Motor / side / drive all live in the one latch written anywhere in 0FFCH-0FFFH. Motor-off also drops the
// drive select, though the hardware holds both active for a further ~1.2s (FD access still works meanwhile).
static inline void x1d_latch(t_Z80CPU *cpu, int drive, int side, bool motor)
{
    uint8_t v = (uint8_t) ((motor ? X1D_LATCH_MON : 0) | (side ? X1D_LATCH_SIDE1 : 0) | (drive & 0x03));
    Z80CPU_writePhysicalIO(cpu, X1FDC_LATCH_PORT, v);
}

// Density and media type are selected by the ACT of reading these ports - the returned value is a
// don't-care. Only the X1 turbo / turbo Z and the CZ-8BF1 interface implement them; on a plain X1 the reads
// are harmless no-ops and the drive runs at its fixed 2D MFM rate, which is what those machines use anyway.
static inline void x1d_selectDensity(t_Z80CPU *cpu, bool mfm) { (void) x1d_rd(cpu, mfm ? X1FDC_DENS_MFM : X1FDC_DENS_FM); }
static inline void x1d_selectMedia(t_Z80CPU *cpu, bool hd)    { (void) x1d_rd(cpu, hd ? X1FDC_DENS_2HD : X1FDC_DENS_2D2DD); }

// Sector-size code for the ID field: 128->0, 256->1, 512->2, 1024->3.
static int x1d_sizeCode(int secSize) { int n = 0, s = 128; while (s < secSize && n < 3) { s <<= 1; n++; } return n; }

// Watchdog-fed millisecond delay - long spins on core 1 must not starve the watchdog.
static void x1d_delayMs(int ms) { for (int i = 0; i < ms; i++) { busy_wait_ms(1); if ((i & 0x3F) == 0) watchdog_update(); } }

// True when the image filename asks for D88 (per-sector headers, mixed sector sizes, unformatted tracks)
// rather than a flat sector dump (.2d / .2dd / .dsk / .img - the other common X1 distribution form).
static bool x1d_isD88Name(const char *name)
{
    size_t n = strlen(name);
    return (n >= 4 && strcasecmp(name + n - 4, ".d88") == 0);
}

// Verify the host CLK is toggling. Every physical bus cycle waits on a CLK edge, so if the machine's clock
// is gated (held in reset, or powered down) any access would block forever and trip the watchdog.
static bool x1d_clockAlive(void)
{
    int hi = 0, lo = 0;
    for (int i = 0; i < 4000 && (hi == 0 || lo == 0); i++)
    {
        if (gpio_get(X1D_PIN_CLK)) hi++; else lo++;
        busy_wait_us(1);
    }
    return (hi > 0 && lo > 0);
}

// Wait for FDC BUSY (status bit0) to clear; returns the status, or 0xFF on timeout.
static uint8_t x1d_waitNotBusy(t_Z80CPU *cpu, int timeoutMs)
{
    for (int ms = 0; ms < timeoutMs; ms++)
    {
        uint8_t st = x1d_rd(cpu, X1D_PORT_CMD);
        if (!(st & 0x01)) return st;
        busy_wait_ms(1);
        if ((ms & 0x3F) == 0) watchdog_update();
    }
    return 0xFF;
}

// Wait for DRQ (status bit1) during a data transfer. Returns true when a byte is due, false when the command
// finished (BUSY cleared) or it timed out. Feeds the watchdog while waiting, so one slow byte can't reset us.
static bool x1d_waitDRQ(t_Z80CPU *cpu)
{
    for (int to = 0; to < 200000; to++)
    {
        uint8_t st = x1d_rd(cpu, X1D_PORT_CMD);
        if (st & 0x02) return true;        // DRQ asserted.
        if (!(st & 0x01)) return false;    // BUSY cleared -> transfer done/aborted.
        if ((to & 0x1FFF) == 0) watchdog_update();
    }
    return false;
}

// RESTORE, confirming the head really reached track 0 (status S2/TR00). Checking only for "no seek error"
// is not enough - a disturbed FDC can report done with the head elsewhere, after which every sector access
// lands on the wrong track and fails as RNF.
static bool x1d_restore(t_Z80CPU *cpu)
{
    for (int attempt = 0; attempt < 3; attempt++)
    {
        x1d_wr(cpu, X1D_PORT_CMD, 0x08);   // RESTORE, head load, fastest step rate.
        busy_wait_ms(5);
        uint8_t st = x1d_waitNotBusy(cpu, 5000);
        if (st == 0xFF) { debugf("X1DSK: RESTORE timeout\r\n"); continue; }
        if (st & 0x04) return true;        // TR00 - head confirmed at track 0.
        debugf("X1DSK: RESTORE st=%02X (TR00 not set) - retry %d\r\n", st, attempt);
        busy_wait_ms(50);
    }
    debugf("X1DSK: RESTORE failed - head not at track 0\r\n");
    return false;
}

static bool x1d_seek(t_Z80CPU *cpu, uint8_t track)
{
    x1d_wr(cpu, X1D_PORT_DATA, track);
    x1d_wr(cpu, X1D_PORT_CMD, 0x18);   // SEEK, head load, fastest step rate.
    busy_wait_ms(2);
    uint8_t st = x1d_waitNotBusy(cpu, 3000);
    if (st == 0xFF || (st & 0x10)) { debugf("X1DSK: SEEK T%d fail st=%02X\r\n", track, st); return false; }
    return true;
}

// Idle the FDC and poll for READY. The MB8877A gates type-II (read/write sector) commands on READY, which
// can take a second or two after motor-on. Many drives fitted to these machines never assert it at all, so
// if it does not clear we still proceed - RESTORE and SEEK run regardless and a genuinely dead drive then
// shows up as a seek error or RNF. Returns false only when the FDC does not respond at all.
static bool x1d_checkReady(t_Z80CPU *cpu, int drive)
{
    watchdog_update();
    x1d_wr(cpu, X1D_PORT_CMD, 0xD0);   // Force Interrupt -> type-I idle, so status reflects the drive lines.
    busy_wait_us(200);

    uint8_t st = 0;
    bool ready = false;
    for (int i = 0; i < 300; i++)      // up to ~3 seconds.
    {
        st = x1d_rd(cpu, X1D_PORT_CMD);
        if (st != 0xFF && !(st & 0x80)) { ready = true; break; }
        busy_wait_ms(10);
        if ((i & 0x0F) == 0) watchdog_update();
    }

    debugf("X1DSK: drive %d status=%02X (TR00=%d index=%d ready=%d headLoaded=%d writeProt=%d)\r\n", drive, st,
           !!(st & 0x04), !!(st & 0x02), ready, !!(st & 0x20), !!(st & 0x40));
    // NB do NOT read anything into headLoaded being clear here: this status is sampled right after a Force
    // Interrupt and BEFORE the RESTORE that loads the head, so a clear bit 5 is the normal case. It is
    // reported only because it is free to report, not because it indicates a fault.

    // An all-ones status is the signature of nothing driving the bus: no FDC card, or the machine is off.
    if (st == 0xFF)
    {
        debugf("X1DSK: drive %d - FDC not responding (is the floppy interface present and the X1 on?)\r\n", drive);
        return false;
    }
    if (!ready)
        debugf("X1DSK: drive %d S7=NOT READY after wait (READY may not be wired) - proceeding; reads may RNF.\r\n", drive);
    return true;
}

// READ ADDRESS (0xC0): return the next sector ID field the head passes - C, H, R, N and its CRC. This asks
// the drive what is ACTUALLY on the track, independently of what we think should be there, and separates the
// two remaining explanations for "format reports success but nothing reads back":
//   no ID found      -> nothing is reaching the media at all (write-protected disk, or write gate/current)
//   IDs found        -> the track IS written; the addresses simply are not the ones being searched for
static bool x1d_readAddress(t_Z80CPU *cpu, uint8_t *id6)
{
    x1d_wr(cpu, X1D_PORT_CMD, 0xD0); busy_wait_us(100);   // force interrupt - clean state
    x1d_wr(cpu, X1D_PORT_CMD, 0xC4); busy_wait_us(100);   // READ ADDRESS + E (head-settling delay)
    int n = 0;
    for (int i = 0; i < 6; i++)
    {
        if (!x1d_waitDRQ(cpu)) break;
        id6[i] = x1d_rd(cpu, X1D_PORT_DATA);
        n++;
    }
    uint8_t st = x1d_waitNotBusy(cpu, 1000);
    return (n == 6 && st != 0xFF && !(st & 0x10));
}

// Log what the track actually holds, for the write path's diagnostics.
static void x1d_probeTrack(t_Z80CPU *cpu, const char *when)
{
    uint8_t id[6];
    if (x1d_readAddress(cpu, id))
        debugf("X1DSK: track %s: ID C=%d H=%d R=%d N=%d (sector size %d)\r\n",
               when, id[0], id[1], id[2], id[3], 128 << (id[3] & 3));
    else
        debugf("X1DSK: track %s: NO readable sector ID\r\n", when);
}

// Read one sector. Returns the number of bytes transferred.
static int x1d_readSector(t_Z80CPU *cpu, uint8_t sector, uint8_t *buf, int sectorSize)
{
    x1d_wr(cpu, X1D_PORT_CMD, 0xD0); busy_wait_us(100);   // Force interrupt - clean state.
    x1d_wr(cpu, X1D_PORT_SECTOR, sector);
    x1d_wr(cpu, X1D_PORT_CMD, 0x84); busy_wait_us(100);   // READ SECTOR + E (head-settling delay).
    int n = 0;
    for (int i = 0; i < sectorSize; i++)
    {
        if (!x1d_waitDRQ(cpu)) break;
        buf[i] = x1d_rd(cpu, X1D_PORT_DATA);
        n++;
    }
    x1d_waitNotBusy(cpu, 1000);
    return n;
}

// Write one sector, optionally reading it back to verify. Returns bytes written, -1 on verify mismatch, or
// -2 when the FDC stopped responding (the caller should give up on the drive rather than grind every track).
static int x1d_writeSector(t_Z80CPU *cpu, uint8_t sector, const uint8_t *buf, int sectorSize, uint8_t *verifyBuf)
{
    x1d_wr(cpu, X1D_PORT_CMD, 0xD0); busy_wait_us(100);
    x1d_wr(cpu, X1D_PORT_SECTOR, sector);
    x1d_wr(cpu, X1D_PORT_CMD, 0xA4); busy_wait_us(100);   // WRITE SECTOR + E (head-settling delay).
    int n = 0;
    for (int i = 0; i < sectorSize; i++)
    {
        if (!x1d_waitDRQ(cpu)) break;
        x1d_wr(cpu, X1D_PORT_DATA, buf[i]);
        n++;
    }
    uint8_t fin = x1d_waitNotBusy(cpu, 1000);
    if (fin == 0xFF)     { debugf("X1DSK: WR S%d - FDC not responding (drive absent/not selected?)\r\n", sector); return -2; }
    else if (fin & 0x40) { debugf("X1DSK: WR S%d WRITE_PROTECT\r\n", sector); return -4; }
    else if (fin & 0x10) return -3;   // RNF: no such sector ID on this track - it needs formatting.
    if (verifyBuf && n == sectorSize)
    {
        int rb = x1d_readSector(cpu, sector, verifyBuf, sectorSize);
        if (rb != sectorSize || memcmp(buf, verifyBuf, sectorSize) != 0) return -1;
    }
    return n;
}

// Format one track with WRITE TRACK, laying down the sector headers and their data in one pass. The gap and
// sync byte counts are the standard IBM System 34 (MFM) / FM layout the MB8877A expects; F5/F7/FB/FE are the
// controller's write-track escape codes (A1 sync, CRC, data mark, ID mark).
// Returns the number of bytes the controller actually accepted. That figure IS the track's capacity, because
// WRITE TRACK runs from one index pulse to the next - so it measures (rotation period x data rate) directly:
//   ~6250 = 300rpm @ 250kbit/s (2D, what this layout is built for)
//   ~5208 = 360rpm @ 250kbit/s (a 2HD-mechanism drive - the layout would overrun and lose the tail)
//   ~12500 = 300rpm @ 500kbit/s
// If it comes back far below the bytes we tried to write, the track was truncated and the missing sectors
// simply are not on the disk - which looks exactly like a format that "did not take".
static int x1d_formatTrack(t_Z80CPU *cpu, uint8_t cyl, uint8_t head, int spt, int secSize, bool mfm,
                           const uint8_t *ids, const uint8_t **secData)
{
    int nCode = x1d_sizeCode(secSize);
    int nWritten = 0;
    x1d_wr(cpu, X1D_PORT_CMD, 0xD0); busy_wait_us(100);
    x1d_wr(cpu, X1D_PORT_CMD, 0xF4); busy_wait_us(100);   // WRITE TRACK (format) + E (head-settling delay).

    #define X1D_FMT(val) do { if (!x1d_waitDRQ(cpu)) goto fmt_done; x1d_wr(cpu, X1D_PORT_DATA, (val)); nWritten++; } while (0)
    #define X1D_FMTN(val, cnt) do { for (int _i = 0; _i < (cnt); _i++) X1D_FMT(val); } while (0)

    if (mfm)
    {
        // IBM System 34 MFM. F5 writes an A1 with a missing clock, F6 a C2, F7 the 2-byte CRC. The index
        // mark needs its three C2s - writing a bare FC leaves a malformed track. Byte budget for a 2D track
        // (250kbit/s, 300rpm) is ~6250: 146 preamble + 16 x 370 = 6066, leaving room for GAP4b.
        X1D_FMTN(0x4E, 80); X1D_FMTN(0x00, 12);
        X1D_FMT(0xF6); X1D_FMT(0xF6); X1D_FMT(0xF6); X1D_FMT(0xFC);   // C2 C2 C2 FC = index address mark
        X1D_FMTN(0x4E, 50);                                            // GAP1
        for (int s = 0; s < spt; s++)
        {
            X1D_FMTN(0x00, 12); X1D_FMT(0xF5); X1D_FMT(0xF5); X1D_FMT(0xF5); X1D_FMT(0xFE);   // sync, A1x3, IDAM
            X1D_FMT(cyl); X1D_FMT(head); X1D_FMT(ids[s]); X1D_FMT((uint8_t) nCode); X1D_FMT(0xF7);  // C H R N + CRC
            X1D_FMTN(0x4E, 22); X1D_FMTN(0x00, 12); X1D_FMT(0xF5); X1D_FMT(0xF5); X1D_FMT(0xF5); X1D_FMT(0xFB);  // GAP2, sync, A1x3, DAM
            for (int b = 0; b < secSize; b++) X1D_FMT(secData[s][b]);
            X1D_FMT(0xF7);             // data CRC
            X1D_FMTN(0x4E, 54);        // GAP3
            watchdog_update();
        }
        for (int i = 0; i < 1200; i++) { if (!x1d_waitDRQ(cpu)) break; x1d_wr(cpu, X1D_PORT_DATA, 0x4E); }  // GAP4b
    }
    else
    {
        // FM (single density): no A1 sync bytes, FF gap filler, half the byte counts of MFM.
        X1D_FMTN(0xFF, 40); X1D_FMTN(0x00, 6); X1D_FMT(0xFC); X1D_FMTN(0xFF, 26);
        for (int s = 0; s < spt; s++)
        {
            X1D_FMTN(0x00, 6); X1D_FMT(0xFE);
            X1D_FMT(cyl); X1D_FMT(head); X1D_FMT(ids[s]); X1D_FMT((uint8_t) nCode); X1D_FMT(0xF7);
            X1D_FMTN(0xFF, 11); X1D_FMTN(0x00, 6); X1D_FMT(0xFB);
            for (int b = 0; b < secSize; b++) X1D_FMT(secData[s][b]);
            X1D_FMT(0xF7);
            X1D_FMTN(0xFF, 27);
            watchdog_update();
        }
        for (int i = 0; i < 1200; i++) { if (!x1d_waitDRQ(cpu)) break; x1d_wr(cpu, X1D_PORT_DATA, 0xFF); }
    }
fmt_done:
    {
        int want = mfm ? (146 + spt * (316 + 54)) : (73 + spt * (secSize + 33));
        uint8_t st = x1d_waitNotBusy(cpu, 2000);
        debugf("X1DSK: FORMAT C%d H%d - %d bytes accepted of %d wanted, end status %02X%s\r\n",
               cyl, head, nWritten, want, st,
               (nWritten < want) ? "  <-- TRACK TOO SHORT: check drive RPM / data rate" : "");
        if (st != 0xFF && (st & 0x40))
            debugf("X1DSK: FORMAT refused - disk is WRITE PROTECTED\r\n");
    }
    #undef X1D_FMT
    #undef X1D_FMTN
    return nWritten;
}

// Bring the selected drive up and put the head at track 0. Shared by the read and write paths.
static bool x1d_prepareDrive(t_Z80CPU *cpu, t_X1FDCDskImg *img, bool mfm, bool hd, const char *what)
{
    if (!x1d_clockAlive())
    {
        debugf("X1DSK: host CLK not toggling - is the X1 powered on and running (not held in reset)?\r\n");
        return false;
    }
    debugf("X1DSK: %s drive %d - motor on, %s, %s\r\n", what, img->drive, mfm ? "MFM" : "FM", hd ? "2HD" : "2D/2DD");
    x1d_latch(cpu, img->drive, 0, true);
    x1d_delayMs(500);                      // Motor spin-up (watchdog-fed).
    x1d_selectDensity(cpu, mfm);
    x1d_selectMedia(cpu, hd);
    if (!x1d_checkReady(cpu, img->drive) || !x1d_restore(cpu))
    {
        x1d_latch(cpu, img->drive, 0, false);
        return false;
    }
    return true;
}

// Read-only survey: seek across the disk and report the sector IDs actually present on each track. This
// distinguishes the two things a failed write cannot: whether the drive and this code can see formatting at
// all, versus whether one particular track happens to be blank. It writes nothing, so it is safe on media
// that must not be damaged.
static void x1d_doDiskProbe(t_Z80CPU *cpu)
{
    t_X1FDCDskImg *img = &x1fdcCtrl->dskImg;
    static const int cyls[] = { 0, 1, 2, 5, 10, 20, 39 };

    debugf("X1DSK: PROBE drive %d - read-only survey, nothing is written\r\n", img->drive);
    if (!x1d_prepareDrive(cpu, img, true, false, "PROBE")) { img->active = false; return; }

    static uint8_t vprobe[1024];
    int found = 0, sectorsOk = 0;
    for (unsigned ci = 0; ci < sizeof(cyls) / sizeof(cyls[0]); ci++)
    {
        if (!x1d_seek(cpu, (uint8_t) cyls[ci]))
        {
            debugf("X1DSK: PROBE C%-2d seek failed\r\n", cyls[ci]);
            continue;
        }
        busy_wait_ms(20);
        for (int head = 0; head < 2; head++)
        {
            x1d_latch(cpu, img->drive, head, true);
            busy_wait_ms(5);
            uint8_t id[6];
            if (x1d_readAddress(cpu, id))
            {
                found++;
                // Also read every sector on the side. An ID proves the track is formatted; the sector count
                // measures how healthy the surface and the read channel actually are.
                int sz = 128 << (id[3] & 3), ok = 0;
                if (sz > 0 && sz <= 1024)
                {
                    for (int sec = 1; sec <= 16; sec++)
                    {
                        if (x1d_readSector(cpu, (uint8_t) sec, vprobe, sz) == sz) ok++;
                        watchdog_update();
                    }
                }
                sectorsOk += ok;
                debugf("X1DSK: PROBE C%-2d H%d -> ID C=%d H=%d R=%d N=%d (%d byte sectors), %d/16 sectors read\r\n",
                       cyls[ci], head, id[0], id[1], id[2], id[3], sz, ok);
            }
            else
            {
                debugf("X1DSK: PROBE C%-2d H%d -> no ID\r\n", cyls[ci], head);
            }
            watchdog_update();
        }
    }

    x1d_latch(cpu, img->drive, 0, false);
    debugf("X1DSK: PROBE done - %d of 14 track sides carry sector IDs, %d sectors read cleanly\r\n",
           found, sectorsOk);
    if (found == 0)
        debugf("X1DSK: PROBE: nothing readable ANYWHERE - drive, disks or geometry, not just track 0\r\n");
    else
        debugf("X1DSK: PROBE: the drive and this code CAN read formatting - so this drive still reads.\r\n");
    img->active = false;
}

// Read the physical floppy into an image and hand it to Core 0 to save.
static void x1d_doDiskRead(t_Z80CPU *cpu)
{
    t_X1FDCDskImg *img = &x1fdcCtrl->dskImg;
    int cyls    = img->cylinders ? img->cylinders : 40;    // X1 default is 2D: 40 x 2 x 16 x 256 = 320KB.
    int heads   = img->heads     ? img->heads     : 2;
    int spt     = img->spt       ? img->spt       : 16;
    int secSize = img->secSize   ? img->secSize   : 256;
    bool mfm    = (img->density != DBGSH_DENSITY_FM);
    bool hd     = (secSize >= 1024 || spt >= 26);
    int nCode   = x1d_sizeCode(secSize);
    int totalTracks = cyls * heads;
    bool d88    = x1d_isD88Name(img->filename);
    uint8_t *buf = img->buf;

    // D88's track table is 164 entries; a flat image has no such limit but the buffer still bounds it.
    uint32_t need = d88 ? (0x2B0u + (uint32_t) totalTracks * spt * (16 + secSize))
                        : ((uint32_t) totalTracks * spt * secSize);
    if ((d88 && totalTracks > 164) || need > img->bufSize)
    {
        debugf("X1DSK: geometry too large (%lu B needed, %lu buffer, %d tracks)\r\n",
               (unsigned long) need, (unsigned long) img->bufSize, totalTracks);
        img->active = false; return;
    }

    debugf("X1DSK: READ drive %d, %d cyl x %d head x %d sec x %d B %s -> '%s' (%s)\r\n", img->drive, cyls,
           heads, spt, secSize, mfm ? "MFM" : "FM", img->filename, d88 ? "D88" : "flat");

    uint32_t off = 0;
    if (d88)
    {
        memset(buf, 0, 0x2B0);
        buf[0x1B] = hd ? 0x20 : 0x10;      // media byte: 2HD : 2DD/2D.
        off = 0x2B0;
    }

    if (!x1d_prepareDrive(cpu, img, mfm, hd, "READ")) { img->active = false; return; }

    int goodTracks = 0, badSectors = 0;
    for (int trk = 0; trk < totalTracks; trk++)
    {
        int cyl = trk / heads, head = trk % heads;
        if (head == 0 && cyl > 0) { x1d_seek(cpu, (uint8_t) cyl); busy_wait_ms(15); }
        x1d_latch(cpu, img->drive, head, true);

        if (d88)
        {
            buf[0x20 + trk * 4 + 0] = off & 0xFF;
            buf[0x20 + trk * 4 + 1] = (off >> 8) & 0xFF;
            buf[0x20 + trk * 4 + 2] = (off >> 16) & 0xFF;
            buf[0x20 + trk * 4 + 3] = (off >> 24) & 0xFF;
        }

        // The Z80 issues no M1 cycles while we hold core 1 here, so DRAM refresh stops for the duration of
        // the transfer; suppressing it outright keeps the tight DRQ polling clean. The machine's RAM is
        // therefore stale afterwards - see the note at the end of this function.
        bool savedRefresh = cpu->refreshEnable;
        cpu->refreshEnable = false;
        int good = 0;
        for (int s = 0; s < spt; s++)
        {
            uint8_t *data;
            if (d88)
            {
                uint8_t *sec = buf + off;
                sec[0] = (uint8_t) cyl; sec[1] = (uint8_t) head; sec[2] = (uint8_t) (s + 1); sec[3] = (uint8_t) nCode;
                sec[4] = spt & 0xFF; sec[5] = (spt >> 8) & 0xFF;
                sec[6] = mfm ? 0x00 : 0x40;   // density: 00 = double (MFM), 40 = single (FM).
                sec[7] = 0x00;                // not a deleted-data sector.
                sec[8] = 0x00;                // status: OK.
                sec[14] = secSize & 0xFF; sec[15] = (secSize >> 8) & 0xFF;
                data = sec + 16;
            }
            else
            {
                data = buf + off;
            }

            int got = x1d_readSector(cpu, (uint8_t) (s + 1), data, secSize);
            if (got != secSize)
            {
                memset(data, 0, secSize);
                if (d88) buf[off + 8] = 0x10;    // record the RNF in the D88 sector status.
                badSectors++;
            }
            else good++;
            off += d88 ? (uint32_t) (16 + secSize) : (uint32_t) secSize;
            watchdog_update();
        }
        cpu->refreshEnable = savedRefresh;
        if (good == spt) goodTracks++;
        else debugf("X1DSK: T%d C%d H%d %d/%d sectors\r\n", trk, cyl, head, good, spt);
        watchdog_update();
    }

    if (d88)
    {
        buf[0x1C] = off & 0xFF; buf[0x1D] = (off >> 8) & 0xFF;
        buf[0x1E] = (off >> 16) & 0xFF; buf[0x1F] = (off >> 24) & 0xFF;
    }

    x1d_latch(cpu, img->drive, 0, false);   // Motor off.
    debugf("X1DSK: READ done %d/%d tracks (%d bad sectors), saving %lu B\r\n", goodTracks, totalTracks,
           badSectors, (unsigned long) off);

    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = MSG_WRITE_FILE;
    strncpy(msg.fileOp.filename, img->filename, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = buf;
    msg.fileOp.size = off;
    queue_add_blocking(&cpu->requestQueue, &msg);

    debugf("X1DSK: imaging complete - reset the X1 before using it again (its RAM was not refreshed).\r\n");
    img->active = false;
}

// Write a track of a flat (headerless) image: every track has the same geometry, taken from the read
// geometry arguments or inferred from the file size.
static bool x1d_flatGeometry(t_X1FDCDskImg *img, int *cyls, int *heads, int *spt, int *secSize)
{
    *heads   = img->heads   ? img->heads   : 2;
    *spt     = img->spt     ? img->spt     : 16;
    *secSize = img->secSize ? img->secSize : 256;

    if (img->cylinders)
    {
        *cyls = img->cylinders;
        return true;
    }
    // No geometry given: derive the cylinder count from the file size at the standard X1 sector layout.
    uint32_t perCyl = (uint32_t) (*heads) * (uint32_t) (*spt) * (uint32_t) (*secSize);
    if (perCyl == 0 || img->loadedSize == 0 || (img->loadedSize % perCyl) != 0)
        return false;
    *cyls = (int) (img->loadedSize / perCyl);
    return (*cyls > 0 && *cyls <= 85);
}

// Write a previously loaded image from the scratch buffer onto the physical floppy. Each track is formatted
// (WRITE TRACK lays the sector data down with the headers), then every sector is read back and only
// rewritten if it does not already match - which both verifies the track and repairs the odd bad sector.
static void x1d_doDiskWrite(t_Z80CPU *cpu)
{
    t_X1FDCDskImg *img = &x1fdcCtrl->dskImg;

    // A drive's TUNNEL-ERASE head is a separate element from the write head, and WRITE GATE energises both.
    // So a drive whose write path can no longer RECORD readably will still happily ERASE every track it is
    // pointed at: the controller reports a clean, complete write, nothing is recorded, and whatever was there
    // before is gone. That failure is silent and destructive, and it is what appears to have happened to a
    // known-good disk here. Probe before writing, and never write to irreplaceable media with an unproven drive.
    debugf("X1DSK: WARNING - a write ERASES each track before recording. If this drive's write path is\r\n");
    debugf("X1DSK: WARNING - faulty the track is erased and nothing is written back, silently. Run\r\n");
    debugf("X1DSK: WARNING - `dskimage probe %d` first and only write to disks you can afford to lose.\r\n",
           img->drive);

    // Read the loaded image through the cache-through (uncached) PSRAM alias so we always see the bytes DMA
    // put there. Do NOT call xip_cache_*_all() here - on RP2350 PSRAM they are unnecessary and can stall.
    uint8_t *d = PSRAM_UNCACHED(img->buf);

    uint32_t firstOfs = d[0x20] | (d[0x21] << 8) | (d[0x22] << 16) | (d[0x23] << 24);
    bool d88 = (firstOfs == 0x2B0);
    bool mfm = (img->density != DBGSH_DENSITY_FM);

    int flatCyls = 0, flatHeads = 0, flatSpt = 0, flatSecSize = 0;
    if (!d88)
    {
        if (!x1d_flatGeometry(img, &flatCyls, &flatHeads, &flatSpt, &flatSecSize))
        {
            debugf("X1DSK: '%s' is neither a D88 nor a recognised flat image (%lu bytes) - pass the geometry "
                   "explicitly, e.g. dskimage write <file> 0 (after 'dskimage read ... 40 2 16 256').\r\n",
                   img->filename, (unsigned long) img->loadedSize);
            img->active = false; return;
        }
        debugf("X1DSK: flat image %d cyl x %d head x %d sec x %d B\r\n", flatCyls, flatHeads, flatSpt, flatSecSize);
    }

    // D88 marks an unformatted track with a zero offset, and those can appear in the MIDDLE of a disk - so
    // find the LAST non-zero entry and skip the zero ones on the way, rather than stopping at the first.
    int lastTrk, firstTrk = -1;
    if (d88)
    {
        lastTrk = -1;
        for (int t = 0; t < 164; t++)
            if (d[0x20 + t * 4] | (d[0x20 + t * 4 + 1] << 8) | (d[0x20 + t * 4 + 2] << 16) | (d[0x20 + t * 4 + 3] << 24))
            {
                if (firstTrk < 0) firstTrk = t;
                lastTrk = t;
            }
        // Take the density from the image itself unless the command line forced one: D88 records it per
        // sector (header byte 6, 00 = double/MFM, 40 = single/FM), so the first formatted sector speaks for
        // the disk. That way an FM disk image writes back as FM without the user having to know.
        if (img->density == DBGSH_DENSITY_AUTO && firstTrk >= 0)
        {
            uint32_t fOfs = d[0x20 + firstTrk * 4] | (d[0x20 + firstTrk * 4 + 1] << 8) |
                            (d[0x20 + firstTrk * 4 + 2] << 16) | (d[0x20 + firstTrk * 4 + 3] << 24);
            mfm = ((d[fOfs + 6] & 0x40) == 0);
        }
    }
    else
    {
        lastTrk = flatCyls * flatHeads - 1;
    }

    bool hd = d88 ? (d[0x1B] == 0x20) : (flatSecSize >= 1024 || flatSpt >= 26);
    if (!x1d_prepareDrive(cpu, img, mfm, hd, "WRITE")) { img->active = false; return; }

    static uint8_t        ids[32];
    static const uint8_t *secData[32];
    static uint8_t        vbuf[1024];

    int goodTracks = 0, totalTracks = 0, curCyl = 0;   // RESTORE left the head at cylinder 0.
    for (int trk = 0; trk <= lastTrk; trk++)
    {
        int cyl, head, nsec, secSize;

        if (d88)
        {
            uint32_t tOfs = d[0x20 + trk * 4] | (d[0x20 + trk * 4 + 1] << 8) |
                            (d[0x20 + trk * 4 + 2] << 16) | (d[0x20 + trk * 4 + 3] << 24);
            if (tOfs == 0) { debugf("X1DSK: T%d unformatted (skip)\r\n", trk); continue; }
            uint8_t *sh = d + tOfs;
            cyl = sh[0]; head = sh[1];
            nsec = sh[4] | (sh[5] << 8);
            if (nsec <= 0 || nsec > 32) { debugf("X1DSK: T%d bad sector count %d\r\n", trk, nsec); continue; }
            secSize = 0;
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
            if (secSize <= 0 || secSize > 1024) { debugf("X1DSK: T%d bad sector size %d\r\n", trk, secSize); continue; }
        }
        else
        {
            cyl = trk / flatHeads; head = trk % flatHeads;
            nsec = flatSpt; secSize = flatSecSize;
            uint32_t base = (uint32_t) trk * (uint32_t) flatSpt * (uint32_t) flatSecSize;
            for (int s = 0; s < nsec; s++)
            {
                ids[s] = (uint8_t) (s + 1);
                secData[s] = d + base + (uint32_t) s * (uint32_t) secSize;
            }
        }
        totalTracks++;

        if (cyl != curCyl) { x1d_seek(cpu, (uint8_t) cyl); busy_wait_ms(15); curCyl = cyl; }
        x1d_latch(cpu, img->drive, head, true);

        bool savedRefresh = cpu->refreshEnable;
        cpu->refreshEnable = false;
        // WRITE SECTORS FIRST, and only FORMAT the track if the drive says the sectors are not there.
        //
        // A disk that already carries this layout - which is the normal case, since the user is usually
        // rewriting a disk that reads fine - needs no formatting at all, and re-laying the track is the
        // riskiest thing this code does: WRITE TRACK has to be fed a byte every 32us for a whole revolution,
        // and a single late byte corrupts sectors that were previously good. Formatting unconditionally
        // turned a healthy disk into a part-formatted one (7/16, then 0/16, then 4/16 sectors surviving).
        // So: try the sectors, and fall back to a format only on RNF (-3), meaning the track genuinely has
        // no such sector IDs. A blank disk still gets formatted; a good one is left alone.
        int good = 0;
        bool fdcDead = false, needFormat = false, wprot = false;

        if (totalTracks == 1)
            x1d_probeTrack(cpu, "before write");   // what is on the disk to begin with

        for (int pass = 0; pass < 2 && !fdcDead && !wprot; pass++)
        {
            if (pass == 1)
            {
                if (!needFormat)
                    break;
                debugf("X1DSK: T%d C%d H%d not formatted for this layout - laying the track down\r\n",
                       trk, cyl, head);
                (void) x1d_formatTrack(cpu, (uint8_t) cyl, (uint8_t) head, nsec, secSize, mfm, ids, secData);
                if (totalTracks == 1)
                {
                    uint8_t probe[6];
                    if (!x1d_readAddress(cpu, probe))
                    {
                        debugf("X1DSK: track after format: NO readable sector ID\r\n");
                        debugf("X1DSK: ** the controller wrote a full track with no errors, yet the disk holds\r\n");
                        debugf("X1DSK: ** nothing - so the data is not reaching the media. This is physical, not\r\n");
                        debugf("X1DSK: ** firmware. In order of likelihood:\r\n");
                        debugf("X1DSK: **  1. Disk write-protected. On 5.25\" the notch must be OPEN/uncovered.\r\n");
                        debugf("X1DSK: **     No notch at all = permanently protected. (The FDC sees WP=0, so\r\n");
                        debugf("X1DSK: **     that line is evidently not wired here - as READY is not either.)\r\n");
                        debugf("X1DSK: **  2. Wrong media. 2HD (1.2MB) disks need a much higher write current\r\n");
                        debugf("X1DSK: **     than a 2D/2DD drive supplies - they read back blank. Use 2D/2DD.\r\n");
                        debugf("X1DSK: **  3. The drive's write path (write gate / erase head / amplifier).\r\n");
                        debugf("X1DSK: **     Reading works on this drive, so only the WRITE side is suspect.\r\n");
                    }
                    else
                        debugf("X1DSK: track after format: ID C=%d H=%d R=%d N=%d - format DID reach the media\r\n",
                               probe[0], probe[1], probe[2], probe[3]);
                }
            }

            good = 0;
            needFormat = false;
            for (int s = 0; s < nsec; s++)
            {
                int rb = x1d_readSector(cpu, ids[s], vbuf, secSize);
                if (rb == secSize && memcmp(vbuf, secData[s], secSize) == 0) { good++; continue; }
                int wr = x1d_writeSector(cpu, ids[s], secData[s], secSize, vbuf);
                if (wr == secSize) { good++; }
                else
                {
                    if (wr == -3)      { needFormat = true; }
                    else if (wr == -4) { wprot = true; debugf("X1DSK: disk is WRITE PROTECTED\r\n"); break; }
                    else if (wr == -2) { fdcDead = true; break; }
                    else debugf("X1DSK: WR C%d H%d S%d failed (verify)\r\n", cyl, head, ids[s]);
                }
                watchdog_update();
            }
            if (good == nsec)
                break;      // all sectors in place - no need for the format pass
        }
        cpu->refreshEnable = savedRefresh;
        if (good == nsec) goodTracks++;
        debugf("X1DSK: T%d C%d H%d %d/%d\r\n", trk, cyl, head, good, nsec);
        watchdog_update();

        if (wprot)
        {
            debugf("X1DSK: aborting - remove the write-protect tab and try again.\r\n");
            break;
        }
        if (fdcDead)
        {
            debugf("X1DSK: FDC not responding - aborting write (drive %d absent/not selected?).\r\n", img->drive);
            break;
        }
        // Nothing landed on the very first track: the disk is not being written at all (write-protected,
        // head not really at track 0, or a bad drive state). Say so now rather than grind every track.
        if (good == 0 && totalTracks == 1)
        {
            debugf("X1DSK: first track wrote 0 sectors - aborting (disk write-protected / not ready / wrong density?).\r\n");
            break;
        }
    }

    x1d_latch(cpu, img->drive, 0, false);   // Motor off.
    debugf("X1DSK: WRITE done %d/%d tracks\r\n", goodTracks, totalTracks);
    debugf("X1DSK: imaging complete - reset the X1 to boot the freshly written disk (its RAM was not refreshed).\r\n");
    img->active = false;
}

// Arm the read-only ID survey. Debug-shell hook.
static bool X1FDC_armDiskProbe(int drive)
{
    if (!x1fdcCtrl || !x1fdcCpu) return false;
    t_X1FDCDskImg *img = &x1fdcCtrl->dskImg;
    if (img->active) return false;
    img->drive = (drive >= 0 && drive <= 3) ? drive : 0;
    img->probeArmed = true;
    img->readArmed = false;
    img->writeArmed = false;
    return true;
}

// Arm a read (physical floppy -> image file). Debug-shell hook; the work runs from X1FDC_PollCB on core 1.
static bool X1FDC_armDiskRead(const char *filename, int drive, int cylinders, int heads, int spt, int secSize, int density)
{
    if (!x1fdcCtrl || !x1fdcCpu) return false;
    t_X1FDCDskImg *img = &x1fdcCtrl->dskImg;
    if (img->active || !img->buf) return false;
    strncpy(img->filename, filename, sizeof(img->filename) - 1);
    img->filename[sizeof(img->filename) - 1] = '\0';
    img->drive = (drive >= 0 && drive <= 3) ? drive : 0;
    img->cylinders = cylinders; img->heads = heads; img->spt = spt; img->secSize = secSize;
    img->density = density;
    img->readArmed = true; img->writeArmed = false; img->active = false;
    return true;
}

// Arm a write (image file -> physical floppy). Geometry comes from the D88 header, or from the read
// geometry arguments / the file size for a flat image.
static bool X1FDC_armDiskWrite(const char *filename, int drive, int cylinders, int heads, int spt, int secSize, int density)
{
    if (!x1fdcCtrl || !x1fdcCpu) return false;
    t_X1FDCDskImg *img = &x1fdcCtrl->dskImg;
    if (img->active || !img->buf) return false;
    strncpy(img->filename, filename, sizeof(img->filename) - 1);
    img->filename[sizeof(img->filename) - 1] = '\0';
    img->drive = (drive >= 0 && drive <= 3) ? drive : 0;
    img->cylinders = cylinders; img->heads = heads; img->spt = spt; img->secSize = secSize;
    img->density = density;
    img->loadedSize = 0;
    img->writeArmed = true; img->readArmed = false; img->active = false;

    // Load the image asynchronously through the well-tested SD path. The unique context sentinel (&dskImg)
    // is what lets the WD1773 response handler tell this completion apart from its own disk loads.
    img->writeLoadPending = true;
    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = MSG_LOAD_FLOPPYDISK;
    msg.context = &x1fdcCtrl->dskImg;
    strncpy(msg.fileOp.filename, filename, MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer = img->buf;
    msg.fileOp.size = img->bufSize;
    msg.fileOp.diskNo = 0;
    queue_add_blocking(&x1fdcCpu->requestQueue, &msg);
    debugf("X1DSK: queued load of '%s' for write-to-floppy\r\n", filename);
    return true;
}
#endif  // INCLUDE_DBGSH

// -----------------------------------------------------------------------------------------------
// Interface: Sharp X1 / X1 Turbo built-in Floppy Disk Controller.
// -----------------------------------------------------------------------------------------------

// Install (or remove) the virtual FDC's I/O-port handlers. Removing sets the entries back to NULL so
// Z80CPU_read/writeIO falls through to the physical bus - i.e. the REAL MB8877 decodes the ports.
// The X1 uses FULL 16-bit ports (FF8-FFF), unlike the MZ cards which decode only the low byte.
static void x1fdc_installIOHooks(t_Z80CPU *cpu, bool install)
{
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        if (idx >= X1FDC_REG_BASE && idx <= (X1FDC_REG_BASE + 3))          // FF8-FFB: WD1773 registers.
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) X1FDC_IO_WD1773 : NULL;
        if (idx >= X1FDC_LATCH_PORT && idx <= X1FDC_DENS_2D2DD)            // FFC-FFF: latch (W) / density (R).
            cpu->_z80PSRAM->ioPtr[idx] = install ? (t_MemoryFunc) X1FDC_IO_Latch : NULL;
    }
}

// Switch the FDC between VIRTUAL (emulated MB8877 over SD images) and REAL (physical passthrough to the
// X1's built-in MB8877) at runtime - the web GUI Floppy-menu toggle. Keeps disk images for switching back.
static void x1fdc_setDeckMode(t_Z80CPU *cpu, bool real)
{
    if (x1fdcCtrl == NULL || x1fdcReal == real)
        return;
    x1fdcReal = real;
    cpu->floppyReal = real;
    x1fdc_installIOHooks(cpu, !real);

    // The persona's Z80DMA belongs to the VIRTUAL floppy: in REAL deck mode the machine's own DMA and MB8877
    // must be left paired, so take the device's I/O dispatch out of the way and put it back on the way in.
    // Done here rather than in x1fdc_installIOHooks because that also runs at Init, where the device may not
    // have registered itself yet and clearing its entry would be silently destructive.
    for (int idx = X1FDC_DMA_BASE; idx <= X1FDC_DMA_TOP; idx++)
    {
        if (real)
        {
            if (cpu->_z80PSRAM->ioPtr[idx] != NULL)
                x1fdcDmaIoPtr = cpu->_z80PSRAM->ioPtr[idx];
            cpu->_z80PSRAM->ioPtr[idx] = NULL;
        }
        else if (x1fdcDmaIoPtr != NULL)
        {
            cpu->_z80PSRAM->ioPtr[idx] = x1fdcDmaIoPtr;
        }
        else if (idx == X1FDC_DMA_BASE)
        {
            // Booted REAL, so the built-in DMA was never created and there is nothing to hand back.
            // 2D/2DD disks are read by polling and work regardless; 2HD needs the DMA, so say so rather
            // than leaving the user to rediscover "1M disks do not boot" from first principles.
            debugf("X1FDC: no virtual DMA (booted in REAL deck mode) - 1M/2HD disks need a config "
                   "re-apply with the FDC set to VIRTUAL\r\n");
        }
    }
    t_WD1773 *fdc = &x1fdcCtrl->fdc;
    fdc->busy = false;
    fdc->drq = false;
    fdc->currentOperation = OP_NONE;
    debugf("X1FDC: deck mode -> %s\r\n", real ? "REAL" : "VIRTUAL");
}

// Method to initialise the CPU state to support the X1 built-in Floppy Disk Controller.
uint8_t X1FDC_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // Locals.
    uint8_t result = 0;

    // The interface initialises its virtual machinery in BOTH configurations so the web GUI Floppy menu +
    // Virtual/Real toggle are available either way. A physical-configured interface simply starts in REAL
    // deck mode: the FDC ports are left unhooked so the real MB8877 decodes them until toggled.
    x1fdcReal = config->isPhysical;

    // First instance, allocate memory.
    if (x1fdcCtrl == NULL)
    {
        x1fdcCtrl = (t_X1FDC *) calloc(1, sizeof(t_X1FDC));
        if (!x1fdcCtrl)
            return (0);
    }
    else
    {
        // Only one instance of this board allowed.
        return (0);
    }

    // Register the physical-floppy imaging hooks (dskimage) in BOTH deck modes - they drive the machine's
    // own MB8877A directly, so they work whether or not the virtual FDC owns the ports. The image scratch
    // lives in the high PSRAM bank pool (banks 32-63 = 2MB), which is free: the X1 persona runs the machine
    // physically, so none of that pool backs the Z80. 2MB holds the largest format handled here (2HD D88 at
    // 77 x 2 x 8 x 1024 = ~1.25MB).
    x1fdcCpu = cpu;             // Needed by the DMA RDY plumbing in every build, not just debug-shell ones.
#ifdef INCLUDE_DBGSH
    x1fdcCtrl->dskImg.buf     = &cpu->_z80PSRAM->RAM[32u * MEMORY_PAGE_SIZE];
    x1fdcCtrl->dskImg.bufSize = 32u * MEMORY_PAGE_SIZE;
    cpu->dbgHooks.diskImagingStart = X1FDC_armDiskRead;
    cpu->dbgHooks.diskWriteStart   = X1FDC_armDiskWrite;
    cpu->dbgHooks.diskProbeStart   = X1FDC_armDiskProbe;
#endif

    // Size a per-drive buffer for the LARGEST X1 floppy the machine offers, not for the 2DD.  The turbo's
    // 1M formats are 77 cylinders x 2 heads, either 26 x 256-byte sectors (2HD / 2D-256) or 8 x 1024-byte
    // (2HD), and a D88 adds a 16-byte header per sector plus the 0x2B0 image header on top of the data.
    //
    // The old figure - 2DD (640KB) x 1.5 = 960KB - is ~128KB short of a real 1M D88, and the failure was
    // silent-ish: MSG_LOAD_COMPLETE clamps diskSize to the buffer, wd1773_parseD88 then rejects the image
    // because its declared size no longer matches the (truncated) file size, and the disk falls through to
    // being read as a flat image - so a 1M title simply would not work.  `cz-8fb02 turbo basic.d88` is
    // 1,089,776 bytes; the 8 x 1024 variant is larger still, so size for the worst case of both.
    const int maxTracks  = X1FDC_MAX_CYLINDERS * X1FDC_MAX_HEADS;
    const int maxData    = maxTracks * ((X1FDC_MAX_SPT * 256 > 8 * 1024) ? (X1FDC_MAX_SPT * 256) : (8 * 1024));
    const int maxSecHdrs = maxTracks * X1FDC_MAX_SPT * 16;    // D88 carries a 16-byte header per sector.
    int diskSize = wd1773_getDiskSize(&x1fdcCtrl->fdc, MZ_X1);
    int bufSize  = maxData + maxSecHdrs + 0x2B0 + 4096;       // + image header + slack.
    if (bufSize < diskSize + diskSize / 2)
        bufSize = diskSize + diskSize / 2;

    // Auto-configure the number of buffered drives to what the PSRAM heap can actually hold. calloc() PANICS
    // (does NOT return NULL) on OOM under the SDK default PICO_MALLOC_PANIC=1, so a "calloc-then-shrink-on-NULL"
    // loop would HardFault on the first oversized request (4 x 960KB ~ 3.8MB > ~3.2MB heap) before it could
    // shrink. Instead measure the free heap up front (__HeapLimit - current sbrk break, a conservative lower
    // bound) and cap nDrives so the single calloc() below is guaranteed to fit, keeping a reserve for other
    // runtime allocations (WiFi/ESP/dir-cache). Mirrors MZ-1E05. Drives that don't fit report "no disk".
    int nDrives = MAX_X1FDC_DISK_DRIVES;
    if (bufSize > 0)
    {
        extern char  __HeapLimit;
        char        *heapBrk  = (char *) sbrk(0);
        size_t       freeHeap = (heapBrk && heapBrk < &__HeapLimit) ? (size_t) (&__HeapLimit - heapBrk) : 0;
        const size_t reserve  = 384u * 1024u;   // headroom left for WiFi/ESP/dir-cache allocations.
        int          fit;
        if (freeHeap < (size_t) bufSize)
            fit = 0;                                                     // can't hold even one image
        else if (freeHeap <= reserve + (size_t) bufSize)
            fit = 1;                                                     // room for exactly one (tight)
        else
            fit = (int) ((freeHeap - reserve) / (size_t) bufSize);      // room for more, keeping the reserve
        if (nDrives > fit)
            nDrives = fit;
        debugf("X1FDC: freeHeap=%uKB bufSize=%dKB -> %d of %d drive(s) buffered\r\n",
               (unsigned) (freeHeap / 1024u), bufSize / 1024, nDrives, MAX_X1FDC_DISK_DRIVES);
        if (nDrives > 0)
            x1fdcCtrl->disk = (uint8_t *) calloc(nDrives, bufSize);
    }
    if (x1fdcCtrl->disk != NULL)
    {
        x1fdcCtrl->mediaTrace      = X1FDC_MEDIA_TRACE_LINES;
        // Publish this card's wires into the signal table so the persona can hook them up.  Nothing here
        // decides WHAT they drive - the interlink does - which is the point: the turbo wants DRQ on a
        // Z80DMA's RDY, but another design might feed it to a CTC or watch it from a SignalPort.
        x1fdcCtrl->sigBase     = Signal_registerPins(X1FDC_SIGNAL_ID, x1fdcSignals, X1FDC_PIN_COUNT,
                                                     NULL, x1fdcCtrl);
        x1fdcCtrl->dmaRdyLevel = false;
        if (x1fdcCtrl->sigBase < 0)
            debugf("X1FDC: could not register signals - DMA-driven transfers will not work.\r\n");
        x1fdcCtrl->numDrivesAvail  = nDrives;
        x1fdcCtrl->bufSizePerDrive = (uint32_t) bufSize;
        x1fdcCtrl->currentDrive    = 0;
        x1fdcCtrl->loadingDrive    = 0;   // wd1773_init queues drive 0's initial load below.
        if (nDrives < MAX_X1FDC_DISK_DRIVES)
            debugf("X1FDC: heap fits %d of %d drives; extra drives report disk error.\r\n",
                   nDrives, MAX_X1FDC_DISK_DRIVES);

        // Initialise the per-drive cache: each drive points at its own region of the heap block.
        for (int d = 0; d < MAX_X1FDC_DISK_DRIVES; d++)
        {
            t_X1FDCDrive *c = &x1fdcCtrl->drive[d];
            c->available   = (d < nDrives);
            c->loaded      = false;
            c->diskImage   = c->available ? (x1fdcCtrl->disk + (uint32_t) d * (uint32_t) bufSize) : NULL;
            c->densityMfm  = true;   // X1 default: MFM double-density.
        }

        // Go through the config parameters to obtain any predefined FDC disk file names.
        for (int idx = 0; idx < MAX_X1FDC_DISK_DRIVES; idx++)
        {
            if (idx < config->ifParamCount)
            {
                // "file" is optional - a param entry may carry only a port or an ip, and the JSON
                // parser leaves .file NULL for an empty or absent key, so strdup cannot take it raw.
                const char *imageName = config->ifParam[idx].file;
                x1fdcCtrl->diskName[idx] = (imageName != NULL) ? strdup(imageName) : NULL;
                x1fdcCtrl->diskctl = X1FDC_FILE_NOT_LOADED;
            }
            else
            {
                x1fdcCtrl->diskName[idx] = NULL;
                x1fdcCtrl->diskctl = X1FDC_NO_FILE;
            }
        }

        // Initialise the WD1773 engine with drive 0's image + region (queues the drive-0 load).
        if (wd1773_init(&x1fdcCtrl->fdc, &cpu->requestQueue, &cpu->responseQueue,
                        x1fdcCtrl->diskName[0], x1fdcCtrl->drive[0].diskImage, (uint32_t) bufSize, MZ_X1))
        {
            result = 1;

            // An empty drive (no image name) must report "not ready".  wd1773_init marks a file-less
            // drive as LOADED, which is right where an image is simply not named yet, but here it would
            // tell the FDC a disk is present over an empty buffer.  Same correction T3444M already
            // makes for its drives.  Reachable only since wd1773_init stopped crashing on a NULL name.
            if (x1fdcCtrl->diskName[0] == NULL || x1fdcCtrl->diskName[0][0] == '\0')
                x1fdcCtrl->fdc.diskLoaded = false;

            // Install I/O handlers - only when starting VIRTUAL; a physical-configured interface leaves the
            // ports to the real MB8877 until toggled.
            x1fdc_installIOHooks(cpu, !x1fdcReal);
            cpu->floppyReal = x1fdcReal;

            // The turbo's floppy DMA (Z8410 at 1F80-1F8F) is part of THIS MACHINE, not an optional card:
            // the IPL programs it for every 2HD sector and a 1M disk cannot boot without it.  Declare it
            // as a built-in so a working X1 needs no hand-wiring in the Devices editor; a user entry with
            // the same id or address still wins, so existing configurations keep working.
            //
            // Only when starting VIRTUAL - in REAL deck mode the machine's own DMA and MB8877 stay paired
            // and must own those ports.  CE, WAIT, IEI and M1 idle at their inactive level already, so
            // only the three connections that carry real traffic are declared.
            if (!x1fdcReal)
            {
                devicesRequestBuiltin("Z80DMA", "fddma", X1FDC_DMA_BASE,
                                      (X1FDC_DMA_TOP - X1FDC_DMA_BASE) + 1, true, true, 4096);
                devicesRequestLink("fddma.RDY", "x1fdc.DRQ");     // Sector byte ready / wanted.
                devicesRequestLink("fddma.BAI", "cpu.BUSACK");    // Bus grant.
                devicesRequestLink("cpu.INT",   "fddma.INT");     // End-of-block / match interrupt.
                // Tied on the X1's board.  They idle at the same level anyway, but stating it keeps the
                // "pin not connected" diagnostic meaningful - a warning that fires on a correct machine
                // every boot is a warning nobody reads.
                devicesRequestLink("fddma.CE",   "1");
                devicesRequestLink("fddma.WAIT", "1");
                devicesRequestLink("fddma.IEI",  "1");
                devicesRequestLink("fddma.M1",   "1");
            }

            // Register FDC debug-shell hooks so `fdctrace` traces the WD1773 commands.
#ifdef INCLUDE_DBGSH
            extern void WD1773_dumpLog(void);
            extern bool fdcDbgEnabled;
            cpu->dbgHooks.fdcName         = "WD1773";
            cpu->dbgHooks.fdcTraceDump    = WD1773_dumpLog;
            cpu->dbgHooks.fdcTraceEnabled = &fdcDbgEnabled;
#endif
        }
    }

    // Any errors allocating the disk images then we cant activate the interface, free memory and exit.
    if (!result)
    {
        if (x1fdcCtrl->disk != NULL)
            free(x1fdcCtrl->disk);
        free(x1fdcCtrl);
        x1fdcCtrl = NULL;
    }
    else
    {
        // Report drive count to the host (ESP32 INF) so the web GUI shows the right slots, in BOTH deck modes.
        cpu->floppyDriveCount = x1fdcCtrl->numDrivesAvail;
    }

    return (result);
}

// Reset handler for the X1 built-in FDC.
uint8_t X1FDC_Reset(t_Z80CPU *cpu)
{
    return (0);
}

// Poll handler - drains pending WD1773 async SD responses on the core-0/management path.
uint8_t __func_in_RAM(X1FDC_PollCB)(t_Z80CPU *cpu)
{
    if (x1fdcCtrl && (x1fdcCtrl->fdc.opState.loadPending || x1fdcCtrl->fdc.opState.writePending))
    {
        bool wasLoading = x1fdcCtrl->fdc.opState.loadPending;
        wd1773_processResponses(&x1fdcCtrl->fdc);

        // When a disk load completes, persist the freshly parsed geometry/format tables into the drive the
        // load targeted so they survive a later drive switch.
        if (wasLoading && !x1fdcCtrl->fdc.opState.loadPending && x1fdcCtrl->fdc.diskLoaded)
        {
            int ld = (x1fdcCtrl->loadingDrive >= 0) ? x1fdcCtrl->loadingDrive : x1fdcCtrl->currentDrive;
            x1fdc_saveDrive(ld);
            x1fdcCtrl->loadingDrive = -1;
        }
    }

#ifdef INCLUDE_DBGSH
    // Physical floppy <-> image (dskimage), driven here once the debug shell has armed a read or write.
    // Both run to completion on this core: they are seconds long, which is why the machine's DRAM goes
    // unrefreshed and the user has to reset the X1 afterwards.
    if (x1fdcCtrl)
    {
        t_X1FDCDskImg *img = &x1fdcCtrl->dskImg;
        if (img->probeArmed && !img->active)
        {
            img->probeArmed = false;
            img->active = true;
            x1d_doDiskProbe(cpu);
        }
        else if (img->readArmed && !img->active)
        {
            img->readArmed = false;
            img->active = true;
            x1d_doDiskRead(cpu);
        }
        else if (img->writeArmed && img->writeLoadPending)
        {
            // Wait for the async image load to land, then write it to the floppy.
            t_CoreMsg msg;
            if (queue_try_remove(&cpu->responseQueue, &msg))
            {
                if (msg.type == MSG_LOAD_COMPLETE && msg.context == &x1fdcCtrl->dskImg)
                {
                    img->writeLoadPending = false;
                    img->writeArmed = false;
                    if (msg.response.success)
                    {
                        img->loadedSize = msg.response.size;   // Sizes a flat image's geometry.
                        img->active = true;
                        x1d_doDiskWrite(cpu);
                    }
                    else
                        debugf("X1DSK: load of '%s' failed\r\n", img->filename);
                }
                else
                    queue_add_blocking(&cpu->responseQueue, &msg);  // Not ours - put it back.
            }
        }
    }
#endif

    return (0);
}

// Task processor - external events (disk change / eject, Virtual<->Real deck toggle).
uint8_t X1FDC_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    uint8_t result = 0;

    switch (task)
    {
    case DRIVE_MODE_CHANGE:   // Web GUI Virtual<->Real deck toggle ("F:<0|1>"; 'Q' params are for the QD interface).
        if (param && param[0] == 'F' && param[1] == ':')
            x1fdc_setDeckMode(cpu, param[2] == '1');
        break;

    case FLOPPY_DISK_CHANGE:
        if (x1fdcCtrl)
        {
            int diskNo = atoi(strtok(param, ","));
            char *fileName = strtok(NULL, ",");
            if (fileName != NULL)
            {
                if (diskNo < 0 || diskNo >= MAX_X1FDC_DISK_DRIVES || !x1fdcCtrl->drive[diskNo].available)
                {
                    debugf("X1FDC: CHGD drive %d unavailable (only %d buffered) - disk error.\r\n",
                           diskNo, x1fdcCtrl->numDrivesAvail);
                    result = 1;
                    break;
                }
                // Make the target drive the active context so the async load lands in that drive's own
                // heap region, then queue the load.
                x1fdc_saveDrive(x1fdcCtrl->currentDrive);
                x1fdc_restoreDrive(diskNo);
                x1fdcCtrl->currentDrive = diskNo;
                x1fdcCtrl->loadingDrive = diskNo;
                if (x1fdcCtrl->diskName[diskNo])
                    free(x1fdcCtrl->diskName[diskNo]);
                x1fdcCtrl->diskName[diskNo] = strdup(fileName);
                wd1773_changeDisk(&x1fdcCtrl->fdc, fileName, diskNo);
            }
            else
            {
                // Empty path -> EJECT drive diskNo.
                if (diskNo >= 0 && diskNo < MAX_X1FDC_DISK_DRIVES && x1fdcCtrl->drive[diskNo].available)
                {
                    x1fdc_saveDrive(x1fdcCtrl->currentDrive);
                    x1fdc_restoreDrive(diskNo);
                    x1fdcCtrl->currentDrive = diskNo;
                    if (x1fdcCtrl->diskName[diskNo])
                    {
                        free(x1fdcCtrl->diskName[diskNo]);
                        x1fdcCtrl->diskName[diskNo] = NULL;
                    }
                    wd1773_changeDisk(&x1fdcCtrl->fdc, "", diskNo);
                    x1fdc_saveDrive(diskNo);
                }
            }
        }
        break;

    default:
        break;
    }
    return (result);
}

// -----------------------------------------------------------------------------------------------
// I/O handlers.
// -----------------------------------------------------------------------------------------------

// MB8877A register access at 0xFF8-0xFFB (reg = addr & 0x03: 0 status/cmd, 1 track, 2 sector, 3 data).
// The X1 bus is TRUE data, so cancel the WD1773 engine's internal inversion in both directions.
// ---------------------------------------------------------------------------------------------------
// DRQ -> DMA RDY.
//
// The turbo does not move floppy data with the CPU: the MB8877's DRQ is wired to a Z80-DMA's RDY input (CSP
// `x1.cpp`: `fdc->set_context_drq(dma, SIG_Z80DMA_READY, 1)` under _X1TURBO_FEATURE), so the BIOS programs
// the DMA, issues READ SECTOR and then only POLLS the FDC status while the DMA drains the data register.
// That is why 1M turbo disks read nothing while the polled 2D/2DD IPL path works perfectly - and why a
// virtual FDC needs a DMA beside it: bridging 1F80-1F8F through to the machine's own Z80-DMA cannot work,
// because that chip would read the real (empty) MB8877 rather than our SD image.
//
// The DMA itself is the shared catalogue device (drivers/Z80DMA.c) declared by the persona, so all this
// driver contributes is the wire between the two chips.  The device's bus accessors go through
// Z80CPU_readIO(), which lands back in X1FDC_IO_WD1773 for the data register - exactly as the real DMA
// would read the real controller.
// ---------------------------------------------------------------------------------------------------
static void x1fdc_updateDmaReady(void)
{
    t_X1FDC *ctrl = x1fdcCtrl;

    if (ctrl->sigBase < 0)
        return;                                  // Signals unavailable - nothing to publish.
    if (ctrl->fdc.drq == ctrl->dmaRdyLevel)
        return;                                  // Level unchanged; RDY is a level, not an edge.
    ctrl->dmaRdyLevel = ctrl->fdc.drq;
    Signal_drive(ctrl->sigBase + X1FDC_PIN_DRQ, !ctrl->dmaRdyLevel);   // active LOW - see x1fdcSignals[]
    Signal_drive(ctrl->sigBase + X1FDC_PIN_INTRQ, ctrl->fdc.intrq);
}

uint8_t __func_in_RAM(X1FDC_IO_WD1773)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t reg = addr & 0x03;
    if (x1fdcCtrl == NULL)
        return read ? 0xFF : data;

    if (read)
    {
        // Update DRQ->RDY first, then report: the DMA is what empties the data register on this machine, so
        // a status poll must see the state the transfer has ALREADY reached, exactly as it would on real
        // hardware where the DMA has been cycle-stealing since the command was issued.
        if (reg == 0)
            x1fdc_updateDmaReady();
        uint8_t val = wd1773_read(&x1fdcCtrl->fdc, reg);
#if X1FDC_INVERT == 0
        val ^= 0xFF;                                        // Present TRUE data/status to the X1.
#endif
        // A data-register read is what RETIRES a byte, so the DRQ line has to be republished here too -
        // this is where it DEASSERTS, at the end of a sector.  The host programs the DMA with a block
        // length of zero and relies on RDY dropping to end the transfer, so without this the DMA reads
        // straight past the sector and writes format filler over whatever follows the buffer in memory.
        // Only the deassert can happen inside a DMA burst, and Z80DMA_setReady() acts on a false->true
        // edge only, so this cannot recurse back into the transfer.
        if (reg == 3)
            x1fdc_updateDmaReady();
        return val;
    }
#if X1FDC_INVERT == 0
    wd1773_write(&x1fdcCtrl->fdc, reg, (uint8_t)(data ^ 0xFF));  // Feed the engine pre-inverted (true X1 data).
#else
    wd1773_write(&x1fdcCtrl->fdc, reg, data);
#endif
    if (reg == 0)
        x1fdc_updateDmaReady();   // A command may have made the FDC ask for data straight away.
    return data;
}

// Motor/side/drive latch (write 0xFFC) and density/media select (read 0xFFC-0xFFF).
//   Write 0xFFC: bit7 MON (motor on), bit4 SIDE1 (side select), bits1:0 DRVSEL (drive 0-3).
//   Read  0xFFC=FM, 0xFFD=MFM, 0xFFE=2HD, 0xFFF=2D/2DD  (selects the transfer density as a side effect).
uint8_t __func_in_RAM(X1FDC_IO_Latch)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (x1fdcCtrl == NULL)
        return read ? 0xFF : data;

    if (!read)
    {
        // The motor/side/drive latch answers to a WRITE anywhere in FFC-FFF (the I/O map lists the register
        // as "0FFCH-0FFFH W"); only the READ side distinguishes those four addresses, to pick the density
        // and media type. Decoding writes at 0xFFC alone would miss BIOS code that uses one of the mirrors.
        if (addr >= X1FDC_LATCH_PORT && addr <= X1FDC_DENS_2D2DD)
        {
            x1fdcCtrl->latch = data;
            int drive = data & 0x03;
            uint8_t side = (data >> 4) & 0x01;
            bool motor = (data & 0x80) != 0;

            // Switch the active drive context if the selected drive changed.
            if (drive != x1fdcCtrl->currentDrive && drive < MAX_X1FDC_DISK_DRIVES)
            {
                x1fdc_saveDrive(x1fdcCtrl->currentDrive);
                x1fdc_restoreDrive(drive);
                x1fdcCtrl->currentDrive = drive;
            }
            x1fdcCtrl->fdc.motorOn = motor;
            wd1773_setHead(&x1fdcCtrl->fdc, side);
        }
        return data;
    }

    // Density/media-select reads set the transfer density (0=MFM, 1=FM in the WD1773 engine) and, for the two
    // media addresses, the DATA RATE.  The media selection has to be HONOURED, not just noted: a 1M 2HD disk
    // holds 26 sectors per track, and a host that believes it has 2D/2DD media addresses that same disk as 16
    // sectors per track - reading S1-S16 of every side, skipping S17-S26 entirely and loading a program full of
    // holes.  That is exactly what `cz-8fb02 turbo basic.d88` did: every sector we served matched the image byte
    // for byte, and the machine still fell back to tape.  Answering RNF while the selection does not match the
    // disk is what real hardware does - the wrong data rate decodes nothing - and is how a BIOS finds the media.
    switch (addr)
    {
    case X1FDC_DENS_FM:   wd1773_setDensity(&x1fdcCtrl->fdc, 1); break;  // FM single density.
    case X1FDC_DENS_MFM:  wd1773_setDensity(&x1fdcCtrl->fdc, 0); break;  // MFM double density.
    case X1FDC_DENS_2HD:   x1fdcCtrl->mediaSel = X1FDC_MEDIA_2HD;   break;
    case X1FDC_DENS_2D2DD: x1fdcCtrl->mediaSel = X1FDC_MEDIA_2D2DD; break;
    default: break;
    }

    if (addr == X1FDC_DENS_2HD || addr == X1FDC_DENS_2D2DD)
    {
        t_WD1773 *fdc = &x1fdcCtrl->fdc;

        // Enforce only what we are sure of - a 2HD image while the host has EXPLICITLY selected 2D/2DD.  A 2D or
        // 2DD image is left alone whatever is selected, so every disk that works today is untouched.
        bool img2hd = (fdc->isD88 && fdc->mediaType == 0x20);
        fdc->mediaBlocked = (img2hd && x1fdcCtrl->mediaSel == X1FDC_MEDIA_2D2DD);

        if (x1fdcCtrl->mediaTrace > 0)
        {
            x1fdcCtrl->mediaTrace--;
            debugf("X1FDC: host selected %s media; disk is %s -> %s\r\n",
                   (x1fdcCtrl->mediaSel == X1FDC_MEDIA_2HD) ? "2HD" : "2D/2DD",
                   img2hd ? "2HD" : (fdc->isD88 ? "2D/2DD" : "not D88"),
                   fdc->mediaBlocked ? "BLOCKED (RNF until the host selects 2HD)" : "readable");
        }
    }
    return 0xFF;   // Density ports read as open-bus; the value is a don't-care to the BIOS.
}
