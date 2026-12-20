/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            M6809CPU.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     M6809 CPU - bus glue around the M6809.c core (pico6809).
//                  Owns everything between the core and the socket:
//                    - the memory map, parsed from the persona with the pico6502's JSON schema;
//                    - the PSRAM pool and banking;
//                    - the driver framework (persona functions, ROM capture to flash, driver polls);
//                    - reset, the Core-1 run loop and the debug-shell hooks;
//                    - the per-cycle routing of the core's bus-cycle descriptors (M6809CPU_cycle).
//                  The socket itself is behind the bus-layer API in M6809CPU.h: on the target the
//                  implementation is M6809CPU_bus.inl on the M6809.pio engine, included at the bottom of
//                  this file (design doc phase 5); the simulator links sim/src/bus6809_sim.c instead.
//
//                  Deliberately NOT carried over from M6502CPU.c: the 6502's bus-timing machinery
//                  (ladder, latch, burst, shadow serve, pacing, clock followers) and every BBC knob.
//                  The 6809's timing decisions belong to M6809.pio, which consumes the same
//                  descriptors this file produces (design doc 4.3).
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write: phase 3 of the pico6809 plan.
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

#include "M6809CPU.h"
#include "ESP.h"     // ESP_readFile - the ROM capture at config-apply time.
#include <string.h>
#include <stdlib.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include <pico/multicore.h>
#include <hardware/gpio.h>
#include <hardware/watchdog.h>  // watchdog_update() during the chunked flash-config clear/store.
#include <hardware/vreg.h>      // enum vreg_voltage - per-partition voltage override in the config store.
#include <unistd.h>             // sbrk() for the pre-alloc heap check in the flash-config store.
#include "usb_bridge.h"         // updateFlashBytes() - commit the app-config header to flash.
#include "intercore.h"          // t_CoreMsg / MAX_INTERCORE_QUEUE_SIZE.
#include "devices.h"            // Virtual device framework (shared with the Z80 and 6502 builds).
#include "pcprof.h"             // PCPROF_POLL(): the shared Core-1 PC sampler.

#ifdef BUILD_SIM
// Supplied by the simulator (sim/src/simcore.c).
extern bool simCore1ExitRequested(void);
#endif

//-------------------------------------------------------------------------------------------------------
// Globals.
//-------------------------------------------------------------------------------------------------------
uint8_t           g_m6809MemioMap[65536 / 8];
volatile uint8_t  g_m6809SoftLines[4] __attribute__((aligned(4)));
volatile uint32_t g_m6809CycleCount = 0;
volatile uint32_t g_m6809InstrCount = 0;
volatile uint8_t  g_m6809Model      = M6809_MODEL_MC6809;
void (*g_core0ServiceHook)(void)          = NULL;
void (*g_hostResetHook)(t_M6809CPU *cpu)  = NULL;
volatile uint8_t  g_m6809StartHold = 0;

// Set by Core 0 when service init (FSPI/ESP/OOB) completes; Core 1 holds the host in reset until then,
// so the host's first boot cannot race Core 0's bring-up (the pico6502's cold-boot fix, kept).
volatile uint8_t g_servicesReady = 0;

#ifdef INCLUDE_DBGSH
volatile uint8_t  g_dbgInstrBytes[4];
volatile uint8_t  g_dbgInstrLen;
volatile uint16_t g_dbgBusFetchAddr;
#endif

// True from an LIC-flagged cycle until the next opcode fetch: that fetch is the first byte of a new
// instruction (the debug shell's trace and opcode capture key off it).
static bool s_m6809NewInstr = true;

// Core-voltage lookup for the per-partition config store (each translation unit keeps its own copy,
// matching the Z80 and 6502 layout).
typedef struct { double constant; enum vreg_voltage value; } t_M6809VoltPair;
static const t_M6809VoltPair m6809VoltageMap[] = {
    {0.85, VREG_VOLTAGE_0_85}, {0.90, VREG_VOLTAGE_0_90}, {0.95, VREG_VOLTAGE_0_95},
    {1.00, VREG_VOLTAGE_1_00}, {1.05, VREG_VOLTAGE_1_05}, {1.10, VREG_VOLTAGE_1_10},
    {1.15, VREG_VOLTAGE_1_15}, {1.20, VREG_VOLTAGE_1_20}, {1.25, VREG_VOLTAGE_1_25},
    {1.30, VREG_VOLTAGE_1_30},
    {1.35, VREG_VOLTAGE_1_35}, {1.40, VREG_VOLTAGE_1_40}, {1.50, VREG_VOLTAGE_1_50},
};
static const size_t m6809VoltageMapSize = sizeof(m6809VoltageMap) / sizeof(m6809VoltageMap[0]);

//-------------------------------------------------------------------------------------------------------
// JSON lookup tables. The names are the pico6502's, so a persona's memory map reads the same.
//-------------------------------------------------------------------------------------------------------
static const t_StringValuePair memoryTypeMap[] = {
    {"PHYSICAL", MEMBANK_TYPE_PHYSICAL},
    {"PHYSICALVRAM", MEMBANK_TYPE_PHYSICAL_VRAM},
    {"PHYSICALHW", MEMBANK_TYPE_PHYSICAL_HW},
    {"RAM", MEMBANK_TYPE_RAM},
    {"VRAM", MEMBANK_TYPE_VRAM},
    {"ROM", MEMBANK_TYPE_ROM},
    {"FUNC", MEMBANK_TYPE_FUNC},
};
static const size_t memoryTypeMapSize = sizeof(memoryTypeMap) / sizeof(memoryTypeMap[0]);

// Functions a memory region can name ("func"). None yet: the first will arrive with the Dragon's
// virtual devices.
static const t_FuncMap funcMap[] = {
    {NULL, NULL},
};
static const size_t funcMapSize = 0;

// Post-configuration tasks a memory region can name ("task").
static const t_TaskMap taskMap[] = {
    {"COPYTOPHYSICAL", (t_MemoryTask) M6809CPU_taskMirrorInternalRAMToPhysical},
    {"COPYTORAM", (t_MemoryTask) M6809CPU_taskMirrorPhysicalToInternalRAM},
};
static const size_t taskMapSize = sizeof(taskMap) / sizeof(taskMap[0]);

#include "psramArena.c"             // PSRAM arena: device buffers (the WD2797's disc images), unity build as on the 6502.

// Persona functions, by driver name. The drivers are #included in situ, as on the Z80 and 6502 sides.
#ifdef INCLUDE_OPEN6809_DRIVERS
#include "drivers/Other/Open6809.c"  // Generic/experimenter 6809 persona.
#endif
#ifdef INCLUDE_DRAGON6809_DRIVERS
#include "drivers/Dragon/Dragon.c"   // Dragon 32 / 64 persona + its virtual DragonDOS and cassette.
#endif

static const t_VirtualFuncMap virtualFuncMap[] = {
    #ifdef INCLUDE_OPEN6809_DRIVERS
    {"Open6809", (t_VirtualFunc) Open6809_Init, NULL},
    #endif
    #ifdef INCLUDE_DRAGON6809_DRIVERS
    {"Dragon32", (t_VirtualFunc) Dragon_Init, Dragon_Config},
    {"Dragon64", (t_VirtualFunc) Dragon_Init, Dragon_Config},
    {"Dragon",   (t_VirtualFunc) Dragon_Init, Dragon_Config},   // "model": 32 | 64.
    #endif
    {NULL, NULL, NULL},
};
static const size_t virtualFuncMapSize = (sizeof(virtualFuncMap) / sizeof(virtualFuncMap[0])) - 1;

// Case-insensitive exact-match lookups.
uint8_t M6809CPU_getMemoryType(const char *input)
{
    if (!input)
        return (MEMBANK_TYPE_UNKNOWN);
    for (size_t i = 0; i < memoryTypeMapSize; i++)
        if (strcasecmp(input, memoryTypeMap[i].constant) == 0)
            return (memoryTypeMap[i].value);
    return (MEMBANK_TYPE_UNKNOWN);
}

t_MemoryFunc M6809CPU_getMemoryFunc(const char *funcName)
{
    if (!funcName)
        return (NULL);
    for (size_t i = 0; i < funcMapSize; i++)
        if (strcasecmp(funcName, funcMap[i].funcName) == 0)
            return (funcMap[i].funcPtr);
    return (NULL);
}

t_MemoryTask M6809CPU_getMemoryTask(const char *taskName)
{
    if (!taskName)
        return (NULL);
    for (size_t i = 0; i < taskMapSize; i++)
        if (strcasecmp(taskName, taskMap[i].taskName) == 0)
            return (taskMap[i].taskPtr);
    return (NULL);
}

t_VirtualFunc M6809CPU_getVirtualFunc(const char *funcName)
{
    if (!funcName)
        return (NULL);
    for (size_t i = 0; i < virtualFuncMapSize; i++)
        if (strcasecmp(funcName, virtualFuncMap[i].virtualFuncName) == 0)
            return (virtualFuncMap[i].virtualFuncPtr);
    return (NULL);
}

static t_ConfigFunc m6809GetConfigFunc(const char *funcName)
{
    if (!funcName)
        return (NULL);
    for (size_t i = 0; i < virtualFuncMapSize; i++)
        if (strcasecmp(funcName, virtualFuncMap[i].virtualFuncName) == 0)
            return (virtualFuncMap[i].configFuncPtr);
    return (NULL);
}

