/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCModelB.c
// Created:         Sep 2026
// Author(s):       Philip Smart
// Description:     6502 CPU DRIVER - Acorn BBC Model B persona.
//
//                  A physical-passthrough persona: the Model B keeps its RAM, ROM and peripherals,
//                  and this driver contributes MACHINE KNOWLEDGE - the memory map facts the bus
//                  engine needs before it may speculate. Declaring them is what takes the CPU from
//                  the vanilla-conservative ~40% to the campaign-proven ~89% of a real 6502, with
//                  the bus byte-identical throughout (the shadow verifier ran 0 mismatches over
//                  every soak).
//
//                  The values live in BBCModelB_Tuning, applied at CONFIG PARSE time (before the
//                  JSON keys in the driver object, so a config can override any of them - see
//                  M6502CPU_configDriversFromJSON). Sibling machines with different silicon or
//                  maps (the BBC Master's 65C12, shadow RAM and different paging) belong in
//                  drivers of their own, not in conditionals here.
//
//                  ROM loading: supported through the shared Open6502 loader pattern should a
//                  config ever overlay images (sideways ROM from SD, say); a bare Model B needs
//                  none and the "rom" array is normally empty.
//
//                  MODEL A HOSTS ("modelaram": true): the Model A is the same machine with 16K
//                  RAM ($0000-$3FFF) and some ports unpopulated. The option overlays $4000-$7FFF
//                  with VIRTUAL 16K (PSRAM-backed, zero bus cycles) so the OS sees a 32K Model B.
//                  CAVEAT (to verify on hardware): the video ULA fetches screen memory from the
//                  host DRAM directly and cannot see virtual RAM - and a 32K-aware OS places
//                  screens at Model-B top-of-RAM addresses inside this window. How the Model A's
//                  address decoding aliases that region decides what the screen shows; expect the
//                  upgrade to be useful for program/data space first, and screen behaviour to
//                  need a follow-up decision (write-through options exist - see the picoZ80 PCW
//                  video-only write-through precedent).
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Sep 2026 v1.0 - Initial write.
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

// NB: #included insitu by M6502CPU.c (the house driver pattern) - no own includes needed.
#include "drivers/Acorn/BBCVirt.h"      // VIRTUAL mode (body: BBCVirt.c, included after this file).
static void bbcMapOsSocket(t_M6502CPU *cpu);
static void bbcRestoreFeTaps(t_M6502CPU *cpu);

//---------------------------------------------------------------------------------------------------
// Machine tuning - the proven BBC Model B values (2026-09 speed campaign).
//
// Called by the config parser when this driver is selected, BEFORE the driver object's own JSON
// keys are applied, so every value here is a default the config can override.
//---------------------------------------------------------------------------------------------------
// Set by the config parser when the driver object carries "modelaram": true.
static uint8_t s_bbcModelARam = 0;

//---------------------------------------------------------------------------------------------------
// SIDEWAYS ROM / RAM SOCKETS. The Model B has 4 physical sideways sockets addressed as ROMSEL
// banks 0-15; this table lets a persona populate any of the 16 banks VIRTUALLY - a ROM image
// (virtual ROM) or writable sideways RAM (virtual RAM), both PSRAM-backed. An enabled socket
// OVERRIDES whatever is physically in that bank: the ROMSEL write itself still goes to the
// hardware latch untouched (vanilla bus - the host's own decode stays consistent), but while
// an overridden bank is selected, every read/write of $8000-$BFFF is served from PSRAM and
// never reaches the physical socket.
//
// PSRAM layout: socket N lives at pool offset SW_POOL_BASE + N*16K (pool banks 1-4, clear of
// the identity-mapped bank 0 the live address space uses).
//---------------------------------------------------------------------------------------------------
#define BBC_SW_SOCKETS    16
#define BBC_SW_SIZE       0x4000
#define BBC_SW_POOL_BASE  0x10000
typedef struct
{
    uint8_t  enable;                   // socket overrides the physical bank.
    uint8_t  ram;                      // 1 = sideways RAM, 0 = ROM image from file.
    char     file[160];                // ROM image path (ram=0). 64 truncated real MMFS names (2026-09-30).
    uint32_t fileofs;                  // byte offset of this bank within a larger image (the
                                       // 128K Master MOS MegaROM: one file, eight 16K banks).
    uint8_t  persist;                  // per-socket persistence override for RAM sockets:
                                       // 0xFF = inherit the driver "persist" default, else
                                       // BBC_PERSIST_SD/FLASH/OFF. Lets a game that uses its
                                       // sideways RAM as scratch be set to no-save while other
                                       // sockets keep persisting.
} t_bbcSwSocket;
static t_bbcSwSocket s_swSocket[BBC_SW_SOCKETS];
static uint8_t       s_swAny     = 0;  // any socket enabled -> hook the paging writes.
static uint8_t       s_swCurBank = 0xFF;

// OS SOCKET: a 16K OS ROM image virtualised over $C000-$FFFF - EXCEPT the I/O window, which
// must always pass through to the bus. Granularity: $C000-$FBFF are whole virtual-ROM blocks;
// $FC00-$FDFF stays a physical block; $FE00-$FFFF is ONE block holding both I/O ($FE00-$FEFF,
// physical) and the vectors ($FF00-$FFFF, OS ROM) - it becomes a PTR block with per-BYTE
// resolution (the vectors MUST come from the virtual OS or its body runs with the physical
// OS's vectors). PSRAM slot: index 16, directly after the sideways sockets.
#define BBC_OS_SLOT  (BBC_SW_POOL_BASE + (BBC_SW_SOCKETS * BBC_SW_SIZE))
static t_bbcSwSocket s_osSocket;       // .ram unused - the OS socket is ROM-only.
static uint32_t      s_osFileOfs = 0;  // byte offset of the 16K OS within a LARGER image file
                                       // (config "fileoffset") - lets a 128K Master MOS image be
                                       // used directly, its sideways halves going to sockets.

//---------------------------------------------------------------------------------------------------
// BBC MASTER MODE ("mastermode": true). Gives a Model B host the Master 128's extra memory,
// virtually: LYNNE (20K shadow screen RAM, $3000-$7FFF alternate), HAZEL (8K OS workspace,
// $C000-$DFFF alternate) and ANDY (4K, $8000-$8FFF, ROMSEL bit 7) - HAZEL+ANDY = the 12K "OS
// mirror" RAM - all paged by ACCCON exactly as MOS 3.x expects.
//
// ACCCON ($FE34, b0=D b1=E b2=X b3=Y) is VIRTUALISED AND SWALLOWED: on a Model B host the
// ROMSEL latch is partially decoded across $FE30-$FE3F, so a bus write to $FE34 would clobber
// the physical sideways selection - the per-byte PTR block on $FE00-$FFFF routes $FE34-$FE37
// to a FUNC handler instead and the write never reaches the bus. ROMSEL ($FE30-$FE33) still
// passes through physically.
//
// THE SHADOW-DISPLAY SOLUTION: the host's video ULA can only fetch the PHYSICAL $3000-$7FFF, so
// the invariant is: WHICHEVER BANK ACCCON.D SELECTS FOR DISPLAY LIVES IN PHYSICAL RAM; the other
// bank lives in its PSRAM slot. On a D flip the residency swaps: the physical bank's content is
// already byte-mirrored in m6502Shadow (write-through window), so old-physical -> its PSRAM slot
// is a 20K memcpy, and the new display bank streams PSRAM -> physical through the 1-cycle write
// engine (~10ms, mode switches only). CPU access routing (X, and E's the-PC-is-in-the-VDU-driver
// rule) runs through per-byte FUNC handlers - INSTALLED ONLY while any of D/E/X is set; with
// ACCCON=0 the region stays plain PHYSICAL blocks at full speed.
//---------------------------------------------------------------------------------------------------
#define BBC_LYNNE_SLOT  (BBC_OS_SLOT   + BBC_SW_SIZE)   // 20K shadow bank (CPU side)
#define BBC_MAIN_SLOT   (BBC_LYNNE_SLOT + 0x5000)       // 20K main bank (while shadow displays)
#define BBC_HAZEL_SLOT  (BBC_MAIN_SLOT  + 0x5000)       // 8K  OS workspace
#define BBC_ANDY_SLOT   (BBC_HAZEL_SLOT + 0x2000)       // 4K  filing-system RAM
#define BBC_EMPTY_SLOT  (BBC_ANDY_SLOT  + 0x1000)
#define BBC_OSREF_SLOT  0x68000    // pristine copy of the OS 16K - integrity watchdog (2026-09-27:
                                   // the OS slot was found corrupted at runtime with the flash
                                   // store intact; this catches the writer in the act).       // 16K of zeros: the alias mask (below)
static uint8_t s_masterMode = 0;
static uint8_t s_aliasMaskEn = 1;
static uint8_t s_presetDiscRoms = 0;   // MegaROM preset: include DFS(9)/ADFS(13)? Default NO -
                                       // they need the Master FDC this host lacks, and skipping
                                       // bank 13 lets the physical filing ROM (MMFS) show there.   // dbgsh 'bbc mask' toggle (keyboard forensics 2026-09-27).
static uint8_t s_accCon     = 0;    // b0 D (display=shadow), b1 E (VDU access), b2 X (CPU
                                    // access=shadow), b3 Y (HAZEL over the OS at $C000-$DFFF).
static uint8_t s_dispShadow = 0;    // which bank the PHYSICAL $3000-$7FFF holds (mirrors D).

void BBCModelB_SetMasterMode(uint8_t enable) { s_masterMode = enable; }
uint8_t BBCModelB_MasterMode(void) { return (s_masterMode); }
// MASTER HOST (Oct 13 2026): the pico sits in a real Master 128's 65SC12 socket. The Master MODEL
// applies (ROMSEL mask 0x8F, ANDY on bit 7, the 1770 at FE24/FE28, MOS 3.x = CMOS core) but the
// hardware provides LYNNE/HAZEL/ANDY, ACCCON, the CMOS and both VIAs, so none of them is emulated:
// ACCCON ($FE34) stays on the bus and is only OBSERVED (HAZEL under a pico MOS, TST, shadow ranges),
// the system VIA is not tapped, banks 4-7 are ordinary sockets (the Master's own sideways RAM unless
// overridden), and the speed engine's shadow is excluded from the regions ACCCON remaps.
static uint8_t s_hostMaster = 0;
void BBCModelB_SetHostMaster(uint8_t on) { s_hostMaster = on; if (on) { s_masterMode = 1; s_aliasMaskEn = 0; } }   // the host's banks must show through.
uint8_t BBCModelB_HostMaster(void) { return (s_hostMaster); }
void BBCModelB_SetPresetDiscRoms(uint8_t on)  { s_presetDiscRoms = on; }
void BBCModelB_SetOsFileOfs(uint32_t ofs)    { s_osFileOfs  = ofs; }

// Per-byte handler for $3000-$7FFF while shadow state is active. Picks the bank the Master's
// rules select, then routes: display-resident bank -> the physical bus (the ULA must see every
// write); the other bank -> its PSRAM slot.
// RAM-resident (as every handler below): called per CPU access from Core 1's hot path - LTO had
// placed these in flash, so each access ran through XIP and stalled on Core 0's flash traffic.
static uint8_t *__not_in_flash_func(bbcLynneFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint16_t pc = cpu->_M6502.pc;
    uint8_t  shadow = (s_accCon & 0x02) ? (pc >= 0xC000 && pc < 0xE000) : 0;   // E rule first...
    if (!(s_accCon & 0x02))
        shadow = (s_accCon & 0x04) ? 1u : 0u;                                  // ...else X.
    if (shadow == s_dispShadow)
    {
        if (g_virtRamHi)                         // VIRTUAL mode: the image, video pages written through.
        {
            if (read)
                return ((uint8_t *)(uintptr_t) M6502CPU_virtRead(addr));
            M6502CPU_virtWrite(cpu, addr, data);
            return (NULL);
        }
        if (read)
            return ((uint8_t *)(uintptr_t) M6502CPU_readPhysicalMem(cpu, addr));
        M6502CPU_writePhysicalMem(cpu, addr, data);
        return (NULL);
    }
    uint8_t *slot = &cpu->_PSRAM->RAM[(shadow ? BBC_LYNNE_SLOT : BBC_MAIN_SLOT) + (addr - 0x3000)];
    if (read)
        return ((uint8_t *)(uintptr_t) *slot);
    *slot = data;
    return (NULL);
}

// $3000-$7FFF mapping per ACCCON: plain physical when no shadow state (B-compatible, full
// speed); per-byte FUNC while any of D/E/X is active.
static void bbcMapLynne(t_M6502CPU *cpu)
{
    bool active = (s_accCon & 0x07) != 0;
    for (uint32_t blk = 0x3000 / MEMORY_BLOCK_SIZE; blk < 0x8000 / MEMORY_BLOCK_SIZE; blk++)
        cpu->_SRAM.membankPtr[blk] = M6502CPU_virtTag(blk, active    // keeps the VIRTUAL window tag.
            ? ((MEMBANK_TYPE_FUNC << 24) | (blk * MEMORY_BLOCK_SIZE))
            : ((MEMBANK_TYPE_PHYSICAL << 24) | (blk * MEMORY_BLOCK_SIZE)));
    if (active)
        for (uint32_t a = 0x3000; a < 0x8000; a++)
            M6502_SET_MEMIO(cpu, a, bbcLynneFunc);
    g_qBufLen = 0;                     // stream barrier: the region's meaning just changed.
}

// HAZEL: ACCCON.Y pages 8K of RAM over the OS at $C000-$DFFF.
static void bbcMapHazel(t_M6502CPU *cpu)
{
    // Y set: HAZEL - the Master host's own RAM (PHYSICAL), or the emulated 8K elsewhere. Y clear: the
    // OS image when the pico supplies the MOS, else the host's.
    for (uint32_t blk = 0xC000 / MEMORY_BLOCK_SIZE; blk < 0xE000 / MEMORY_BLOCK_SIZE; blk++)
        cpu->_SRAM.membankPtr[blk] = (s_accCon & 0x08)
            ? (s_hostMaster ? ((MEMBANK_TYPE_PHYSICAL << 24) | (blk * MEMORY_BLOCK_SIZE))
                            : ((MEMBANK_TYPE_RAM << 24) | (BBC_HAZEL_SLOT + (blk * MEMORY_BLOCK_SIZE - 0xC000))))
            : (s_osSocket.enable
               ? ((MEMBANK_TYPE_ROM << 24) | (BBC_OS_SLOT + (blk * MEMORY_BLOCK_SIZE - 0xC000)))
               : ((MEMBANK_TYPE_PHYSICAL << 24) | (blk * MEMORY_BLOCK_SIZE)));
    g_qBufLen = 0;
}

