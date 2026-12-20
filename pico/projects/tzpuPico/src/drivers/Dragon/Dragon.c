/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            Dragon.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     6809 CPU DRIVER - Dragon 32 / Dragon 64 persona (pico6809).
//
//                  Driver names "Dragon32" and "Dragon64" ("Dragon" + "model": 32|64). Driver "type":
//                  PHYSICAL (default) or VIRTUAL.
//
//                  PHYSICAL: every cycle goes to the Dragon; its own SAM, RAM, ROMs and I/O do the work.
//                  The persona only overlays the virtual devices it is configured with (below) and
//                  tracks what they depend on: the SAM's map type (on a Dragon 64 in 64K mode the
//                  cartridge window $C000-$FEFF is RAM, so a virtual DOS ROM must step aside) and
//                  PIA1 (the cassette and the DOS's FIRQ path).
//
//                  VIRTUAL: RAM and ROM are served from PSRAM - only $FF00-$FFDF (PIAs, SAM, the
//                  D64's ACIA, cartridge I/O) and the video RAM writes reach the Dragon. The persona
//                  does what the SAM and the D64's ROM switch do on the host:
//                    - SAM ($FFC0-$FFDF, set/clear by address): V (display mode), F (display base),
//                      P1 (page, map type 0), TY (map type). TY=0: $0000-$7FFF RAM, $8000-$BFFF BASIC
//                      ROM, $C000-$FEFF cartridge; TY=1 (Dragon 64): $0000-$FEFF RAM. $FFE0-$FFFF read
//                      the selected ROM's last 32 bytes in both (the SAM routes the vectors to it).
//                    - Dragon 64 ROM select: PIA1 PB2 (1 = 32K BASIC = ROM A, 0 = 64K BASIC = ROM B);
//                      an input bit reads 1 (pull-up), so a reset selects ROM A.
//                    - Video: the VDG reads the Dragon's own RAM through the SAM, so the RAM the SAM
//                      displays (F x 512, the size from V) must be in the host. "video": "track"
//                      (default) makes each 512-byte block VRAM (write-through: read from PSRAM, every
//                      write also sent to the host) while it is displayed, copies it to the host once
//                      when it enters the display, and keeps it VRAM from then on (so page flipping
//                      costs one copy per page, ever) - blocks below $0400 (direct page, system
//                      variables) drop back to RAM when the display moves away. "all" = all RAM is
//                      VRAM (always coherent, every RAM write is a bus write). "none" = no host display.
//
//                  Virtual devices (the driver's "if" array; each works in both modes):
//                    - "DRAGONDOS": a DragonDOS cartridge the pico provides itself - the DOS ROM at
//                      $C000 from the flash store, the WD2797 + drive latch at $FF40-$FF5F, 4 drives of
//                      .vdk / .dsk (JVC) images on the SD card (DragonDOS.c). No cartridge may be fitted.
//                    - "DRAGONFDC" / "DRAGONCART": the same card split in two - the floppy controller
//                      ($FF40, drives) and the cartridge ROM slot ($C000), each on its own; the web GUI
//                      Floppy and Cartridge menus follow them.
//                    - "CMT-CAS": a cassette deck playing .cas images into PIA1 PA0 and recording the
//                      DAC into a .cas (DragonCMT.c).
//
//                  The cartridge FIRQ (the DOS's DRQ). On a real Dragon the cartridge's CART line is
//                  PIA1 CB1; an active edge (CRB bit 1: 1 = rising) sets CRB bit 7, and with CRB bit 0
//                  set the PIA's IRQB output pulls /FIRQ. Reading PIA1 PB ($FF22, data register
//                  selected) clears the flag and releases /FIRQ. The pico cannot drive the host PIA's
//                  CB1 (no cartridge is fitted), so it models that one flag itself: CRB is shadowed
//                  from the writes to $FF23 (which still reach the host PIA), a CART edge sets the
//                  shadow flag, the flag ORs into bit 7 of every $FF23 read (the host's own bit 7 stays
//                  0 - nothing drives its CB1), a $FF22 read clears it, and flag AND CRB bit 0 is a
//                  soft /FIRQ line (g_m6809DrvLines). DragonDOS 1.0-4.x read sector: CRB = $37, poll
//                  "LDA <$23 / BMI" for the first DRQ, then "SYNC / LDA <$43 (data) / LDB <$22 (clear)"
//                  with FIRQ masked - SYNC wakes on the soft line exactly as on the PIA's IRQB.
//                  The PIA reads that need it are patched AFTER their bus cycle by a physical snoop
//                  handler (M6809CPU.h, "physical snoop"), so the host still sees every cycle.
//
//                  #included in situ by M6809CPU.c (unity build, as the other personas); the two
//                  device files are included at the end of this one.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write (phase 7 of docs/PICO6809_DESIGN.md).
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

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include "debug.h"
#include "M6809CPU.h"
#include "intercore.h"
#include "drivers/Dragon/Dragon.h"
#include "drivers/WD177x.h"

