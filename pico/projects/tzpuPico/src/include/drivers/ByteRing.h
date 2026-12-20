/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            ByteRing.h
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     DRIVER COMPONENT - single producer, single consumer byte ring.
//                  Shared by the serial chip models (ACIA, USART, Centronics) to bridge the Z80
//                  emulation on Core 1 to the USB service on Core 0. One producer and one consumer per
//                  ring, so no locking is needed; head and tail are volatile and each side updates only
//                  its own index. One slot is kept empty so full and empty are distinguishable.
// Credits:         The same pattern the Z80 SIO model has used since Jul 2026.
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write.
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and/or modify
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

#ifndef BYTERING_H
#define BYTERING_H

#include <stdint.h>
#include <stdbool.h>

#define BYTERING_SIZE       512                    // Must be a power of two.
#define BYTERING_MASK       (BYTERING_SIZE - 1)

typedef struct
{
    volatile uint16_t head;                        // Producer write index.
    volatile uint16_t tail;                        // Consumer read index.
    uint8_t           buf[BYTERING_SIZE];
} t_byteRing;

static inline bool byteRingEmpty(const t_byteRing *r)
{
    return (r->head == r->tail);
}

static inline bool byteRingHasSpace(const t_byteRing *r)
{
    return (((r->head + 1) & BYTERING_MASK) != r->tail);
}

static inline bool byteRingPush(t_byteRing *r, uint8_t b)
{
    uint16_t next = (uint16_t)((r->head + 1) & BYTERING_MASK);

    if (next == r->tail)
        return (false);                            // Full.
    r->buf[r->head] = b;
    r->head = next;
    return (true);
}

static inline bool byteRingPop(t_byteRing *r, uint8_t *b)
{
    if (r->head == r->tail)
        return (false);                            // Empty.
    *b = r->buf[r->tail];
    r->tail = (uint16_t)((r->tail + 1) & BYTERING_MASK);
    return (true);
}

static inline void byteRingReset(t_byteRing *r)
{
    r->head = r->tail = 0;
}

#endif  // BYTERING_H