// Display-bank residency swap (ACCCON.D changed). The physical bank's truth is m6502Shadow
// (write-through mirror, we are the sole writer); the incoming bank streams out through the
// 1-cycle write engine so the ULA's RAM holds it.
static void bbcFlipDisplay(t_M6502CPU *cpu, uint8_t newD)
{
    uint8_t *oldSlot = &cpu->_PSRAM->RAM[(s_dispShadow ? BBC_LYNNE_SLOT : BBC_MAIN_SLOT)];
    uint8_t *newSlot = &cpu->_PSRAM->RAM[(newD        ? BBC_LYNNE_SLOT : BBC_MAIN_SLOT)];
    memcpy(oldSlot, &m6502Shadow[0x3000], 0x5000);        // physical content -> its slot.
    for (uint32_t a = 0; a < 0x5000; a++)
    {
        M6502CPU_writePhysicalMem(cpu, (uint16_t) (0x3000 + a), newSlot[a]);
        if ((a & 0x0FFF) == 0)
            watchdog_update();                            // ~10ms total at 1 cycle/write.
    }
    s_dispShadow = newD;
    if (g_virtRamHi)
        for (uint32_t pg = 0x30; pg < 0x80; pg++)
            g_vidStale[pg >> 5] &= ~(1u << (pg & 31u));   // VIRTUAL: the stream left the host current.
    debugf("BBC Master: display bank -> %s\n", newD ? "LYNNE (shadow)" : "main RAM");
}

static void bbcMapTst(t_M6502CPU *cpu, uint8_t on);   // ACCCON.TST - defined after the VIA tap.

// ACCCON handler - reached through the $FE00-$FFFF per-byte PTR block; the bus never sees it.
static uint8_t *__not_in_flash_func(bbcAccConFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void) addr;
    if (read)
        return ((uint8_t *)(uintptr_t) s_accCon);
    uint8_t old = s_accCon;
    s_accCon = data;
    if ((old ^ data) & 0x01)
        bbcFlipDisplay(cpu, data & 0x01);
    if ((old ^ data) & 0x07)
        bbcMapLynne(cpu);
    if ((old ^ data) & 0x08)
        bbcMapHazel(cpu);
    if ((old ^ data) & 0x40)
        bbcMapTst(cpu, (uint8_t) (data & 0x40));
    return (NULL);
}

//---------------------------------------------------------------------------------------------------
// PERSISTENCE (house MZ-1R12 pattern: intercore file-op queue, Core 0 does the ESP/SD work).
// Two things persist under /sdcard/ram:
//   - the 64-byte virtual CMOS/RTC (Master mode) -> ram/BBC_CMOS.bin, so *CONFIGURE survives
//     power-off like a battery-backed Master;
//   - every enabled sideways-RAM socket        -> ram/BBC_SWRAM_<n>.bin (16K each).
// LOADS are queued at init (MSG_LOAD_RAMFILE: tolerant of a missing file - first boot keeps the
// pre-filled buffer and the file is created on first save) and complete asynchronously once the
// ESP link is up. Because the host MOS boots meanwhile on defaults/zeros, the poll handler
// compares each buffer's checksum after its load: if any content actually CHANGED, one host
// reset is issued so the MOS reboots seeing the persisted CMOS and sideways RAM.
// SAVES are change-driven: the poll (Core 1, ~250ms) checksums the CMOS (dirty-flagged) and one
// sideways-RAM socket per pass (round-robin); a change posts MSG_WRITE_FILE_SCHEDULED, which
// Core 0 coalesces per filename and flushes after 3s of quiet - SD wear stays low and the final
// content always wins.
// NB: the load path reallocs the destination only if the file on SD is LARGER than requested;
// our files are written at exactly the requested sizes, so keep them that way (a hand-replaced
// oversized file would realloc a PSRAM/static pointer).
//---------------------------------------------------------------------------------------------------
// Persistence backend ("persist" config key): SD (default, zero emulation stall, restore needs
// one automatic reboot), FLASH (the RP2350 NV region: content is present BEFORE the host boots -
// the battery-backed-Master experience, no reboot - at the cost of a ~50ms/sector machine pause
// per commit and flash wear ~100K erase cycles/sector; commits are quiet-detected so a program
// load into sideways RAM costs one commit), or OFF.
#define BBC_PERSIST_SD     0
#define BBC_PERSIST_FLASH  1
#define BBC_PERSIST_OFF    2
#define BBC_PERSIST_INHERIT 0xFF
static uint8_t s_persistMode = BBC_PERSIST_SD;
void BBCModelB_SetPersistMode(uint8_t mode) { s_persistMode = mode; }

// Effective persistence mode for one sideways-RAM socket (per-socket override or the default).
static uint8_t bbcSktPersist(uint32_t skt)
{
    uint8_t p = s_swSocket[skt].persist;
    return (p == BBC_PERSIST_INHERIT) ? s_persistMode : p;
}

// FLASH NV layout (see FLASH_BBC_NV_* in flash_ram.h): sector 0 = meta, then 16 x 16K SWRAM.
#define BBC_NV_MAGIC  0x4E564242u                   // "BBNV"
typedef struct
{
    uint32_t magic;
    uint16_t swValid;                               // bit n = SWRAM slot n holds a saved image.
    uint8_t  pad[2];
    uint8_t  cmos[64];
} t_bbcNvMeta;
static uint32_t s_nvBasePos = 0;                    // this PARTITION's NV region (set in Init
                                                    // from t_FlashPartitionHeader.activeApp, so
                                                    // partition 1 and 2 personas never share).
#define BBC_NV_SWSLOT_POS(n)  (s_nvBasePos + FLASH_SECTOR_SIZE + ((uint32_t)(n) * BBC_SW_SIZE))
static uint8_t s_nvMetaBuf[FLASH_SECTOR_SIZE];      // staging sector for meta commits (Core 0
                                                    // reads it during the held flash write).

#define BBC_PERSIST_CMOS_FILE  "ram/BBC_CMOS.bin"
#define BBC_PERSIST_SWRAM_FMT  "ram/BBC_SWRAM_%02u.bin"
#define BBC_PERSIST_FLUSH_US   3000000u             // scheduled-write quiet time (us).
#define BBC_PERSIST_CMOS_ID    BBC_SW_SOCKETS       // requestId: 0-15 sockets, 16 = CMOS.

static struct
{
    uint8_t  pendingLoads;                          // outstanding MSG_LOAD_RAMFILE count.
    uint8_t  needReset;                             // a load changed content -> reboot the MOS once.
    uint8_t  resetIssued;
    uint8_t  cmosDirty;                             // set by bbcSysViaFunc on any CMOS commit.
    uint8_t  pollSocket;                            // round-robin cursor for socket checksums.
    uint32_t preSum[BBC_SW_SOCKETS + 1];            // checksums before the load was posted.
    uint32_t saveSum[BBC_SW_SOCKETS + 1];           // checksums as last posted for saving.
    uint32_t pendSum[BBC_SW_SOCKETS + 1];           // FLASH mode: last seen sum (quiet detect).
    uint16_t nvValid;                               // FLASH mode: mirror of the meta valid mask.
} s_persist;

static uint32_t bbcPersistSum(const uint8_t *p, uint32_t n)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < n; i++)
        sum = ((sum << 1) | (sum >> 31)) ^ p[i];
    return (sum);
}

static uint8_t *bbcSwRamSlot(t_M6502CPU *cpu, uint32_t skt)
{
    return (&cpu->_PSRAM->RAM[BBC_SW_POOL_BASE + skt * BBC_SW_SIZE]);
}

// Queue a load of one persisted image (socket 0-15 or the CMOS). Missing file = keep buffer.
static void bbcPersistLoad(t_M6502CPU *cpu, uint32_t id, uint8_t *buf, uint32_t size)
{
    t_CoreMsg msg = {.type = MSG_LOAD_RAMFILE, .context = &s_persist, .requestId = id};
    if (id == BBC_PERSIST_CMOS_ID)
        strncpy(msg.fileOp.filename, BBC_PERSIST_CMOS_FILE, MAX_IC_FILENAME_LEN - 1);
    else
        snprintf(msg.fileOp.filename, MAX_IC_FILENAME_LEN, BBC_PERSIST_SWRAM_FMT, (unsigned) id);
    msg.fileOp.buffer = buf;
    msg.fileOp.size   = size;
    s_persist.preSum[id]  = bbcPersistSum(buf, size);
    s_persist.saveSum[id] = s_persist.preSum[id];
    if (queue_try_add(&cpu->requestQueue, &msg))
        s_persist.pendingLoads++;
}

// Queue a coalesced save of one image. Core 0 copies the buffer at dequeue time and flushes
// after BBC_PERSIST_FLUSH_US of quiet; a change on the next poll simply re-posts.
static void bbcPersistSave(t_M6502CPU *cpu, uint32_t id, uint8_t *buf, uint32_t size)
{
    t_CoreMsg msg = {.type = MSG_WRITE_FILE_SCHEDULED, .context = &s_persist, .requestId = id};
    if (id == BBC_PERSIST_CMOS_ID)
        strncpy(msg.fileOp.filename, BBC_PERSIST_CMOS_FILE, MAX_IC_FILENAME_LEN - 1);
    else
        snprintf(msg.fileOp.filename, MAX_IC_FILENAME_LEN, BBC_PERSIST_SWRAM_FMT, (unsigned) id);
    msg.fileOp.buffer  = buf;
    msg.fileOp.size    = size;
    msg.fileOp.timeout = BBC_PERSIST_FLUSH_US;
    queue_try_add(&cpu->requestQueue, &msg);
}

//---------------------------------------------------------------------------------------------------
// VIRTUAL CMOS/RTC (Master mode). The Master's HD146818 hangs off the SYSTEM VIA, not the
// address bus: PB6 = chip enable, PB7 = address strobe (the register number is latched from
// port A on the AS falling edge), IC32 latch bit 1 = read select, bit 2 = data strobe, data
// over port A (the slow data bus). A Model B host has no RTC there, so MOS 3.x reads garbage
// *CONFIGURE values - the observed TERMINAL-as-language boot. This tap virtualises it: every
// $FE40-$FE4F access still runs on the REAL bus (the VIA is the keyboard - bus stays vanilla);
// the tap only mirrors ORB/IC32/port-A state and, when the read sequence is active, returns
// the virtual CMOS byte in place of the physical (floating) data. Writes update the virtual
// CMOS too, so *CONFIGURE works - values last until power-off (no battery, by definition).
//
// Layout: regs 0-9 clock, 10-13 control (A/B/C/D), 14-63 the 50 CMOS RAM bytes. Defaults are
// the BeebEm-compatible factory set: byte 5 = $C9 (LANG 12 = BASIC in the high nibble, FILE 9
// in the low), bytes 6/7 = ROM-inserted flags (all in), byte 10 = MODE 7, etc. Reg B = $06
// (binary data, 24h), reg D = $80 (VRT: "battery good" - MOS treats CMOS as invalid without it).
//---------------------------------------------------------------------------------------------------
//
// REAL MASTER HOST (Oct 23 2026, "cmos": "virtual"): the same tap over the Master's own System
// VIA replaces its HD146818 - the usual dead-battery fix. The real chip still sees every access
// (the bus is untouched: it is written alongside, and its answers are read and discarded), so a
// good battery stays in step and a dead one no longer matters. On the first boot without a saved
// image the tap LEARNS: every CMOS RAM byte the MOS reads comes from the real chip and is kept,
// so the machine's *CONFIGURE carries over (the rest of the 50 bytes are learned as they are
// read - *STATUS reads them all - and anything never read keeps the factory default). A dead
// battery learns garbage: hold R at power-on as on any Master and the MOS writes the factory
// set through the tap.
//
// CLOCK: regs 0-9 are generated, not stored - a base (local epoch seconds at an RP2350
// time_us_64 stamp) plus the elapsed time. The base comes from the ESP32's clock (browser-set or
// gateway SNTP; asked on Core 0 once the link is up, then every 15 min), or from the MOS when it
// sets the time (*TIME=: SET in reg B falls after the registers were written - that base then
// holds until the next boot), or, until either, from whatever the registers held (the saved
// image or the defaults). Data mode (reg B bit 2 binary/BCD, bit 1 24/12 h) is honoured on the
// way out. Reg A's UIP is never set, reg C reads 0 (the IRQ pin is not wired on the Master),
// reg D reads VRT.
//---------------------------------------------------------------------------------------------------
#define BBC_CMOS_HOST       0           // "cmos": "host" - the machine's own chip.
#define BBC_CMOS_VIRTUAL    1           // "cmos": "virtual" - the tap, persisted, network clock.
#define BBC_CMOS_AUTO       0xFF        // unset: virtual on a Model B in Master mode, host on a real Master.
#define BBC_RTC_SRC_NONE    0           // free-running from the registers (defaults / saved image).
#define BBC_RTC_SRC_ESP32   1           // the ESP32's clock.
#define BBC_RTC_SRC_HOST    2           // set by the MOS (*TIME=) - kept until the next boot.
#define BBC_RTC_SYNC_MS     900000u     // re-sync period once the ESP32 clock is known.
#define BBC_RTC_RETRY_MS    30000u      // retry while the ESP32 has no clock yet.
#define BBC_CMOS_LOAD_FILL  0xA5        // staging-buffer sentinel: still all this after the load = no file.

static uint8_t s_cmos[64];
static uint8_t s_cmosLoad[64];      // SD restore lands here (Core 0 writes it) - merged by the poll.
static uint8_t s_viaOrb  = 0;       // last ORB value (PB6=CE, PB7=AS).
static uint8_t s_viaOra  = 0;       // last port-A value written (address/data candidate).
static uint8_t s_viaIc32 = 0;       // addressable latch mirror (b1=read, b2=DS).
static uint8_t s_cmosAddr = 0;      // latched register number.
static uint8_t s_cmosCfg     = BBC_CMOS_AUTO;
static uint8_t s_cmosVirtual = 0;   // resolved in Init: the tap is installed.
static uint8_t s_cmosLearn   = 0;   // real Master, no saved image: RAM bytes come from the chip as read.
static uint64_t s_cmosLearned = 0;  // bit n = CMOS byte n (reg 14 + n) learned or written this session.
static uint32_t s_cmosLearnCount = 0;
static struct
{
    uint32_t baseEpoch;             // local time, seconds since 1970, current at baseUs.
    uint64_t baseUs;
    uint32_t curEpoch;              // the second the registers show.
    uint64_t nextTickUs;            // when curEpoch moves on (one 64-bit divide per second at most).
    uint8_t  src;
    volatile uint8_t pendFlag;      // Core 0 -> Core 1: a fresh reading waits in pend*.
    uint8_t  pendSrc;               // BBC_RTC_SRC_ESP32 (the sync) or BBC_RTC_SRC_HOST (the web page set it).
    uint8_t  pendForce;             // web page "sync now": the ESP32 reading applies even after a host set.
    uint32_t pendEpoch;
    uint64_t pendUs;
    uint32_t nextSyncMs;
    uint32_t syncs, fails;
    uint8_t  evSync, evNoClock, evSet, evLearn;
} s_rtc;