#define DRG_VIDEO_TRACK  0
#define DRG_VIDEO_ALL    1
#define DRG_VIDEO_NONE   2

#define DRG_RAMBLOCKS    128                          // 64K of RAM in 512-byte blocks.
#define DRG_VB_VRAM      0x01                         // block is VRAM (write-through) now.
#define DRG_VB_COHERENT  0x02                         // the host's copy of the block equals PSRAM.

typedef struct
{
    t_M6809CPU *cpu;
    uint8_t     model;                                // DRAGON_MODEL_32 / _64.
    bool        configured;                           // Dragon_Config ran (else Init uses defaults).
    bool        virt;                                 // VIRTUAL bus mode.
    uint8_t     video;                                // DRG_VIDEO_*.
    bool        haveRomA, haveRomB;
    // SAM (as written over the bus).
    uint8_t     samV, samF, samP, samR, samM, samTY;
    // PIA1 shadow.
    uint8_t     cra, crb, ddra, ddrb, ora, orb;
    uint8_t     cb1Flag, cartLevel, nmiLevel;
    uint8_t     romSel;                               // 0 = ROM A, 1 = ROM B (Dragon 64 PB2 low).
    uint8_t     motor;
    // Video coherence per RAM block (DRG_VB_*).
    uint8_t     vb[DRG_RAMBLOCKS];
    uint16_t    winFirst, winCount;                   // displayed RAM blocks.
    // Time: 64-bit extension of the core's 32-bit cycle counter.
    uint64_t    cycExt;
    uint32_t    cycLast;
    // Statistics (Core 0 reads them for the report).
    uint32_t    samWrites, remaps, vramCopies, vramCopyBytes, firqEdges, nmiEdges, resets;
    uint16_t    repFirst, repCount;                   // display window last reported.
} t_Dragon;

static t_Dragon s_drg;

// Forward declarations: the device files included at the bottom.
static void drgDrainResponses(void);

//-------------------------------------------------------------------------------------------------------
// Time.
//-------------------------------------------------------------------------------------------------------
uint64_t __not_in_flash_func(DragonNow)(void)
{
    uint32_t c = s_drg.cpu->_M6809.cycles;
    s_drg.cycExt += (uint32_t) (c - s_drg.cycLast);
    s_drg.cycLast = c;
    return (s_drg.cycExt);
}

//-------------------------------------------------------------------------------------------------------
// The soft interrupt lines (byte 0 of g_m6809SoftLines belongs to the persona).
//-------------------------------------------------------------------------------------------------------
void __not_in_flash_func(DragonFirqUpdate)(void)
{
    if (s_drg.cb1Flag && (s_drg.crb & 0x01))
        g_m6809DrvLines |= M6809_LINE_FIRQ;
    else
        g_m6809DrvLines &= (uint8_t) ~M6809_LINE_FIRQ;
}

// PIA1 CB1. CRB bit 1 picks the active edge (1 = low-to-high), as mc6821_set_cx1.
void __not_in_flash_func(DragonCartLine)(bool level)
{
    uint8_t l = level ? 1 : 0;
    if (l == s_drg.cartLevel)
        return;
    s_drg.cartLevel = l;
    if (((s_drg.crb & 0x02) ? 1 : 0) == l)
    {
        s_drg.cb1Flag = 1;
        s_drg.firqEdges++;
        DragonFirqUpdate();
    }
}