// The persona's "cputype" -> M6809_CPUTYPE_*. Accepts the bare part numbers and the vendor-prefixed
// forms (MC6809E, HD6309, HD63C09E, ...). Returns false for anything else.
static bool m6809ParseCpuType(const char *s, uint8_t *out)
{
    static const struct { const char *name; uint8_t type; } types[] = {
        {"6809", M6809_CPUTYPE_6809},    {"mc6809", M6809_CPUTYPE_6809},   {"mc68b09", M6809_CPUTYPE_6809},
        {"6809e", M6809_CPUTYPE_6809E},  {"mc6809e", M6809_CPUTYPE_6809E}, {"mc68b09e", M6809_CPUTYPE_6809E},
        {"6309", M6809_CPUTYPE_6309},    {"hd6309", M6809_CPUTYPE_6309},   {"hd63c09", M6809_CPUTYPE_6309},
        {"6309e", M6809_CPUTYPE_6309E},  {"hd6309e", M6809_CPUTYPE_6309E}, {"hd63c09e", M6809_CPUTYPE_6309E},
    };
    if (s == NULL)
        return (false);
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++)
    {
        if (strcasecmp(s, types[i].name) == 0)
        {
            *out = types[i].type;
            return (true);
        }
    }
    return (false);
}

const char *M6809CPU_cpuTypeName(uint8_t cpuType)
{
    switch (cpuType)
    {
    case M6809_CPUTYPE_6809:  return ("6809");
    case M6809_CPUTYPE_6809E: return ("6809E");
    case M6809_CPUTYPE_6309:  return ("6309");
    case M6809_CPUTYPE_6309E: return ("6309E");
    default:                  return ("?");
    }
}

//-------------------------------------------------------------------------------------------------------
// Configuration: memory map.
//
// Each "memory" entry maps whole 512-byte blocks: {enable, addr, size, type, func, bank, task, file}
// - the pico6502's keys. func/bank/task/file are optional here (the 6502 parser required them all).
// A "file" is read from the per-partition flash ROM store, which parseJSONStore filled at config-apply
// time: Core 1 runs this during cpu_init, before Core 0 has brought the ESP32 link up, so an ESP read
// here would deadlock by construction (the pico6502's sideways-socket no-boot).
//-------------------------------------------------------------------------------------------------------
bool M6809CPU_configMemoryFromJSON(t_M6809CPU *cpu, cJSON *memorymap, size_t items)
{
    bool result = true;

    for (size_t i = 0; i < items; i++)
    {
        cJSON *memoryItem = cJSON_GetArrayItem(memorymap, (int) i);
        if (!cJSON_IsObject(memoryItem))
        {
            debugf("Warning: Memory item %zu is not an object, skipping\n", i);
            continue;
        }

        cJSON *enable = cJSON_GetObjectItem(memoryItem, "enable");
        cJSON *addr   = cJSON_GetObjectItem(memoryItem, "addr");
        cJSON *size   = cJSON_GetObjectItem(memoryItem, "size");
        cJSON *type   = cJSON_GetObjectItem(memoryItem, "type");
        cJSON *func   = cJSON_GetObjectItem(memoryItem, "func");
        cJSON *bank   = cJSON_GetObjectItem(memoryItem, "bank");
        cJSON *task   = cJSON_GetObjectItem(memoryItem, "task");
        cJSON *file   = cJSON_GetObjectItem(memoryItem, "file");

        if (cJSON_IsNumber(enable) && enable->valueint != 1)
            continue;
        if (!cJSON_IsNumber(addr) || !cJSON_IsNumber(size) || !cJSON_IsString(type) ||
            addr->valuedouble < 0 || addr->valuedouble >= 0x10000 ||
            size->valuedouble < MEMORY_BLOCK_SIZE || size->valuedouble > 0x10000)
        {
            debugf("Warning: Invalid or missing fields in memory item %zu, skipping\n", i);
            continue;
        }
        uint32_t bankNo = cJSON_IsNumber(bank) ? (uint32_t) bank->valueint : 0;
        if (bankNo >= MEMORY_PAGE_BANKS)
        {
            debugf("Warning: memory item %zu bank %lu out of range, skipping\n", i, (unsigned long) bankNo);
            continue;
        }

        uint32_t block         = (uint32_t) addr->valuedouble / MEMORY_BLOCK_SIZE;
        uint32_t blockAddr     = block * MEMORY_BLOCK_SIZE;
        uint32_t blockBankAddr = blockAddr + (bankNo * MEMORY_PAGE_SIZE);   // 32-bit: the bank offset survives.
        uint32_t blockSize     = ((uint32_t) size->valuedouble / MEMORY_BLOCK_SIZE) * MEMORY_BLOCK_SIZE;
        if (blockAddr + blockSize > MEMORY_PAGE_SIZE)
            blockSize = MEMORY_PAGE_SIZE - blockAddr;
        uint8_t      memType  = M6809CPU_getMemoryType(type->valuestring);
        const char  *funcName = cJSON_IsString(func) ? func->valuestring : "";
        t_MemoryFunc thisFunc = M6809CPU_getMemoryFunc(funcName);

        if (memType == MEMBANK_TYPE_UNKNOWN)
        {
            debugf("Warning: Unknown memory type '%s' in memory item %zu\r\n", type->valuestring, i);
            continue;
        }
        if (thisFunc == NULL && funcName[0] != '\0')
            debugf("Warning: Unknown function '%s' in memory item %zu, $%04lX-$%04lX will not be serviced.\r\n",
                   funcName, i, (unsigned long) blockAddr, (unsigned long) (blockAddr + blockSize - 1));

        for (uint32_t idx = 0; idx < blockSize; idx++)
            M6809_SET_MEMIO(cpu, blockAddr + idx, ((memType & (MEMBANK_TYPE_PHYSICAL | MEMBANK_TYPE_PHYSICAL_HW)) ? NULL : thisFunc));
        for (uint32_t idx = 0; idx < blockSize / MEMORY_BLOCK_SIZE; idx++)
            cpu->_SRAM.membankPtr[block + idx] = ((uint32_t) memType << 24) | (blockBankAddr + (idx * MEMORY_BLOCK_SIZE));
        debugf("Memory: $%04lX-$%04lX %s (bank %lu)\r\n", (unsigned long) blockAddr,
               (unsigned long) (blockAddr + blockSize - 1), type->valuestring, (unsigned long) bankNo);

        if (cJSON_IsString(file) && file->valuestring[0] != '\0')
        {
            int got = M6809CPU_flashRomRead(cpu, file->valuestring, &cpu->_PSRAM->RAM[blockBankAddr], (int) blockSize);
            if (got <= 0)
            {
                debugf("Error: memory item %zu file '%s' is not in the flash ROM store (re-apply the config)\r\n", i, file->valuestring);
                result = false;
            }
            else
                debugf("Memory: '%s' -> bank %lu:$%04lX, %d bytes\r\n", file->valuestring, (unsigned long) bankNo,
                       (unsigned long) blockAddr, got);
        }

        // Task last, in case it copies a just-loaded image out to the host.
        t_MemoryTask thisTask = M6809CPU_getMemoryTask(cJSON_IsString(task) ? task->valuestring : NULL);
        if (thisTask != NULL)
            thisTask(cpu, blockBankAddr, (uint16_t) blockAddr, (uint16_t) blockSize);
    }

    return (result);
}

//-------------------------------------------------------------------------------------------------------
// Configuration: drivers.
//
// A driver entry: {name, enable, type: "PHYSICAL"|"VIRTUAL", rom: [{file, enable, loadaddr: [{enable,
// position, addr, bank, size}]}], if: [{name, enable, type, rom: [...]}]} - the pico6502 shape. Any
// enabled driver of type VIRTUAL puts the bus into VIRTUAL mode (only PHYSICAL* regions reach the
// socket); otherwise every cycle goes out (PHYSICAL mode, the default).
//-------------------------------------------------------------------------------------------------------
static int m6809ParseRoms(cJSON *romArr, t_drvROMConfig **outCfg)
{
    int n = cJSON_IsArray(romArr) ? cJSON_GetArraySize(romArr) : 0;
    int valid = 0;

    *outCfg = NULL;
    if (n <= 0)
        return (0);
    t_drvROMConfig *cfg = (t_drvROMConfig *) calloc((size_t) n, sizeof(t_drvROMConfig));
    if (cfg == NULL)
        return (0);

    for (int i = 0; i < n; i++)
    {
        cJSON *it = cJSON_GetArrayItem(romArr, i);
        if (!cJSON_IsObject(it))
            continue;
        cJSON *en = cJSON_GetObjectItem(it, "enable");
        if ((cJSON_IsNumber(en) && en->valueint != 1) || cJSON_IsFalse(en))
            continue;
        cJSON *file = cJSON_GetObjectItem(it, "file");
        if (!cJSON_IsString(file) || file->valuestring[0] == '\0')
            continue;

        cJSON *la  = cJSON_GetObjectItem(it, "loadaddr");
        int    nla = cJSON_IsArray(la) ? cJSON_GetArraySize(la) : 0;
        cfg[valid].romFile      = strdup(file->valuestring);
        cfg[valid].romAddrCount = 0;
        if (nla > 0)
        {
            cfg[valid].romAddr = (t_drvROMLoadAddr *) calloc((size_t) nla, sizeof(t_drvROMLoadAddr));
            for (int j = 0; j < nla && cfg[valid].romAddr; j++)
            {
                cJSON *li  = cJSON_GetArrayItem(la, j);
                cJSON *le  = cJSON_IsObject(li) ? cJSON_GetObjectItem(li, "enable") : NULL;
                cJSON *pos = cJSON_IsObject(li) ? cJSON_GetObjectItem(li, "position") : NULL;
                cJSON *ad  = cJSON_IsObject(li) ? cJSON_GetObjectItem(li, "addr") : NULL;
                cJSON *bk  = cJSON_IsObject(li) ? cJSON_GetObjectItem(li, "bank") : NULL;
                cJSON *sz  = cJSON_IsObject(li) ? cJSON_GetObjectItem(li, "size") : NULL;
                if (cJSON_IsNumber(le) && le->valueint != 1)
                    continue;
                if (!cJSON_IsNumber(ad))
                    continue;
                t_drvROMLoadAddr *r = &cfg[valid].romAddr[cfg[valid].romAddrCount++];
                r->position = cJSON_IsNumber(pos) ? (uint32_t) pos->valueint : 0;
                r->addr     = (uint32_t) ad->valueint;
                r->bank     = cJSON_IsNumber(bk) ? (uint16_t) bk->valueint : 0;
                r->size     = cJSON_IsNumber(sz) ? (uint32_t) sz->valueint : 0;
            }
        }
        valid++;
    }
    *outCfg = cfg;
    return (valid);
}