void    BBCModelB_SetCmosMode(uint8_t mode) { s_cmosCfg = mode; }
uint8_t BBCModelB_CmosVirtual(void)         { return (s_cmosVirtual); }
void    BBCModelB_WebCmosInfo(int32_t *mode, int32_t *clockSrc, uint32_t *epoch, int32_t *learned, uint8_t *regs64);   // (tail: the web GUI page's INF hook)

static inline uint8_t  bbcBcd(uint32_t v)       { return ((uint8_t) (((v / 10u) << 4) | (v % 10u))); }
static inline uint32_t bbcFromBcd(uint8_t v)    { return ((uint32_t) (v >> 4) * 10u + (v & 0x0Fu)); }

// Civil date from local epoch seconds (Hinnant's civil_from_days). wd: 1 = Sunday (the chip's).
typedef struct { uint32_t y, m, d, hh, mi, ss, wd; } t_bbcCivil;
static void __not_in_flash_func(bbcCivil)(uint32_t epoch, t_bbcCivil *c)
{
    uint32_t days = epoch / 86400u, secs = epoch % 86400u;
    uint32_t z = days + 719468u, era = z / 146097u, doe = z - era * 146097u;
    uint32_t yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    uint32_t y = yoe + era * 400u, doy = doe - (365u * yoe + yoe / 4u - yoe / 100u), mp = (5u * doy + 2u) / 153u;
    c->d  = doy - (153u * mp + 2u) / 5u + 1u;
    c->m  = (mp < 10u) ? mp + 3u : mp - 9u;
    c->y  = y + ((c->m <= 2u) ? 1u : 0u);
    c->hh = secs / 3600u; c->mi = (secs / 60u) % 60u; c->ss = secs % 60u;
    c->wd = (days + 4u) % 7u + 1u;                       // 1970-01-01 was a Thursday.
}

static void bbcRtcFormat(uint32_t epoch, char *buf, size_t len)
{
    static const char *dow[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    t_bbcCivil c; bbcCivil(epoch, &c);
    snprintf(buf, len, "%s %02lu/%02lu/%04lu %02lu:%02lu:%02lu", dow[(c.wd - 1u) % 7u],
             (unsigned long) c.d, (unsigned long) c.m, (unsigned long) c.y, (unsigned long) c.hh, (unsigned long) c.mi, (unsigned long) c.ss);
}

// Regs 0-9 from an epoch, in the chip's current data mode.
static void __not_in_flash_func(bbcRtcRegsFromEpoch)(uint32_t epoch)
{
    t_bbcCivil c; bbcCivil(epoch, &c);
    uint8_t regB = s_cmos[11], pm = 0;
    uint32_t hh = c.hh;
    if (!(regB & 0x02))                                  // 12-hour mode: 12,1..11 with bit 7 = PM.
    {
        pm = (hh >= 12u) ? 0x80u : 0u;
        hh %= 12u; if (hh == 0u) hh = 12u;
    }
    if (regB & 0x04)                                     // binary.
    {
        s_cmos[0] = (uint8_t) c.ss; s_cmos[2] = (uint8_t) c.mi; s_cmos[4] = (uint8_t) (hh | pm);
        s_cmos[6] = (uint8_t) c.wd; s_cmos[7] = (uint8_t) c.d;  s_cmos[8] = (uint8_t) c.m; s_cmos[9] = (uint8_t) (c.y % 100u);
    }
    else                                                 // BCD.
    {
        s_cmos[0] = bbcBcd(c.ss); s_cmos[2] = bbcBcd(c.mi); s_cmos[4] = (uint8_t) (bbcBcd(hh) | pm);
        s_cmos[6] = bbcBcd(c.wd); s_cmos[7] = bbcBcd(c.d);  s_cmos[8] = bbcBcd(c.m); s_cmos[9] = bbcBcd(c.y % 100u);
    }
}

// Local epoch seconds from regs 0-9 (the MOS wrote them). Two-digit year: 80-99 = 19xx, else 20xx.
// 0 = not a date (the clock keeps its old base).
static uint32_t bbcRtcEpochFromRegs(void)
{
    uint8_t regB = s_cmos[11], hr = s_cmos[4];
    uint32_t ss, mi, hh, dd, mm, yy;
    if (regB & 0x04) { ss = s_cmos[0]; mi = s_cmos[2]; hh = hr & 0x7Fu; dd = s_cmos[7]; mm = s_cmos[8]; yy = s_cmos[9]; }
    else { ss = bbcFromBcd(s_cmos[0]); mi = bbcFromBcd(s_cmos[2]); hh = bbcFromBcd(hr & 0x7Fu); dd = bbcFromBcd(s_cmos[7]); mm = bbcFromBcd(s_cmos[8]); yy = bbcFromBcd(s_cmos[9]); }
    if (!(regB & 0x02)) { hh %= 12u; if (hr & 0x80u) hh += 12u; }
    if (ss > 59u || mi > 59u || hh > 23u || dd < 1u || dd > 31u || mm < 1u || mm > 12u || yy > 99u)
        return (0);
    uint32_t y = ((yy >= 80u) ? 1900u : 2000u) + yy;
    y -= (mm <= 2u) ? 1u : 0u;
    uint32_t era = y / 400u, yoe = y - era * 400u;
    uint32_t doy = (153u * (mm > 2u ? mm - 3u : mm + 9u) + 2u) / 5u + dd - 1u;
    uint32_t doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    uint32_t days = era * 146097u + doe - 719468u;
    return (days * 86400u + hh * 3600u + mi * 60u + ss);
}

// A new base: epoch was current at atUs. Core 1 only (the handler and the poll share the core).
static void bbcRtcSetBase(uint32_t epoch, uint64_t atUs, uint8_t src)
{
    s_rtc.baseEpoch  = epoch;
    s_rtc.baseUs     = atUs;
    s_rtc.curEpoch   = epoch;
    s_rtc.nextTickUs = atUs;                             // the next read re-renders the registers.
    s_rtc.src        = src;
}

// Bring regs 0-9 up to the current second (called before a clock register is read).
static void __not_in_flash_func(bbcRtcRefresh)(void)
{
    uint64_t now = time_us_64();
    if (now < s_rtc.nextTickUs)
        return;
    uint32_t cur = s_rtc.baseEpoch + (uint32_t) ((now - s_rtc.baseUs) / 1000000ull);
    s_rtc.curEpoch   = cur;
    s_rtc.nextTickUs = s_rtc.baseUs + (uint64_t) (cur - s_rtc.baseEpoch + 1u) * 1000000ull;
    if (!(s_cmos[11] & 0x80))                            // not while the MOS holds SET (it is writing them).
        bbcRtcRegsFromEpoch(cur);
}

static uint8_t __not_in_flash_func(bbcCmosRead)(uint8_t addr, uint8_t phys)
{
    if (addr <= 9)
        bbcRtcRefresh();
    else if (addr == 12)
        return (0);                                      // reg C: no interrupt sources.
    else if (addr == 13)
        return (0x80);                                   // reg D: VRT - battery/content valid.
    else if (addr >= 14 && s_cmosLearn && !(s_cmosLearned & (1ull << (addr - 14u))))
    {
        s_cmosLearned |= 1ull << (addr - 14u);           // first sight of this byte: the real chip's.
        s_cmosLearnCount++;
        if (s_cmos[addr] != phys) { s_cmos[addr] = phys; s_persist.cmosDirty = 1; }
    }
    return (s_cmos[addr]);
}

static void __not_in_flash_func(bbcCmosWrite)(uint8_t addr, uint8_t data)
{
    if (addr == 12 || addr == 13)
        return;                                          // read-only.
    if (addr == 10)
        data &= 0x7F;                                    // UIP is not writable.
    if (addr == 11)
    {
        uint8_t old = s_cmos[11];
        if (!(old & 0x80) && (data & 0x80))
            bbcRtcRefresh();                             // SET rising: the MOS edits the current values.
        s_cmos[11] = data;
        if ((old & 0x80) && !(data & 0x80))              // SET falling: a new time has been written.
        {
            uint32_t e = bbcRtcEpochFromRegs();
            if (e) { bbcRtcSetBase(e, time_us_64(), BBC_RTC_SRC_HOST); s_rtc.evSet = 1; }
        }
        else if (!(data & 0x80) && ((old ^ data) & 0x06))
            bbcRtcRegsFromEpoch(s_rtc.curEpoch);         // data mode changed: re-render.
    }
    else
    {
        s_cmos[addr] = data;
        if (addr >= 14)
            s_cmosLearned |= 1ull << (addr - 14u);       // the MOS's own value: nothing to learn.
    }
    s_persist.cmosDirty = 1;
}

static void bbcCmosDefaults(void)
{
    memset(s_cmos, 0, sizeof(s_cmos));
    // Clock: a plausible static moment (binary mode) until a base exists - MOS only needs it
    // self-consistent. The RTC base is (re)derived from these by the caller.
    s_cmos[2] = 12;                              // hours
    s_cmos[6] = 1; s_cmos[7] = 1; s_cmos[8] = 1; // day/date/month
    s_cmos[9] = 26;                              // year
    s_cmos[10] = 0x20;                           // reg A: oscillator on, UIP clear.
    s_cmos[11] = 0x06;                           // reg B: binary data mode, 24h.
    s_cmos[13] = 0x80;                           // reg D: VRT - battery/content valid.
    static const uint8_t factory[] = {           // CMOS bytes 0.. (reg 14..):
        0x00, 0x00, 0x00, 0x00, 0x00,            // 0-4  Econet
        0xCD,                                    // 5    LANG 12 (BASIC) | FILE 13 (the host's
                                                 //      own filing ROM lives in physical socket
                                                 //      13 on this board layout - MMFS here)
        0xFF, 0xFF,                              // 6-7  ROM inserted flags (all in)
        0x32, 0x00,                              // 8-9  Edit/telecom
        0x07,                                    // 10   MODE 7
        0xC1,                                    // 11   flags (caps, etc.)
        0x1E, 0x05,                              // 12-13 keyboard delay/repeat
        0x00, 0x59, 0xA2                         // 14-16 printer/baud/misc flags
    };
    static const uint8_t factoryMaster[] = {     // a real Master 128's factory set (R power-on):
        0x01, 0xFE, 0x00, 0xEA, 0x00,            // 0-4  station 1, FS 254.0, PS 235.0
        0xC9,                                    // 5    LANG 12 (BASIC) | FILE 9 (DFS)
        0xFF, 0xFE,                              // 6-7  ROM inserted flags (all but 8)
        0x32, 0x00,                              // 8-9  Edit mode K
        0x07,                                    // 10   MODE 7, *TV 0,0
        0xC0,                                    // 11   floppy speed, FLOPPY, NODIR, CAPS
        0x1E, 0x08,                              // 12-13 keyboard delay 30 / repeat 8
        0x00, 0x31, 0xA2                         // 14-16 printer ignore 0; parallel, 1200 baud,
                                                 //      TUBE; 8N1, NOBOOT, SCROLL, LOUD
    };
    if (s_hostMaster)
        memcpy(&s_cmos[14], factoryMaster, sizeof(factoryMaster));
    else
        memcpy(&s_cmos[14], factory, sizeof(factory));
}

// Passthrough tap on the System VIA block. Every access reaches the physical VIA exactly as
// before (reads AND writes); only the DATA of a port-A read inside an active CMOS read
// sequence is replaced.
static uint8_t *__not_in_flash_func(bbcSysViaFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t reg = (uint8_t) (addr & 0x0F);

    if (read)
    {
        uint8_t phys = M6502CPU_readPhysicalMem(cpu, addr);
        if ((reg == 0x01 || reg == 0x0F) &&
            (s_viaOrb & 0x40) && (s_viaIc32 & 0x04) && (s_viaIc32 & 0x02))
            return ((uint8_t *)(uintptr_t) bbcCmosRead(s_cmosAddr, phys));   // CE + DS + read.
        return ((uint8_t *)(uintptr_t) phys);
    }

    M6502CPU_writePhysicalMem(cpu, addr, data);
    switch (reg)
    {
    case 0x00:                                   // ORB: IC32 latch + CE/AS pins.
    {
        uint8_t oldOrb  = s_viaOrb;
        uint8_t oldIc32 = s_viaIc32;
        s_viaOrb = data;
        if (data & 0x08)
            s_viaIc32 |= (uint8_t) (1u << (data & 7u));
        else
            s_viaIc32 &= (uint8_t) ~(1u << (data & 7u));
        // AS falling edge with CE high latches the register number from port A.
        if ((oldOrb & 0x80) && !(data & 0x80) && (data & 0x40))
            s_cmosAddr = (uint8_t) (s_viaOra & 0x3F);
        // DS rising edge in write mode commits the port-A byte.
        if (!(oldIc32 & 0x04) && (s_viaIc32 & 0x04) &&
            (s_viaOrb & 0x40) && !(s_viaIc32 & 0x02))
            bbcCmosWrite(s_cmosAddr, s_viaOra);
        break;
    }
    case 0x01:
    case 0x0F:                                   // ORA: the slow data bus.
        s_viaOra = data;
        if ((s_viaOrb & 0x40) && (s_viaIc32 & 0x04) && !(s_viaIc32 & 0x02))
            bbcCmosWrite(s_cmosAddr, data);      // write while DS already active.
        break;
    default:
        break;
    }
    return (NULL);
}

//---------------------------------------------------------------------------------------------------
// ACCCON.TST (bit 6) - the Master's ROM-over-I/O test map. While set, READS (including instruction
// fetches) of $FC00-$FEFF return the OS ROM's top bytes instead of FRED/JIM/SHEILA; WRITES behave
// exactly as normal (hardware passthrough, ROMSEL hook, ACCCON, the CMOS tap). MOS 3.26/3.50 boot
// THROUGH this: reset sets TST|X|Y in ACCCON and executes 'JMP $FC00' - the hidden reset
// continuation at the top of the OS image (it sizes RAM, clears main memory, then clears TST).
// Without this the jump landed on the open Model B bus: BRK at ~590 cycles, recursive error
// dispatch, dead machine - the 2026-09-27 'only variant_1 boots' saga.
//---------------------------------------------------------------------------------------------------
static uint8_t *__not_in_flash_func(bbcTstFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return ((uint8_t *)(uintptr_t) cpu->_PSRAM->RAM[BBC_OS_SLOT + (addr - 0xC000)]);
    if (!s_hostMaster && addr >= 0xFE34 && addr <= 0xFE37)   // emulated ACCCON (Model B host only):
        return (bbcAccConFunc(cpu, false, addr, data));       // the TST clear itself lands here.
    if (s_cmosVirtual && addr >= 0xFE40 && addr <= 0xFE4F)
        return (bbcSysViaFunc(cpu, false, addr, data));       // keep the CMOS tap mirror coherent.
    M6502CPU_writePhysicalMem(cpu, addr, data);           // hardware + ROMSEL hook + barriers (+ the host's ACCCON via the snoop).
    return (NULL);
}

static uint32_t s_tstToggles = 0;      // MOS 3.x flips TST routinely (hidden-region tables).

static void bbcMapTst(t_M6502CPU *cpu, uint8_t on)
{
    if (on && s_osSocket.enable)
    {
        // $FC00-$FDFF: promote the physical block to a per-byte PTR block of TST FUNCs;
        // $FE00-$FEFF: retarget the existing per-byte entries. $FF00-$FFFF stays OS ROM.
        cpu->_SRAM.membankPtr[0xFC00 / MEMORY_BLOCK_SIZE] = (MEMBANK_TYPE_PTR << 24) | 0xFC00;
        for (uint32_t a = 0xFC00; a <= 0xFEFF; a++)
        {
            cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | (a & ~(uint32_t)(MEMORY_BLOCK_SIZE - 1));
            M6502_SET_MEMIO(cpu, a, bbcTstFunc);
        }
        if (++s_tstToggles <= 2)
            debugf("BBC Master: ACCCON.TST set - $FC00-$FEFF reads mapped to the OS ROM (the MOS uses this routinely; further toggles logged only in 'bbc')\n");
    }
    else if (!on)
    {
        // Deterministic rebuild of the normal map (mirrors the OS-socket init exactly).
        cpu->_SRAM.membankPtr[0xFC00 / MEMORY_BLOCK_SIZE] = (MEMBANK_TYPE_PHYSICAL << 24) | 0xFC00;
        for (uint32_t a = 0xFE00; a <= 0xFEFF; a++)
            cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_PHYSICAL << 24) | a;
        if (!s_hostMaster)                 // the host's own ACCCON on a real Master.
            for (uint32_t a = 0xFE34; a <= 0xFE37; a++)
            {
                cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
                M6502_SET_MEMIO(cpu, a, bbcAccConFunc);
            }
        if (s_cmosVirtual)                 // the System VIA tap (virtual CMOS/RTC).
            for (uint32_t a = 0xFE40; a <= 0xFE4F; a++)
            {
                cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
                M6502_SET_MEMIO(cpu, a, bbcSysViaFunc);
            }
        BBCCMT_Remap(cpu);                 // cassette ACIA/SERPROC entries live in this window...
        BBCRS423_Remap(cpu);               // ...with the RS423 model layered over them.
        BBCMMC_Remap(cpu);                 // and the User VIA overlay of the virtual MMFS card...
        BBCPrinter_Remap(cpu);             // ...with the printer's port A layered over it.
        BBCFDC_Remap(cpu);                 // and the 8271 window.
        BBCNet_Remap(cpu);                 // and the ADLC / station-ID windows.
        BBCSCSI_Remap(cpu);                // and the SCSI host adapter in FRED.
        BBCJim_Remap(cpu);                 // and the JIM paged RAM.
        BBCTeletext_Remap(cpu);            // and the teletext adapter in FRED.
        if (s_tstToggles <= 2)
            debugf("BBC Master: ACCCON.TST cleared - I/O window restored\n");
    }
    g_qBufLen = 0;                     // stream barrier: the region's meaning just changed.
}

