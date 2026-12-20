/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            dbgsh.h
// Created:         May 2026
// Author(s):       Philip Smart
// Description:     Debug command shell on USB CDC channel 1.
//                  Provides an interactive debug shell for inspecting Z80 CPU state, memory,
//                  I/O mappings and system status via the second USB serial port.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         May 2026 v1.0 - Initial write.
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
#ifndef DBGSH_H_
#define DBGSH_H_

#include "cpu.h"

#ifdef INCLUDE_DBGSH

// Shell configuration.
#define DBGSH_CHANNEL           1                   // USB CDC channel for the debug shell.
#define DBGSH_LINE_MAX          128                 // Maximum input line length.
#define DBGSH_PROMPT            "dbg> "             // Shell prompt string.
#define DBGSH_MAX_ARGS          8                   // Maximum number of command arguments.
#define DBGSH_OUT_MAX           256                 // Per-line output buffer size.
#define DBGSH_HIST_SIZE         16                  // Number of history entries.
#define DBGSH_HIST_FILE         "dbghist.txt"       // History file on ESP32 SD card.
#define DBGSH_SAVE_INTERVAL_MS  5000                // Auto-save interval in milliseconds.

// Escape sequence parser states.
enum dbgshEscState
{
    DBGSH_ESC_NONE  = 0,                            // Normal input.
    DBGSH_ESC_ESC   = 1,                            // Received ESC (0x1B).
    DBGSH_ESC_CSI   = 2,                            // Received ESC [ (CSI).
    DBGSH_ESC_PARAM = 3,                            // Accumulating numeric parameter.
};

// Shell state.
typedef struct
{
    // Line editing.
    char            lineBuf[DBGSH_LINE_MAX];        // Line input buffer.
    int             lineLen;                        // Number of characters in lineBuf.
    int             cursorPos;                      // Cursor position within lineBuf (0..lineLen).

    // Command history (ring buffer).
    char            history[DBGSH_HIST_SIZE][DBGSH_LINE_MAX]; // History entries.
    int             histHead;                       // Next write slot (0..HIST_SIZE-1).
    int             histCount;                      // Number of valid entries (0..HIST_SIZE).
    int             histIdx;                        // Browse offset from current (-1 = not browsing).
    char            saveBuf[DBGSH_LINE_MAX];        // Saved in-progress line when browsing starts.
    int             saveLen;                        // Length of saved line.

    // Escape sequence parser.
    enum dbgshEscState escState;                    // Current parser state.
    int             escParam;                       // Accumulated numeric parameter.

    // Flags.
    bool            echoEnabled;                    // Echo characters back to terminal.
    bool            promptPending;                  // Need to print prompt on next poll.
    bool            connected;                      // CDC channel was connected on last poll.

    // Persistent history (auto-save to ESP32, restore on boot).
    bool            histDirty;                      // True if history changed since last save.
    bool            histRestored;                   // True once history has been loaded from file.
    uint32_t        lastSaveMs;                     // Timestamp of last auto-save.
} t_DbgShell;

// Command handler function type.
typedef void (*t_DbgShCmdFn)(t_CPU *cpu, int argc, char **argv);

// Command table entry.
typedef struct
{
    const char     *name;                           // Command name.
    const char     *help;                           // One-line help text.
    t_DbgShCmdFn   handler;                        // Handler function.
} t_DbgShCmd;

// Public API.
void dbgshInit(void);
void dbgshPoll(t_CPU *cpu);

#endif // INCLUDE_DBGSH

#endif // DBGSH_H_
