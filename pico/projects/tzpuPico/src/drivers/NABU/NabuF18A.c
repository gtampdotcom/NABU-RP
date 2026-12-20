/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuF18A.c
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - The F18A as the consoles' VDPs use it
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "Z80CPU.h"
#include <string.h>
#include <pico/stdlib.h>
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuConsole.h"
#include "drivers/NABU/NabuF18A.h"

// What it has.
uint8_t   phys[0x4000];
uint8_t   physReg[64];
bool      physRegKnown[64];
uint16_t  physPal[64];
bool     f18V9938;                                     // It may have what only a V9938 has (NabuMsx2V99.inl).
bool     f18Restore;
uint32_t f18Writes;                                     // For the log: what went to the VDP.

void __func_in_RAM(f18Ctl)(t_Z80CPU *cpu, uint8_t data)
{
    f18Writes++;
    Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_CTRL, data);
}

// The queue: 80h + register, value; 40h + address high, low, count, bytes; 0, count, bytes for the data port.
uint8_t *f18Q;
uint32_t f18QLen;
#ifdef NABU_HOST
static uint32_t f18QAt;                                 // f18QSome()'s place.
#endif
bool     f18QOn;

void __func_in_RAM(f18QFlush)(t_Z80CPU *cpu)
{
#ifdef NABU_HOST
    const uint8_t *p = f18Q + f18QAt, *end = f18Q + f18QLen;
    f18QAt = 0;
#else
    const uint8_t *p = f18Q, *end = f18Q + f18QLen;
#endif
    f18QOn  = false;
    f18QLen = 0;
    while (p < end)
    {
        uint8_t k = *p++;
        if (k & 0x80)
        {
            f18Ctl(cpu, *p++);
            f18Ctl(cpu, k);
            continue;
        }
        if (k & 0x40)
        {
            f18Ctl(cpu, *p++);
            f18Ctl(cpu, k);
        }
        int n = *p++;
        f18Writes += (uint32_t)n;
        while (n-- > 0)
            Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, *p++);
    }
}

#ifdef NABU_HOST
void f18QSome(t_Z80CPU *cpu, int writes)
{
    uint32_t at = f18QAt, w0 = f18Writes;
    while (at < f18QLen && (f18Writes - w0 < (uint32_t)writes || (f18Q[at] & 0xC0) != 0x40))   // Colours in one go.
    {
        uint8_t k = f18Q[at++];
        if (k & 0xC0)
        {
            f18Ctl(cpu, f18Q[at++]);
            f18Ctl(cpu, k);
            if (k & 0x80)
                continue;
        }
        int n = f18Q[at++];
        f18Writes += (uint32_t)n;
        while (n-- > 0)
            Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, f18Q[at++]);
    }
    if (at >= f18QLen)
        at = f18QLen = 0;
    f18QAt = at;
}
#endif

static void __func_in_RAM(f18QAdd)(t_Z80CPU *cpu, uint8_t k, int low, const uint8_t *data, uint32_t n)
{
#ifdef NABU_HOST
    if (f18QLen == 0)
        f18QAt = 0;
#endif
    if (f18QLen + n + 3 > F18_QUEUE)                    // Never that many; if so, as without.
    {
        f18QFlush(cpu);
        f18QOn = true;
    }
    f18Q[f18QLen++] = k;
    if (low >= 0)
        f18Q[f18QLen++] = (uint8_t)low;
    if (!(k & 0x80))
    {
        f18Q[f18QLen++] = (uint8_t)n;
        memcpy(&f18Q[f18QLen], data, n);
        f18QLen += n;
    }
}

void f18RegNow(t_Z80CPU *cpu, uint8_t r, uint8_t data)
{
    if (f18QOn)
        f18QAdd(cpu, 0x80 | r, data, NULL, 0);
    else
    {
        f18Ctl(cpu, data);
        f18Ctl(cpu, 0x80 | r);
    }
    physReg[r]      = data;
    physRegKnown[r] = true;
}

void __func_in_RAM(f18Reg)(t_Z80CPU *cpu, uint8_t r, uint8_t data)
{
    if (!physRegKnown[r] || physReg[r] != data)
        f18RegNow(cpu, r, data);
}