#ifndef BUILD_SIM
// FLASH commits: post MSG_WRITE_NVRAM; Core 0 holds Core 1 (RAM park) and programs the sectors.
static void bbcNvCommitMeta(t_M6502CPU *cpu)
{
    t_bbcNvMeta *meta = (t_bbcNvMeta *) s_nvMetaBuf;
    memset(s_nvMetaBuf, 0xFF, sizeof(s_nvMetaBuf));
    meta->magic   = BBC_NV_MAGIC;
    meta->swValid = s_persist.nvValid;
    memcpy(meta->cmos, s_cmos, sizeof(s_cmos));
    t_CoreMsg msg = {.type = MSG_WRITE_NVRAM, .context = &s_persist, .requestId = BBC_PERSIST_CMOS_ID};
    msg.sectorOp.offset = s_nvBasePos;
    msg.sectorOp.size   = FLASH_SECTOR_SIZE;
    msg.sectorOp.buffer = s_nvMetaBuf;
    queue_try_add(&cpu->requestQueue, &msg);
}

static void bbcNvCommitSwRam(t_M6502CPU *cpu, uint32_t skt)
{
    t_CoreMsg msg = {.type = MSG_WRITE_NVRAM, .context = &s_persist, .requestId = skt};
    msg.sectorOp.offset = BBC_NV_SWSLOT_POS(skt);
    msg.sectorOp.size   = BBC_SW_SIZE;
    msg.sectorOp.buffer = bbcSwRamSlot(cpu, skt);
    queue_try_add(&cpu->requestQueue, &msg);
    if (!(s_persist.nvValid & (1u << skt)))
    {
        s_persist.nvValid |= (uint16_t) (1u << skt);
        bbcNvCommitMeta(cpu);                       // record the newly-valid slot.
    }
}
#endif

// Driver poll (Core 1, ~250ms): drain our load responses, then change-detect for saving.
// OS-slot integrity watchdog. Armed after the OS image loads; each poll checksums the live slot
// against the reference copy and reports the corrupt span the moment it appears, then re-arms so
// successive hits show whether the writer strikes once (init-time) or continuously (runtime).
static uint8_t  s_osWatch = 0;
static uint32_t s_osHits  = 0;

static void bbcOsCheck(t_M6502CPU *cpu, uint8_t verbose)
{
    if (!s_osWatch)
        return;
    // MAP WATCH: after init the $E000-$FBFF blocks must point at the OS slot FOREVER - HAZEL
    // pages only $C000-$DFFF, PageWrite only $8000-$BFFF, LYNNE only $3000-$7FFF. Any deviation
    // is a stray writer trashing the map (the 2026-09-27 no-boot: slot+flash intact, dm v junk).
    // Log the garbage value (it fingerprints the writer), repair the entry, keep counting.
    uint8_t mapHit = 0;
    for (uint32_t blk = 0xE000 / MEMORY_BLOCK_SIZE; blk < 0xFC00 / MEMORY_BLOCK_SIZE; blk++)
    {
        uint32_t want = (MEMBANK_TYPE_ROM << 24) | (BBC_OS_SLOT + (blk * MEMORY_BLOCK_SIZE - 0xC000));
        uint32_t have = cpu->_SRAM.membankPtr[blk];
        if (have != want)
        {
            s_osHits++;
            debugf("BBC MAP CLOBBERED (event %lu): membankPtr[$%02lX] ($%04lX-) = %08lX, expected %08lX - repaired\n",
                   (unsigned long) s_osHits, (unsigned long) blk,
                   (unsigned long) (blk * MEMORY_BLOCK_SIZE), (unsigned long) have,
                   (unsigned long) want);
            cpu->_SRAM.membankPtr[blk] = want;
            mapHit = 1;
        }
    }
    if (verbose && !mapHit)
        debugf("BBC oscheck: $E000-$FBFF map INTACT\n");
    uint8_t *slot = &cpu->_PSRAM->RAM[BBC_OS_SLOT];
    uint8_t *ref  = &cpu->_PSRAM->RAM[BBC_OSREF_SLOT];
    if (memcmp(slot, ref, BBC_SW_SIZE) == 0)
    {
        if (verbose)
            debugf("BBC oscheck: OS slot INTACT (%lu corruption event%s so far)\n",
                   (unsigned long) s_osHits, s_osHits == 1 ? "" : "s");
        return;
    }
    uint32_t first = 0, last = BBC_SW_SIZE - 1;
    while (slot[first] == ref[first]) first++;
    while (slot[last]  == ref[last])  last--;
    s_osHits++;
    debugf("BBC OS SLOT CORRUPTED (event %lu): +$%04lX..+$%04lX ($%04lX..$%04lX in OS space)\n",
           (unsigned long) s_osHits, (unsigned long) first, (unsigned long) last,
           (unsigned long) (0xC000 + first), (unsigned long) (0xC000 + last));
    debugf("  slot: ");
    for (uint32_t i = 0; i < 16 && first + i < BBC_SW_SIZE; i++)
        debugf("%02X ", slot[first + i]);
    debugf("\n  ref : ");
    for (uint32_t i = 0; i < 16 && first + i < BBC_SW_SIZE; i++)
        debugf("%02X ", ref[first + i]);
    debugf("\n");
    memcpy(ref, slot, BBC_SW_SIZE);      // re-arm on the new content: next hit = next writer strike.
}

// Host reset follow-through for the virtual devices on the /RES line.
// Steered shadow windows (Master host) - defined with BBCMaster_Tuning below.
static uint8_t s_steerMask = 3;      // bit 0: $3000-$7FFF (LYNNE/main), bit 1: $C000-$DFFF (HAZEL/MOS).
static uint8_t s_accKnown  = 0;      // ACCCON has been observed since the last reset (see bbcSteerArm).
static void bbcSteerArm(void);
static void bbcHostResetAccCon(void);

// INF: the printer's mode (1 virtual, 2 real) and jobs spooled since boot (the web GUI's Printer menu).
static int32_t bbcPrnInfo(int32_t *jobs)
{
    *jobs = (int32_t) BBCPrinter_Jobs();
    return (BBCPrinter_Real() ? 2 : 1);
}

// INF: RAM discs mounted across the floppy and Winchester drivers (the web GUI's "Save RAM discs").
static int32_t bbcRamDiscCount(void)
{
    return ((int32_t) BBCFDC_RamCount() + (int32_t) BBCSCSI_RamCount());
}

static void bbcHostReset(t_M6502CPU *cpu)
{
    if (s_hostMaster)
        bbcHostResetAccCon();                     // BREAK clears ACCCON: the steered windows go unknown.
    BBCFDC_HostReset(cpu);
    BBCNet_HostReset(cpu);
    BBCSCSI_HostReset(cpu);
    BBCJim_HostReset(cpu);
    BBCPrinter_HostReset(cpu);
    BBCRS423_HostReset(cpu);
    BBCTeletext_HostReset(cpu);
}

// Composite sub-millisecond tick for the persona's virtual interfaces (one hook, several users).
static void __not_in_flash_func(bbcFastTick)(t_M6502CPU *cpu)
{
    BBCCMT_FastTick(cpu);
    BBCMMC_FastTick(cpu);
    BBCFDC_FastTick(cpu);
    BBCNet_FastTick(cpu);
    BBCSCSI_FastTick(cpu);
    BBCPrinter_FastTick(cpu);
    BBCRS423_FastTick(cpu);
    BBCTeletext_FastTick(cpu);
}

// Core 0 main-loop service for the persona's devices with a Core 0 side (sockets, SD writes): the
// Econet UDP engine, the printer spooler and its forward, the JIM init image, the RS423 TCP transport.
// Core 0: the ESP32's clock for the virtual RTC - once the link is up, retried every 30 s until
// the ESP32 has a synced clock, then every 15 min. The reading is handed to Core 1 (pend*): the
// poll applies it, so the handler never races a half-written base.
extern volatile uint8_t g_servicesReady;                 // M6502CPU.c: the ESP32/SD link is up.
static void bbcCmosCore0Service(void)
{
    if (!s_cmosVirtual || !g_servicesReady || s_rtc.pendFlag)
        return;
    uint32_t nowMs = to_ms_since_boot(get_absolute_time());
    if (nowMs < s_rtc.nextSyncMs)
        return;
    uint64_t epoch = 0; bool synced = false;
    if (ESP_getTime(&epoch, &synced) && synced && epoch > 1600000000ull)
    {
        s_rtc.pendEpoch = (uint32_t) epoch;
        s_rtc.pendUs    = time_us_64();
        s_rtc.pendSrc   = BBC_RTC_SRC_ESP32;
        s_rtc.pendFlag  = 1;
        s_rtc.nextSyncMs = nowMs + BBC_RTC_SYNC_MS;
    }
    else
    {
        s_rtc.nextSyncMs = nowMs + BBC_RTC_RETRY_MS;
        if (++s_rtc.fails == 4)
            s_rtc.evNoClock = 1;                         // ~2 min without one: say so once.
    }
}

static void bbcCore0Service(void)
{
    bbcCmosCore0Service();
    if (BBCNet_Enabled())     BBCNet_Core0Service();
    if (BBCCMT_Enabled())     BBCCMT_Core0Service();
    if (BBCPrinter_Enabled()) BBCPrinter_Core0Service();
    if (BBCJim_Enabled())     BBCJim_Core0Service();
    if (BBCRS423_Enabled())   BBCRS423_Core0Service();
    if (BBCTeletext_Enabled()) BBCTeletext_Core0Service();
}