// The cartridge NMI. A level: M6809CPU_lines turns a rising soft NMI into the core's edge.
void __not_in_flash_func(DragonNmiLine)(bool level)
{
    uint8_t l = level ? 1 : 0;
    if (l == s_drg.nmiLevel)
        return;
    s_drg.nmiLevel = l;
    if (l)
    {
        s_drg.nmiEdges++;
        g_m6809DrvLines |= M6809_LINE_NMI;
    }
    else
        g_m6809DrvLines &= (uint8_t) ~M6809_LINE_NMI;
}

//-------------------------------------------------------------------------------------------------------
// Memory map.
//-------------------------------------------------------------------------------------------------------
static inline uint32_t drgEnt(uint8_t type, uint32_t poolOfs)
{
    return (((uint32_t) type << 24) | (poolOfs & 0x00FFFFFFu));
}

// Split the top block ($FE00-$FFFF) into per-address entries once (devices.c's PTR form: each entry is a
// type plus the address the read path adds the in-block offset to).
static void drgTopBlockPtr(t_M6809CPU *cpu)
{
    if ((cpu->_SRAM.membankPtr[127] >> 24) == MEMBANK_TYPE_PTR)
        return;
    uint32_t ent = cpu->_SRAM.membankPtr[127];
    for (uint32_t a = 0xFE00; a <= 0xFFFF; a++)
        cpu->_PSRAM->memPtr[a] = ent;
    cpu->_SRAM.membankPtr[127] = ((uint32_t) MEMBANK_TYPE_PTR << 24) | 0xFE00u;
}

// One per-address entry of the top block; 'poolOfs' is where addr itself lives in the pool.
static inline void drgTopEnt(t_M6809CPU *cpu, uint16_t addr, uint8_t type, uint32_t poolOfs)
{
    cpu->_PSRAM->memPtr[addr] = drgEnt(type, poolOfs - (addr & (MEMORY_BLOCK_SIZE - 1)));
}

static inline bool drgDosOn(void)
{
    return (DragonDOS_RomMapped());
}

// The RAM block a CPU block reaches in the current map, or -1 (ROM / cartridge / I/O).
static int drgRamBlockOf(uint32_t cpuBlk)
{
    bool ty = (s_drg.model == DRAGON_MODEL_64) && s_drg.samTY;
    if (cpuBlk < 64)
    {
        if (s_drg.model == DRAGON_MODEL_64 && !ty && s_drg.samP)
            return ((int) cpuBlk + 64);                   // P1: the upper 32K at $0000-$7FFF.
        return ((int) cpuBlk);
    }
    if (ty)
        return ((int) cpuBlk);                            // 64K mode ($FE00-$FEFF part of block 127).
    return (-1);
}

// The CPU block a RAM block is visible at now, or -1.
static int drgCpuBlockOf(int ramBlk)
{
    for (uint32_t b = 0; b < 127; b++)
        if (drgRamBlockOf(b) == ramBlk)
            return ((int) b);
    return (-1);
}

// (Re)build one CPU block's entry from the state. Blocks 0-126; block 127 is drgRemapTop.
static void drgMapBlock(t_M6809CPU *cpu, uint32_t blk)
{
    uint32_t addr = blk * MEMORY_BLOCK_SIZE;
    int      rb   = drgRamBlockOf(blk);
    uint32_t ent;

    if (rb >= 0)
    {
        if (!s_drg.virt)
            ent = drgEnt(MEMBANK_TYPE_PHYSICAL, addr);
        else
            ent = drgEnt((s_drg.vb[rb] & DRG_VB_VRAM) ? MEMBANK_TYPE_VRAM : MEMBANK_TYPE_RAM, DRAGON_PS_RAM + (uint32_t) rb * MEMORY_BLOCK_SIZE);
    }
    else if (addr < 0xC000)
    {
        bool rom = s_drg.romSel ? s_drg.haveRomB : s_drg.haveRomA;
        if (s_drg.virt && rom)
            ent = drgEnt(MEMBANK_TYPE_ROM, (s_drg.romSel ? DRAGON_PS_ROMB : DRAGON_PS_ROMA) + (addr - 0x8000));
        else
            ent = drgEnt(MEMBANK_TYPE_PHYSICAL, addr);
    }
    else
    {
        if (drgDosOn())                                   // the 8K DOS ROM, mirrored up to $FEFF.
            ent = drgEnt(MEMBANK_TYPE_ROM, DRAGON_PS_DOS + ((addr - 0xC000) & 0x1FFFu));
        else
            ent = drgEnt(MEMBANK_TYPE_PHYSICAL, addr);
    }
    cpu->_SRAM.membankPtr[blk] = ent;
}