bool M6809CPU_configDriversFromJSON(t_M6809CPU *cpu, cJSON *driversmap, size_t driversCount)
{
    if (driversCount == 0)
    {
        cpu->_drivers.drvCount = 0;
        return (true);
    }
    if (!cpu->_drivers.driver)
        cpu->_drivers.driver = (t_drvConfig *) calloc(driversCount, sizeof(t_drvConfig));
    if (!cpu->_drivers.driver)
    {
        debugf("Warning: Cannot allocate the driver table (%zu drivers), aborting driver config\r\n", driversCount);
        return (false);
    }

    int validDrivers = 0;
    for (size_t d = 0; d < driversCount; d++)
    {
        cJSON *driver = cJSON_GetArrayItem(driversmap, (int) d);
        if (!cJSON_IsObject(driver))
            continue;
        cJSON *en = cJSON_GetObjectItem(driver, "enable");
        if ((cJSON_IsNumber(en) && en->valueint != 1) || cJSON_IsFalse(en))
            continue;
        cJSON *name = cJSON_GetObjectItem(driver, "name");
        if (!cJSON_IsString(name))
        {
            debugf("Error: driver %zu is missing its name\r\n", d);
            continue;
        }
        if (M6809CPU_getVirtualFunc(name->valuestring) == NULL)
        {
            debugf("Error: driver '%s' is not compiled into this build, skipping\r\n", name->valuestring);
            continue;
        }

        t_drvConfig *drv = &cpu->_drivers.driver[validDrivers];
        cJSON *type = cJSON_GetObjectItem(driver, "type");
        drv->isPhysical = !(cJSON_IsString(type) && strcasecmp(type->valuestring, "VIRTUAL") == 0);
        if (!drv->isPhysical)
            cpu->virtualMode = true;
        drv->romCount = m6809ParseRoms(cJSON_GetObjectItem(driver, "rom"), &drv->romConfig);

        // Interfaces: recorded for the INF driver summary and for future cards; none is implemented yet.
        cJSON *ifArr = cJSON_GetObjectItem(driver, "if");
        int    ifN   = cJSON_IsArray(ifArr) ? cJSON_GetArraySize(ifArr) : 0;
        if (ifN > 0)
            drv->ifConfig = (t_drvIFConfig *) calloc((size_t) ifN, sizeof(t_drvIFConfig));
        for (int i = 0; i < ifN && drv->ifConfig; i++)
        {
            cJSON *ife = cJSON_GetArrayItem(ifArr, i);
            cJSON *ien = cJSON_IsObject(ife) ? cJSON_GetObjectItem(ife, "enable") : NULL;
            cJSON *inm = cJSON_IsObject(ife) ? cJSON_GetObjectItem(ife, "name") : NULL;
            cJSON *ity = cJSON_IsObject(ife) ? cJSON_GetObjectItem(ife, "type") : NULL;
            if (!cJSON_IsString(inm) || !((cJSON_IsNumber(ien) && ien->valueint == 1) || cJSON_IsTrue(ien)))
                continue;
            t_drvIFConfig *ifc = &drv->ifConfig[drv->ifCount++];
            ifc->name       = strdup(inm->valuestring);
            ifc->isPhysical = !(cJSON_IsString(ity) && strcasecmp(ity->valuestring, "VIRTUAL") == 0);
            ifc->romCount   = m6809ParseRoms(cJSON_GetObjectItem(ife, "rom"), &ifc->romConfig);
            debugf("Driver %s: interface %s (%s)%s\r\n", name->valuestring, ifc->name, ifc->isPhysical ? "physical" : "virtual",
                   m6809GetConfigFunc(name->valuestring) ? "" : " recorded - this persona has no interface cards");
        }

        drv->name = strdup(name->valuestring);
        debugf("Driver %s: %s, %d ROM(s)\r\n", drv->name, drv->isPhysical ? "PHYSICAL" : "VIRTUAL", drv->romCount);
        // The persona's own keys (and its interface cards), while the JSON is still alive.
        t_ConfigFunc cfgFn = m6809GetConfigFunc(drv->name);
        if (cfgFn != NULL && !cfgFn(cpu, driver))
            debugf("Warning: driver '%s' rejected part of its configuration\r\n", drv->name);
        validDrivers++;
    }
    cpu->_drivers.drvCount = validDrivers;
    return (true);
}

//-------------------------------------------------------------------------------------------------------
// Configuration: the "6809" object for this partition.
//
// rp2350."6809" is an array indexed by the active flash partition ([0] = bootloader, unused), exactly
// as "z80" and "6502" are; a single object is accepted as "whichever partition is running".
//-------------------------------------------------------------------------------------------------------
static cJSON *m6809PartitionObj(cJSON *configRoot, int cfgAppNo)
{
    cJSON *root = cJSON_GetObjectItem(configRoot, "6809");
    if (cJSON_IsArray(root))
    {
        if (cfgAppNo < 0 || cfgAppNo >= cJSON_GetArraySize(root))
            return (NULL);
        return (cJSON_GetArrayItem(root, cfgAppNo));
    }
    return (cJSON_IsObject(root) ? root : NULL);
}

bool M6809CPU_configFromParsedRoot(t_M6809CPU *cpu, cJSON *configRoot, int cfgAppNo)
{
    bool   result = true;
    cJSON *obj    = m6809PartitionObj(configRoot, cfgAppNo);

    if (!cJSON_IsObject(obj))
    {
        debugf("Error: no '6809' configuration object for partition %d\n", cfgAppNo);
        return (false);
    }

    // "cputype": 6809 / 6809e / 6309 / 6309e. The Dragon (the first target) is a 6809E host, so that
    // is the default; an unknown value warns and keeps the default rather than leaving it unset.
    cpu->cpuType = M6809_CPUTYPE_6809E;
    cJSON *cpuType = cJSON_GetObjectItem(obj, "cputype");
    if (cJSON_IsString(cpuType))
    {
        if (!m6809ParseCpuType(cpuType->valuestring, &cpu->cpuType))
            debugf("Warning: unknown 'cputype' \"%s\", defaulting to 6809E.\n", cpuType->valuestring);
    }
    debugf("CPU type: %s\n", M6809CPU_cpuTypeName(cpu->cpuType));

    // Bus mode: physical unless a VIRTUAL driver (below) or "busmode": "virtual" says otherwise.
    cpu->virtualMode = false;
    cJSON *busMode = cJSON_GetObjectItem(obj, "busmode");
    if (cJSON_IsString(busMode) && strcasecmp(busMode->valuestring, "virtual") == 0)
        cpu->virtualMode = true;

    // Read shadow (phase 6, M6809CPU_shadow.inl): "off" (default) | "on" | "verify". Its coherency rules
    // are the Dragon / CoCo (SAM) host's, so other hosts leave it off.
    uint8_t shadowMode = M6809_SHADOW_OFF;
    cJSON *shadow = cJSON_GetObjectItem(obj, "shadow");
    if (cJSON_IsString(shadow))
    {
        if (strcasecmp(shadow->valuestring, "on") == 0)          shadowMode = M6809_SHADOW_ON;
        else if (strcasecmp(shadow->valuestring, "verify") == 0) shadowMode = M6809_SHADOW_VERIFY;
        else if (strcasecmp(shadow->valuestring, "off") != 0)
            debugf("Warning: unknown 'shadow' \"%s\" - the read shadow stays off.\n", shadow->valuestring);
    }
    M6809CPU_shadowSetMode(shadowMode);
    if (shadowMode != M6809_SHADOW_OFF)
        debugf("Read shadow: %s (Dragon/CoCo SAM coherency rules)\n", shadowMode == M6809_SHADOW_VERIFY ? "verify" : "on");

    cJSON *memorymap  = cJSON_GetObjectItem(obj, "memory");
    cJSON *driversmap = cJSON_GetObjectItem(obj, "drivers");
    size_t memCount     = cJSON_IsArray(memorymap) ? (size_t) cJSON_GetArraySize(memorymap) : 0;
    size_t driversCount = cJSON_IsArray(driversmap) ? (size_t) cJSON_GetArraySize(driversmap) : 0;

    result &= M6809CPU_configMemoryFromJSON(cpu, memorymap, memCount);
    result &= M6809CPU_configDriversFromJSON(cpu, driversmap, driversCount);

    // Virtual devices and the interlink netlist (devices.c), after the memory map and the drivers so a
    // device's decode is authoritative over a blanket region.
    devicesConfigFromJSON(cpu, obj);

    debugf("Bus mode: %s\n", cpu->virtualMode ? "VIRTUAL (only PHYSICAL regions reach the socket)"
                                              : "PHYSICAL (every cycle, dummies included, reaches the socket)");
    return (result);
}