uint8_t BBCModelB_Poll(t_M6502CPU *cpu)
{
    bbcOsCheck(cpu, 0);
    BBCCMT_Poll(cpu);
    BBCMMC_Poll(cpu);
    BBCFDC_Poll(cpu);
    BBCNet_Poll(cpu);
    BBCSCSI_Poll(cpu);
    BBCJim_Poll(cpu);
    BBCPrinter_Poll(cpu);
    BBCRS423_Poll(cpu);
    BBCTeletext_Poll(cpu);
    // Virtual RTC: a fresh ESP32 reading (unless the MOS set the clock itself this session).
    if (s_rtc.pendFlag)
    {
        if (s_rtc.pendSrc == BBC_RTC_SRC_HOST)              // the web page set the clock: as *TIME= would.
        {
            bbcRtcSetBase(s_rtc.pendEpoch, s_rtc.pendUs, BBC_RTC_SRC_HOST);
            s_rtc.evSet = 1;
        }
        else if (s_rtc.src != BBC_RTC_SRC_HOST || s_rtc.pendForce)
        {
            bbcRtcSetBase(s_rtc.pendEpoch, s_rtc.pendUs, BBC_RTC_SRC_ESP32);
            if (s_rtc.syncs++ == 0 || s_rtc.pendForce) s_rtc.evSync = 1;
            s_rtc.pendForce = 0;
        }
        s_rtc.pendFlag = 0;
    }
    if (s_rtc.evSync || s_rtc.evSet || s_rtc.evNoClock || s_rtc.evLearn)
    {
        char when[32]; bbcRtcFormat(s_rtc.curEpoch, when, sizeof(when));
        if (s_rtc.evSync)    { s_rtc.evSync = 0;    debugf("BBC Master: CMOS clock set from the ESP32 - %s (re-synced every 15 min)\n", when); }
        if (s_rtc.evSet)     { s_rtc.evSet = 0;     debugf("BBC Master: CMOS clock set by the MOS - %s (kept until the next boot)\n", when); }
        if (s_rtc.evNoClock) { s_rtc.evNoClock = 0; debugf("BBC Master: the ESP32 has no clock yet (no browser visit or gateway SNTP) - the CMOS clock runs from %s\n", when); }
        if (s_rtc.evLearn)   { s_rtc.evLearn = 0;   debugf("BBC Master: no saved CMOS image - the host's own chip is copied as the MOS reads it (*STATUS reads it all)\n"); }
    }
    // Load responses: ours are matched by context; anything else is pushed back (house pattern).
    while (s_persist.pendingLoads)
    {
        t_CoreMsg rsp;
        if (!queue_try_remove(&cpu->responseQueue, &rsp))
            break;
        if (rsp.context != (void *) &s_persist)
        {
            queue_add_blocking(&cpu->responseQueue, &rsp);
            break;
        }
        if (rsp.type == MSG_LOAD_COMPLETE && rsp.requestId == BBC_PERSIST_CMOS_ID)
        {
            // The CMOS image landed in the staging buffer (the live copy may have been learning
            // from the host's chip meanwhile). Still the sentinel fill = no file yet: keep going
            // as we are. Otherwise the saved image is the truth: apply it, and reboot the MOS
            // once if it differs from what it booted on.
            bool missing = true;
            for (uint32_t i = 0; i < sizeof(s_cmosLoad) && missing; i++)
                if (s_cmosLoad[i] != BBC_CMOS_LOAD_FILL) missing = false;
            if (!missing)
            {
                if (BBCNet_Enabled())
                    BBCNet_CmosEconet(&s_cmosLoad[14]);   // the Econet station/fileserver come from the config, not the saved image.
                if (memcmp(s_cmosLoad, s_cmos, sizeof(s_cmos)) != 0)
                {
                    memcpy(s_cmos, s_cmosLoad, sizeof(s_cmos));
                    s_persist.needReset = 1;            // the MOS booted on stale content.
                    debugf("BBCModelB: persisted CMOS restored\n");
                }
                s_cmosLearn = 0;
                if (s_rtc.src == BBC_RTC_SRC_NONE)      // no better clock yet: continue from the image's.
                {
                    uint32_t e = bbcRtcEpochFromRegs();
                    bbcRtcSetBase(e ? e : s_rtc.curEpoch, time_us_64(), BBC_RTC_SRC_NONE);
                }
            }
            else if (s_cmosLearn)
                s_rtc.evLearn = 1;
            s_persist.saveSum[BBC_PERSIST_CMOS_ID] = bbcPersistSum(s_cmos, sizeof(s_cmos));
            if (s_persist.pendingLoads)
                s_persist.pendingLoads--;
        }
        else if (rsp.type == MSG_LOAD_COMPLETE)
        {
            uint32_t id   = rsp.requestId;
            uint8_t *buf  = bbcSwRamSlot(cpu, id);
            uint32_t size = BBC_SW_SIZE;
            uint32_t sum  = bbcPersistSum(buf, size);
            if (sum != s_persist.preSum[id])
            {
                s_persist.needReset = 1;            // the MOS booted on stale content.
                debugf("BBCModelB: persisted sideways RAM restored\n");
            }
            s_persist.saveSum[id] = sum;
            if (s_persist.pendingLoads)
                s_persist.pendingLoads--;
        }
    }
    if (!s_persist.pendingLoads && s_persist.needReset && !s_persist.resetIssued)
    {
        s_persist.resetIssued = 1;
        s_persist.needReset   = 0;
        cpu->forceReset = true;                     // one reboot: MOS re-reads CMOS + rescans ROMs.
        debugf("BBCModelB: persisted state loaded - rebooting the host once\n");
    }

    // CMOS save: dirty-flag driven (writes are rare - *CONFIGURE/TIME, and learned bytes).
    if (s_cmosVirtual && s_persist.cmosDirty)
    {
        s_persist.cmosDirty = 0;
        uint32_t sum = bbcPersistSum(s_cmos, sizeof(s_cmos));
        if (sum != s_persist.saveSum[BBC_PERSIST_CMOS_ID])
        {
            s_persist.saveSum[BBC_PERSIST_CMOS_ID] = sum;
            #ifndef BUILD_SIM
            if (s_persistMode == BBC_PERSIST_FLASH)
                bbcNvCommitMeta(cpu);
            else
            #endif
                bbcPersistSave(cpu, BBC_PERSIST_CMOS_ID, s_cmos, sizeof(s_cmos));
        }
    }

    // Sideways RAM: one socket per poll (16K checksum ~ tens of us), full rotation ~4s.
    if (s_swAny)
    {
        uint32_t skt = s_persist.pollSocket;
        s_persist.pollSocket = (uint8_t) ((skt + 1) & (BBC_SW_SOCKETS - 1));
        uint8_t sktMode = bbcSktPersist(skt);
        if (s_swSocket[skt].enable && s_swSocket[skt].ram && sktMode != BBC_PERSIST_OFF)
        {
            uint8_t *slot = bbcSwRamSlot(cpu, skt);
            uint32_t sum  = bbcPersistSum(slot, BBC_SW_SIZE);
            if (sum != s_persist.saveSum[skt])
            {
                #ifndef BUILD_SIM
                if (sktMode == BBC_PERSIST_FLASH)
                {
                    // A flash commit pauses the machine (~50ms/sector), so wait until the bank
                    // is QUIET: commit only when the content is unchanged since the last visit
                    // (~4s apart) - one commit per program load, not one per write burst.
                    if (sum == s_persist.pendSum[skt])
                    {
                        s_persist.saveSum[skt] = sum;
                        bbcNvCommitSwRam(cpu, skt);
                    }
                    else
                        s_persist.pendSum[skt] = sum;
                }
                else
                #endif
                {
                    s_persist.saveSum[skt] = sum;
                    bbcPersistSave(cpu, skt, slot, BBC_SW_SIZE);
                }
            }
        }
    }
    return (0);
}

void BBCModelB_SetOsSocket(const char *file)
{
    if (!file || !file[0])
        return;
    s_osSocket.enable  = 1;
    s_osSocket.ram     = 0;
    strncpy(s_osSocket.file, file, sizeof(s_osSocket.file) - 1);
    s_osSocket.file[sizeof(s_osSocket.file) - 1] = '\0';
}

void BBCModelB_SetSocket(uint8_t socket, uint8_t ram, const char *file, uint32_t fileofs, uint8_t persist)
{
    if (socket >= BBC_SW_SOCKETS)
        return;
    s_swSocket[socket].enable  = 1;
    s_swSocket[socket].ram     = ram;
    s_swSocket[socket].fileofs = fileofs;
    s_swSocket[socket].persist = persist;
    s_swSocket[socket].file[0] = '\0';
    if (!ram && file)
    {
        strncpy(s_swSocket[socket].file, file, sizeof(s_swSocket[socket].file) - 1);
        s_swSocket[socket].file[sizeof(s_swSocket[socket].file) - 1] = '\0';
    }
    s_swAny = 1;
}

// ROMSEL hook - called by the write path AT the paging-register write (the physical write still
// proceeds; see g_pageWriteHook). Remaps the sideways window's membank blocks to match the newly
// selected bank: an overridden socket points them into PSRAM (ROM or RAM type), anything else
// restores physical passthrough. Block-granular, 32 entries - a handful of SRAM writes.
// Master host: ACCCON is a real register on the bus; this observes the write (the page hook covers
// the whole $FE30-$FE3F window) for what the pico still owns - HAZEL under a pico-supplied MOS, the
// TST window, and the speed engine's shadow of the regions ACCCON remaps.
static void __not_in_flash_func(bbcAccConObserve)(t_M6502CPU *cpu, uint8_t data)
{
    extern volatile uint8_t g_fetchEcho, g_fetchEchoMode;
    uint8_t old = s_accCon;
    s_accCon = data;
    if (!s_accKnown)
    {
        s_accKnown = 1;                                 // first ACCCON since reset: arm the windows, empty,
        bbcSteerArm();                                  // in the state this write carries (below).
        old = 0;                                        // reset cleared it: every set bit is a change.
    }
    if (g_fetchEchoMode == 2)
        g_fetchEcho = (data & 0x02) ? 1u : 0u;          // E: the host steers VDU accesses by SYNC - pico-served fetches must show.
    if ((data & 0x02) && !(old & 0x02))
        g_mosExec = 0xFF;                               // E just rose: the next opcode echoes whatever region it is in.
    g_accXBit = (data & 0x04) ? 1u : 0u;
    g_accEBit = (data & 0x02) ? 1u : 0u;
    // $3000-$7FFF: LYNNE while X, or while E and the code runs in the MOS (g_mosExec, kept by the
    // opcode fetch under the echo flag). The shadow's steered window follows (valid bits parked and
    // restored - M6502CPU_steerWindow), so main-RAM code and data above $3000 stay served.
    M6502CPU_steerWindow(0, g_accXBit || (g_accEBit && g_mosExec == 1u));   // 0xFF = not yet tracked since E rose.
    if ((old ^ data) & 0x08)
    {
        bbcMapHazel(cpu);                               // the membank map of $C000-$DFFF changed...
        M6502CPU_romImageInvalidate(0xC000, 0xE000);    // ...so the engine's per-page cache of it must go.
    }
    M6502CPU_steerWindow(1, (data & 0x08) != 0);        // $C000-$DFFF: HAZEL while Y, else the MOS ROM.
    if ((old ^ data) & 0x40)
        bbcMapTst(cpu, (uint8_t) (data & 0x40));
    g_qBufLen = 0;
}

// Master host: ACCCON reaches us through the I/O write snoop (no page-window side effects).
static void __not_in_flash_func(bbcHostIoSnoop)(t_M6502CPU *cpu, uint16_t addr, uint8_t data)
{
    if ((addr & 0xFFFCu) == 0xFE34u)
        bbcAccConObserve(cpu, data);
}

void __not_in_flash_func(BBCModelB_PageWrite)(t_M6502CPU *cpu, uint16_t addr, uint8_t data)   // RAM: per write in the page window.
{
    if (s_hostMaster && addr >= 0xFE34u)
        return;                                                                    // only $FE30-$FE33 is ROMSEL here
    // Master mode: ROMSEL bit 7 = ANDY (4K RAM at $8000-$8FFF over the sideways bank), so the
    // dedupe must include it there.
    uint8_t bank = (uint8_t) (data & (s_masterMode ? 0x8F : 0x0F));
    if (bank == s_swCurBank)
        return;
    s_swCurBank = bank;
    bank &= 0x0F;
    // ALIAS MASK (Master mode): the Model B decodes ROMSEL with 2 bits, so each physical socket
    // answers at four banks (N, N+4, N+8, N+12) - *ROMS showed every host ROM four times. A real
    // Master shows each ROM once, so banks 0-11 without a virtual socket read as EMPTY (16K of
    // zeros: no ROM header, the MOS scan skips them). Banks 12-15 = the sockets' true homes.
    if (s_masterMode && s_aliasMaskEn && bank < 12 && !s_swSocket[bank].enable)
    {
        for (uint32_t blk = 0; blk < BBC_SW_SIZE / MEMORY_BLOCK_SIZE; blk++)
            cpu->_SRAM.membankPtr[(0x8000 / MEMORY_BLOCK_SIZE) + blk] =
                (MEMBANK_TYPE_ROM << 24) | (BBC_EMPTY_SLOT + blk * MEMORY_BLOCK_SIZE);
    }
    else if (s_swSocket[bank].enable)
    {
        uint32_t base = BBC_SW_POOL_BASE + ((uint32_t) bank * BBC_SW_SIZE);
        uint32_t type = s_swSocket[bank].ram ? MEMBANK_TYPE_RAM : MEMBANK_TYPE_ROM;
        for (uint32_t blk = 0; blk < BBC_SW_SIZE / MEMORY_BLOCK_SIZE; blk++)
            cpu->_SRAM.membankPtr[(0x8000 / MEMORY_BLOCK_SIZE) + blk] =
                (type << 24) | (base + blk * MEMORY_BLOCK_SIZE);
    }
    else
    {
        for (uint32_t blk = 0x8000 / MEMORY_BLOCK_SIZE; blk < 0xC000 / MEMORY_BLOCK_SIZE; blk++)
            cpu->_SRAM.membankPtr[blk] = (MEMBANK_TYPE_PHYSICAL << 24) | (blk * MEMORY_BLOCK_SIZE);
    }
    // ANDY overlays the low 4K of whatever the bank map above chose.
    if (s_masterMode && (data & 0x80))
        for (uint32_t blk = 0x8000 / MEMORY_BLOCK_SIZE; blk < 0x9000 / MEMORY_BLOCK_SIZE; blk++)
            cpu->_SRAM.membankPtr[blk] = s_hostMaster
                ? ((MEMBANK_TYPE_PHYSICAL << 24) | (blk * MEMORY_BLOCK_SIZE))                    // the host's ANDY
                : ((MEMBANK_TYPE_RAM << 24) | (BBC_ANDY_SLOT + (blk * MEMORY_BLOCK_SIZE - 0x8000)));
}

void BBCModelB_SetModelARam(t_M6502CPU *cpu, uint8_t enable)
{
    s_bbcModelARam = enable;
    if (!enable)
        return;
    if (BBCVirt_Enabled())
    {
        // VIRTUAL mode already holds all 32K in the pico; screen writes reach the Model A's 16K through
        // its partial decode at their Model B addresses - exactly where its video reads them.
        debugf("BBC Model B: Model A host - VIRTUAL mode already provides 32K (no separate overlay)\n");
        return;
    }
    // Overlay $4000-$7FFF with virtual RAM, identity-mapped into PSRAM. Driver parsing runs
    // AFTER the "memory" array is applied, so this deliberately wins over the map for these
    // blocks. Type RAM = every access served from PSRAM, no bus cycle at all.
    for (uint32_t blk = 0x4000 / MEMORY_BLOCK_SIZE; blk < 0x8000 / MEMORY_BLOCK_SIZE; blk++)
    {
        cpu->_SRAM.membankPtr[blk] = (MEMBANK_TYPE_RAM << 24) | (blk * MEMORY_BLOCK_SIZE);
    }
    debugf("BBC Model B: Model A host - 16K virtual RAM overlaid at $4000-$7FFF (32K total)\n");
}

void BBCModelB_Tuning(t_M6502CPU *cpu)
{
    (void) cpu;

    g_ioRegionLo   = 0xFC00;   // FRED/JIM/SHEILA: the engine never speculates into or across it.
    g_ioRegionHi   = 0xFF00;
    g_shadowWrLo   = 0x0000;   // main RAM: this CPU is the sole writer -> write-through shadow.
    g_shadowWrHi   = 0x8000;
    g_pageRegAddr  = 0xFE30;   // ROMSEL, partially decoded (hence the mask)...
    g_pageRegMask  = 0xFFF0;
    g_pageRegionLo = 0x8000;   // ...banks the sideways ROM window.
    g_pageRegionHi = 0xC000;
    g_burstSpec    = 3;        // 3 (Oct 2026 board A/B, PHYSICAL): Elite 84 -> 89%, Galaxians play 81-82 ->
                               // 82-83% / menus 85-88 -> 91-94% vs 6. BBC code is mostly 2-3 byte instructions:
                               // a deeper burst mostly fetches past the next branch, and every wasted byte
                               // still costs a capture + drain. 1 starves the stream (65%). MMFS-safe.

    debugf("BBC Model B: bus tuning applied (I/O $%04X-$%04X, shadow-wr $%04X-$%04X, ROMSEL $%04X)\n",
           g_ioRegionLo, g_ioRegionHi, g_shadowWrLo, g_shadowWrHi, g_pageRegAddr);
}