// $FE00-$FEFF (cartridge / 64K-mode RAM) and $FFE0-$FFFF (vectors) of the top block. $FF00-$FFDF is
// set once at init (I/O on the bus, the DOS window FUNC).
static void drgRemapTop(t_M6809CPU *cpu)
{
    bool ty = (s_drg.model == DRAGON_MODEL_64) && s_drg.samTY;
    for (uint32_t a = 0xFE00; a <= 0xFEFF; a++)
    {
        if (ty && s_drg.virt)
            drgTopEnt(cpu, (uint16_t) a, (s_drg.vb[127] & DRG_VB_VRAM) ? MEMBANK_TYPE_VRAM : MEMBANK_TYPE_RAM, DRAGON_PS_RAM + a);
        else if (!ty && drgDosOn())
            drgTopEnt(cpu, (uint16_t) a, MEMBANK_TYPE_ROM, DRAGON_PS_DOS + ((a - 0xC000) & 0x1FFFu));
        else
            drgTopEnt(cpu, (uint16_t) a, MEMBANK_TYPE_PHYSICAL, a);
    }
    bool rom = s_drg.romSel ? s_drg.haveRomB : s_drg.haveRomA;
    for (uint32_t a = 0xFFE0; a <= 0xFFFF; a++)
    {
        if (s_drg.virt && rom)
            drgTopEnt(cpu, (uint16_t) a, MEMBANK_TYPE_ROM, (s_drg.romSel ? DRAGON_PS_ROMB : DRAGON_PS_ROMA) + 0x3FE0u + (a - 0xFFE0));
        else
            drgTopEnt(cpu, (uint16_t) a, MEMBANK_TYPE_PHYSICAL, a);
    }
}

static void drgRemapAll(t_M6809CPU *cpu)
{
    for (uint32_t b = 0; b < 127; b++)
        drgMapBlock(cpu, b);
    drgRemapTop(cpu);
    s_drg.remaps++;
}

// Copy one RAM block from PSRAM to the host (bus writes at the CPU address it is visible at now).
static void drgCopyToHost(t_M6809CPU *cpu, int rb)
{
    int cb = drgCpuBlockOf(rb);
    if (cb < 0)
        return;                                           // not CPU-visible in this map: stays incoherent.
    uint32_t base = (uint32_t) cb * MEMORY_BLOCK_SIZE;
    const uint8_t *src = &cpu->_PSRAM->RAM[DRAGON_PS_RAM + (uint32_t) rb * MEMORY_BLOCK_SIZE];
    uint32_t n = (cb == 127) ? 256u : MEMORY_BLOCK_SIZE;  // never the I/O page.
    for (uint32_t i = 0; i < n; i++)
        M6809CPU_busCycle(cpu, M6809_DESC(M6809_CYC_WRITE, base + i), src[i]);
    s_drg.vb[rb] |= DRG_VB_COHERENT;
    s_drg.vramCopies++;
    s_drg.vramCopyBytes += n;
}

// The displayed RAM blocks from the SAM: base F x 512, the byte count of the V mode (the SAM's row
// counter: 0 = 512 .. 6 = 6144; 7 = DMA, taken as 6144).
static void drgVideoUpdate(t_M6809CPU *cpu)
{
    static const uint16_t vlen[8] = {512, 1024, 2048, 1536, 3072, 3072, 6144, 6144};
    if (!s_drg.virt || s_drg.video != DRG_VIDEO_TRACK)
        return;
    uint32_t mask  = (s_drg.model == DRAGON_MODEL_64) ? 127u : 63u;
    uint32_t first = (uint32_t) s_drg.samF & mask;
    uint32_t count = (vlen[s_drg.samV & 7] + MEMORY_BLOCK_SIZE - 1) / MEMORY_BLOCK_SIZE;
    bool     changed = false;

    // Blocks below $0400 leave VRAM when the display moves off them (the rest stay: sticky).
    for (uint32_t rb = 0; rb < 2; rb++)
    {
        bool inWin = ((rb - first) & mask) < count;
        if (!inWin && (s_drg.vb[rb] & DRG_VB_VRAM))
        {
            s_drg.vb[rb] &= (uint8_t) ~(DRG_VB_VRAM | DRG_VB_COHERENT);
            changed = true;
        }
    }
    for (uint32_t i = 0; i < count; i++)
    {
        int rb = (int) ((first + i) & mask);
        if (!(s_drg.vb[rb] & DRG_VB_VRAM))
        {
            s_drg.vb[rb] |= DRG_VB_VRAM;
            changed = true;
        }
        if (!(s_drg.vb[rb] & DRG_VB_COHERENT))
            drgCopyToHost(cpu, rb);
    }
    s_drg.winFirst = (uint16_t) first;
    s_drg.winCount = (uint16_t) count;
    if (changed)
        drgRemapAll(cpu);
}