// Read a ROM image out of the per-partition FlashRAM store (captured at config-apply time by
// parseJSONStore). The ONLY way a driver may source a file during Core 1 init. Returns bytes copied,
// or -1 when the filename is not in the store.
int M6809CPU_flashRomReadOfs(t_M6809CPU *cpu, const char *fileName, uint8_t *dest, int maxLen, uint32_t ofs)
{
    if (cpu->appConfig == NULL || fileName == NULL || cpu->appConfig->s.configured != FLASH_APP_CONFIGURED_FLAG)
        return (-1);
    for (int idx = 0; idx < cpu->appConfig->s.romCount; idx++)
    {
        if (strcmp(fileName, cpu->appConfig->s.ROMS[idx].filename) == 0)
        {
            if (ofs >= cpu->appConfig->s.ROMS[idx].size)
                return (-1);
            int len = ((int) (cpu->appConfig->s.ROMS[idx].size - ofs) < maxLen) ? (int) (cpu->appConfig->s.ROMS[idx].size - ofs) : maxLen;
            memcpy(dest, (uint8_t *) (FLASH_RAM_BASE + cpu->appConfig->s.ROMS[idx].addr + ofs), (size_t) len);
            return (len);
        }
    }
    return (-1);
}

int M6809CPU_flashRomRead(t_M6809CPU *cpu, const char *fileName, uint8_t *dest, int maxLen)
{
    return (M6809CPU_flashRomReadOfs(cpu, fileName, dest, maxLen, 0));
}

// Configure the emulation from the config stored in FLASH. Unconfigured = false, and the caller runs
// the vanilla drop-in 6809 with the whole address space physical.
bool M6809CPU_configFromJSON(t_M6809CPU *cpu, int cfgAppNo)
{
    t_FlashAppConfigHeader *appConfig = (t_FlashAppConfigHeader *) (FLASH_APP_START_CONFIG_ADDR + ((cfgAppNo - 1) * FLASH_APP_CONFIG_SIZE));

    cpu->appConfig = appConfig;
    if (appConfig->s.configured != FLASH_APP_CONFIGURED_FLAG)
    {
        debugf("CFG: partition %d not configured in flash - using defaults (whole address space physical)\r\n", cfgAppNo);
        return (false);
    }

    cJSON *jsonRoot = cJSON_Parse(appConfig->s.configJSON);
    if (!jsonRoot)
    {
        debugf("CFG: flash configJSON did not parse - using defaults\r\n");
        return (false);
    }
    cJSON *rp2350 = cJSON_GetObjectItem(jsonRoot, "rp2350");
    bool   result = false;
    if (cJSON_IsObject(rp2350))
        result = M6809CPU_configFromParsedRoot(cpu, rp2350, cfgAppNo);
    else
        debugf("CFG: flash config has no 'rp2350' object - using defaults\r\n");
    cJSON_Delete(jsonRoot);
    return (result);
}

// One file into the partition's FlashRAM ROM store (deduplicated). Runs on Core 0 with the ESP link live.
static void m6809CaptureRom(t_FlashAppConfigHeader *appConfig, uint8_t cfgApp, uint32_t *romNextPos, uint8_t **romBuffer, const char *fileName)
{
    if (fileName == NULL || fileName[0] == '\0')
        return;
    for (int idx = 0; idx < appConfig->s.romCount; idx++)
        if (strcmp(appConfig->s.ROMS[idx].filename, fileName) == 0)
            return;
    if (appConfig->s.romCount >= (FLASH_MAX_ROM_IMAGES - 1))
    {
        debugf("Error: no free ROM slots for %s\r\n", fileName);
        return;
    }
    if (*romBuffer == NULL)
    {
        *romBuffer = (uint8_t *) calloc(1, FLASH_MAX_ROM_IMAGE_SIZE);
        if (*romBuffer == NULL)
        {
            debugf("Error: no heap for the ROM staging buffer\r\n");
            return;
        }
    }
    memset(*romBuffer, 0, FLASH_MAX_ROM_IMAGE_SIZE);
    watchdog_update();
    debugf("CFG: reading ROM file %s\r\n", fileName);
    uint8_t *dst = *romBuffer;                       // ESP_readFile advances the pointer it is given.
    int fileSize = ESP_readFile(fileName, NULL, NULL, NULL, &dst, FLASH_MAX_ROM_IMAGE_SIZE, false, 0);
    watchdog_update();
    if (fileSize <= 0)
    {
        debugf("Error: failed to read %s - it will be missing at boot\r\n", fileName);
        return;
    }
    uint32_t flashSize = (((uint32_t) fileSize + FLASH_SECTOR_SIZE - 1) / FLASH_SECTOR_SIZE) * FLASH_SECTOR_SIZE;
    uint32_t limit     = FLASH_APP_START_CONFIG_POS + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_SIZE;
    if ((*romNextPos + flashSize) > limit)
    {
        debugf("Error: %s (%d bytes) exceeds the partition's FlashRAM store\r\n", fileName, fileSize);
        return;
    }
    updateFlashBytes(*romNextPos, *romBuffer, flashSize);
    appConfig->s.ROMS[appConfig->s.romCount].size = (uint32_t) fileSize;
    appConfig->s.ROMS[appConfig->s.romCount].addr = *romNextPos;
    strcpy(appConfig->s.ROMS[appConfig->s.romCount].filename, fileName);
    *romNextPos += flashSize;
    appConfig->s.romCount++;
    debugf("CFG: ROM %s stored (%d bytes)\r\n", fileName, fileSize);
}

static void m6809CaptureRomArray(t_FlashAppConfigHeader *appConfig, uint8_t cfgApp, uint32_t *romNextPos, uint8_t **romBuffer, cJSON *arr)
{
    int n = cJSON_IsArray(arr) ? cJSON_GetArraySize(arr) : 0;
    for (int i = 0; i < n; i++)
    {
        cJSON *it = cJSON_GetArrayItem(arr, i);
        cJSON *en = cJSON_IsObject(it) ? cJSON_GetObjectItem(it, "enable") : NULL;
        cJSON *fl = cJSON_IsObject(it) ? cJSON_GetObjectItem(it, "file") : NULL;
        if ((cJSON_IsNumber(en) && en->valueint != 1) || cJSON_IsFalse(en) || !cJSON_IsString(fl))
            continue;
        m6809CaptureRom(appConfig, cfgApp, romNextPos, romBuffer, fl->valuestring);
    }
}