// Master host tuning: the B's values, with the shadow kept out of everything ACCCON can remap behind
// the engine's back - LYNNE/main at $3000-$7FFF (E, X) and HAZEL/MOS at $C000-$DFFF (Y). ANDY at
// $8000-$8FFF rides on ROMSEL bit 7, which the page hook already invalidates. Write-through serve
// therefore covers $0000-$2FFF only; the MOS at $E000+ is captured as ROM as on the B.
// Diagnostic: steered windows on (the default) or off (the static exclusions of the first Master
// persona: $3000-$7FFF and $C000-$DFFF never shadowed). Lets a regression be bisected live.

// Arm the steered windows. A window is steered only while the mask enables it AND ACCCON is KNOWN:
// a hardware reset (BREAK) clears ACCCON in the Master, and until the MOS rewrites it from CMOS the
// pico cannot know which RAM a window shows - serving across that gap is how MMFS2 mode hung (the
// MOS ROM bytes read while Y was really 0 were filed as HAZEL, then served as its workspace once Y
// came back). Unknown = both windows excluded (no fill, no serve); the first observed ACCCON write
// arms them, empty, in the state it carries.
static void __not_in_flash_func(bbcSteerArm)(void)
{
    extern void M6502CPU_shadowInvalidateRange(uint16_t lo, uint32_t hi);
    bool w0 = s_accKnown && (s_steerMask & 1), w1 = s_accKnown && (s_steerMask & 2);
    // LYNNE (window 0's alternate) is shadowed with write-through like main RAM - Elite's screen
    // lives there; HAZEL (window 1's alternate) stays bus-only until the fill guard has a record.
    bool lynneExcl = (s_steerMask & 8) != 0, hazelExcl = (s_steerMask & 4) == 0;
    if (w0) { g_shadowExclLo[0] = 0; g_shadowExclHi[0] = 0; M6502CPU_steerWindowSet(0, 0x3000, 0x8000, lynneExcl); }
    else    { M6502CPU_steerWindowSet(0, 0, 0, false); g_shadowExclLo[0] = 0x3000; g_shadowExclHi[0] = 0x8000; }
    if (w1) { g_shadowExclLo[1] = 0; g_shadowExclHi[1] = 0; M6502CPU_steerWindowSet(1, 0xC000, 0xE000, hazelExcl); }
    else    { M6502CPU_steerWindowSet(1, 0, 0, false); g_shadowExclLo[1] = 0xC000; g_shadowExclHi[1] = 0xE000; }
    g_shadowWr2Lo = 0; g_shadowWr2Hi = 0;
    M6502CPU_shadowInvalidateRange(0x3000, 0x8000);
    M6502CPU_shadowInvalidateRange(0xC000, 0xE000);
    g_qBufLen = 0;
}

// Host reset (BREAK): the hardware clears ACCCON - forget what we knew until the MOS writes it.
static void __not_in_flash_func(bbcHostResetAccCon)(void)
{
    extern volatile uint8_t g_fetchEcho, g_fetchEchoMode;
    s_accKnown = 0;
    s_accCon   = 0;
    g_accXBit  = 0; g_accEBit = 0; g_mosExec = 0xFF;     // first tracked opcode after the reset echoes.
    if (g_fetchEchoMode == 2)
        g_fetchEcho = 0;
    bbcSteerArm();
}

void BBCModelB_DbgSteer(int mask)
{
    s_steerMask = (uint8_t) (mask & 15);
    if (!s_hostMaster)
    {
        debugf("BBC: steered windows apply to the Master host persona only\n");
        return;
    }
    bbcSteerArm();
    debugf("BBC Master HOST: steered shadow windows: $3000-$7FFF %s (LYNNE %s), $C000-$DFFF %s (HAZEL %s)%s\n",
           (s_steerMask & 1) ? "STEERED" : "excluded", (s_steerMask & 8) ? "bus only" : "shadowed, write-through",
           (s_steerMask & 2) ? "STEERED" : "excluded", (s_steerMask & 4) ? "shadowed, write-through" : "bus only",
           s_accKnown ? "" : " - armed at the first ACCCON write");
}

void BBCMaster_Tuning(t_M6502CPU *cpu)
{
    BBCModelB_Tuning(cpu);
    g_pageRegMask     = 0xFFFC;      // the Master decodes ROMSEL at $FE30-$FE33 only: ACCCON ($FE34) and INTOFF/INTON
                                     // ($FE38/$FE3C) must not count as page writes (each would wipe the sideways shadow -
                                     // the MOS flips ACCCON.TST routinely). ACCCON is observed through the I/O snoop.
    g_shadowWrHi      = 0x8000;      // main RAM write-through up to $7FFF: the steered window keeps LYNNE's bytes apart.
    s_accKnown        = 0;           // windows excluded until the MOS's first ACCCON write (bbcSteerArm).
    bbcSteerArm();
    debugf("BBC Master HOST: shadow write-through $%04X-$%04X; $3000-$7FFF STEERED main RAM / LYNNE (both shadowed), $C000-$DFFF STEERED MOS ROM (shadowed) / HAZEL (bus only); excluded until ACCCON is known\n",
           g_shadowWrLo, g_shadowWrHi);
}

//---------------------------------------------------------------------------------------------------
// OS socket map: the image in BBC_OS_SLOT over $C000-$FFFF except the I/O window (see BBC_OS_SLOT).
// Used at init for a configured OS socket and by VIRTUAL mode's ROM capture for a captured one.
//---------------------------------------------------------------------------------------------------
static void bbcMapOsSocket(t_M6502CPU *cpu)
{
    // $C000-$FBFF: whole blocks of virtual OS ROM (image offset = addr - $C000).
    for (uint32_t blk = 0xC000 / MEMORY_BLOCK_SIZE; blk < 0xFC00 / MEMORY_BLOCK_SIZE; blk++)
        cpu->_SRAM.membankPtr[blk] =
            (MEMBANK_TYPE_ROM << 24) | (BBC_OS_SLOT + (blk * MEMORY_BLOCK_SIZE - 0xC000));
    // $FC00-$FDFF: physical (inside the I/O window).
    cpu->_SRAM.membankPtr[0xFC00 / MEMORY_BLOCK_SIZE] =
        (MEMBANK_TYPE_PHYSICAL << 24) | 0xFC00;
    // $FE00-$FFFF: PTR block, per-byte routing. The block's low bits carry its own base
    // address so the fixed FUNC/PTR indexing lands on memPtr[addr] exactly.
    cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] =
        (MEMBANK_TYPE_PTR << 24) | 0xFE00;
    for (uint32_t a = 0xFE00; a <= 0xFFFF; a++)
    {
        if (a < 0xFF00)
            cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_PHYSICAL << 24) | a;
        else
            // readMem's ROM case adds the in-block offset (addr & blockmask) to the
            // stored base, so pre-subtract it: stored + (a & (BLOCK-1)) = image byte.
            cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_ROM << 24)
                | ((BBC_OS_SLOT + (a - 0xC000)) - (a & (MEMORY_BLOCK_SIZE - 1)));
    }
    g_qBufLen = 0;                     // stream barrier: the region's meaning just changed.
}

// Re-install every per-byte entry in the $FE00 block after it was rebuilt AFTER init (a captured
// OS socket): the Master taps (ACCCON, the System VIA CMOS tap) and the virtual interfaces'.
static void bbcRestoreFeTaps(t_M6502CPU *cpu)
{
    if (s_masterMode && !s_hostMaster)
        for (uint32_t a = 0xFE34; a <= 0xFE37; a++)
        {
            cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
            M6502_SET_MEMIO(cpu, a, bbcAccConFunc);
        }
    if (s_cmosVirtual)
        for (uint32_t a = 0xFE40; a <= 0xFE4F; a++)
        {
            cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
            M6502_SET_MEMIO(cpu, a, bbcSysViaFunc);
        }
    BBCCMT_Remap(cpu);
    BBCRS423_Remap(cpu);               // after the cassette: the RS423 role over its ACIA/ULA.
    BBCMMC_Remap(cpu);
    BBCPrinter_Remap(cpu);             // after the MMFS card: port A over its overlay.
    BBCFDC_Remap(cpu);
    BBCNet_Remap(cpu);
    BBCSCSI_Remap(cpu);
    BBCJim_Remap(cpu);
    BBCTeletext_Remap(cpu);
    g_qBufLen = 0;
}