// Dragon 64 ROM select: PIA1 PB2 as the outside world sees it (DDR output: the data bit; input: the
// pull-up's 1). 1 = 32K BASIC (ROM A).
static void drgRomSelect(t_M6809CPU *cpu)
{
    if (s_drg.model != DRAGON_MODEL_64)
        return;
    uint8_t pb2 = (s_drg.ddrb & 0x04) ? (s_drg.orb & 0x04) : 0x04;
    uint8_t sel = pb2 ? 0 : 1;
    if (sel != s_drg.romSel)
    {
        s_drg.romSel = sel;
        if (s_drg.virt)
            drgRemapAll(cpu);
    }
}

//-------------------------------------------------------------------------------------------------------
// Physical snoop handlers (called by M6809CPU_cycle after the cycle went to the host).
//-------------------------------------------------------------------------------------------------------
// SAM: $FFC0-$FFDF, even = clear, odd = set; acted on for writes (XRoar's mc6883 does the same).
static uint8_t *__not_in_flash_func(drgSamSnoop)(t_M6809CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return ((uint8_t *) (uintptr_t) data);
    uint8_t bit = (uint8_t) (addr & 1);
    uint8_t reg = (uint8_t) ((addr >> 1) & 0x0F);
    uint8_t oldTY = s_drg.samTY, oldP = s_drg.samP, oldF = s_drg.samF, oldV = s_drg.samV;
    s_drg.samWrites++;
    switch (reg)
    {
        case 0x0: case 0x1: case 0x2:
            s_drg.samV = (uint8_t) ((s_drg.samV & ~(1u << reg)) | (bit << reg));
            break;
        case 0x3: case 0x4: case 0x5: case 0x6: case 0x7: case 0x8: case 0x9:
            s_drg.samF = (uint8_t) ((s_drg.samF & ~(1u << (reg - 3))) | (bit << (reg - 3)));
            break;
        case 0xA: s_drg.samP = bit; break;
        case 0xB: s_drg.samR = (uint8_t) ((s_drg.samR & ~1u) | bit); break;
        case 0xC: s_drg.samR = (uint8_t) ((s_drg.samR & ~2u) | (bit << 1)); break;
        case 0xD: s_drg.samM = (uint8_t) ((s_drg.samM & ~1u) | bit); break;
        case 0xE: s_drg.samM = (uint8_t) ((s_drg.samM & ~2u) | (bit << 1)); break;
        case 0xF: s_drg.samTY = bit; break;
    }
    if (s_drg.model == DRAGON_MODEL_64 && (s_drg.samTY != oldTY || (s_drg.virt && s_drg.samP != oldP)))
        drgRemapAll(cpu);
    if (s_drg.samF != oldF || s_drg.samV != oldV)
        drgVideoUpdate(cpu);
    return (NULL);
}

