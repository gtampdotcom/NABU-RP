/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            DragonDOS.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Virtual DragonDOS controller for the Dragon persona (pico6809) - the Dragon glue
//                  around the host-independent chip model drivers/WD177x.c in its WD2797 variant.
//
//                  What a DragonDOS cartridge is, and what this provides in its place (no cartridge
//                  may be fitted to the host):
//                    - the DOS ROM, 8K at $C000 (mirrored to $FEFF; Dragon.c maps it while the SAM is
//                      in map type 0), from the flash ROM store ("rom" of the "DRAGONDOS" interface);
//                    - the WD2797 at $FF40-$FF43 (mirrored at $FF50) - status/command, track, sector,
//                      data; READY tied high, side from the command's U bit (SSO);
//                    - the latch at $FF48 (mirrored to $FF4F / $FF58-$FF5F): b0-1 drive, b2 motor, b3
//                      density (1 = single), b4 precompensation, b5 NMI enable;
//                    - INTRQ -> /NMI (gated by latch b5, XRoar's dragondos.c), DRQ -> the CART line ->
//                      PIA1 CB1 -> /FIRQ (Dragon.c models the PIA flag: see its header);
//                    - 4 drives of disc images on the SD card: .vdk (12-byte+ "dk" header, cylinders at
//                      +8, heads at +9, write-protect +10 b0) and JVC/.dsk (header = size mod 256:
//                      sectors/track, heads, size code, first sector, all optional; default 18/1/256/1).
//                      Sectors are laid out cylinder, head, sector. 256-byte MFM sectors.
//                  The chip runs in emulated time: the core's E-cycle counter (DragonNow) is its clock,
//                  the byte timer is the core's device timer 1 (devDelay) and the command engine is
//                  ticked from device timer 2 while a command runs, so a transfer takes the cycles it
//                  takes on a real Dragon in either bus mode.
//
//                  Media: drivers/FDImage.c, shared with the WD2797 catalogue device - each image read
//                  whole into its 768K PSRAM slot at boot, dirty sectors written back by the poll, Write
//                  Track growth, and the web GUI Floppy menu (one slot per drive, live disc changes).
//
//                  Stack rule (as the BBC devices): the FUNC handlers, the media callbacks and the
//                  timers run inside m6809_run on Core 1 - no printing there; the poll reports.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
//                  Oct 2026 v1.1 - The image layer moved to drivers/FDImage.c (shared with the WD2797
//                                  device); web GUI Floppy menu and disc changes.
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

// Included by Dragon.c (which has the includes and s_drg).

#include "ESP.h"
#include <hardware/watchdog.h>

#include "drivers/FDImage.h"

#define DOS_TICK_CYCLES  64                           // command engine tick while busy (~72us).

typedef struct
{
    bool        fdcOn;                                // the floppy controller ($FF40 window, drives) is configured.
    bool        cartOn;                               // the virtual cartridge slot ($C000 ROM) is configured.
    uint8_t     speed;                                // WD177x speed: 1 = real timing (default), 0 = fast.
    char        romFile[MAX_IC_FILENAME_LEN];
    bool        haveRom;
    t_WD177x    wd;
    t_WD177xMedia media;
    t_FDImage   img;                                  // the four drives (drivers/FDImage.c).
    uint8_t     latch;
    uint16_t    deferredCmd;                          // a command written while mounting: 0x100 | cmd.
    uint8_t     traceOn;
    uint32_t    nmis, latchWrites, regReads, regWrites;
    uint32_t    lastCmdCount;
} t_DragonDOS;

static t_DragonDOS s_dos;

//-------------------------------------------------------------------------------------------------------
// The chip's clock and timers (emulated E cycles).
//-------------------------------------------------------------------------------------------------------
static uint64_t __not_in_flash_func(dosNowUs)(void *ctx)
{
    (void) ctx;
    return ((DragonNow() * 1000000ull) / DRAGON_E_HZ);
}