// Writes what differs. A few bytes that do not cost less than another address.
void __func_in_RAM(f18Put)(t_Z80CPU *cpu, uint32_t addr, const uint8_t *data, uint32_t len)
{
    uint32_t i = 0;

    while (i < len)
    {
        if (phys[addr + i] == data[i])
        {
            i++;
            continue;
        }
        uint32_t end = i + 1, same = 0;
        for (uint32_t k = end; k < len && same < 4; k++)
        {
            if (phys[addr + k] != data[k])
            {
                end  = k + 1;
                same = 0;
            }
            else
            {
                same++;
            }
        }
        if (f18QOn)
        {
            while (i < end)
            {
                uint32_t n = end - i > 255 ? 255 : end - i;
                f18QAdd(cpu, (uint8_t)(0x40 | ((addr + i) >> 8)), (uint8_t)(addr + i), &data[i], n);
                memcpy(&phys[addr + i], &data[i], n);
                i += n;
            }
            continue;
        }
        f18Ctl(cpu, (uint8_t)(addr + i));
        f18Ctl(cpu, (uint8_t)(0x40 | ((addr + i) >> 8)));
        f18Writes += end - i;
        for (; i < end; i++)
        {
            Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, data[i]);
            phys[addr + i] = data[i];
        }
    }
}

void f18Colour(t_Z80CPU *cpu, uint8_t first, const uint16_t *rgb, int count)
{
    f18RegNow(cpu, 47, 0xC0 | first);
    for (int i = 0; i < count; i++)
    {
        uint8_t two[2] = { (uint8_t)(rgb[i] >> 8), (uint8_t)rgb[i] };
        if (f18QOn)
            f18QAdd(cpu, 0, -1, two, 2);
        else
        {
            Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, two[0]);
            Z80CPU_writePhysicalIO(cpu, NABU_IO_VDP_DATA, two[1]);
        }
        physPal[(first + i) & 63] = rgb[i];
    }
    f18RegNow(cpu, 47, 0);
}

void __func_in_RAM(f18Palette)(t_Z80CPU *cpu, const uint16_t *rgb, int count)
{
    for (int i = 0; i < count; i++)
    {
        if (physPal[i] == rgb[i])
            continue;
        int end = i + 1;
        while (end < count && physPal[end] != rgb[end])
            end++;
        f18Colour(cpu, (uint8_t)i, &rgb[i], end - i);
        i = end;
    }
}

void f18Unlock(t_Z80CPU *cpu)
{
    f18RegNow(cpu, 57, 0x1C);
    f18RegNow(cpu, 57, 0x1C);
}

const uint16_t tmsColours[16] = {
    0x000, 0x000, 0x2C3, 0x5D6, 0x54F, 0x76F, 0xD54, 0x4EF, 0xF54, 0xF76, 0xDC3, 0xED6, 0x2B2, 0xC5C, 0xCCC, 0xFFF
};

// A status register, R15 selecting it. A PICO9918 (an RP2040) takes the write in an interrupt and only then has the
// register's value ready to be read: given time, more than an F18A (an FPGA, at once) or a Z80's OUT then IN need,
// as this bus's cycles come one after another.
static uint32_t f18StatusUs = 10;
#ifdef NABU_HOST
#define f18Wait(us)     ((void)(us))                    // MAME's VDPs answer at once.
#else
#define f18Wait(us)     busy_wait_us_32(us)
#endif

static uint8_t f18Status(t_Z80CPU *cpu, uint8_t sr)
{
    f18RegNow(cpu, 15, sr);
    f18Wait(f18StatusUs);
    return Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL);
}

