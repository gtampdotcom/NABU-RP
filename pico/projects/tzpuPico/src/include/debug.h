/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            debug.h
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Debug helper macros. When debug disabled, all strings etc wont be compiled into binary
//                  saving significant space.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2024 v1.0 - Initial write of the debug macros.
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
#ifndef DEBUG_H_
#define DEBUG_H_

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <pico/multicore.h>

// Define DEBUG for debug output via the UART->USB bridge. Either set it here or set via make build line.
//#define DEBUG                            1         // DEBUG Mode, 0 = off, 1 = on
#define MAX_DEBUG_BUFFER_SIZE 65536        // Debug buffer size (in PSRAM — survives watchdog resets)
                                           // created prior to flushing out to USB. If output is truncated, suspect buffer length.
#define MAX_STATIC_DEBUG_BUFFER_SIZE 1024  // Maximum size of a debug message when heap is not used. Typically used in bootloader.

#ifdef DEBUG
#ifndef BOOTLOADER
// Buffer in which to build our printf string.
extern char *debugBuffer;
#else
extern char debugBuffer[];
#endif
extern int debugBufferSize;
extern mutex_t debugMutex;
extern volatile bool debugMutexReady;   // False until mutex_init() has run (early boot).

// Logging must never be able to WEDGE.  These macros used to take debugMutex with mutex_enter_blocking(),
// which deadlocks outright if the other core is stopped while holding it - exactly what a config apply does
// when it holds the Z80 core, and a core parked mid-debugf then takes the whole logging path down with it.
// The symptom is the worst kind: total silence, then a watchdog reset 30 seconds later with no clue why.
//
// So: bounded acquire, and if the lock cannot be had within 100ms, write anyway.  A frozen core is not
// concurrently appending, so the race is theoretical, while the deadlock was real and cost a day to find.
// The debugMutexReady test also matters - the macro was taking an uninitialised mutex during early boot.
// Macro to print to the debug channel.
//
// debugWrite(debugBuffer, strlen(debugBuffer));
#ifndef BOOTLOADER
// Core 1 formats into its OWN lock-free ring and never touches debugMutex; Core 0 folds that into the
// main buffer and emits it.  Core 1 is running the emulated Z80, and on a machine whose DRAM is
// refreshed only by the Z80's /RFSH cycles any pause here is a pause in refresh - and Core 0 holds
// this very mutex across the USB write in pollUSBtoUART().  Formatting is NOT the cost (tens of
// microseconds); the lock was.  See dbgCore1Push() in usb_bridge.c.
#define debugf(a, ...)                                                                                                                                         \
    ({                                                                                                                                                         \
        if (get_core_num() == 1)                                                                                                                               \
        {                                                                                                                                                      \
            dbgCore1Push((a), ##__VA_ARGS__);                                                                                                  \
        }                                                                                                                                                      \
        else                                                                                                                                                   \
        {                                                                                                                                                      \
        bool dbgLocked = debugMutexReady ? mutex_enter_timeout_ms(&debugMutex, 100) : false;                                                                                                                     \
        if (debugBuffer != NULL && (debugBufferSize + strlen(a)) < MAX_DEBUG_BUFFER_SIZE - 256)                                                                \
        {                                                                                                                                                      \
            debugBufferSize += dbg_snprintf(&debugBuffer[debugBufferSize],                                                                                     \
                                            (size_t)(MAX_DEBUG_BUFFER_SIZE - debugBufferSize), a, ##__VA_ARGS__);                                          \
            ((volatile uint32_t *) 0x117EF004)[0] = (uint32_t) debugBufferSize;                                                                                \
        }                                                                                                                                                      \
        if (dbgLocked) mutex_exit(&debugMutex);                                                                                                                               \
        }                                                                                                                                                      \
    })
// Core 1 gets a zero-wait attempt: a dropped character is always better than a stalled Z80.
#define debug_putchar(a)                                                                                                                                       \
    ({                                                                                                                                                         \
        bool dbgLocked = debugMutexReady ? mutex_enter_timeout_ms(&debugMutex, get_core_num() == 1 ? 0 : 100) : false;                                          \
        if (dbgLocked && debugBuffer != NULL && (debugBufferSize + 1) < MAX_DEBUG_BUFFER_SIZE - 2)                                                                          \
        {                                                                                                                                                      \
            debugBuffer[debugBufferSize++] = a;                                                                                                                \
        }                                                                                                                                                      \
        if (dbgLocked) mutex_exit(&debugMutex);                                                                                                                               \
    })
#define debug_puts(a)                                                                                                                                          \
    ({                                                                                                                                                         \
        bool dbgLocked = debugMutexReady ? mutex_enter_timeout_ms(&debugMutex, get_core_num() == 1 ? 0 : 100) : false;                                          \
        if (dbgLocked && debugBuffer != NULL && (debugBufferSize + strlen(a)) < MAX_DEBUG_BUFFER_SIZE)                                                                      \
        {                                                                                                                                                      \
            strcpy(&debugBuffer[debugBufferSize], a);                                                                                                          \
            debugBufferSize += strlen(a);                                                                                                                      \
        }                                                                                                                                                      \
        if (dbgLocked) mutex_exit(&debugMutex);                                                                                                                               \
    })
#else
#define debugf(a, ...)                                                                                                                                         \
    ({                                                                                                                                                         \
        bool dbgLocked = debugMutexReady ? mutex_enter_timeout_ms(&debugMutex, 100) : false;                                                                                                                     \
        if ((strlen(a) + strlen(debugBuffer)) < MAX_STATIC_DEBUG_BUFFER_SIZE - 100)                                                                            \
        {                                                                                                                                                      \
            snprintf(&debugBuffer[strlen(debugBuffer)],                                                                                                        \
                     MAX_STATIC_DEBUG_BUFFER_SIZE - strlen(debugBuffer), a, ##__VA_ARGS__);                                                                    \
            debugWrite(debugBuffer, strlen(debugBuffer));                                                                                                      \
        }                                                                                                                                                      \
        if (dbgLocked) mutex_exit(&debugMutex);                                                                                                                               \
    })
#define debug_putchar(a)                                                                                                                                       \
    ({                                                                                                                                                         \
        bool dbgLocked = debugMutexReady ? mutex_enter_timeout_ms(&debugMutex, 100) : false;                                                                                                                     \
        if ((1 + strlen(debugBuffer)) < MAX_STATIC_DEBUG_BUFFER_SIZE - 100)                                                                                    \
        {                                                                                                                                                      \
            debugBuffer[strlen(debugBuffer)] = a;                                                                                                              \
            debugWrite(debugBuffer, 1);                                                                                                                        \
        }                                                                                                                                                      \
        if (dbgLocked) mutex_exit(&debugMutex);                                                                                                                               \
    })
#define debug_puts(a)                                                                                                                                          \
    ({                                                                                                                                                         \
        bool dbgLocked = debugMutexReady ? mutex_enter_timeout_ms(&debugMutex, 100) : false;                                                                                                                     \
        if ((strlen(a) + strlen(debugBuffer)) < MAX_STATIIC_DEBUG_BUFFER_SIZE)                                                                                 \
        {                                                                                                                                                      \
            debugWrite(a, strlen(a));                                                                                                                          \
        }                                                                                                                                                      \
        if (dbgLocked) mutex_exit(&debugMutex);                                                                                                                               \
    })
#endif

// Public Prototypes, defined in usb_bridge module.
int debugWrite(char *, int);
void dbgCore1Push(const char *fmt, ...) __attribute__((format(printf, 1, 2)));  // Core 1: format, no lock.
void dbgCore1Drain(void);                       // Core 0: fold into the main buffer and emit.
extern volatile uint32_t dbgCore1Dropped;
int debugRead(char *, int);
int dbg_sprintf(char *buf, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int dbg_snprintf(char *buf, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int dbg_vsnprintf_pub(char *buf, size_t size, const char *fmt, va_list ap);

#else

#define debug_putchar(a)
#define debug_puts(a)
#define debugf(a, ...)

#endif

// ---------------------------------------------------------------------------
// PSRAM persistent debug log — survives watchdog resets.
// Writes to the last 4KB of PSRAM (0x117FF000). On the next successful boot
// (when USB is online), dump_plog() outputs the captured log.
// Use plogf() in boot-critical code paths where debugf output is lost.
// ---------------------------------------------------------------------------
// Through the uncached alias (0x117FF000 + 0x04000000): the XIP cache is write-back, and a watchdog reset loses
// what is only in it - the log, and that it was cleared, so that an old one came back at each boot.
#define PLOG_ADDR   0x157FF000
#define PLOG_SIZE   3840          // Leave 256 bytes for fault diag at 0x117FFF00
#define PLOG_MAGIC  0x504C4F47    // "PLOG"

typedef struct {
    uint32_t magic;
    uint32_t len;
    char     buf[PLOG_SIZE - 8];
} t_PsramLog;

// Write to the PSRAM log.  This USED to call the libc sprintf with no lock, on the grounds that only
// core 0 reaches it during boot.  That is not true in practice - FSPI.c and ESP.c call plogf() from the
// SPI error paths long after core 1 is running - and the libc sprintf is pico_printf, whose _ntoa_long()
// is exactly where the core 0 HardFault was captured.  It now takes the same mutex debugf() uses and
// formats with the bounded dbg_snprintf(), so the two logging paths can never be inside the formatter
// at the same time.  Before mutex_init() has run only core 0 is alive, so the lock is skipped.
#ifdef DEBUG
// An EXPRESSION, so the caller owns the flag and lock/unlock can agree about it.  Bounded like debugf's:
// a core stopped while holding the mutex must not take the log down with it.
#define PLOG_LOCK()      (debugMutexReady ? mutex_enter_timeout_ms(&debugMutex, 100) : false)
#define PLOG_UNLOCK(l)   do { if (l) mutex_exit(&debugMutex); } while (0)
#define PLOG_FORMAT(d, n, a, ...)   dbg_snprintf((d), (n), a, ##__VA_ARGS__)
#else
#define PLOG_LOCK()      (false)
#define PLOG_UNLOCK(l)   do { (void) (l); } while (0)
#define PLOG_FORMAT(d, n, a, ...)   snprintf((d), (n), a, ##__VA_ARGS__)
#endif

#define plogf(a, ...)                                                          \
    ({                                                                         \
        volatile t_PsramLog *_pl = (volatile t_PsramLog *) PLOG_ADDR;          \
        bool _plLocked = PLOG_LOCK();                                          \
        if (_pl->magic != PLOG_MAGIC)                                          \
        {                                                                      \
            _pl->magic = PLOG_MAGIC;                                           \
            _pl->len = 0;                                                      \
        }                                                                      \
        if (_pl->len < sizeof(_pl->buf) - 256)                                 \
        {                                                                      \
            _pl->len += PLOG_FORMAT((char *) &_pl->buf[_pl->len],              \
                                    sizeof(_pl->buf) - _pl->len, a, ##__VA_ARGS__); \
        }                                                                      \
        PLOG_UNLOCK(_plLocked);                                                \
    })

// Dump PSRAM log to normal debug output, then clear it.
static inline void dump_plog(void)
{
    volatile t_PsramLog *pl = (volatile t_PsramLog *) PLOG_ADDR;
    if (pl->magic == PLOG_MAGIC && pl->len > 0)
    {
        debugf("=== PSRAM boot log from previous boot (%lu bytes) ===\r\n", pl->len);
        // Copy to a null-terminated string and output via debugf
        for (uint32_t i = 0; i < pl->len; i++)
        {
            debug_putchar(pl->buf[i]);
        }
        debugf("\r\n=== end PSRAM boot log ===\r\n");
        pl->magic = 0;  // Clear so we don't show it again
        pl->len = 0;
    }
}

#endif