static inline uint32_t dosUsToCycles(uint32_t us)
{
    uint32_t c = (uint32_t) (((uint64_t) us * DRAGON_E_HZ + 999999u) / 1000000u);
    return (c ? c : 1u);
}

// Schedule the engine tick while a command is running (device timer 2).
static void __not_in_flash_func(dosKick)(void)
{
    t_WD177x *c = &s_dos.wd;
    if (c->phase == WD177X_PH_IDLE && c->indexIntUs == 0)
        return;
    uint32_t cyc = DOS_TICK_CYCLES;
    if (!c->armed && !c->waitingMedia && c->phase != WD177X_PH_WRITETRACK)
    {
        uint64_t now = dosNowUs(NULL);
        if (c->busyUntilUs > now)
        {
            uint64_t us = c->busyUntilUs - now;
            cyc = dosUsToCycles(us > 60000u ? 60000u : (uint32_t) us);
        }
    }
    if (cyc > 65535u)
        cyc = 65535u;
    if (s_drg.cpu->_M6809.devDelay2 == 0 || s_drg.cpu->_M6809.devDelay2 > cyc)
        s_drg.cpu->_M6809.devDelay2 = (t_Mc16) cyc;
}

static void __not_in_flash_func(dosTickTimer)(void *context)
{
    (void) context;
    wd177x_tick(&s_dos.wd);
    dosKick();
}

static void __not_in_flash_func(dosFireTimer)(void *context)
{
    (void) context;
    wd177x_fire(&s_dos.wd);
    dosKick();
}

static void __not_in_flash_func(dosArm)(void *ctx, uint16_t us)
{
    (void) ctx;
    uint32_t cyc = dosUsToCycles(us);
    s_drg.cpu->_M6809.devDelay = (t_Mc16) (cyc > 65535u ? 65535u : cyc);
}

static void __not_in_flash_func(dosSetIntrq)(void *ctx, bool level)
{
    (void) ctx;
    if (level)
    {
        if (s_dos.latch & 0x20)
        {
            s_dos.nmis++;
            DragonNmiLine(true);
        }
    }
    else
        DragonNmiLine(false);
}

static void __not_in_flash_func(dosSetDrq)(void *ctx, bool level)
{
    (void) ctx;
    DragonCartLine(level);
}

//-------------------------------------------------------------------------------------------------------
// The register window $FF40-$FF5F (FUNC).
//-------------------------------------------------------------------------------------------------------
static void __not_in_flash_func(dosLatchWrite)(uint8_t v)
{
    s_dos.latch = v;
    s_dos.latchWrites++;
    wd177x_setDrive(&s_dos.wd, (uint8_t) (v & 3));
    wd177x_setMotor(&s_dos.wd, (uint8_t) ((v >> 2) & 1));
    wd177x_setDensity(&s_dos.wd, (uint8_t) (((v >> 3) & 1) ^ 1));      // b3: 1 = single density.
}

// The images are still being read in (boot): a command waits - status BUSY - and starts once they are.
static bool __not_in_flash_func(dosDeferred)(void)
{
    if (!s_dos.deferredCmd)
        return (false);
    if (FDImage_Mounting(&s_dos.img))
        drgDrainResponses();                          // the mount job's completion comes this way.
    if (FDImage_Mounting(&s_dos.img))
        return (true);
    uint8_t cmd = (uint8_t) s_dos.deferredCmd;
    s_dos.deferredCmd = 0;
    wd177x_write(&s_dos.wd, WD177X_REG_CMD_STATUS, cmd);
    dosKick();
    return (false);
}