// Store a machine configuration to FLASH so the next boot reads it (the pico6502's store): the minified
// JSON, the partition's core clock/voltage overrides, and every file the configuration names - driver
// and interface "rom" entries and memory-map "file" entries - captured into the partition's FlashRAM
// store. Runs on Core 0 with Core 1 held.
bool M6809CPU_parseJSONStore(t_M6809CPU *cpu, cJSON *configRoot, uint8_t cfgApp, char *json)
{
    (void) cpu;
    debugf("CFG: store entry, app %d, header %u bytes\r\n", cfgApp, (unsigned) sizeof(t_FlashAppConfigHeader));

    {
        extern char  __HeapLimit;
        char        *heapBrk  = (char *) sbrk(0);
        size_t       freeHeap = (heapBrk && heapBrk < &__HeapLimit) ? (size_t) (&__HeapLimit - heapBrk) : 0;
        if (freeHeap < sizeof(t_FlashAppConfigHeader) + (8u * 1024u))
        {
            debugf("Error: %uKB heap free, the config header needs %uKB - config NOT stored.\r\n",
                   (unsigned) (freeHeap / 1024u), (unsigned) (sizeof(t_FlashAppConfigHeader) / 1024u));
            return (false);
        }
    }

    cJSON *obj = m6809PartitionObj(configRoot, cfgApp);
    if (!cJSON_IsObject(obj))
    {
        debugf("Error: '6809' has no valid object for partition %d\r\n", cfgApp);
        return (false);
    }
    if (strlen(json) >= FLASH_APP_MAX_JSON_SIZE)
    {
        debugf("Error: JSON is > %d bytes, reduce size.\r\n", FLASH_APP_MAX_JSON_SIZE);
        return (false);
    }

    t_FlashAppConfigHeader *appConfig = (t_FlashAppConfigHeader *) malloc(sizeof(t_FlashAppConfigHeader));
    if (appConfig == NULL)
    {
        debugf("Failed to allocate %u bytes for the appConfig struct.\r\n", (unsigned) sizeof(t_FlashAppConfigHeader));
        return (false);
    }
    {
        const size_t chunk = 16u * 1024u;
        uint8_t     *p     = (uint8_t *) appConfig;
        for (size_t done = 0; done < sizeof(t_FlashAppConfigHeader); done += chunk)
        {
            size_t n = sizeof(t_FlashAppConfigHeader) - done;
            memset(p + done, 0, n > chunk ? chunk : n);
            watchdog_update();
        }
    }
    strcpy(appConfig->s.configJSON, json);
    appConfig->s.configured = FLASH_APP_CONFIGURED_FLAG;
    appConfig->s.cpufreq    = 0;
    appConfig->s.psramfreq  = 0;
    appConfig->s.voltage    = 0;
    appConfig->s.romCount   = 0;

    // Per-partition core overrides ("6809"[n].core), as on the Z80 and 6502 sides.
    cJSON *core = cJSON_GetObjectItem(obj, "core");
    if (cJSON_IsObject(core))
    {
        cJSON *voltage   = cJSON_GetObjectItem(core, "voltage");
        cJSON *cpufreq   = cJSON_GetObjectItem(core, "cpufreq");
        cJSON *psramfreq = cJSON_GetObjectItem(core, "psramfreq");
        if (cJSON_IsNumber(voltage))
        {
            size_t i;
            for (i = 0; i < m6809VoltageMapSize; i++)
                if (voltage->valuedouble == m6809VoltageMap[i].constant)
                {
                    appConfig->s.voltage = m6809VoltageMap[i].value;
                    break;
                }
            if (i == m6809VoltageMapSize)
                debugf("Warning: partition 'voltage' (%f) not an allowed value, skipping\r\n", voltage->valuedouble);
        }
        if (cJSON_IsNumber(cpufreq) && (uint32_t) cpufreq->valueint >= 50000000 && (uint32_t) cpufreq->valueint <= 600000000)
            appConfig->s.cpufreq = cpufreq->valueint;
        if (cJSON_IsNumber(psramfreq) && (uint32_t) psramfreq->valueint >= 50000000 && (uint32_t) psramfreq->valueint <= 200000000)
            appConfig->s.psramfreq = psramfreq->valueint;
    }

    // ROM capture: everything Core 1's cpu_init will need, read now while the ESP link is live.
    {
        uint32_t romNextPos = FLASH_APP_START_CONFIG_POS + ((cfgApp - 1) * FLASH_APP_CONFIG_SIZE) + FLASH_APP_CONFIG_HEADER_SIZE;
        uint8_t *romBuffer  = NULL;
        cJSON   *drvArr     = cJSON_GetObjectItem(obj, "drivers");
        int      drvN       = cJSON_IsArray(drvArr) ? cJSON_GetArraySize(drvArr) : 0;
        for (int d = 0; d < drvN; d++)
        {
            cJSON *drv = cJSON_GetArrayItem(drvArr, d);
            cJSON *en  = cJSON_IsObject(drv) ? cJSON_GetObjectItem(drv, "enable") : NULL;
            if (!cJSON_IsObject(drv) || (cJSON_IsNumber(en) && en->valueint != 1) || cJSON_IsFalse(en))
                continue;
            m6809CaptureRomArray(appConfig, cfgApp, &romNextPos, &romBuffer, cJSON_GetObjectItem(drv, "rom"));
            cJSON *ifArr = cJSON_GetObjectItem(drv, "if");
            int    ifN   = cJSON_IsArray(ifArr) ? cJSON_GetArraySize(ifArr) : 0;
            for (int i = 0; i < ifN; i++)
            {
                cJSON *ife = cJSON_GetArrayItem(ifArr, i);
                cJSON *ien = cJSON_IsObject(ife) ? cJSON_GetObjectItem(ife, "enable") : NULL;
                if ((cJSON_IsNumber(ien) && ien->valueint == 1) || cJSON_IsTrue(ien))
                    m6809CaptureRomArray(appConfig, cfgApp, &romNextPos, &romBuffer, cJSON_GetObjectItem(ife, "rom"));
            }
        }
        m6809CaptureRomArray(appConfig, cfgApp, &romNextPos, &romBuffer, cJSON_GetObjectItem(obj, "memory"));
        if (romBuffer)
            free(romBuffer);
    }

    watchdog_update();
    updateFlashBytes(FLASH_APP_START_CONFIG_POS + (FLASH_APP_CONFIG_SIZE * (cfgApp - 1)), (uint8_t *) appConfig, sizeof(t_FlashAppConfigHeader));
    debugf("CFG: app %d COMMITTED to flash - %u bytes of JSON, %d ROM(s)\r\n", cfgApp, (unsigned) strlen(appConfig->s.configJSON), appConfig->s.romCount);
    free(appConfig);
    return (true);
}

//-------------------------------------------------------------------------------------------------------
// Memory tasks.
//-------------------------------------------------------------------------------------------------------
void M6809CPU_taskMirrorPhysicalToInternalRAM(t_M6809CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size)
{
    for (uint32_t idx = 0; idx < size; idx++)
        cpu->_PSRAM->RAM[intAddr + idx] = M6809CPU_readPhysicalMem(cpu, (uint16_t) (extAddr + idx));
}

void M6809CPU_taskMirrorInternalRAMToPhysical(t_M6809CPU *cpu, uint32_t intAddr, uint16_t extAddr, uint16_t size)
{
    for (uint32_t idx = 0; idx < size; idx++)
        M6809CPU_writePhysicalMem(cpu, (uint16_t) (extAddr + idx), cpu->_PSRAM->RAM[intAddr + idx]);
}

//-------------------------------------------------------------------------------------------------------
// Construction.
//-------------------------------------------------------------------------------------------------------
static void m6809InstallCallbacks(t_M6809CPU *cpu)
{
    // m6809_init clears every callback, so these are (re)installed after each init.
    cpu->_M6809.context = cpu;
    cpu->_M6809.cycle   = M6809CPU_cycle;
    cpu->_M6809.linesFn = M6809CPU_lines;
}

void M6809CPU_deinit(t_M6809CPU *cpu)
{
    if (cpu && cpu->_PSRAM)
    {
        free(cpu->_PSRAM);
        cpu->_PSRAM = NULL;
    }
}

// Allocate the PSRAM pool, build the default map (the whole address space physical: a plain CPU in
// the socket) and set up the core. The control structure is static in SRAM, not heap (PSRAM): the
// block map and the registers are read on every cycle.
t_M6809CPU *M6809CPU_init(void)
{
    static t_M6809CPU s_cpu;
    t_M6809CPU *cpu = &s_cpu;
    memset(cpu, 0, sizeof(*cpu));

    m6809_init(&cpu->_M6809, M6809_MODEL_MC6809);
    m6809InstallCallbacks(cpu);
    cpu->cpuType = M6809_CPUTYPE_6809E;

    queue_init(&cpu->requestQueue, sizeof(t_CoreMsg), MAX_INTERCORE_QUEUE_SIZE);
    queue_init(&cpu->responseQueue, sizeof(t_CoreMsg), MAX_INTERCORE_QUEUE_SIZE);

    cpu->_PSRAM = (t_PSRAM *) calloc(1, sizeof(t_PSRAM));
    if (!cpu->_PSRAM)
        return (NULL);
    memset(g_m6809MemioMap, 0, sizeof(g_m6809MemioMap));
    memset((void *) g_m6809SoftLines, 0, sizeof(g_m6809SoftLines));

    for (int idx = 0; idx < MEMORY_PAGE_BLOCKS; idx++)
        cpu->_SRAM.membankPtr[idx] = ((uint32_t) MEMBANK_TYPE_PHYSICAL << 24) | (uint32_t) (idx * MEMORY_BLOCK_SIZE);

    M6809CPU_reset(cpu);
    return (cpu);
}

// Run each configured persona function, in config order.
void M6809CPU_InitDrivers(t_M6809CPU *cpu)
{
    g_hostResetHook = NULL;
    for (int d = 0; d < cpu->_drivers.drvCount; d++)
    {
        t_VirtualFunc fn = M6809CPU_getVirtualFunc(cpu->_drivers.driver[d].name);
        if (fn == NULL)
        {
            debugf("Warning: no persona named \"%s\" - skipping it\n", cpu->_drivers.driver[d].name ? cpu->_drivers.driver[d].name : "(null)");
            continue;
        }
        fn(cpu, cpu->_drivers.driver[d].romConfig);
    }
}

// Select the core model from cputype. m6809_init re-initialises the core (and clears its callbacks),
// so this runs once at Core 1 init before the first reset. The clocking half of cputype (E/Q in or
// out) is the bus layer's: on the target only the self-detect is compared against it for now.
void M6809CPU_applyCpuModel(t_M6809CPU *cpu)
{
    uint8_t model = (cpu->cpuType == M6809_CPUTYPE_6309 || cpu->cpuType == M6809_CPUTYPE_6309E) ? M6809_MODEL_HD6309 : M6809_MODEL_MC6809;
    bool    eMode = (cpu->cpuType == M6809_CPUTYPE_6809E || cpu->cpuType == M6809_CPUTYPE_6309E);

    m6809_init(&cpu->_M6809, model);
    m6809InstallCallbacks(cpu);
    g_m6809Model = model;
    M6809CPU_busAttach(cpu);
    debugf("6809 Core: %s core, %s clocking (E/Q %s)\r\n", model == M6809_MODEL_HD6309 ? "HD6309" : "MC6809",
           eMode ? "external" : "crystal", eMode ? "from the host" : "driven by the board - phase 8, not yet generated");
    #ifndef BUILD_SIM
    if (eMode && cpu->clockDetect != M6809_CLKDET_6809E)
        debugf("6809 Core: WARNING - cputype is a 6809E part but no E clock was seen on GPIO%d at boot\r\n", M6809_PIN_E);
    else if (!eMode && cpu->clockDetect == M6809_CLKDET_6809E)
        debugf("6809 Core: WARNING - E is toggling (a 6809E host) but cputype selects a crystal part - check JP1!\r\n");
    #endif
}

void M6809CPU_reset(t_M6809CPU *cpu)
{
    m6809_reset(&cpu->_M6809);
    s_m6809NewInstr = true;
    #ifdef INCLUDE_DBGSH
    cpu->dbgBpSkipAddr = DBG_BP_NONE;    // a breakpoint on the reset-vector target is honoured.
    #endif
}