// PIA1, $FF20-$FF23 (and its mirrors).
static uint8_t *__not_in_flash_func(drgPia1Snoop)(t_M6809CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t reg = (uint8_t) (addr & 3);
    if (read)
    {
        switch (reg)
        {
            case 0:
                if (s_drg.cra & 0x04)
                    data = DragonCMT_ReadBit(data);       // cassette comparator on PA0.
                break;
            case 2:
                if (s_drg.crb & 0x04)                     // PRB read: clears the CB1 flag.
                {
                    s_drg.cb1Flag = 0;
                    DragonFirqUpdate();
                }
                break;
            case 3:
                if (s_drg.cb1Flag)
                    data |= 0x80;                         // the CB1 flag the host PIA never sees.
                break;
            default:
                break;
        }
        return ((uint8_t *) (uintptr_t) data);
    }
    switch (reg)
    {
        case 0:
            if (s_drg.cra & 0x04)
            {
                s_drg.ora = data;
                DragonCMT_Dac(data);
            }
            else
                s_drg.ddra = data;
            break;
        case 1:
        {
            s_drg.cra = (uint8_t) (data & 0x3F);
            uint8_t motor = ((s_drg.cra & 0x38) == 0x38) ? 1 : 0;   // CA2 output, set/reset, high.
            if (motor != s_drg.motor)
            {
                s_drg.motor = motor;
                DragonCMT_Motor(motor != 0);
            }
            break;
        }
        case 2:
            if (s_drg.crb & 0x04) s_drg.orb = data; else s_drg.ddrb = data;
            drgRomSelect(cpu);
            break;
        case 3:
            s_drg.crb = (uint8_t) (data & 0x3F);
            DragonFirqUpdate();
            break;
    }
    return (NULL);
}

//-------------------------------------------------------------------------------------------------------
// Reset of the host machine (the core's reset path calls it with the bus flushed).
//-------------------------------------------------------------------------------------------------------
static void drgHostReset(t_M6809CPU *cpu)
{
    s_drg.resets++;
    s_drg.samV = s_drg.samF = s_drg.samP = s_drg.samR = s_drg.samM = s_drg.samTY = 0;
    s_drg.cra = s_drg.crb = s_drg.ddra = s_drg.ddrb = s_drg.ora = s_drg.orb = 0;
    s_drg.cb1Flag = 0;
    s_drg.cartLevel = 0;
    s_drg.romSel = 0;
    if (s_drg.motor)
    {
        s_drg.motor = 0;
        DragonCMT_Motor(false);
    }
    DragonFirqUpdate();
    DragonDOS_Reset();
    DragonCMT_Reset();
    DragonNmiLine(false);
    // The host's RAM is not ours to vouch for after a reset (power-on contents): every block is
    // re-copied when it is next displayed. VRAM blocks stay VRAM (sticky).
    for (int rb = 0; rb < DRG_RAMBLOCKS; rb++)
    {
        if (s_drg.video == DRG_VIDEO_ALL)
            s_drg.vb[rb] |= DRG_VB_VRAM;
        s_drg.vb[rb] &= (uint8_t) ~DRG_VB_COHERENT;
        if (rb < 2 && s_drg.video == DRG_VIDEO_TRACK)
            s_drg.vb[rb] &= (uint8_t) ~DRG_VB_VRAM;
    }
    if (s_drg.video == DRG_VIDEO_ALL && s_drg.virt)
        for (int rb = 0; rb < (s_drg.model == DRAGON_MODEL_64 ? DRG_RAMBLOCKS : 64); rb++)
            drgCopyToHost(cpu, rb);
    drgRemapAll(cpu);
}