static uint8_t *__not_in_flash_func(dosFunc)(t_M6809CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void) cpu;
    uint8_t v = 0xFF;
    if ((addr & 0x0C) == 0)
    {
        uint8_t reg = (uint8_t) (addr & 3);
        if (read)
        {
            s_dos.regReads++;
            if (reg == WD177X_REG_CMD_STATUS && dosDeferred())
                return ((uint8_t *) (uintptr_t) WD177X_ST_BUSY);
            v = wd177x_read(&s_dos.wd, reg);
        }
        else
        {
            s_dos.regWrites++;
            if (reg == WD177X_REG_CMD_STATUS && (data & 0xF0) != 0xD0 && (FDImage_Mounting(&s_dos.img) || s_dos.deferredCmd))
            {
                s_dos.deferredCmd = (uint16_t) (0x100u | data);
                (void) dosDeferred();
                return (NULL);
            }
            if (reg == WD177X_REG_CMD_STATUS && (data & 0xF0) == 0xD0)
                s_dos.deferredCmd = 0;                // Force Interrupt cancels a waiting command.
            wd177x_write(&s_dos.wd, reg, data);
        }
        dosKick();
    }
    else if (addr & 0x08)
    {
        if (!read)
            dosLatchWrite(data);
    }
    return (read ? (uint8_t *) (uintptr_t) v : NULL);
}

//-------------------------------------------------------------------------------------------------------
// Configuration and mount (the images are read on Core 0: SD access). Two interfaces, either or both:
// DRAGONFDC (DOS_PART_FDC) - the WD2797 + drive latch at $FF40 and drives 1-4; DRAGONCART
// (DOS_PART_CART) - the cartridge ROM at $C000. The original DRAGONDOS is both in one.
//-------------------------------------------------------------------------------------------------------
void DragonDOS_ConfigReset(void)
{
    static const uint32_t slots[DRAGON_DOS_DRIVES] = { DRAGON_PS_DISK0, DRAGON_PS_DISK0 + DRAGON_PS_DISK_SIZE,
                                                       DRAGON_PS_DISK0 + 2u * DRAGON_PS_DISK_SIZE, DRAGON_PS_DISK0 + 3u * DRAGON_PS_DISK_SIZE };
    memset(&s_dos, 0, sizeof(s_dos));
    s_dos.speed = 1;
    FDImage_Setup(&s_dos.img, s_drg.cpu, "DragonDOS", DRAGON_DOS_DRIVES, slots, &s_dos.wd);
}

bool DragonDOS_Config(cJSON *ifObj, uint8_t parts)
{
    if (parts & DOS_PART_FDC)
    {
        s_dos.fdcOn = true;
        cJSON *speed = cJSON_GetObjectItem(ifObj, "speed");
        if (cJSON_IsNumber(speed))
            s_dos.speed = speed->valueint ? 1 : 0;
        cJSON *trace = cJSON_GetObjectItem(ifObj, "trace");
        s_dos.traceOn = (uint8_t) ((cJSON_IsNumber(trace) && trace->valueint) || cJSON_IsTrue(trace));
        cJSON *par = cJSON_GetObjectItem(ifObj, "param");
        int n = cJSON_IsArray(par) ? cJSON_GetArraySize(par) : 0;
        for (int i = 0, d = 0; i < n && d < DRAGON_DOS_DRIVES; i++, d++)
        {
            cJSON *it = cJSON_GetArrayItem(par, i);
            cJSON *en = cJSON_IsObject(it) ? cJSON_GetObjectItem(it, "enable") : NULL;
            cJSON *fl = cJSON_IsObject(it) ? cJSON_GetObjectItem(it, "file") : NULL;
            cJSON *ro = cJSON_IsObject(it) ? cJSON_GetObjectItem(it, "readonly") : NULL;
            if ((cJSON_IsNumber(en) && en->valueint != 1) || cJSON_IsFalse(en) || !cJSON_IsString(fl))
                continue;
            FDImage_SetFile(&s_dos.img, d, fl->valuestring, (cJSON_IsNumber(ro) && ro->valueint) || cJSON_IsTrue(ro));
        }
    }
    if (parts & DOS_PART_CART)
    {
        s_dos.cartOn = true;
        cJSON *roms = cJSON_GetObjectItem(ifObj, "rom");
        int n = cJSON_IsArray(roms) ? cJSON_GetArraySize(roms) : 0;
        for (int i = 0; i < n && !s_dos.romFile[0]; i++)
        {
            cJSON *it = cJSON_GetArrayItem(roms, i);
            cJSON *en = cJSON_IsObject(it) ? cJSON_GetObjectItem(it, "enable") : NULL;
            cJSON *fl = cJSON_IsObject(it) ? cJSON_GetObjectItem(it, "file") : NULL;
            if ((cJSON_IsNumber(en) && en->valueint != 1) || cJSON_IsFalse(en) || !cJSON_IsString(fl))
                continue;
            strncpy(s_dos.romFile, fl->valuestring, sizeof(s_dos.romFile) - 1);
        }
    }
    return (true);
}