void M6809CPU_pollDrivers(t_M6809CPU *cpu)
{
    for (int idx = 0; idx < cpu->_drivers.drvCount; idx++)
        if (cpu->_drivers.driver[idx].pollPtr != NULL)
            cpu->_drivers.driver[idx].pollPtr(cpu);
}

// Reset the host machine. resetHardware = true drives /RESET now (the caller must own the bus);
// false sets forceReset for the Core 1 loop to act on at its next slice - the form Core 0 uses.
void M6809CPU_ForceHostResetActive(t_M6809CPU *cpu, bool resetHardware)
{
    if (!resetHardware)
    {
        cpu->forceReset = true;
        return;
    }
    M6809CPU_busFlush(cpu);
    M6809CPU_busHostReset(cpu, true);
    sleep_ms(250);                       // well past any 6809-era reset circuit's minimum.
    M6809CPU_busHostReset(cpu, false);
    M6809CPU_shadowHostReset();
    M6809CPU_reset(cpu);
    cpu->forceReset = false;
}

// Core 1 init: config from FLASH (no ESP), CPU model, drivers, host reset, then let the board drive
// the bus. Runs on Core 1, so it must not touch FSPI/ESP.
void M6809CPU_cpu_init(t_M6809CPU *cpu)
{
    t_FlashPartitionHeader *flashPart = (t_FlashPartitionHeader *) (FLASH_START_PARTITION_TABLE_ADDR);
    uint8_t app = flashPart->activeApp;
    if (app < 1 || app >= FLASH_APP_MAX_INSTANCES)
        app = 1;

    M6809CPU_configFromJSON(cpu, app);       // false = unconfigured -> vanilla physical passthrough.
    M6809CPU_applyCpuModel(cpu);
    M6809CPU_InitDrivers(cpu);
    M6809CPU_ForceHostResetActive(cpu, true);
    // The bus has been floated since power-on (R66 pulls BUSFLOAT high). The core is ready now.
    M6809CPU_busEnable(cpu, true);
}

//-------------------------------------------------------------------------------------------------------
// Execution stall monitor - the pico6502's, unchanged in behaviour (Core 0 repeating timer sampling
// emulLoopCount; nothing on the Core 1 hot path).
//-------------------------------------------------------------------------------------------------------
#define M6809_STALL_SAMPLE_US  250

static struct repeating_timer m6809StallTimer;

static bool __not_in_flash_func(m6809StallMonSample)(struct repeating_timer *t)
{
    t_M6809CPU *cpu = (t_M6809CPU *) t->user_data;
    if (cpu == NULL || !cpu->stallMon.enabled)
        return (true);
    if (!g_servicesReady)
    {
        cpu->stallMon.lastChangeUs = time_us_32();
        cpu->stallMon.lastLoop     = cpu->emulLoopCount;
        return (true);
    }

    uint32_t now  = time_us_32();
    uint32_t loop = cpu->emulLoopCount;
    if (loop == cpu->stallMon.lastLoop)
    {
        if (M6809CPU_busResetAsserted(cpu))
            cpu->stallMon.resetHeldSamples++;
        return (true);
    }
    uint32_t gap = now - cpu->stallMon.lastChangeUs;
    if ((int32_t) gap < 0)
        gap = 0;                                    // a concurrent stallMonReset moved the base past 'now'.
    cpu->stallMon.lastLoop     = loop;
    cpu->stallMon.lastChangeUs = now;
    cpu->stallMon.gapCount++;
    if (gap > cpu->stallMon.maxGapUs)
    {
        cpu->stallMon.maxGapUs   = gap;
        cpu->stallMon.maxGapAtMs = to_ms_since_boot(get_absolute_time());
    }
    if (gap < cpu->stallMon.minGapUs || cpu->stallMon.minGapUs == 0)
        cpu->stallMon.minGapUs = gap;
    if (gap > 50000)      cpu->stallMon.gapsOver50ms++;
    else if (gap > 10000) cpu->stallMon.gapsOver10ms++;
    else if (gap > 4000)  cpu->stallMon.gapsOver4ms++;
    cpu->stallMon.windowSlices++;
    if (gap > cpu->stallMon.windowMaxUs)
        cpu->stallMon.windowMaxUs = gap;
    if (gap > 4000)
        cpu->stallMon.windowOver4ms++;
    if (gap > 4000 && gap >= cpu->stallMon.maxGapUs)
        cpu->stallMon.reportGapUs = gap;
    return (true);
}

void M6809CPU_stallMonReset(t_M6809CPU *cpu)
{
    if (cpu == NULL)
        return;
    bool wasEnabled = cpu->stallMon.enabled;
    memset(&cpu->stallMon, 0, sizeof(cpu->stallMon));
    cpu->stallMon.enabled      = wasEnabled;
    cpu->stallMon.lastLoop     = cpu->emulLoopCount;
    cpu->stallMon.lastChangeUs = time_us_32();
    cpu->stallMon.startMs      = to_ms_since_boot(get_absolute_time());
}

// Core 0 main loop: report what the sampler found (never from the timer IRQ - debugf takes a mutex).
void M6809CPU_stallMonPoll(t_M6809CPU *cpu)
{
    if (cpu == NULL || !cpu->stallMon.enabled)
        return;
    if (cpu->stallMon.reportGapUs != 0)
    {
        uint32_t gap = cpu->stallMon.reportGapUs;
        cpu->stallMon.reportGapUs = 0;
        debugf("6809 SLOW SLICE: %lu us (baseline %lu us) - execution slower than usual, not halted\r\n",
               (unsigned long) gap, (unsigned long) cpu->stallMon.minGapUs);
    }
    uint32_t nowMs = to_ms_since_boot(get_absolute_time());
    if (cpu->stallMon.windowStartMs == 0)
        cpu->stallMon.windowStartMs = nowMs;
    if ((nowMs - cpu->stallMon.windowStartMs) >= 30000)
    {
        if (cpu->stallMon.windowOver4ms != 0)
            debugf("6809 SLOW SLICE: %lu over 4ms in %lus, worst %lu us (baseline %lu us)\r\n",
                   (unsigned long) cpu->stallMon.windowOver4ms, (unsigned long) ((nowMs - cpu->stallMon.windowStartMs) / 1000),
                   (unsigned long) cpu->stallMon.windowMaxUs, (unsigned long) cpu->stallMon.minGapUs);
        cpu->stallMon.windowOver4ms = 0;
        cpu->stallMon.windowMaxUs   = 0;
        cpu->stallMon.windowSlices  = 0;
        cpu->stallMon.windowStartMs = nowMs;
    }
    // Load the sampler's timestamp BEFORE reading the clock: the sampling timer (an IRQ on the board,
    // another thread in the sim) can advance it in between, and the subtraction would then wrap to a
    // bogus ~71-minute "FROZEN". Clamp a negative difference (the same race the other way) to 0.
    uint32_t lastChange = cpu->stallMon.lastChangeUs;
    uint32_t openGap    = time_us_32() - lastChange;
    if ((int32_t) openGap < 0)
        openGap = 0;
    if (openGap > 1000000 && !cpu->stallMon.frozenReported)
    {
        cpu->stallMon.frozenReported = true;
        if (M6809CPU_busResetAsserted(cpu) || cpu->stallMon.resetHeldSamples != 0)
            debugf("6809 HELD IN RESET: /RESET low during the last %lu ms - not a freeze\r\n", (unsigned long) (openGap / 1000));
        else
            debugf("6809 FROZEN: no execution for %lu ms - emulation has stopped, the machine has not\r\n", (unsigned long) (openGap / 1000));
    }
    else if (openGap < 100000)
    {
        cpu->stallMon.frozenReported   = false;
        cpu->stallMon.resetHeldSamples = 0;
    }
}

void M6809CPU_stallMonStart(t_M6809CPU *cpu)
{
    if (cpu == NULL || cpu->stallMon.enabled)
        return;
    M6809CPU_stallMonReset(cpu);
    cpu->stallMon.enabled = true;
    add_repeating_timer_us(-M6809_STALL_SAMPLE_US, m6809StallMonSample, cpu, &m6809StallTimer);
    debugf("6809 Core: execution stall monitor sampling every %dus\r\n", M6809_STALL_SAMPLE_US);
}

//-------------------------------------------------------------------------------------------------------
// Memory the firmware serves itself (and, for Core 0, the physical case too).
//
// The memioPtr/memPtr tables are keyed by the 16-bit CPU address (never by the entry's low bits, which
// are a pool offset for a banked block - the pico6502's Master no-boot lesson).
//-------------------------------------------------------------------------------------------------------
uint8_t __attribute__((noinline)) __not_in_flash_func(M6809CPU_readMem)(t_M6809CPU *cpu, uint16_t addr, uint32_t membankptr)
{
    uint32_t ramAddr = (membankptr & 0x7FFFFFu) + (addr & (MEMORY_BLOCK_SIZE - 1));
    uint8_t  data    = 0xFF;

    switch (membankptr >> 24)
    {
    case MEMBANK_TYPE_PHYSICAL:
    case MEMBANK_TYPE_PHYSICAL_VRAM:
    case MEMBANK_TYPE_PHYSICAL_HW:
        data = M6809CPU_busCycle(cpu, M6809_DESC(M6809_CYC_READ, addr), 0);
        break;
    case MEMBANK_TYPE_ROM:
    case MEMBANK_TYPE_RAM:
    case MEMBANK_TYPE_VRAM:
        data = cpu->_PSRAM->RAM[ramAddr];
        if (M6809_MEMIO_TEST(addr) && cpu->_PSRAM->memioPtr[addr])
            cpu->_PSRAM->memioPtr[addr](cpu, true, addr, 0);   // tandem function: its value is ignored.
        break;
    case MEMBANK_TYPE_FUNC:
        if (cpu->_PSRAM->memioPtr[addr])
            data = (uint8_t) (uintptr_t) cpu->_PSRAM->memioPtr[addr](cpu, true, addr, 0);
        break;
    case MEMBANK_TYPE_PTR:
        data = M6809CPU_readMem(cpu, addr, cpu->_PSRAM->memPtr[addr]);
        break;
    default:
        break;
    }
    return (data);
}