//---------------------------------------------------------------------------------------------------
// Persona entry point - called once per configured driver by M6502CPU_InitDrivers.
// Returns NULL: the value is unused; the signature matches t_VirtualFunc.
//---------------------------------------------------------------------------------------------------
uint8_t *BBCModelB_Init(t_M6502CPU *cpu, t_drvROMConfig *config)
{
    debugf("BBCModelB: Acorn BBC Model B persona\n");

    if (cpu == NULL)
    {
        return (NULL);
    }

    #ifndef BUILD_SIM
    // Resolve THIS partition's flash NV region (persist mode "flash" - see flash_ram.h).
    {
        const t_FlashPartitionHeader *flashPart =
            (const t_FlashPartitionHeader *) FLASH_START_PARTITION_TABLE_ADDR;
        int app = (flashPart->activeApp >= FLASH_APP_INSTANCE1 &&
                   flashPart->activeApp < FLASH_APP_MAX_INSTANCES) ? flashPart->activeApp
                                                                   : FLASH_APP_INSTANCE1;
        s_nvBasePos = FLASH_BBC_NV_POS(app);
        if (s_persistMode == BBC_PERSIST_FLASH)
            debugf("BBCModelB: flash persistence - partition %d NV region at 0x%08lX\n",
                   app, (unsigned long) (FLASH_RAM_BASE + s_nvBasePos));
    }
    #endif

    // ROM overlays are optional and rare for this physical-passthrough persona.
    int romCount = 0;
    int drvIdx   = -1;
    for (int d = 0; d < cpu->_drivers.drvCount; d++)
    {
        if (cpu->_drivers.driver[d].romConfig == config)
        {
            romCount = cpu->_drivers.driver[d].romCount;
            drvIdx   = d;
            break;
        }
    }

    if (config != NULL && romCount > 0)
    {
        for (int r = 0; r < romCount; r++)
        {
            // A BBC's images belong in the sockets / OS socket. An entry with no load address would
            // take the shared loader's top-of-memory default and cover the OS, so it is refused here.
            if (config[r].romAddrCount <= 0)
            {
                debugf("BBCModelB: ROM '%s' has no load address - use a sideways socket or the OS socket, ignored\n",
                       config[r].romFile ? config[r].romFile : "");
                continue;
            }
            Open6502_loadROM(cpu, &config[r]);   // shared loader (Open6502.c always compiled in).
        }
    }

    // MULTI-BANK IMAGE AID: a Master MOS dump is often 64K/128K with the OS as one 16K
    // quarter. Scan each quarter's RESET vector ($3FFC in the quarter): only an OS section
    // points it into $C000-$FFFF. Log every quarter; when the user gave no fileoffset and
    // exactly ONE quarter qualifies, auto-select it (explicit "fileoffset" always wins).
    // Runs BEFORE the MegaROM preset below - the preset derives every bank from this offset.
    if (s_osSocket.enable && s_osFileOfs == 0)
    {
        uint32_t hit = 0xFFFFFFFF, hits = 0;
        for (uint32_t q = 0; ; q++)
        {
            uint8_t vec[4];
            if (M6502CPU_flashRomReadOfs(cpu, s_osSocket.file, vec, 4,
                                         q * BBC_SW_SIZE + 0x3FFC) != 4)
                break;
            bool os = (vec[1] >= 0xC0) && (vec[3] >= 0xC0);   // RESET + IRQ vectors in OS space.
            debugf("BBCModelB: OS scan: +%luK RESET=$%02X%02X IRQ=$%02X%02X%s\n",
                   (unsigned long) (q * 16u), vec[1], vec[0], vec[3], vec[2],
                   os ? " <- OS candidate" : "");
            if (os) { hit = q * BBC_SW_SIZE; hits++; }
            if (q >= 7)
                break;
        }
        if (hits == 1 && hit != 0)
        {
            s_osFileOfs = hit;
            debugf("BBCModelB: OS section auto-selected at file offset +%luK\n",
                   (unsigned long) (hit / 1024u));
        }
    }

    // MASTER MEGAROM PRESET: the real Master 128's 1Mbit ROM (IC24) carries the MOS plus seven
    // sideways banks in a FIXED allocation - 9=DFS, 10=ViewSheet, 11=Edit, 12=BASIC, 13=ADFS,
    // 14=View, 15=Terminal (the MOS overflow code lives inside the Terminal bank; MOS 3.50 also
    // spills into View). When Master mode has an OS socket image bigger than 16K, preset each
    // bank 9-15 from the successive 16K sections of THAT file, so a single 128K MegaROM dump
    // configures the whole machine. An explicitly configured socket always wins (unlike the
    // real hardware, any bank can still be overridden), and banks beyond the image's end are
    // left alone (a 64K half-image presets only 9-11).
    if (s_masterMode && s_osSocket.enable)
    {
        for (uint32_t bank = 9; bank <= 15; bank++)
        {
            if (s_swSocket[bank].enable)
                continue;                                       // explicit config wins.
            if (!s_presetDiscRoms && !BBCFDC_MasterFdc() && !s_hostMaster && (bank == 9 || bank == 13))
            {
                // DFS/ADFS talk to the Master's 1770 FDC ($FE24/$FE28) - absent on this host
                // unless the virtual 1770 (BBC-FDC chip 1770, board master) provides it.
                // Skipping bank 13 also leaves it OUTSIDE the alias mask, so the host's own
                // filing ROM (MMFS) shows through - matching the FILE 13 CMOS default.
                debugf("BBC Master: bank %lu (disc filing) NOT preset - no Master FDC on this host (\"presetdiscroms\" overrides)\n",
                       (unsigned long) bank);
                continue;
            }
            uint32_t ofs = s_osFileOfs + (bank - 8u) * BBC_SW_SIZE;
            uint8_t  probe[4];
            // The bank exists only if the file reaches its LAST bytes.
            if (M6502CPU_flashRomReadOfs(cpu, s_osSocket.file, probe, 4,
                                         ofs + BBC_SW_SIZE - 4u) != 4)
                continue;
            s_swSocket[bank].enable  = 1;
            s_swSocket[bank].ram     = 0;
            s_swSocket[bank].fileofs = ofs;
            s_swSocket[bank].persist = BBC_PERSIST_INHERIT;
            strncpy(s_swSocket[bank].file, s_osSocket.file, sizeof(s_swSocket[bank].file) - 1);
            s_swSocket[bank].file[sizeof(s_swSocket[bank].file) - 1] = '\0';
            s_swAny = 1;
            debugf("BBC Master: bank %lu preset from the OS ROM image (+%luK)\n",
                   (unsigned long) bank, (unsigned long) (ofs / 1024u));
        }
    }

    // BBC MASTER FIXED SIDEWAYS RAM: a real Master 128's banks 4-7 ARE RAM - the 64K of its
    // 128K not taken by main/LYNNE/HAZEL/ANDY. Master mode provides them automatically as
    // virtual sideways RAM, NON-PERSISTED (working memory, blank at power-on exactly like the
    // real machine). Config entries for sockets 4-7 are overridden while Master mode is on;
    // the GUI greys those rows to match.
    if (s_masterMode && !s_hostMaster)
    {
        for (uint32_t skt = 4; skt <= 7; skt++)
        {
            s_swSocket[skt].enable  = 1;
            s_swSocket[skt].ram     = 1;
            s_swSocket[skt].persist = BBC_PERSIST_OFF;
            s_swSocket[skt].file[0] = '\0';
        }
        s_swAny = 1;
        debugf("BBC Master: banks 4-7 = fixed sideways RAM (64K, not persisted)\n");
    }

    // Sideways sockets: load each enabled ROM image into its PSRAM slot; blank sideways RAM.
    // The membank remap happens per ROMSEL write (BBCModelB_PageWrite) - nothing is mapped here,
    // the OS's own reset bank scan selects each bank and the hook follows it.
    if (s_swAny)
    {
        for (uint32_t skt = 0; skt < BBC_SW_SOCKETS; skt++)
        {
            if (!s_swSocket[skt].enable)
                continue;
            uint8_t *slot = &cpu->_PSRAM->RAM[BBC_SW_POOL_BASE + skt * BBC_SW_SIZE];
            if (s_swSocket[skt].ram)
            {
                memset(slot, 0x00, BBC_SW_SIZE);
                uint8_t sktMode = bbcSktPersist(skt);
                #ifndef BUILD_SIM
                if (sktMode == BBC_PERSIST_FLASH)
                {
                    // FLASH: the image is XIP-readable RIGHT NOW - restored before the host
                    // CPU executes an instruction, no reboot needed (battery-backed feel).
                    const t_bbcNvMeta *nv = (const t_bbcNvMeta *) (FLASH_RAM_BASE + s_nvBasePos);
                    if (nv->magic == BBC_NV_MAGIC && (nv->swValid & (1u << skt)))
                    {
                        memcpy(slot, (const uint8_t *) (FLASH_RAM_BASE + BBC_NV_SWSLOT_POS(skt)), BBC_SW_SIZE);
                        debugf("BBCModelB: socket %lu sideways RAM restored from FlashRAM\n", (unsigned long) skt);
                    }
                    s_persist.saveSum[skt] = bbcPersistSum(slot, BBC_SW_SIZE);
                    s_persist.pendSum[skt] = s_persist.saveSum[skt];
                }
                else
                #endif
                if (sktMode == BBC_PERSIST_SD)
                {
                    // SD: content loads asynchronously once the ESP link is up; a missing file
                    // keeps the blank bank (created on first save).
                    bbcPersistLoad(cpu, skt, slot, BBC_SW_SIZE);
                }
                debugf("BBCModelB: socket %lu = 16K sideways RAM (virtual%s)\n", (unsigned long) skt,
                       sktMode == BBC_PERSIST_OFF ? "" : ", persisted");
            }
            else
            {
                // Flash store, never the ESP - see M6502CPU_flashRomRead (an init-time ESP
                // read deadlocks: the link comes up only after Core 1 signals started).
                int got = M6502CPU_flashRomReadOfs(cpu, s_swSocket[skt].file, slot, BBC_SW_SIZE,
                                                   s_swSocket[skt].fileofs);
                if (got <= 0)
                {
                    debugf("BBCModelB: socket %lu ROM '%s' (+%lu) unreadable - socket DISABLED (the physical bank shows through)\n",
                           (unsigned long) skt, s_swSocket[skt].file,
                           (unsigned long) s_swSocket[skt].fileofs);
                    s_swSocket[skt].enable = 0;
                    continue;
                }
                debugf("BBCModelB: socket %lu = '%s' +%lu (%d bytes, virtual ROM)\n",
                       (unsigned long) skt, s_swSocket[skt].file,
                       (unsigned long) s_swSocket[skt].fileofs, got);
            }
        }
        g_pageWriteHook = BBCModelB_PageWrite;   // follow every ROMSEL write from now on.
    }

    // OS socket: load the image, then build the split map described at BBC_OS_SLOT.
    if (s_osSocket.enable)
    {
        uint8_t *slot = &cpu->_PSRAM->RAM[BBC_OS_SLOT];
        int got = M6502CPU_flashRomReadOfs(cpu, s_osSocket.file, slot, BBC_SW_SIZE, s_osFileOfs);
        if (got <= 0)
        {
            debugf("BBCModelB: OS socket ROM '%s' (+%lu) not in the flash store - OS socket DISABLED\n",
                   s_osSocket.file, (unsigned long) s_osFileOfs);
            s_osSocket.enable = 0;
        }
        else
        {
            bbcMapOsSocket(cpu);
            debugf("BBCModelB: OS socket = '%s' +%lu (%d bytes) - $C000-$FBFF + $FF00-$FFFF virtual, I/O window physical\n",
                   s_osSocket.file, (unsigned long) s_osFileOfs, got);
            // LOAD SELF-CHECK (2026-09-27): the watchdog only proves the slot is UNCHANGED since
            // load; a wrong load would read 'intact' forever. So verify the just-loaded slot byte-
            // for-byte against a SECOND independent flash read into the ref buffer, and report the
            // first divergence with both source and destination bytes - this catches a bad copy,
            // a wrong store address, or a slot-vs-flashRomReadOfs discrepancy at the source.
            uint8_t *osref = &cpu->_PSRAM->RAM[BBC_OSREF_SLOT];
            int rgot = M6502CPU_flashRomReadOfs(cpu, s_osSocket.file, osref, BBC_SW_SIZE, s_osFileOfs);
            if (rgot != got || memcmp(osref, slot, BBC_SW_SIZE) != 0)
            {
                uint32_t d = 0;
                while (d < (uint32_t) BBC_SW_SIZE && osref[d] == slot[d]) d++;
                debugf("BBC OS LOAD MISMATCH: got1=%d got2=%d, first diff at +$%04lX (slot=%02X ref=%02X)\n",
                       got, rgot, (unsigned long) d, slot[d], osref[d]);
                debugf("  slot +$2580: %02X %02X %02X %02X %02X %02X %02X %02X\n",
                       slot[0x2580], slot[0x2581], slot[0x2582], slot[0x2583],
                       slot[0x2584], slot[0x2585], slot[0x2586], slot[0x2587]);
                debugf("  ref  +$2580: %02X %02X %02X %02X %02X %02X %02X %02X\n",
                       osref[0x2580], osref[0x2581], osref[0x2582], osref[0x2583],
                       osref[0x2584], osref[0x2585], osref[0x2586], osref[0x2587]);
            }
            else
            {
                debugf("BBC OS load self-check OK (slot +$2584 = %02X %02X %02X %02X)\n",
                       slot[0x2584], slot[0x2585], slot[0x2586], slot[0x2587]);
            }
            // Arm the integrity watchdog on the (re-read, known-good) reference image.
            s_osWatch = 1;
            // VECTOR SANITY (the vectorless-image no-boot, 2026-09-26): an OS section MUST carry
            // RESET/IRQ vectors pointing into $C000-$FFFF at its top. A blank/implausible vector
            // page means the wrong quarter of a multi-bank image (use "fileoffset") or a dump
            // with the top page blanked - say so LOUDLY, the machine is about to run garbage.
            if (slot[0x3FFD] < 0xC0 || slot[0x3FFF] < 0xC0)
                debugf("BBCModelB: *** OS image RESET=$%02X%02X IRQ=$%02X%02X - NO VALID VECTORS: "
                       "wrong fileoffset or a blanked-top dump; the machine will NOT boot this ***\n",
                       slot[0x3FFD], slot[0x3FFC], slot[0x3FFF], slot[0x3FFE]);
        }
    }

    // MASTER MODE: needs the $FE00-$FFFF per-byte PTR block (for ACCCON swallowing) even when no
    // OS socket built one; then the ACCCON FUNC entries, blank RAM banks, and the ROMSEL hook
    // (ANDY rides ROMSEL bit 7, so the hook is needed even with no sideways sockets).
    if (s_masterMode)
    {
        if (!s_osSocket.enable)
        {
            cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] = (MEMBANK_TYPE_PTR << 24) | 0xFE00;
            for (uint32_t a = 0xFE00; a <= 0xFFFF; a++)
                cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_PHYSICAL << 24) | a;
            if (!s_hostMaster)
                debugf("BBC Master: no OS socket - Master mode really wants a MOS 3.x image\n");
        }
        if (!s_hostMaster)                   // the real Master has its own ACCCON.
            for (uint32_t a = 0xFE34; a <= 0xFE37; a++)
            {
                cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
                M6502_SET_MEMIO(cpu, a, bbcAccConFunc);
            }
        // System VIA tap ($FE40-$FE4F): virtual CMOS/RTC over the real VIA (see bbcSysViaFunc).
        // Always on the Model B host (it has no chip); on a real Master only when asked ("cmos":
        // "virtual" - the dead-battery fix), its own chip otherwise.
        s_cmosVirtual = (s_cmosCfg == BBC_CMOS_AUTO) ? (uint8_t) !s_hostMaster : (uint8_t) (s_cmosCfg == BBC_CMOS_VIRTUAL);
        if (s_cmosVirtual)
        {
        bbcCmosDefaults();
        s_cmosLearn = s_hostMaster;          // a real chip to copy, until a saved image says otherwise.
        #ifndef BUILD_SIM
        if (s_persistMode == BBC_PERSIST_FLASH)
        {
            const t_bbcNvMeta *nv = (const t_bbcNvMeta *) (FLASH_RAM_BASE + s_nvBasePos);
            if (nv->magic == BBC_NV_MAGIC)
            {
                memcpy(s_cmos, nv->cmos, sizeof(s_cmos));
                s_persist.nvValid = nv->swValid;
                s_cmosLearn = 0;
                debugf("BBC Master: CMOS restored from FlashRAM\n");
            }
            else if (s_cmosLearn)
                s_rtc.evLearn = 1;
            s_persist.saveSum[BBC_PERSIST_CMOS_ID] = bbcPersistSum(s_cmos, sizeof(s_cmos));
        }
        else
        #endif
        if (s_persistMode == BBC_PERSIST_SD)
        {
            memset(s_cmosLoad, BBC_CMOS_LOAD_FILL, sizeof(s_cmosLoad));
            bbcPersistLoad(cpu, BBC_PERSIST_CMOS_ID, s_cmosLoad, sizeof(s_cmosLoad));   // ram/BBC_CMOS.bin -> staging (merged by the poll).
        }
        else if (s_cmosLearn)
            s_rtc.evLearn = 1;
        {
            uint32_t e = bbcRtcEpochFromRegs();  // the clock runs on from the image/defaults until a better source.
            bbcRtcSetBase(e ? e : 1767225600u, time_us_64(), BBC_RTC_SRC_NONE);   // (2026-01-01 if unreadable)
        }
        for (uint32_t a = 0xFE40; a <= 0xFE4F; a++)
        {
            cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
            M6502_SET_MEMIO(cpu, a, bbcSysViaFunc);
        }
        if (s_hostMaster)
            debugf("BBC Master: virtual CMOS/RTC on the System VIA tap in place of the host's HD146818 - persisted (%s), clock from the ESP32\n",
                   s_persistMode == BBC_PERSIST_FLASH ? "FlashRAM" : s_persistMode == BBC_PERSIST_SD ? BBC_PERSIST_CMOS_FILE : "not persisted");
        else
            debugf("BBC Master: virtual CMOS/RTC on the System VIA tap - LANG 12 (BASIC), FILE 13, MODE 7 defaults\n");
        }
        if (!s_hostMaster)
            debugf("BBC Master: ROMSEL alias mask on - banks 0-11 without a virtual socket read empty\n");
        memset(&cpu->_PSRAM->RAM[BBC_LYNNE_SLOT], 0, 0x5000);
        memset(&cpu->_PSRAM->RAM[BBC_MAIN_SLOT],  0, 0x5000);
        memset(&cpu->_PSRAM->RAM[BBC_HAZEL_SLOT], 0, 0x2000);
        memset(&cpu->_PSRAM->RAM[BBC_ANDY_SLOT],  0, 0x1000);
        memset(&cpu->_PSRAM->RAM[BBC_EMPTY_SLOT], 0, BBC_SW_SIZE);   // the alias-mask bank.
        s_accCon = 0; s_dispShadow = 0;
        g_pageWriteHook = BBCModelB_PageWrite;
        if (s_hostMaster)
        {
            debugf("BBC Master HOST: Master model on the real machine - LYNNE/HAZEL/ANDY, ACCCON, CMOS and VIAs are the host's; ACCCON observed for HAZEL/TST/shadow%s\n",
                   s_osSocket.enable ? "; MOS from the OS socket" : "");
        }
        else
            debugf("BBC Master: mode ON - LYNNE 20K + HAZEL 8K + ANDY 4K virtual, ACCCON $FE34 virtualised (swallowed)\n");
    }

    // Persistence poll: needed when the CMOS persists (Master mode, driver-level setting) or
    // any sideways-RAM socket's EFFECTIVE mode (per-socket override or default) persists.
    {
        bool anyPersist = (s_cmosVirtual && s_persistMode != BBC_PERSIST_OFF) ||
                          s_persist.pendingLoads;
        for (uint32_t skt = 0; skt < BBC_SW_SOCKETS && !anyPersist; skt++)
            if (s_swSocket[skt].enable && s_swSocket[skt].ram &&
                bbcSktPersist(skt) != BBC_PERSIST_OFF)
                anyPersist = true;
        if (drvIdx >= 0 && (anyPersist || s_cmosVirtual || s_osWatch || BBCCMT_Enabled() || BBCMMC_Enabled() || BBCFDC_Enabled() || BBCNet_Enabled() || BBCSCSI_Enabled() || BBCJim_Enabled() || BBCPrinter_Enabled() || BBCRS423_Enabled() || BBCTeletext_Enabled()))
            cpu->_drivers.driver[drvIdx].pollPtr = (t_PollFunc) BBCModelB_Poll;
    }

    // Virtual cassette deck (UEF) and virtual MMFS card - configured via the driver's "if" array;
    // need the memory map above in place before they overlay their SHEILA bytes. The persona owns
    // the single fast-tick hook and fans it out (RAM-resident, no printing).
    PsramArena_Reset(PSRAM_ARENA_BASE, PSRAM_ARENA_LIMIT);   // the driver buffers: above the persona's slots, in init order.
    BBCCMT_Init(cpu);
    BBCRS423_Init(cpu);                // after the cassette: its handlers front the ACIA/ULA model.
    BBCMMC_Init(cpu);
    BBCPrinter_Init(cpu);              // after the MMFS card: its port A handler fronts the card's overlay.
    BBCFDC_Init(cpu);
    BBCNet_Init(cpu);
    BBCJim_Init(cpu);                  // the paged RAM is a fixed size...
    BBCTeletext_Init(cpu);             // ...the teletext field ring too (32 KB)...
    BBCSCSI_Init(cpu);                 // ...last: the Winchester cache takes what the arena has left.
    PsramArena_Report();
    g_ramDiscCountHook = bbcRamDiscCount;   // INF: the web GUI's "Save RAM discs" item.
    if (BBCPrinter_Enabled()) g_prnInfoHook = bbcPrnInfo;   // INF: the web GUI's Printer menu.
    if (s_cmosVirtual) g_cmosInfoHook = BBCModelB_WebCmosInfo;   // INF: the web GUI's Master CMOS page.
    if (BBCNet_Enabled())
        BBCNet_CmosEconet(&s_cmos[14]);    // Master CMOS: station / fileserver, over whatever was restored.
    if (BBCNet_Enabled() || BBCPrinter_Enabled() || BBCJim_Enabled() || BBCRS423_Enabled() || BBCTeletext_Enabled() || s_cmosVirtual)
        g_core0ServiceHook = bbcCore0Service;
    if (BBCCMT_Enabled() || BBCMMC_Enabled() || BBCFDC_Enabled() || BBCNet_Enabled() || BBCSCSI_Enabled() || BBCPrinter_Enabled() || BBCRS423_Enabled() || BBCTeletext_Enabled())
        g_fastTickHook = bbcFastTick;
    if (BBCFDC_Enabled() || BBCNet_Enabled() || BBCSCSI_Enabled() || BBCJim_Enabled() || BBCPrinter_Enabled() || BBCRS423_Enabled() || BBCTeletext_Enabled() || s_hostMaster)
        g_hostResetHook = bbcHostReset;

    // VIRTUAL mode ("type": "VIRTUAL") - armed last, over the finished map (see BBCVirt.c).
    BBCVirt_Init(cpu);
    if (s_hostMaster)
    {
        extern volatile uint8_t g_fetchEcho;
        g_ioWriteSnoop = bbcHostIoSnoop;         // ACCCON observation - after BBCVirt_Init, which clears the snoop in PHYSICAL mode.
        g_fetchEcho    = 0;                      // until ACCCON.E is seen set.
    }

    return (NULL);
}