// On a TMS9918A these are writes to registers 1 and 7 (and 2: R58, only on a PICO9918), and the status has
// no such bits. SR1's identity: E0h an F18A, E8h a PICO9918 (both boards); SR14 the F18A version. A PICO9918's
// configuration, by R58 and SR12: 1 its board (2x the PRO), 2 and 3 its firmware's version.
uint8_t NabuF18A_Identify(t_Z80CPU *cpu, uint8_t ver[3])
{
    uint8_t r1 = NabuPC_VDPReg(1), r2 = NabuPC_VDPReg(2), r7 = NabuPC_VDPReg(7), kind = NF18_NONE, id = 0;

    for (int t = 0; t < 3; t++)                         // Three tries, each with longer for it to answer: 10, 40, 160 us.
    {
        f18StatusUs = 10u << (2 * t);
        (void)Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL);
        (void)Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL); // Its frame flag, if it had one, is gone.
        f18Unlock(cpu);
        f18Wait(f18StatusUs);
        id = f18Status(cpu, 1);
        if ((id & 0xF0) == 0xE0)
            break;
    }
    ver[0] = ver[1] = ver[2] = 0;
    if ((id & 0xF8) == 0xE8)
    {
        f18RegNow(cpu, 58, 1);
        uint8_t hw = f18Status(cpu, 12);
        f18RegNow(cpu, 58, 2);
        ver[1] = f18Status(cpu, 12);
        f18RegNow(cpu, 58, 3);
        ver[2] = f18Status(cpu, 12);
        f18RegNow(cpu, 58, 0);
        kind = hw >= 0x20 ? NF18_PICO_PRO : NF18_PICO;
    }
    else if ((id & 0xF0) == 0xE0)
        kind = NF18_F18A;
    if (kind != NF18_NONE)
        ver[0] = f18Status(cpu, 14);
    f18RegNow(cpu, 15, 0);
    f18RegNow(cpu, 57, 0);
    f18RegNow(cpu, 1, r1);
    f18RegNow(cpu, 2, r2);
    f18RegNow(cpu, 7, r7);
    f18StatusUs = 10;
    return kind;
}

// The line it draws now (status register 3; unlocked already).
uint8_t NabuF18A_ScanLine(t_Z80CPU *cpu)
{
    uint8_t v = f18Status(cpu, 3);
    f18RegNow(cpu, 15, 0);
    return v;
}

bool NabuF18A_Present(t_Z80CPU *cpu)
{
    uint8_t ver[3];
    return NabuF18A_Identify(cpu, ver) != NF18_NONE;
}

// A V9938's registers as a TMS9918A's program expects them, the display off. Its command ends.
void NabuF18A_NoV9938(t_Z80CPU *cpu)
{
    static const uint8_t zero[] = { 46, 45, 8, 9, 10, 11, 12, 13, 14, 15, 18, 19, 23 };
    f18V9938 = false;
    (void)Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL);
    f18RegNow(cpu, 57, 0);                              // Had it been unlocked then.
    f18RegNow(cpu, 1, 0);
    for (unsigned i = 0; i < sizeof(zero); i++)
        f18RegNow(cpu, zero[i], 0);
    f18RegNow(cpu, 0, 0);
}

void NabuF18A_Restore(t_Z80CPU *cpu)
{
    if (f18V9938 && NabuConsole_On() == NCON_NONE)
        NabuF18A_NoV9938(cpu);
    if (!f18Restore || NabuConsole_On() != NCON_NONE)
        return;
    f18Restore = false;
    uint8_t r1 = NabuPC_VDPReg(1), r7 = NabuPC_VDPReg(7);
    (void)Z80CPU_readPhysicalIO(cpu, NABU_IO_VDP_CTRL);
    f18Unlock(cpu);
    f18RegNow(cpu, 56, 0);                              // The GPU stopped, and what only a /RESET cleared: the menu
    f18RegNow(cpu, 50, 0);                              // comes back without one (NabuMenu_Return).
    f18RegNow(cpu, 10, 0);
    f18RegNow(cpu, 11, 0);
    f18RegNow(cpu, 15, 0);
    f18RegNow(cpu, 19, 0);
    f18RegNow(cpu, 30, 4);
    f18RegNow(cpu, 48, 1);
    f18RegNow(cpu, 49, 0);
    f18RegNow(cpu, 31, 0);
    for (uint8_t r = 24; r <= 29; r++)
        f18RegNow(cpu, r, 0);
    f18RegNow(cpu, 51, 32);
    f18Colour(cpu, 0, tmsColours, 16);
    f18RegNow(cpu, 57, 0);
    f18RegNow(cpu, 1, r1);
    f18RegNow(cpu, 7, r7);
}