// The virtual floppy controller is on (its $FF40 window, its drives).
bool DragonDOS_Enabled(void)
{
    return (s_dos.fdcOn);
}

// A ROM is in the virtual cartridge slot: $C000-$FEFF is served from it (else the host's own port answers).
bool DragonDOS_RomMapped(void)
{
    return (s_dos.cartOn && s_dos.haveRom);
}

// Either interface is in the persona: a WD2797 catalogue device would fight it for the media slots and
// the device timers.
bool DragonDOS_Configured(void)
{
    return (s_dos.fdcOn || s_dos.cartOn);
}

// The controller's register window $FF40-$FF5F: FUNC entries in the (already split) top block, or back
// to the host's bus (the host's own cartridge port answers).
static void dosMapWindow(t_M6809CPU *cpu, bool on)
{
    drgTopBlockPtr(cpu);
    for (uint32_t a = 0xFF40; a <= 0xFF5F; a++)
    {
        if (on)
        {
            cpu->_PSRAM->memPtr[a] = ((uint32_t) MEMBANK_TYPE_FUNC << 24) | a;
            M6809_SET_MEMIO(cpu, a, dosFunc);
        }
        else
        {
            M6809_SET_MEMIO(cpu, a, NULL);
            drgTopEnt(cpu, (uint16_t) a, MEMBANK_TYPE_PHYSICAL, a);
        }
    }
}

// INF payload: the web GUI Cartridge menu (one slot) and the ROM in it.
static void dosCartInfo(int32_t *slots, char *buf, int len)
{
    *slots = s_dos.cartOn ? 1 : 0;
    buf[0] = '\0';
    if (s_dos.haveRom)
    {
        strncpy(buf, s_dos.romFile, (size_t) len - 1);
        buf[len - 1] = '\0';
    }
}

void DragonDOS_Init(t_M6809CPU *cpu)
{
    if (!DragonDOS_Configured())
        return;
    s_dos.img.cpu = cpu;
    if (s_dos.cartOn)
    {
        g_cartInfoHook = dosCartInfo;
        if (s_dos.romFile[0])
            s_dos.haveRom = M6809CPU_flashRomRead(cpu, s_dos.romFile, &cpu->_PSRAM->RAM[DRAGON_PS_DOS], 0x2000) > 0;
        if (s_dos.romFile[0] && !s_dos.haveRom)
            debugf("DragonDOS: cartridge ROM '%s' not in the flash ROM store (re-apply the config) - the slot is empty\r\n", s_dos.romFile);
        debugf("DragonDOS: virtual cartridge slot - %s%s\r\n", s_dos.haveRom ? s_dos.romFile : "empty (the host's cartridge port answers)",
               s_dos.haveRom ? " at $C000" : "");
    }
    if (!s_dos.fdcOn)
        return;
    FDImage_Media(&s_dos.img, &s_dos.media);
    s_dos.media.setIntrq = dosSetIntrq;
    s_dos.media.setDrq   = dosSetDrq;
    s_dos.media.nowUs    = dosNowUs;
    s_dos.media.arm      = dosArm;
    wd177x_init(&s_dos.wd, &s_dos.media, WD177X_2797, s_dos.speed);
    wd177x_setReady(&s_dos.wd, 1);                    // DragonDOS ties READY high.
    s_dos.wd.trace_on = s_dos.traceOn;                // "trace": 1 - commands / results / errors in the poll report.
    cpu->_M6809.devTimer  = dosFireTimer;
    cpu->_M6809.devTimer2 = dosTickTimer;
    dosMapWindow(cpu, true);

    // The web GUI Floppy menu, then the images (Core 0; the CPU start waits for them).
    FDImage_Publish(&s_dos.img);
    if (!FDImage_StartMount(&s_dos.img))
        debugf("DragonDOS: the inter-core queue is full - the images are not mounted\r\n");
    debugf("DragonDOS: virtual floppy controller - WD2797 $FF40, latch $FF48, %d image(s)%s\r\n",
           FDImage_Images(&s_dos.img), s_dos.speed ? "" : ", fast (unthrottled) timing");
}