//---------------------------------------------------------------------------------------------------
// DBGSH FORENSICS ('bbc' command): the Master-mode keyboard investigation, 2026-09-27. Exposes the
// paging/CMOS state and lets each regression suspect be toggled LIVE - alias mask, the fixed
// sideways-RAM banks, the flash-restored CMOS content - so a fault bisects over one firmware
// flash instead of four. Toggles poison the ROMSEL dedupe so the next MOS bank switch remaps.
//---------------------------------------------------------------------------------------------------
uint8_t        BBCModelB_DbgMaster(void)  { return (s_masterMode); }
uint32_t       BBCModelB_DbgTstToggles(void) { return (s_tstToggles); }
uint8_t        BBCModelB_DbgAccCon(void)  { return (s_accCon); }
uint8_t        BBCModelB_DbgRomsel(void)  { return (s_swCurBank); }
const uint8_t *BBCModelB_DbgCmos(void)    { return (s_cmos); }

uint8_t BBCModelB_DbgAliasMask(int set)
{
    if (set >= 0)
    {
        s_aliasMaskEn = (uint8_t) (set != 0);
        s_swCurBank   = 0xFE;                    // force a remap on the next ROMSEL write.
    }
    return (s_aliasMaskEn);
}

// Enable/disable a sideways socket live (set < 0 = query). Content is untouched.
uint8_t BBCModelB_DbgSocket(uint32_t skt, int set)
{
    if (skt >= BBC_SW_SOCKETS)
        return (0);
    if (set >= 0)
    {
        s_swSocket[skt].enable = (uint8_t) (set != 0);
        s_swCurBank = 0xFE;
    }
    return ((uint8_t) (s_swSocket[skt].enable | (s_swSocket[skt].ram << 1)));
}

// Reload factory CMOS defaults over whatever was restored. Deliberately does NOT mark the CMOS
// dirty: a test reload must not get committed back over the persisted copy.
void BBCModelB_DbgCmosDefaults(void)
{
    bbcCmosDefaults();
    bbcRtcRegsFromEpoch(s_rtc.curEpoch);
}

// dbgsh 'bbc cmos': one status line (mode, clock source and value, learn state).
void BBCModelB_DbgCmosInfo(char *buf, size_t len)
{
    if (!s_masterMode) { snprintf(buf, len, "CMOS: not a Master"); return; }
    if (!s_cmosVirtual) { snprintf(buf, len, "CMOS/RTC: the host's own HD146818 (\"cmos\": \"virtual\" puts the tap in its place)"); return; }
    // Core 0 caller: compute the moment locally - the clock state is Core 1's.
    uint32_t cur = s_rtc.baseEpoch + (uint32_t) ((time_us_64() - s_rtc.baseUs) / 1000000ull);
    char when[32]; bbcRtcFormat(cur, when, sizeof(when));
    snprintf(buf, len, "CMOS/RTC: virtual on the System VIA tap (%s), persist %s, clock %s from %s (%lu ESP32 syncs, %lu misses), reg B $%02X (%s, %s h)%s",
             s_hostMaster ? "real Master" : "Master mode on a Model B",
             s_persistMode == BBC_PERSIST_FLASH ? "FlashRAM" : s_persistMode == BBC_PERSIST_SD ? BBC_PERSIST_CMOS_FILE : "off",
             when,
             s_rtc.src == BBC_RTC_SRC_ESP32 ? "the ESP32" : s_rtc.src == BBC_RTC_SRC_HOST ? "the MOS (*TIME=)" : "the registers (free-running)",
             (unsigned long) s_rtc.syncs, (unsigned long) s_rtc.fails,
             s_cmos[11], (s_cmos[11] & 0x04) ? "binary" : "BCD", (s_cmos[11] & 0x02) ? "24" : "12",
             s_cmosLearn ? " - LEARNING from the host's chip" : "");
    if (s_cmosLearn || s_cmosLearnCount)
    {
        size_t n = strlen(buf);
        snprintf(buf + n, len > n ? len - n : 0, " (%lu bytes learned)", (unsigned long) s_cmosLearnCount);
    }
}

// dbgsh 'bbc cmos learn': copy the host's chip again as the MOS reads it (real Master only).
uint8_t BBCModelB_DbgCmosLearn(void)
{
    if (!s_cmosVirtual || !s_hostMaster) return (0);
    s_cmosLearn = 1; s_cmosLearned = 0; s_cmosLearnCount = 0;
    return (1);
}

//---------------------------------------------------------------------------------------------------
// WEB GUI "Master CMOS" page (Core 0: the INF hook and main.c's CMW/CMD/CMC/CMI/CME reverse commands).
// The live copy belongs to Core 1; single-byte stores are atomic and the poll's dirty flag persists
// them, so the settings bytes are written in place. Clock changes go through pend* like the sync.
// CMI / CME drive the Master's own HD146818 over the System VIA from Core 0 with the 6502 HELD: the
// chip's own protocol (BeebEm Rtc.h) - CE' from PB6 through an inverter, AS from PB7 (falling edge
// latches the register number from port A), R/W' = IC32 bit 1, DS = IC32 bit 2 (read: high while the
// chip drives the bus; write: the trailing edge latches). Every ORB write also sets one IC32 bit (b0-2
// = which, b3 = value), so each step names the bit it wants. The VIA's DDRA, ORA and ORB and the
// IC32 bits 0-2 are put back as the MOS left them (the tap's mirror has them), so the keyboard and
// sound see nothing. 50 bytes x ~10 bus cycles: well under a millisecond.
//---------------------------------------------------------------------------------------------------
void BBCModelB_WebCmosInfo(int32_t *mode, int32_t *clockSrc, uint32_t *epoch, int32_t *learned, uint8_t *regs64)
{
    *mode     = !s_cmosVirtual ? 0 : !s_hostMaster ? 1 : s_cmosLearn ? 3 : 2;
    *clockSrc = s_rtc.src;
    *epoch    = s_rtc.baseEpoch + (uint32_t) ((time_us_64() - s_rtc.baseUs) / 1000000ull);
    *learned  = (int32_t) s_cmosLearnCount;
    memcpy(regs64, s_cmos, 64);
}

void BBCModelB_WebCmosWrite(const uint8_t *settings50)
{
    if (!s_cmosVirtual) return;
    for (uint32_t i = 0; i < 50; i++)
        s_cmos[14 + i] = settings50[i];
    s_cmosLearned = ~0ull;                         // the page's values: nothing left to learn.
    s_cmosLearn   = 0;
    if (BBCNet_Enabled())
        BBCNet_CmosEconet(&s_cmos[14]);            // the Econet card still owns station / fileserver.
    s_persist.cmosDirty = 1;
}

void BBCModelB_WebCmosDefaults(void)
{
    if (!s_cmosVirtual) return;
    bbcCmosDefaults();
    bbcRtcRegsFromEpoch(s_rtc.curEpoch);
    s_cmosLearned = ~0ull; s_cmosLearn = 0;
    if (BBCNet_Enabled())
        BBCNet_CmosEconet(&s_cmos[14]);
    s_persist.cmosDirty = 1;
}

// epoch = 0: re-sync from the ESP32 NOW - asked here (Core 0) rather than left to the service's timer,
// so the INF that follows already shows the result; 0 = the ESP32 has no synced clock. Otherwise the
// page's time, held like *TIME=. Waits for the poll (Core 1, ~250 ms) to take the new base.
uint8_t BBCModelB_WebCmosClock(uint32_t epoch)
{
    if (!s_cmosVirtual) return (0);
    uint8_t src = BBC_RTC_SRC_HOST;
    if (epoch == 0)
    {
        uint64_t e = 0; bool synced = false;
        if (!(ESP_getTime(&e, &synced) && synced && e > 1600000000ull))
            return (0);
        epoch = (uint32_t) e;
        src   = BBC_RTC_SRC_ESP32;
        s_rtc.nextSyncMs = to_ms_since_boot(get_absolute_time()) + BBC_RTC_SYNC_MS;
    }
    for (int w = 0; s_rtc.pendFlag && w < 500; w++) sleep_ms(1);   // a sync in flight: let the poll take it first.
    s_rtc.pendEpoch = epoch;
    s_rtc.pendUs    = time_us_64();
    s_rtc.pendSrc   = src;
    s_rtc.pendForce = (src == BBC_RTC_SRC_ESP32) ? 1u : 0u;        // even after a host set.
    s_rtc.pendFlag  = 1;
    for (int w = 0; s_rtc.pendFlag && w < 600; w++) sleep_ms(1);
    return (1);
}

#define CHIP_W(a, d)  M6502CPU_writePhysicalMem(cpu, (uint16_t) (a), (uint8_t) (d))
#define CHIP_R(a)     M6502CPU_readPhysicalMem(cpu, (uint16_t) (a))
#define IC32_SET(b)   CHIP_W(0xFE40, ce | 0x08u | (b))      // ORB with the CE/AS pins as given: IC32 bit b := 1
#define IC32_CLR(b)   CHIP_W(0xFE40, ce | (b))              //                                     IC32 bit b := 0
uint8_t BBCModelB_WebCmosChip(t_M6502CPU *cpu, uint8_t toChip)
{
    if (!s_cmosVirtual || !s_hostMaster)
        return (0);
    uint8_t ddra = CHIP_R(0xFE43);
    uint8_t orb0 = s_viaOrb, ora0 = s_viaOra, ic320 = s_viaIc32;
    uint8_t ce = 0x00;
    IC32_SET(0);                                   // sound write-enable off before port A moves.
    CHIP_W(0xFE43, 0xFF);                          // port A out.
    for (uint32_t r = 14; r < 64; r++)
    {
        ce = 0xC0;                                 // CE + AS high.
        IC32_CLR(2);                               // DS low.
        if (toChip) IC32_CLR(1); else IC32_SET(1); // R/W'.
        CHIP_W(0xFE4F, r);                         // the register number on the bus...
        ce = 0x40;
        if (toChip) IC32_CLR(1); else IC32_SET(1); // ...AS falls: latched.
        if (toChip)
        {
            CHIP_W(0xFE4F, s_cmos[r]);
            IC32_SET(2);                           // DS high...
            IC32_CLR(2);                           // ...and its trailing edge latches the data.
        }
        else
        {
            CHIP_W(0xFE43, 0x00);                  // port A in.
            IC32_SET(2);                           // DS high: the chip drives the bus.
            s_cmos[r] = CHIP_R(0xFE4F);
            IC32_CLR(2);
            CHIP_W(0xFE43, 0xFF);
        }
        ce = 0x00;
        IC32_SET(1);                               // CE off, back to read.
    }
    // Put the VIA back as the MOS left it: IC32 bits 0-2, DDRA, the port A value, ORB (its own IC32 write included).
    ce = (uint8_t) (orb0 & 0xC0);
    for (uint32_t b = 0; b < 3; b++)
        if (ic320 & (1u << b)) IC32_SET(b); else IC32_CLR(b);
    CHIP_W(0xFE43, ddra);
    CHIP_W(0xFE4F, ora0);
    CHIP_W(0xFE40, orb0);
    if (!toChip)
    {
        s_cmosLearned = ~0ull; s_cmosLearn = 0; s_cmosLearnCount = 50;
        if (BBCNet_Enabled())
            BBCNet_CmosEconet(&s_cmos[14]);
        s_persist.cmosDirty = 1;
    }
    return (1);
}
#undef CHIP_W
#undef CHIP_R
#undef IC32_SET
#undef IC32_CLR

// On-demand OS-slot integrity verify (dbgsh 'bbc oscheck').
void BBCModelB_DbgOsCheck(t_M6502CPU *cpu)
{
    if (!s_osWatch)
    {
        debugf("BBC oscheck: no OS image loaded - watchdog not armed\n");
        return;
    }
    bbcOsCheck(cpu, 1);
}