bool __attribute__((noinline)) __not_in_flash_func(M6809CPU_writeMem)(t_M6809CPU *cpu, uint16_t addr, uint32_t membankptr, uint8_t data)
{
    uint32_t ramAddr = (membankptr & 0x7FFFFFu) + (addr & (MEMORY_BLOCK_SIZE - 1));
    bool     result  = true;

    switch (membankptr >> 24)
    {
    case MEMBANK_TYPE_PHYSICAL:
    case MEMBANK_TYPE_PHYSICAL_VRAM:
    case MEMBANK_TYPE_PHYSICAL_HW:
        M6809CPU_busCycle(cpu, M6809_DESC(M6809_CYC_WRITE, addr), data);
        break;
    case MEMBANK_TYPE_RAM:
    case MEMBANK_TYPE_VRAM:
        cpu->_PSRAM->RAM[ramAddr] = data;
        if (M6809_MEMIO_TEST(addr) && cpu->_PSRAM->memioPtr[addr])
            cpu->_PSRAM->memioPtr[addr](cpu, false, addr, data);
        break;
    case MEMBANK_TYPE_ROM:
        result = false;
        break;
    case MEMBANK_TYPE_FUNC:
        if (cpu->_PSRAM->memioPtr[addr])
            cpu->_PSRAM->memioPtr[addr](cpu, false, addr, data);
        else
            result = false;
        break;
    case MEMBANK_TYPE_PTR:
        result = M6809CPU_writeMem(cpu, addr, cpu->_PSRAM->memPtr[addr], data);
        break;
    default:
        result = false;
        break;
    }
    return (result);
}

// Single physical cycles for Core 0. With Core 1 held nothing else is issuing cycles, so these simply
// queue one descriptor each; the read forms block for their data, the write is flushed so the caller
// can rely on it having happened.
static void m6809ShadowCore0(t_M6809CPU *cpu, uint16_t a, bool write, uint8_t v);

uint8_t M6809CPU_fetchPhysicalMem(t_M6809CPU *cpu, uint16_t addr)
{
    m6809ShadowCore0(cpu, addr, false, 0);
    return (M6809CPU_busCycle(cpu, M6809_DESC(M6809_CYC_FETCH, addr), 0));
}

uint8_t M6809CPU_readPhysicalMem(t_M6809CPU *cpu, uint16_t addr)
{
    m6809ShadowCore0(cpu, addr, false, 0);
    return (M6809CPU_busCycle(cpu, M6809_DESC(M6809_CYC_READ, addr), 0));
}

bool M6809CPU_writePhysicalMem(t_M6809CPU *cpu, uint16_t addr, uint8_t data)
{
    M6809CPU_busCycle(cpu, M6809_DESC(M6809_CYC_WRITE, addr), data);
    M6809CPU_busFlush(cpu);
    m6809ShadowCore0(cpu, addr, true, data);
    return (true);
}

// The read shadow (phase 6): the PHYSICAL route of M6809CPU_cycle below.
#include "M6809CPU_shadow.inl"

//-------------------------------------------------------------------------------------------------------
// The core's callbacks - the hot path. One call per bus cycle.
//
// Routing (see the bus-layer contract in M6809CPU.h):
//   - BA/BS are added from the core's state: SYNC acknowledge (10) from cpu->state, HALT / bus grant
//     (11) from cpu->busAck. The core already sets BS for vector fetches.
//   - DUMMY ($FFFF, no data): to the bus in PHYSICAL mode only.
//   - An address in a PHYSICAL* block: to the bus, read data from the bus.
//   - Anything else is served from the map; in PHYSICAL mode the cycle STILL goes out - a read as a
//     no-capture DISCARD, a write as written (write-through) - so the host sees the real chip's cycle
//     stream.
//   - VRAM (a PSRAM mirror of host video RAM): reads are served from the mirror in either mode, writes
//     go to the mirror AND to the host in either mode - in VIRTUAL mode too, so the host's video
//     hardware (the Dragon's VDG, reading RAM through the SAM) sees what the program draws while every
//     read stays local. A VRAM read in VIRTUAL mode does not reach the bus.
//-------------------------------------------------------------------------------------------------------
t_Mc8 __not_in_flash_func(M6809CPU_cycle)(void *context, t_Mc32 desc, t_Mc8 data)
{
    t_M6809CPU *cpu  = (t_M6809CPU *) context;
    uint32_t    kind = M6809_DESC_KIND(desc);
    t_Mc8       rd;

    if (cpu->_M6809.busAck)
    {
        desc |= M6809_DESC_BA | M6809_DESC_BS;
        if (s_m6809ShadowAny)
            M6809CPU_shadowInvalidate(0, 0xFFFF);       // bus granted: another master may write RAM.
    }
    else if (cpu->_M6809.state == M6809_STATE_SYNC)
        desc |= M6809_DESC_BA;
    else if (desc & M6809_DESC_LIC)
        g_m6809InstrCount++;                            // one LIC-flagged cycle per executed instruction.

    if (kind == M6809_CYC_DUMMY)
    {
        if (!cpu->virtualMode)
            M6809CPU_busCycle(cpu, desc, 0);
        if (desc & M6809_DESC_LIC)
            s_m6809NewInstr = true;
        return (0xFF);
    }

    uint16_t addr = M6809_DESC_ADDR(desc);
    uint32_t mbp  = cpu->_SRAM.membankPtr[addr / MEMORY_BLOCK_SIZE];
    if ((mbp >> 24) == MEMBANK_TYPE_PTR)
        mbp = cpu->_PSRAM->memPtr[addr];                // one level: per-address entries (devices.c).

    if ((mbp >> 24) & MEMBANK_TYPE_PHYSICAL_ANY)
    {
        rd = m6809PhysCycle(cpu, desc, data, mbp >> 24);   // the host's cycle; a read maybe from the shadow
        // Physical snoop (M6809CPU.h): a persona patches the host's byte / shadows the write.
        if (M6809_MEMIO_TEST(addr) && cpu->_PSRAM->memioPtr[addr])
        {
            uint8_t *v = cpu->_PSRAM->memioPtr[addr](cpu, kind != M6809_CYC_WRITE, addr, kind == M6809_CYC_WRITE ? data : rd);
            if (kind != M6809_CYC_WRITE)
                rd = (t_Mc8) (uintptr_t) v;
        }
    }
    else if (kind == M6809_CYC_WRITE)
    {
        if (!cpu->virtualMode || (mbp >> 24) == MEMBANK_TYPE_VRAM)
            M6809CPU_busCycle(cpu, desc, data);         // write-through: the host sees the cycle.
        M6809CPU_writeMem(cpu, addr, mbp, data);
        rd = 0xFF;
    }
    else
    {
        if (!cpu->virtualMode)
            M6809CPU_busCycle(cpu, M6809_DESC_REKIND(desc, M6809_CYC_DISCARD), 0);
        rd = M6809CPU_readMem(cpu, addr, mbp);
    }

    if (kind == M6809_CYC_FETCH && s_m6809NewInstr)
    {
        s_m6809NewInstr = false;
        #ifdef INCLUDE_DBGSH
        g_dbgInstrBytes[0] = rd;
        g_dbgBusFetchAddr  = addr;
        #endif
    }
    if (desc & M6809_DESC_LIC)
        s_m6809NewInstr = true;
    return (rd);
}

// Live line sampler: the socket's /IRQ /FIRQ /NMI /HALT plus every virtual source, sampled at each
// instruction boundary (never a value latched once per slice - the 6502's phantom-IRQ lesson).
//
// A virtual /NMI source posts a LEVEL (M6809_LINE_NMI in its soft-line byte). Its rising edge is also
// reported once as M6809_LINE_NMIEDGE, because a bus layer with M6809_LINECAP_NMIEDGE (the target's, and
// the stage B sim's default) makes the core ignore the NMI level bit. Like the bus layer's edge latch,
// that edge is consumed by the call that sees it: only Core 1's core should sample.
static uint8_t s_softNmiPrev = 0;

t_Mc8 __not_in_flash_func(M6809CPU_lines)(void *context)
{
    t_M6809CPU *cpu = (t_M6809CPU *) context;
    t_Mc8       ln  = M6809CPU_busLines(cpu);
    uint32_t    sw  = M6809_SOFTLINES_ANY();

    if (sw | s_softNmiPrev)
    {
        t_Mc8 soft = (t_Mc8) (sw | (sw >> 8) | (sw >> 16) | (sw >> 24));
        uint8_t nmi = (soft & M6809_LINE_NMI) ? 1 : 0;
        if (nmi && !s_softNmiPrev)
            soft |= M6809_LINE_NMIEDGE;
        s_softNmiPrev = nmi;
        ln |= soft;
    }
    return (ln);
}

// The same view for Core 0 (dbgsh's register display): consumes no edge and never waits.
t_Mc8 M6809CPU_linesPeek(t_M6809CPU *cpu)
{
    t_Mc8    ln = M6809CPU_busLinesPeek(cpu);
    uint32_t sw = M6809_SOFTLINES_ANY();
    return ((t_Mc8) (ln | sw | (sw >> 8) | (sw >> 16) | (sw >> 24)));
}