// The web GUI Cartridge menu: put a ROM from the SD card into the virtual slot ("" = take it out, the
// host's own cartridge port answers $C000-$FEFF again), then cold-start the Dragon, as a cartridge swap
// needs. Core 0, the 6809 held. The slot is 8K at $C000 (mirrored to $FEFF); a longer image keeps its
// first 8K. The floppy controller is not touched: it is its own interface.
bool DragonDOS_ChangeCart(t_M6809CPU *cpu, const char *file)
{
    if (!s_dos.cartOn)
    {
        debugf("DragonDOS: no DRAGONCART interface in this persona - no cartridge slot\r\n");
        return (false);
    }
    if (file && file[0])
    {
        uint32_t size = 0; bool isDir = false;
        if (!ESP_fileSize(file, &size, &isDir) || isDir || size == 0)
        {
            debugf("DragonDOS: cartridge '%s' not found - slot unchanged\r\n", file);
            return (false);
        }
        uint32_t n = size > 0x2000u ? 0x2000u : size;
        uint8_t *rom = PSRAM_UNCACHED(&cpu->_PSRAM->RAM[DRAGON_PS_DOS]);   // Core 0 writes: past the cache.
        memset(rom, 0xFF, 0x2000);
        if (ESP_readFileAt(file, 0, rom, n) != (int) n)
        {
            debugf("DragonDOS: cartridge '%s' unreadable - the slot is empty\r\n", file);
            s_dos.haveRom = false;
            s_dos.romFile[0] = '\0';
        }
        else
        {
            strncpy(s_dos.romFile, file, sizeof(s_dos.romFile) - 1);
            s_dos.romFile[sizeof(s_dos.romFile) - 1] = '\0';
            s_dos.haveRom = true;
            debugf("DragonDOS: cartridge '%s' inserted (%lu bytes%s)\r\n", file, (unsigned long) size, size > 0x2000u ? ", first 8K mapped" : "");
        }
    }
    else
    {
        s_dos.haveRom = false;
        s_dos.romFile[0] = '\0';
        debugf("DragonDOS: cartridge removed - the host's cartridge port answers $C000-$FEFF\r\n");
    }
    if (s_dos.fdcOn)
    {
        wd177x_reset(&s_dos.wd);
        dosLatchWrite(0);
        DragonNmiLine(false);
    }
    DragonCartLine(false);
    drgRemapAll(cpu);                                 // the $C000-$FEFF window follows DragonDOS_RomMapped().
    // A cold start, as after a power cycle: BASIC only looks for a cartridge (and DragonDOS only hooks
    // itself in) when RSTFLG ($0071) is not $55, and a warm start would keep the old DOS's RAM hooks.
    M6809CPU_writePhysicalMem(cpu, 0x0071, 0x00);
    if (s_drg.virt)
        PSRAM_UNCACHED(&cpu->_PSRAM->RAM[DRAGON_PS_RAM])[0x0071] = 0x00;
    M6809CPU_ForceHostResetActive(cpu, false);        // Core 1 resets the Dragon when it is released.
    return (s_dos.haveRom);
}