//-------------------------------------------------------------------------------------------------------
// Configuration (Core 1, while the persona JSON is parsed).
//-------------------------------------------------------------------------------------------------------
bool Dragon_Config(t_M6809CPU *cpu, cJSON *driver)
{
    (void) cpu;
    memset(&s_drg, 0, sizeof(s_drg));
    s_drg.configured = true;
    s_drg.model = DRAGON_MODEL_32;
    cJSON *name  = cJSON_GetObjectItem(driver, "name");
    cJSON *model = cJSON_GetObjectItem(driver, "model");
    if (cJSON_IsString(name) && strstr(name->valuestring, "64"))
        s_drg.model = DRAGON_MODEL_64;
    if (cJSON_IsNumber(model))
        s_drg.model = (model->valueint == 64) ? DRAGON_MODEL_64 : DRAGON_MODEL_32;
    else if (cJSON_IsString(model) && strstr(model->valuestring, "64"))
        s_drg.model = DRAGON_MODEL_64;
    cJSON *video = cJSON_GetObjectItem(driver, "video");
    s_drg.video = DRG_VIDEO_TRACK;
    if (cJSON_IsString(video))
    {
        if (strcasecmp(video->valuestring, "all") == 0)       s_drg.video = DRG_VIDEO_ALL;
        else if (strcasecmp(video->valuestring, "none") == 0) s_drg.video = DRG_VIDEO_NONE;
    }

    bool ok = true;
    DragonDOS_ConfigReset();
    cJSON *ifArr = cJSON_GetObjectItem(driver, "if");
    int    ifN   = cJSON_IsArray(ifArr) ? cJSON_GetArraySize(ifArr) : 0;
    for (int i = 0; i < ifN; i++)
    {
        cJSON *ife = cJSON_GetArrayItem(ifArr, i);
        cJSON *ien = cJSON_IsObject(ife) ? cJSON_GetObjectItem(ife, "enable") : NULL;
        cJSON *inm = cJSON_IsObject(ife) ? cJSON_GetObjectItem(ife, "name") : NULL;
        if (!cJSON_IsString(inm) || !((cJSON_IsNumber(ien) && ien->valueint == 1) || cJSON_IsTrue(ien)))
            continue;
        if (strcasecmp(inm->valuestring, "DRAGONDOS") == 0)
            ok &= DragonDOS_Config(ife, DOS_PART_FDC | DOS_PART_CART);
        else if (strcasecmp(inm->valuestring, "DRAGONFDC") == 0)
            ok &= DragonDOS_Config(ife, DOS_PART_FDC);
        else if (strcasecmp(inm->valuestring, "DRAGONCART") == 0)
            ok &= DragonDOS_Config(ife, DOS_PART_CART);
        else if (strcasecmp(inm->valuestring, "CMT-CAS") == 0)
            ok &= DragonCMT_Config(ife);
        else
            debugf("Dragon: interface '%s' is not a Dragon card, ignored\r\n", inm->valuestring);
    }
    return (ok);
}

//-------------------------------------------------------------------------------------------------------
// Persona init (Core 1, after the memory map and the driver table).
//-------------------------------------------------------------------------------------------------------
static int drgRomLoad(t_M6809CPU *cpu, const char *file, uint32_t poolOfs, int maxLen)
{
    int got = M6809CPU_flashRomRead(cpu, file, &cpu->_PSRAM->RAM[poolOfs], maxLen);
    if (got <= 0)
        debugf("Dragon: ROM '%s' is not in the flash ROM store (re-apply the config)\r\n", file);
    return (got);
}

