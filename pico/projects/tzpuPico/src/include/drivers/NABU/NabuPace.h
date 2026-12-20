// Name:            NabuPace.h
// Description:     NABU PC - The Z80 at its real speed, 3.579545 MHz
//
//                  Virtual memory answers in about one T-state, where a Z80 takes three or four, and T-states without
//                  an access (DJNZ's, 16 bit INC's) took none: programs ran about four times as fast. What waits for
//                  the HCCA, the VDP or an interrupt was right all the same, a counted delay was not (Battleship's and
//                  Rick Dangerous' speech: LD B,13h / DJNZ $). So every opcode waits until the T-states before it have
//                  really passed. Time lost (a slow access, core 0) is made up for, if it was not much.
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
#ifndef NABUPACE_H
#define NABUPACE_H
#include <stdbool.h>
#include <stdint.h>

#define PACE_T              73234u              // 1/256 us in 1024 T-states of 3.579545 MHz.
#define PACE_LATE           (500 * 256)         // 1/256 us behind that is caught up with.
#define PACE_JUMP           4096u               // More T-states than any opcode: the count was started anew.

typedef struct
{
    bool     on, fresh;
    uint32_t cyc, rem;
    uint32_t due;                               // 1/256 us, wraps.
} t_NabuPace;

// At T-state cyc, at time now: true with p->due the time to wait for, false to go on at once.
static inline bool NabuPace_Wait(t_NabuPace *p, uint32_t cyc, uint32_t now)
{
    uint32_t t = cyc - p->cyc;
    p->cyc = cyc;
    if (p->fresh || t > PACE_JUMP)
    {
        p->fresh = false;
        p->rem   = 0;
        p->due   = now;
        return false;
    }
    t = t * PACE_T + p->rem;
    p->rem  = t & 1023;
    p->due += t >> 10;
    int32_t left = (int32_t)(p->due - now);
    if (left < -PACE_LATE || left > (int32_t)(PACE_JUMP * 80))
    {
        p->due = now;
        return false;
    }
    return left > 0;
}
#endif