//-------------------------------------------------------------------------------------------------------
// Core 1 run loop.
//-------------------------------------------------------------------------------------------------------
#ifndef BUILD_SIM
// Hold park, RAM resident: Core 0 erases/programs flash while Core 1 is held, and a flash-resident spin
// would fetch-fault while XIP is exited.
static void __not_in_flash_func(m6809HoldPark)(t_M6809CPU *cpu)
{
    __dsb();
    cpu->holdAck = true;
    while (cpu->hold == true)
        tight_loop_contents();
    cpu->holdAck = false;
}
#endif

void M6809CPU_cpu(t_M6809CPU *cpu)
{
    int pollCnt   = 0;
    int pollLimit = (int) ((0.250 * (double) (cpu->hostClkHz ? cpu->hostClkHz : 1000000)) / M6809_CYCLES_PER_LOOP);
    if (pollLimit < 1)
        pollLimit = 1;

    // Tell Core 0 the emulation core is configured and running (pushed exactly once).
    multicore_fifo_push_blocking(1);

    // Hold the host in reset until Core 0's service init completes (15s ceiling for debugging).
    for (uint32_t waitMs = 0; !g_servicesReady && waitMs < 15000u; waitMs++)
        sleep_ms(1);
    // Then for the persona's Core 0 start-up work (a virtual disc controller reading its images in):
    // the machine must not run before its devices have their media (10s ceiling).
    {
        uint32_t heldMs = 0;
        for (; g_m6809StartHold && heldMs < 10000u; heldMs++)
        {
            #ifdef BUILD_SIM
            if (simCore1ExitRequested())
                return;
            #endif
            sleep_ms(1);
        }
        if (heldMs)
            debugf("6809 Core: start held %lu ms for the persona's devices%s\r\n", (unsigned long) heldMs,
                   g_m6809StartHold ? " (10s ceiling hit)" : "");
        g_m6809StartHold = 0;
    }
    debugf("6809 Core: running%s\r\n", g_servicesReady ? "" : " (services NOT ready - 15s ceiling hit)");

    #ifdef INCLUDE_DBGSH
    cpu->dbgBpSkipAddr = DBG_BP_NONE;
    #endif

    while (1)
    {
        #ifdef BUILD_SIM
        if (simCore1ExitRequested())
            return;
        #endif

        // Core 0 wants the bus: finish what is queued, acknowledge and idle until released.
        if (cpu->hold == true)
        {
            M6809CPU_busFlush(cpu);
            #ifdef BUILD_SIM
            __dsb();
            cpu->holdAck = true;
            while (cpu->hold == true)
            {
                if (simCore1ExitRequested())
                {
                    cpu->holdAck = false;
                    return;
                }
                tight_loop_contents();
            }
            cpu->holdAck = false;
            #else
            m6809HoldPark(cpu);
            #endif
        }

        // Reset from the host (/RESET low) or requested by Core 0. Held while the line is low (5ms
        // debounce, as the pico6502), then the core's reset sequence fetches the vector on a settled bus.
        if (M6809CPU_busResetAsserted(cpu) || cpu->forceReset)
        {
            bool physicalReset = M6809CPU_busResetAsserted(cpu);
            debugf("6809 Core: %s reset (PC=%04X)\r\n", physicalReset ? "physical" : "software", cpu->_M6809.pc);
            cpu->forceReset = false;
            M6809CPU_busFlush(cpu);
            M6809CPU_shadowHostReset();                 // the SAM / PIAs come back in their reset map.
            if (g_hostResetHook)
                g_hostResetHook(cpu);
            devicesReset(cpu);
            uint32_t stableSince = time_us_32();
            while (true)
            {
                if (M6809CPU_busResetAsserted(cpu))
                    stableSince = time_us_32();
                else if ((time_us_32() - stableSince) > 5000u)
                    break;
                #ifdef BUILD_SIM
                if (simCore1ExitRequested())
                    return;
                #endif
                tight_loop_contents();
            }
            M6809CPU_reset(cpu);
            M6809CPU_stallMonReset(cpu);
        }

        if (devicesPresent())
            devicesPoll(cpu);

        // Driver poll slot, roughly every 250ms of host time.
        if (pollCnt++ > pollLimit)
        {
            pollCnt = 0;
            M6809CPU_pollDrivers(cpu);
        }

        #ifdef INCLUDE_DBGSH
        // Single-step, breakpoints or trace: one instruction per pass so the PC can be checked exactly.
        if (cpu->dbgStepCount > 0 || cpu->dbgBpActive || cpu->dbgTraceEnabled)
        {
            // Breakpoint check BEFORE executing (see the pico6502 loop for why), with the one-shot
            // resume skip. Only at an instruction boundary in RUN state: a 6809 TFM, SYNC or CWAI
            // spans many steps with the PC unchanged.
            if (cpu->dbgBpActive && cpu->dbgStepCount == 0 && cpu->_M6809.state == M6809_STATE_RUN)
            {
                uint16_t bpPc = cpu->_M6809.pc;
                bool atBp = false;
                for (int bp = 0; bp < DBG_MAX_BP; bp++)
                    if (cpu->dbgBpUsed[bp] && cpu->dbgBpAddr[bp] == bpPc)
                    {
                        atBp = true;
                        break;
                    }
                if (atBp && cpu->dbgBpSkipAddr != bpPc)
                {
                    cpu->dbgBpHit      = true;
                    cpu->dbgBpHitAddr  = bpPc;
                    cpu->dbgBpSkipAddr = bpPc;
                    cpu->hold          = true;
                    continue;
                }
                if (cpu->dbgBpSkipAddr == bpPc)
                    cpu->dbgBpSkipAddr = DBG_BP_NONE;
            }

            uint16_t prePc = cpu->_M6809.pc;
            if (cpu->dbgStepCount > 0)
            {
                // Single-step: park the interrupt inputs so a step is one instruction, not an
                // interrupt entry. The live sampler is parked too, and the latched requests are
                // restored afterwards so nothing pending is lost.
                t_Mc8   (*savedFn)(void *) = cpu->_M6809.linesFn;
                t_Mc8    savedLines        = cpu->_M6809.lines;
                uint8_t  savedPend         = cpu->_M6809.nmiPending;
                uint8_t  savedLatch        = cpu->_M6809.intLatch;
                uint8_t  savedActive       = cpu->_M6809.intActive;
                cpu->_M6809.linesFn    = NULL;
                cpu->_M6809.lines      = 0;
                cpu->_M6809.nmiPending = 0;
                cpu->_M6809.intLatch   = 0;
                cpu->_M6809.intActive  = 0;
                m6809_run(&cpu->_M6809, 1);
                cpu->_M6809.linesFn    = savedFn;
                cpu->_M6809.lines      = savedLines;
                cpu->_M6809.nmiPending = savedPend;
                cpu->_M6809.intLatch   = savedLatch;
                cpu->_M6809.intActive  = savedActive;
            }
            else
                m6809_run(&cpu->_M6809, 1);
            g_m6809CycleCount = cpu->_M6809.cycles;
            cpu->emulLoopCount++;
            PCPROF_POLL();

            if (cpu->dbgTraceEnabled)
            {
                cpu->dbgTrace[cpu->dbgTraceHead] = ((uint32_t) prePc << 16) | ((uint32_t) g_dbgInstrBytes[0] << 8) | cpu->_M6809.cc;
                cpu->dbgTraceHead = (cpu->dbgTraceHead + 1) % DBG_TRACE_SZ;
                cpu->dbgTraceCount++;
            }

            if (cpu->dbgStepCount > 0)
            {
                cpu->dbgStepCount--;
                if (cpu->dbgStepCount == 0)
                    cpu->hold = true;
            }
        }
        else
        #endif  // INCLUDE_DBGSH
        {
            m6809_run(&cpu->_M6809, M6809_CYCLES_PER_LOOP);
            g_m6809CycleCount = cpu->_M6809.cycles;
            cpu->emulLoopCount++;
            PCPROF_POLL();
        }
    }

    __builtin_unreachable();
}

#ifndef BUILD_SIM
//-------------------------------------------------------------------------------------------------------
// TARGET BUS LAYER - the M6809.pio engine (design doc phase 5).
//
// The implementation lives in M6809CPU_bus.inl so that the timing bench (sim/pio6809) compiles and runs
// the SAME functions against the real M6809.pio on the cycle-accurate PIO emulator. In brief:
//   - init_pio:    BUSFLOAT (GPIO35) high, control inputs, PIO GPIO bases, the /NMI edge catcher.
//   - detectClock: PIO edge count of E on GPIO31 for 2ms (6809E host or not).
//   - busAttach:   per cputype - 6809E (host E/Q, status pins 24-29 out) or 6809 (E/Q generated, 27-29
//                  in) - loads m6809_addr (window placed for sysclk), m6809_latch, m6809_data (+ clock).
//   - busEnable:   BUSFLOAT low only once the engine runs; high again while the core is halted (BA/BS 11).
//   - busCycle:    one table lookup -> one FIFO word; reads block on the latch FIFO, WRITE / DUMMY /
//                  DISCARD return at once. A word that is late becomes a $FFFF late-dummy, in the PIO.
//   - busFlush:    TX FIFO empty, then a late-dummy with nothing queued (PIO0 irq 5).
//-------------------------------------------------------------------------------------------------------
#include "M6809CPU_bus.inl"
#endif  // !BUILD_SIM