uint8_t *Dragon_Init(t_M6809CPU *cpu, t_drvROMConfig *config)
{
    if (cpu == NULL)
        return (NULL);
    if (!s_drg.configured)                                 // no config callback ran: defaults.
    {
        memset(&s_drg, 0, sizeof(s_drg));
        s_drg.model = DRAGON_MODEL_32;
    }
    s_drg.cpu     = cpu;
    s_drg.virt    = cpu->virtualMode;
    s_drg.cycLast = cpu->_M6809.cycles;
    s_drg.cycExt  = 0;

    // Driver ROMs: [0] = BASIC ROM A (Dragon 32 / D64 32K mode), [1] = ROM B (D64 64K mode). Virtual
    // mode only - a physical Dragon uses its own.
    int romCount = 0;
    for (int d = 0; d < cpu->_drivers.drvCount; d++)
    {
        t_drvConfig *drv = &cpu->_drivers.driver[d];
        if (drv->name == NULL || strncasecmp(drv->name, "Dragon", 6) != 0)
            continue;
        drv->pollPtr = Dragon_Poll;                       // write-back, tape queue, reports.
        if (drv->romConfig == config)
            romCount = drv->romCount;
    }
    if (s_drg.virt)
    {
        if (romCount >= 1 && config[0].romFile)
            s_drg.haveRomA = drgRomLoad(cpu, config[0].romFile, DRAGON_PS_ROMA, 0x4000) > 0;
        if (romCount >= 2 && config[1].romFile && s_drg.model == DRAGON_MODEL_64)
            s_drg.haveRomB = drgRomLoad(cpu, config[1].romFile, DRAGON_PS_ROMB, 0x4000) > 0;
        if (!s_drg.haveRomA)
            debugf("Dragon: virtual mode without a BASIC ROM - $8000-$BFFF and the vectors stay on the host\r\n");
        if (s_drg.model == DRAGON_MODEL_64 && s_drg.haveRomA && !s_drg.haveRomB)
            debugf("Dragon: no 64K-mode ROM (rom[1]) - PB2 low falls back to the host ROM\r\n");
    }

    // The map. Virtual: everything from the state; the I/O page on the bus. Physical: the default map
    // (all PHYSICAL) with the DOS ROM / window overlaid. The I/O page first: the DOS window goes over it.
    drgTopBlockPtr(cpu);
    for (uint32_t a = 0xFF00; a < 0xFFE0; a++)
        drgTopEnt(cpu, (uint16_t) a, MEMBANK_TYPE_PHYSICAL, a);

    // Devices (their config was parsed with the persona).
    DragonDOS_Init(cpu);
    DragonCMT_Init(cpu);
    if (s_drg.video == DRG_VIDEO_ALL)
        for (int rb = 0; rb < DRG_RAMBLOCKS; rb++)
            s_drg.vb[rb] |= DRG_VB_VRAM;
    drgRemapAll(cpu);

    // Snoops: SAM writes and PIA1 (its mirrors: the Dragon 32 decodes $FF20-$FF3F every 4 bytes, the
    // Dragon 64 only where A2 = 0 - XRoar's relaxed_pia1_decode).
    for (uint32_t a = 0xFFC0; a <= 0xFFDF; a++)
        M6809_SET_MEMIO(cpu, a, drgSamSnoop);
    for (uint32_t a = 0xFF20; a <= 0xFF3F; a++)
        if (s_drg.model == DRAGON_MODEL_32 || (a & 4) == 0)
            M6809_SET_MEMIO(cpu, a, drgPia1Snoop);

    g_hostResetHook = drgHostReset;
    drgHostReset(cpu);
    s_drg.resets = 0;

    debugf("Dragon: Dragon %d persona, %s mode%s%s, video %s, DOS %s, cassette %s\r\n", s_drg.model,
           s_drg.virt ? "VIRTUAL" : "PHYSICAL", s_drg.haveRomA ? ", BASIC from PSRAM" : "",
           s_drg.haveRomB ? " (+64K-mode ROM)" : "",
           s_drg.video == DRG_VIDEO_ALL ? "all-RAM write-through" : s_drg.video == DRG_VIDEO_NONE ? "off" : "tracks the SAM",
           DragonDOS_Enabled() ? (DragonDOS_RomMapped() ? "virtual (WD2797 at $FF40 + ROM at $C000)" : "virtual (WD2797 at $FF40)")
                               : (DragonDOS_RomMapped() ? "virtual cartridge ROM only" : "none (host cartridge)"),
           DragonCMT_Enabled() ? "virtual (.cas)" : "host");
    return (NULL);
}

//-------------------------------------------------------------------------------------------------------
// Inter-core responses: one consumer for the persona's devices (each request carries its device's
// context). Anything not ours is left at the head of the queue.
//-------------------------------------------------------------------------------------------------------
static bool dosResponse(const t_CoreMsg *rsp);
static bool cmtResponse(const t_CoreMsg *rsp);

static void __not_in_flash_func(drgDrainResponses)(void)
{
    t_CoreMsg rsp;
    while (queue_try_peek(&s_drg.cpu->responseQueue, &rsp))
    {
        if (!dosResponse(&rsp) && !cmtResponse(&rsp))
            return;
        queue_try_remove(&s_drg.cpu->responseQueue, &rsp);
    }
}

// Core 1 driver poll (~4 times a second): responses, write-back, tape queue, reporting.
uint8_t Dragon_Poll(t_M6809CPU *cpu)
{
    drgDrainResponses();
    DragonDOS_Poll(cpu);
    DragonCMT_Poll(cpu);
    if ((s_drg.winFirst != s_drg.repFirst || s_drg.winCount != s_drg.repCount) && s_drg.video == DRG_VIDEO_TRACK && s_drg.virt)
    {
        s_drg.repFirst = s_drg.winFirst;
        s_drg.repCount = s_drg.winCount;
        debugf("Dragon: display $%04X +%u blocks (V%u), %lu block copies to the host so far\r\n",
               (unsigned) (s_drg.winFirst * MEMORY_BLOCK_SIZE), (unsigned) s_drg.winCount, (unsigned) s_drg.samV,
               (unsigned long) s_drg.vramCopies);
    }
    return (0);
}

#include "drivers/Dragon/DragonDOS.c"
#include "drivers/Dragon/DragonCMT.c"