void DragonDOS_Reset(void)
{
    if (!DragonDOS_Enabled())
        return;
    wd177x_reset(&s_dos.wd);
    dosLatchWrite(0);
    DragonCartLine(false);
    DragonNmiLine(false);
}

//-------------------------------------------------------------------------------------------------------
// Write-back and reporting (driver poll, Core 1).
//-------------------------------------------------------------------------------------------------------
static bool dosResponse(const t_CoreMsg *rsp)
{
    return (FDImage_Response(&s_dos.img, rsp));
}

void DragonDOS_Poll(t_M6809CPU *cpu)
{
    (void) cpu;
    if (!DragonDOS_Enabled())
        return;
    if (!FDImage_Mounting(&s_dos.img))
        (void) dosDeferred();
    // "trace": the chip's event ring (commands with track/sector, status at completion, errors, latch
    // selections), byte transfers left out.
    if ((uint16_t) (s_dos.wd.trHead - s_dos.wd.trTail) > 256u)
        s_dos.wd.trTail = (uint16_t) (s_dos.wd.trHead - 256u);   // overrun: the newest 256.
    while (s_dos.traceOn && s_dos.wd.trTail != s_dos.wd.trHead)
    {
        uint32_t e = s_dos.wd.trace[s_dos.wd.trTail & 255];
        s_dos.wd.trTail++;
        uint8_t k = (uint8_t) (e >> 24), a = (uint8_t) (e >> 16);
        uint16_t b = (uint16_t) e;
        if (k == WD177X_TR_CMD)
            debugf("DragonDOS: cmd %02X (T%u S%u) drive %u side %u head at %u\r\n", a, b >> 8, b & 0xFF, s_dos.wd.drive + 1,
                   s_dos.wd.side, s_dos.wd.headTrack[s_dos.wd.drive]);
        else if (k == WD177X_TR_INTRQ && a)
            debugf("DragonDOS:   done, status %02X\r\n", b & 0xFF);
        else if (k == WD177X_TR_ERR)
            debugf("DragonDOS:   error %02X %04X\r\n", a, b);
        else if (k == WD177X_TR_SEL)
            debugf("DragonDOS:   select %s %u\r\n", a == 0 ? "drive" : a == 1 ? "side" : "mfm", b);
    }
    if (s_dos.wd.cmdCount != s_dos.lastCmdCount && s_dos.wd.phase == WD177X_PH_IDLE)
    {
        s_dos.lastCmdCount = s_dos.wd.cmdCount;
        debugf("DragonDOS: %lu commands (%lu errors, %lu RNF/seek errors), %lu NMIs, %lu DRQs\r\n",
               (unsigned long) s_dos.wd.cmdCount, (unsigned long) s_dos.wd.errors, (unsigned long) s_dos.wd.rnf,
               (unsigned long) s_dos.nmis, (unsigned long) s_dos.wd.drqs);
    }
    FDImage_Poll(&s_dos.img);                         // write-back + the per-drive report.
}

void DragonDOS_Status(void)
{
    if (!DragonDOS_Configured())
    {
        debugf("DragonDOS: not configured\r\n");
        return;
    }
    if (s_dos.cartOn)
        debugf("DragonDOS: cartridge slot %s\r\n", s_dos.haveRom ? s_dos.romFile : "empty (host port)");
    if (!s_dos.fdcOn)
        return;
    debugf("DragonDOS: ROM %s, latch %02X (drive %u, motor %s, %s density, NMI %s), WD2797 status %02X track %u sector %u, phase %s\r\n",
           s_dos.haveRom ? s_dos.romFile : "(missing)", s_dos.latch, (s_dos.latch & 3) + 1, (s_dos.latch & 4) ? "on" : "off",
           (s_dos.latch & 8) ? "single" : "double", (s_dos.latch & 0x20) ? "enabled" : "disabled", s_dos.wd.status,
           s_dos.wd.track, s_dos.wd.sector, wd177x_phaseName(s_dos.wd.phase));
    FDImage_Status(&s_dos.img);
}
