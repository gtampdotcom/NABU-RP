// The NES cartridges' mappers, part of NabuNes.c.
// (c) 2026 NABU persona contributors. GNU General Public License v3.0.

enum { MIR_H, MIR_V, MIR_0, MIR_1 };

static const uint8_t mapKnown[] = {
    0, 1, 2, 3, 4, 5, 7, 9, 10, 11, 13, 16, 18, 19, 21, 22, 23, 24, 25, 26, 32, 33, 34, 48, 65, 66, 67, 68, 69, 70, 71, 73, 75, 76,
    78, 79, 80, 85, 87, 88, 89, 93, 94, 95, 97, 101, 107, 112, 113, 118, 119, 140, 144, 146, 147, 148, 152, 153, 154, 159, 180, 184, 185, 206,
    228, 232
};

static void __func_in_RAM(prg8k)(int slot, int bank)
{
    if (bank < 0)
        bank += (int)prg8;
    rd[4 + slot] = &prg[((uint32_t)bank % prg8) * 0x2000];
}

static void __func_in_RAM(prg16)(int slot, int bank)
{
    if (bank < 0)
        bank += (int)(prg8 / 2);
    prg8k(slot * 2, bank * 2);
    prg8k(slot * 2 + 1, bank * 2 + 1);
}

static void __func_in_RAM(prg32)(int bank)
{
    prg16(0, bank * 2);
    prg16(1, bank * 2 + 1);
}

static void __func_in_RAM(chr1k)(int slot, int bank)
{
    chrPage[slot] = (uint16_t)((uint32_t)bank % chr1);
}

static void __func_in_RAM(chrN)(int slot, int count, int bank)
{
    for (int i = 0; i < count; i++)
        chr1k(slot + i, bank * count + i);
}

static void __func_in_RAM(mapMirror)(int m)
{
    static const uint8_t t[4][4] = { { 0, 0, 1, 1 }, { 0, 1, 0, 1 }, { 0, 0, 0, 0 }, { 1, 1, 1, 1 } };
    if (!fourPages)
        memcpy(ntPage, t[m], 4);
}

// Vertical, horizontal, one page, the other.
static const uint8_t mirVH01[4] = { MIR_V, MIR_H, MIR_0, MIR_1 };

// ---------------------------------------------------------------------------
static void __func_in_RAM(mmc1Set)(void)
{
    static const uint8_t m[4] = { MIR_0, MIR_1, MIR_V, MIR_H };
    uint8_t c = mr[0];
    int     high = prg8 > 32 ? mr[1] & 0x10 : 0;        // 512K.

    mapMirror(m[c & 3]);
    if (c & 0x10)
    {
        chrN(0, 4, mr[1]);
        chrN(4, 4, mr[2]);
    }
    else
    {
        chrN(0, 8, mr[1] >> 1);
    }
    switch ((c >> 2) & 3)
    {
        case 0:
        case 1:
            prg32(((mr[3] & 0x0F) | high) >> 1);
            break;
        case 2:
            prg16(0, high);
            prg16(1, (mr[3] & 0x0F) | high);
            break;
        case 3:
            prg16(0, (mr[3] & 0x0F) | high);
            prg16(1, high | (prg8 > 32 || prg8 == 32 ? 0x0F : (int)(prg8 / 2 - 1)));
            break;
    }
}

static void __func_in_RAM(mmc3Set)(void)
{
    uint8_t s = mr[8];
    int     n = (s & 0x80) ? 4 : 0;

    if (mapper == 76)
    {
        chrN(0, 2, mr[2]);
        chrN(2, 2, mr[3]);
        chrN(4, 2, mr[4]);
        chrN(6, 2, mr[5]);
    }
    else if (mapper == 88 || mapper == 154)
    {
        chrN(0, 2, (mr[0] & 0x3F) >> 1);
        chrN(2, 2, (mr[1] & 0x3F) >> 1);
        for (int i = 0; i < 4; i++)
            chr1k(4 + i, mr[2 + i] | 0x40);
    }
    else
    {
        chrN(n, 2, mr[0] >> 1);
        chrN(n + 2, 2, mr[1] >> 1);
        for (int i = 0; i < 4; i++)
            chr1k((n ^ 4) + i, mr[2 + i]);
        if (mapper == 119)                              // ROM and RAM.
        {
            for (int i = 0; i < 8; i++)
            {
                int b = i < 4 ? (mr[i >> 1] & 0xFE) | (i & 1) : mr[i - 2];
                chr1k(i ^ n, (b & 0x40) ? (int)chrRamFrom + (b & 7) : (b & 0x3F) % (int)chrRamFrom);
            }
        }
    }
    if (mapper == 118)
    {
        for (int i = 0; i < 4; i++)
            ntPage[i] = n ? mr[2 + i] >> 7 : mr[i >> 1] >> 7;
    }
    if (mapper == 95)
    {
        ntPage[0] = ntPage[1] = (mr[0] >> 5) & 1;
        ntPage[2] = ntPage[3] = (mr[1] >> 5) & 1;
    }
    bool swap = (s & 0x40) && mapper != 206 && mapper != 76 && mapper != 88 && mapper != 95 && mapper != 154;
    prg8k(swap ? 2 : 0, mr[6]);
    prg8k(1, mr[7]);
    prg8k(swap ? 0 : 2, -2);
    prg8k(3, -1);
}

static void __func_in_RAM(mmc3Write)(uint16_t a, uint8_t v)
{
    static const uint8_t keep[8] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x3F, 0x3F };
    switch (a & 0xE001)
    {
        case 0x8000:
            mr[8] = v;
            mmc3Set();
            break;
        case 0x8001:
            mr[mr[8] & 7] = v & keep[mr[8] & 7];
            mmc3Set();
            break;
        case 0xA000:
            if (mapper == 4 || mapper == 119)
                mapMirror((v & 1) ? MIR_H : MIR_V);
            break;
        case 0xC000:
            mr[9] = v;
            break;
        case 0xC001:
            mr[10] = 1;
            break;
        case 0xE000:
            irqOn   = false;
            nesIrq &= (uint8_t)~IRQ_MAP;
            break;
        case 0xE001:
            irqOn = true;
            break;
    }
}

// The line's patterns were read.
static void __func_in_RAM(mapLine)(void)
{
    if (irqCount == 0 || mr[10])
    {
        irqCount = mr[9];
        mr[10]   = 0;
    }
    else
    {
        irqCount--;
    }
    if (irqCount == 0 && irqOn)
        nesIrq |= IRQ_MAP;
}

// VRC: mr[16] latch, mr[17] control.
static void __func_in_RAM(vrcIrq)(int what, uint8_t v)
{
    switch (what)
    {
        case 0:
            mr[16] = v;
            break;
        case 1:
            mr[17] = v;
            irqOn  = (v & 2) != 0;
            if (irqOn)
            {
                irqCount = mr[16];
                irqPre   = 341;
            }
            nesIrq &= (uint8_t)~IRQ_MAP;
            break;
        case 2:
            nesIrq &= (uint8_t)~IRQ_MAP;
            irqOn = (mr[17] & 1) != 0;
            break;
    }
}

static void __func_in_RAM(mapClocks)(int n)
{
    if (!irqOn)
        return;
    switch (mapper)
    {
        case 21: case 22: case 23: case 24: case 25: case 26: case 85:
            if (mr[17] & 4)
            {
                irqCount += n;
            }
            else
            {
                irqPre -= 3 * n;
                while (irqPre <= 0)
                {
                    irqPre += 341;
                    irqCount++;
                }
            }
            if (irqCount > 0xFF)
            {
                nesIrq  |= IRQ_MAP;
                irqCount = mr[16] + (irqCount - 0x100 < 0xFF - mr[16] ? irqCount - 0x100 : 0);
            }
            break;
        case 16: case 153: case 159: case 18: case 65: case 67:
            irqCount -= n;
            if (irqCount <= 0)
            {
                nesIrq |= IRQ_MAP;
                irqOn   = false;
            }
            break;
        case 69:
            irqCount -= n;
            if (irqCount < 0)
            {
                irqCount += 0x10000;
                if (mr[16] & 1)
                    nesIrq |= IRQ_MAP;
            }
            break;
        case 19:
            irqCount += n;
            if (irqCount >= 0x7FFF)
            {
                irqCount = 0x7FFF;
                nesIrq  |= IRQ_MAP;
                irqOn    = false;
            }
            break;
        case 73:
            irqCount += n;
            if (mr[17] & 4)
            {
                if ((irqCount & 0xFF) < n)
                {
                    nesIrq  |= IRQ_MAP;
                    irqCount = (irqCount & 0xFF00) | (mw[0] & 0xFF);
                }
            }
            else if (irqCount > 0xFFFF)
            {
                nesIrq  |= IRQ_MAP;
                irqCount = mw[0];
            }
            break;
    }
}

static void __func_in_RAM(vrc4Write)(uint16_t a, uint8_t v)
{
    int a0, a1;

    switch (mapper)
    {
        case 21: a0 = (a >> 1) | (a >> 6); a1 = (a >> 2) | (a >> 7); break;
        case 22: a0 = a >> 1; a1 = a; break;
        case 23: a0 = a | (a >> 2); a1 = (a >> 1) | (a >> 3); break;
        default: a0 = (a >> 1) | (a >> 3); a1 = a | (a >> 2); break;
    }
    int r = ((a1 & 1) << 1) | (a0 & 1);
    switch (a & 0xF000)
    {
        case 0x8000:
            mr[0] = v & 0x1F;
            break;
        case 0x9000:
            if (r < 2)
                mapMirror(mirVH01[v & (mapper == 22 ? 1 : 3)]);
            else
                mr[1] = v;
            break;
        case 0xA000:
            mr[2] = v & 0x1F;
            break;
        case 0xF000:
            switch (r)
            {
                case 0: vrcIrq(0, (uint8_t)((mr[16] & 0xF0) | (v & 0x0F))); break;
                case 1: vrcIrq(0, (uint8_t)((mr[16] & 0x0F) | (v << 4))); break;
                case 2: vrcIrq(1, v); break;
                case 3: vrcIrq(2, v); break;
            }
            return;
        default:                                        // B000-E000
        {
            int s = (((a >> 12) - 0xB) << 1) | (r >> 1);
            mw[s] = (r & 1) ? (uint16_t)((mw[s] & 0x0F) | ((v & 0x1F) << 4)) : (uint16_t)((mw[s] & 0x1F0) | (v & 0x0F));
            chr1k(s, mapper == 22 ? mw[s] >> 1 : mw[s]);
            return;
        }
    }
    prg8k((mr[1] & 2) ? 2 : 0, mr[0]);
    prg8k(1, mr[2]);
    prg8k((mr[1] & 2) ? 0 : 2, -2);
}

static void __func_in_RAM(vrc6Write)(uint16_t a, uint8_t v)
{
    int r = a & 3;
    if (mapper == 26)
        r = ((r & 1) << 1) | (r >> 1);
    switch (a & 0xF000)
    {
        case 0x8000:
            prg16(0, v & 0x0F);
            break;
        case 0xC000:
            prg8k(2, v & 0x1F);
            break;
        case 0xB000:
            if (r == 3)
                mapMirror(mirVH01[(v >> 2) & 3]);
            break;
        case 0xD000:
            chr1k(r, v);
            break;
        case 0xE000:
            chr1k(4 + r, v);
            break;
        case 0xF000:
            if (r < 3)
                vrcIrq(r, v);
            break;
    }
}

static void __func_in_RAM(vrc7Write)(uint16_t a, uint8_t v)
{
    int r = (a & 0x18) != 0;
    switch (a & 0xF000)
    {
        case 0x8000: prg8k(r, v & 0x3F); break;
        case 0x9000: if (!r) prg8k(2, v & 0x3F); break;
        case 0xA000: chr1k(r, v); break;
        case 0xB000: chr1k(2 + r, v); break;
        case 0xC000: chr1k(4 + r, v); break;
        case 0xD000: chr1k(6 + r, v); break;
        case 0xE000: if (r) vrcIrq(0, v); else mapMirror(mirVH01[v & 3]); break;
        case 0xF000: vrcIrq(r ? 2 : 1, v); break;
    }
}

static void __func_in_RAM(fme7Write)(uint16_t a, uint8_t v)
{
    if (a < 0xA000)
    {
        mr[0] = v & 15;
        return;
    }
    if (a >= 0xC000)
        return;
    switch (mr[0])
    {
        case 8:
            rd[3] = (v & 0x40) ? ((v & 0x80) ? prgRam : NULL) : &prg[((v & 0x3Fu) % prg8) * 0x2000];
            wrRam = (v & 0xC0) == 0xC0 ? prgRam : NULL;
            break;
        case 9:
        case 10:
        case 11:
            prg8k(mr[0] - 9, v & 0x3F);
            break;
        case 12:
            mapMirror(mirVH01[v & 3]);
            break;
        case 13:
            mr[16] = v;
            irqOn  = (v & 0x80) != 0;
            nesIrq &= (uint8_t)~IRQ_MAP;
            break;
        case 14:
            irqCount = (irqCount & 0xFF00) | v;
            break;
        case 15:
            irqCount = (irqCount & 0x00FF) | (v << 8);
            break;
        default:
            chr1k(mr[0], v);
            break;
    }
}

static void __func_in_RAM(fcgWrite)(uint16_t a, uint8_t v)
{
    switch (a & 15)
    {
        case 8:
            prg16(0, v & 0x0F);
            break;
        case 9:
            mapMirror(mirVH01[v & 3]);
            break;
        case 10:
            irqOn    = v & 1;
            irqCount = mw[0] ? mw[0] : 1;
            nesIrq  &= (uint8_t)~IRQ_MAP;
            break;
        case 11:
            mw[0] = (uint16_t)((mw[0] & 0xFF00) | v);
            break;
        case 12:
            mw[0] = (uint16_t)((mw[0] & 0x00FF) | (v << 8));
            break;
        case 13:
        case 14:
        case 15:
            break;
        default:
            if (!chrRam)
                chr1k(a & 7, v);
            break;
    }
}

static void __func_in_RAM(jalecoWrite)(uint16_t a, uint8_t v)
{
    int r = ((a >> 12) & 7) * 4 + (a & 3), s;
    v &= 15;
    if (a < 0xA000)
    {
        s = r >> 1;
        if (s < 3)
        {
            mr[s] = (r & 1) ? (uint8_t)((mr[s] & 15) | (v << 4)) : (uint8_t)((mr[s] & 0xF0) | v);
            prg8k(s, mr[s] & 0x3F);
        }
    }
    else if (a < 0xE000)
    {
        s = (r - 8) >> 1;
        mr[8 + s] = (r & 1) ? (uint8_t)((mr[8 + s] & 15) | (v << 4)) : (uint8_t)((mr[8 + s] & 0xF0) | v);
        chr1k(s, mr[8 + s]);
    }
    else if (a < 0xF000)
    {
        s = (a & 3) * 4;
        mw[0] = (uint16_t)((mw[0] & ~(15 << s)) | (v << s));
    }
    else
    {
        switch (a & 3)
        {
            case 0: irqCount = mw[0]; nesIrq &= (uint8_t)~IRQ_MAP; break;
            case 1: irqOn = v & 1; nesIrq &= (uint8_t)~IRQ_MAP; break;
            case 2: mapMirror((v & 2) ? ((v & 1) ? MIR_1 : MIR_0) : ((v & 1) ? MIR_V : MIR_H)); break;
        }
    }
}

static void __func_in_RAM(n163Write)(uint16_t a, uint8_t v)
{
    switch (a & 0xF800)
    {
        case 0x5000:
            irqCount = (irqCount & 0x7F00) | v;
            nesIrq  &= (uint8_t)~IRQ_MAP;
            break;
        case 0x5800:
            irqCount = (irqCount & 0x00FF) | ((v & 0x7F) << 8);
            irqOn    = (v & 0x80) != 0;
            nesIrq  &= (uint8_t)~IRQ_MAP;
            break;
        case 0xC000: case 0xC800: case 0xD000: case 0xD800:
            ntPage[(a >> 11) & 3] = v & 1;              // Those in ROM are not here.
            break;
        case 0xE000: prg8k(0, v & 0x3F); break;
        case 0xE800: prg8k(1, v & 0x3F); break;
        case 0xF000: prg8k(2, v & 0x3F); break;
        default:
            if (a >= 0x8000 && a < 0xC000)
                chr1k((a >> 11) & 7, v);
            break;
    }
}

// ---------------------------------------------------------------------------
// MMC5. mr: 0 PRG mode, 1 CHR mode, 2 ExRAM mode, 3 CHR high bits, 5-9 the PRG registers, 10 and 11 fill, 12 IRQ line,
// 13 on, 14 pending, 15 in the picture, 16 and 17 factors, 24-27 slots with RAM. mw: the CHR registers.
// ExRAM is the third name table, the fill pattern the fourth. No split screen, and not its sound.
static uint8_t *__func_in_RAM(mmc5Ram)(int bank)
{
    return &prgRam[((bank & 4) ? (bank & 1) | 2 : bank & 3) * 0x2000];      // One chip of 32K or two of 8K.
}

static void __func_in_RAM(mmc5Prg)(void)
{
    uint8_t r[4];                                       // Bit 7: ROM.

    switch (mr[0])
    {
        case 0:
            for (int i = 0; i < 4; i++)
                r[i] = (uint8_t)(0x80 | (mr[9] & 0x7C) | i);
            break;
        case 1:
            for (int i = 0; i < 2; i++)
            {
                r[i]     = (uint8_t)((mr[7] & 0xFE) | i);
                r[2 + i] = (uint8_t)(0x80 | (mr[9] & 0x7E) | i);
            }
            break;
        case 2:
            r[0] = mr[7] & 0xFE;
            r[1] = mr[7] | 1;
            r[2] = mr[8];
            r[3] = mr[9] | 0x80;
            break;
        default:
            r[0] = mr[6];
            r[1] = mr[7];
            r[2] = mr[8];
            r[3] = mr[9] | 0x80;
            break;
    }
    for (int i = 0; i < 4; i++)
    {
        mr[24 + i] = !(r[i] & 0x80);
        if (mr[24 + i])
            rd[4 + i] = mmc5Ram(r[i]);
        else
            prg8k(i, r[i] & 0x7F);
    }
    rd[3] = wrRam = mmc5Ram(mr[5]);
}

static void __func_in_RAM(mmc5Chr)(void)
{
    int n = 8 >> mr[1];                                 // In a bank.

    for (int i = 0; i < 8; i++)
    {
        int last = i | (n - 1);
        chrPage[i] = (uint16_t)((mw[last] * (uint32_t)n + (i & (n - 1))) % chr1);
        last       = 8 + (last & 3);
        chrAlt[i]  = (uint16_t)((mw[last] * (uint32_t)n + (i & (n - 1))) % chr1);
    }
}

static void __func_in_RAM(mmc5Irq)(void)
{
    if (mr[14] && mr[13])
        nesIrq |= IRQ_MAP;
    else
        nesIrq &= (uint8_t)~IRQ_MAP;
}

// A line starts.
static void __func_in_RAM(mmc5Line)(void)
{
    if (nLine >= 240 || !(pMask & 0x18))
    {
        mr[15] = 0;
        return;
    }
    if (!mr[15])
    {
        mr[15] = 1;
        mr[14] = 0;
    }
    if (mr[12] != 0 && nLine == mr[12])
        mr[14] = 1;
    mmc5Irq();
}

static void __func_in_RAM(mmc5Write)(uint16_t a, uint8_t v)
{
    if (a >= 0x8000)
    {
        int s = (a >> 13) & 3;
        if (mr[24 + s])
            mmc5Ram(mr[0] == 3 || s == 2 ? mr[6 + s] : (mr[7] & 0xFE) | (s & 1))[a & 0x1FFF] = v;
        return;
    }
    if (a >= 0x6000)
        return;
    if (a >= 0x5C00)
    {
        if (mr[2] != 3)
            ciram[0x800 + (a & 0x3FF)] = v;
        return;
    }
    switch (a)
    {
        case 0x5100: mr[0] = v & 3; mmc5Prg(); break;
        case 0x5101: mr[1] = v & 3; mmc5Chr(); break;
        case 0x5104: mr[2] = v & 3; break;
        case 0x5105:
            for (int i = 0; i < 4; i++)
                ntPage[i] = (v >> (i * 2)) & 3;
            break;
        case 0x5106:
        case 0x5107:
            mr[a == 0x5106 ? 10 : 11] = v;
            memset(&ciram[0xC00], mr[10], 0x3C0);
            memset(&ciram[0xFC0], (mr[11] & 3) * 0x55, 0x40);
            break;
        case 0x5113: case 0x5114: case 0x5115: case 0x5116: case 0x5117:
            mr[5 + a - 0x5113] = v;
            mmc5Prg();
            break;
        case 0x5130: mr[3] = v & 3; break;
        case 0x5203: mr[12] = v; break;
        case 0x5204: mr[13] = v >> 7; mmc5Irq(); break;
        case 0x5205: mr[16] = v; break;
        case 0x5206: mr[17] = v; break;
        default:
            if (a >= 0x5120 && a <= 0x512B)
            {
                mw[a - 0x5120] = (uint16_t)(v | (mr[3] << 8));
                mmc5Chr();
            }
            break;
    }
}

static uint8_t __func_in_RAM(mmc5Read)(uint16_t a)
{
    uint8_t v = (uint8_t)(a >> 8);

    if (a >= 0x5C00)
    {
        if (mr[2] >= 2)
            v = ciram[0x800 + (a & 0x3FF)];
    }
    else if (a == 0x5204)
    {
        v = (uint8_t)((mr[14] << 7) | (mr[15] << 6));
        mr[14] = 0;
        mmc5Irq();
    }
    else if (a == 0x5205)
    {
        v = (uint8_t)(mr[16] * mr[17]);
    }
    else if (a == 0x5206)
    {
        v = (uint8_t)((mr[16] * mr[17]) >> 8);
    }
    return v;
}

// Registers below 8000 and above, of all that are simple.
static void __func_in_RAM(mapWrite)(uint16_t a, uint8_t v)
{
    if (mapper == 5)
    {
        mmc5Write(a, v);
        return;
    }
    if (a < 0x8000)
    {
        switch (mapper)
        {
            case 16: case 153: case 159:
                if (a >= 0x6000)
                    fcgWrite(a, v);
                break;
            case 19:
                if (a < 0x6000)
                    n163Write(a, v);
                break;
            case 34:
                if (a == 0x7FFD) prg32(v & 1);
                if (a == 0x7FFE) chrN(0, 4, v & 15);
                if (a == 0x7FFF) chrN(4, 4, v & 15);
                break;
            case 79: case 113: case 146: case 148:
                if ((a & 0xE100) == 0x4100)
                {
                    if (mapper == 113)
                    {
                        prg32((v >> 3) & 7);
                        chrN(0, 8, (v & 7) | ((v >> 3) & 8));
                        mapMirror((v & 0x80) ? MIR_V : MIR_H);
                    }
                    else
                    {
                        prg32((v >> 3) & 1);
                        chrN(0, 8, v & 7);
                    }
                }
                break;
            case 147:
                if ((a & 0x103) == 0x102)
                {
                    prg32(((v >> 2) & 1) | ((v >> 6) & 2));
                    chrN(0, 8, (v >> 3) & 15);
                }
                break;
            case 80:
                switch (a)
                {
                    case 0x7EF0: chrN(0, 2, v >> 1); break;
                    case 0x7EF1: chrN(2, 2, v >> 1); break;
                    case 0x7EF2: case 0x7EF3: case 0x7EF4: case 0x7EF5: chr1k(4 + (a & 15) - 2, v); break;
                    case 0x7EF6: case 0x7EF7: mapMirror((v & 1) ? MIR_V : MIR_H); break;
                    case 0x7EFA: case 0x7EFB: prg8k(0, v); break;
                    case 0x7EFC: case 0x7EFD: prg8k(1, v); break;
                    case 0x7EFE: case 0x7EFF: prg8k(2, v); break;
                }
                break;
            case 87:
                if (a >= 0x6000)
                    chrN(0, 8, ((v & 1) << 1) | ((v >> 1) & 1));
                break;
            case 101:
                if (a >= 0x6000)
                    chrN(0, 8, v & 3);
                break;
            case 140:
                if (a >= 0x6000)
                {
                    prg32((v >> 4) & 3);
                    chrN(0, 8, v & 15);
                }
                break;
            case 184:
                if (a >= 0x6000)
                {
                    chrN(0, 4, v & 7);
                    chrN(4, 4, ((v >> 4) & 7) | 4);
                }
                break;
        }
        return;
    }
    switch (mapper)
    {
        case 1:
            if (v & 0x80)
            {
                mr[4]  = mr[5] = 0;
                mr[0] |= 0x0C;
                mmc1Set();
                break;
            }
            mr[4] |= (uint8_t)((v & 1) << mr[5]);
            if (++mr[5] == 5)
            {
                mr[(a >> 13) & 3] = mr[4];
                mr[4] = mr[5] = 0;
                mmc1Set();
            }
            break;
        case 2:
            prg16(0, v);
            break;
        case 3:
            chrN(0, 8, v & (chr1 > 32 ? 15 : 3));
            break;
        case 88:
            if (a == 0x8000 && (v & 0x40))
                mapper = 154;                           // Some have the other number.
            // Falls through.
        case 154:
            if (mapper == 154)
                mapMirror((v & 0x40) ? MIR_1 : MIR_0);
            // Falls through.
        case 4: case 76: case 95: case 118: case 119: case 206:
            mmc3Write(mapper == 4 || mapper == 118 || mapper == 119 ? a : (uint16_t)(0x8000 | (a & 1)), v);
            break;
        case 7:
            prg32(v & 15);
            mapMirror((v & 0x10) ? MIR_1 : MIR_0);
            break;
        case 9:
        case 10:
            switch (a & 0xF000)
            {
                case 0xA000: if (mapper == 9) prg8k(0, v & 15); else prg16(0, v & 15); break;
                case 0xB000: chrN(0, 4, v & 31); break;
                case 0xC000: memcpy(mr, chrPage, 16); chrN(0, 4, v & 31); memcpy(chrAlt, chrPage, 8); memcpy(chrPage, mr, 8); break;
                case 0xD000: chrN(4, 4, v & 31); break;
                case 0xE000: memcpy(mr, chrPage, 16); chrN(4, 4, v & 31); memcpy(&chrAlt[4], &chrPage[4], 8); memcpy(&chrPage[4], &mr[8], 8); break;
                case 0xF000: mapMirror((v & 1) ? MIR_H : MIR_V); break;
            }
            break;
        case 11:
        case 144:
            prg32(v & 3);
            chrN(0, 8, v >> 4);
            break;
        case 13:
            chrN(4, 4, v & 3);
            break;
        case 16: case 153: case 159:
            fcgWrite(a, v);
            break;
        case 18:
            jalecoWrite(a, v);
            break;
        case 19:
            n163Write(a, v);
            break;
        case 21: case 22: case 23: case 25:
            vrc4Write(a, v);
            break;
        case 24: case 26:
            vrc6Write(a, v);
            break;
        case 32:
            switch (a & 0xF000)
            {
                case 0x8000: mr[0] = v; break;
                case 0x9000: mr[1] = v; mapMirror((v & 1) ? MIR_H : MIR_V); break;
                case 0xA000: mr[2] = v; break;
                case 0xB000: chr1k(a & 7, v); return;
            }
            prg8k((mr[1] & 2) ? 2 : 0, mr[0] & 31);
            prg8k(1, mr[2] & 31);
            prg8k((mr[1] & 2) ? 0 : 2, -2);
            break;
        case 33:
        case 48:
            switch (a & 0xE003)
            {
                case 0x8000: prg8k(0, v & 0x3F); if (mapper == 33) mapMirror((v & 0x40) ? MIR_H : MIR_V); break;
                case 0x8001: prg8k(1, v & 0x3F); break;
                case 0x8002: chrN(0, 2, v); break;
                case 0x8003: chrN(2, 2, v); break;
                case 0xA000: case 0xA001: case 0xA002: case 0xA003: chr1k(4 + (a & 3), v); break;
                case 0xC000: mr[9] = (uint8_t)~v; break;
                case 0xC001: mr[10] = 1; break;
                case 0xC002: irqOn = true; break;
                case 0xC003: irqOn = false; nesIrq &= (uint8_t)~IRQ_MAP; break;
                case 0xE000: if (mapper == 48) mapMirror((v & 0x40) ? MIR_H : MIR_V); break;
            }
            break;
        case 34:
            if (chrRam)
                prg32(v & 3);
            break;
        case 65:
            switch (a)
            {
                case 0x8000: prg8k(0, v); break;
                case 0xA000: prg8k(1, v); break;
                case 0xC000: prg8k(2, v); break;
                case 0x9001: mapMirror((v & 0x80) ? MIR_H : MIR_V); break;
                case 0x9003: irqOn = (v & 0x80) != 0; nesIrq &= (uint8_t)~IRQ_MAP; break;
                case 0x9004: irqCount = mw[0]; nesIrq &= (uint8_t)~IRQ_MAP; break;
                case 0x9005: mw[0] = (uint16_t)((mw[0] & 0x00FF) | (v << 8)); break;
                case 0x9006: mw[0] = (uint16_t)((mw[0] & 0xFF00) | v); break;
                default: if ((a & 0xFFF8) == 0xB000) chr1k(a & 7, v); break;
            }
            break;
        case 66:
            prg32((v >> 4) & 3);
            chrN(0, 8, v & 3);
            break;
        case 67:
            switch (a & 0xF800)
            {
                case 0x8800: chrN(0, 2, v & 0x3F); break;
                case 0x9800: chrN(2, 2, v & 0x3F); break;
                case 0xA800: chrN(4, 2, v & 0x3F); break;
                case 0xB800: chrN(6, 2, v & 0x3F); break;
                case 0xC800:
                    irqCount = mr[0] ? (irqCount & 0xFF00) | v : (irqCount & 0xFF) | (v << 8);
                    mr[0] ^= 1;
                    break;
                case 0xD800: mr[0] = 0; irqOn = (v & 0x10) != 0; nesIrq &= (uint8_t)~IRQ_MAP; break;
                case 0xE800: mapMirror(mirVH01[v & 3]); break;
                case 0xF800: prg16(0, v & 15); break;
            }
            break;
        case 68:
            switch (a & 0xF000)
            {
                case 0x8000: case 0x9000: case 0xA000: case 0xB000: chrN(((a >> 12) & 3) * 2, 2, v); break;
                case 0xE000: mapMirror(mirVH01[v & 3]); break;
                case 0xF000: prg16(0, v & 15); break;
            }
            break;
        case 69:
            fme7Write(a, v);
            break;
        case 70:
        case 152:
            prg16(0, (v >> 4) & (mapper == 152 ? 7 : 15));
            chrN(0, 8, v & 15);
            if (mapper == 152)
                mapMirror((v & 0x80) ? MIR_1 : MIR_0);
            break;
        case 71:
            if ((a & 0xF000) == 0x9000)
                mapMirror((v & 0x10) ? MIR_1 : MIR_0);
            else if (a >= 0xC000)
                prg16(0, v & 15);
            break;
        case 73:
            switch (a & 0xF000)
            {
                case 0x8000: case 0x9000: case 0xA000: case 0xB000:
                {
                    int s = ((a >> 12) & 3) * 4;
                    mw[0] = (uint16_t)((mw[0] & ~(15 << s)) | ((v & 15) << s));
                    break;
                }
                case 0xC000:
                    mr[17] = v;
                    irqOn  = (v & 2) != 0;
                    if (irqOn)
                        irqCount = mw[0];
                    nesIrq &= (uint8_t)~IRQ_MAP;
                    break;
                case 0xD000: nesIrq &= (uint8_t)~IRQ_MAP; irqOn = mr[17] & 1; break;
                case 0xF000: prg16(0, v & 7); break;
            }
            break;
        case 75:
            switch (a & 0xF000)
            {
                case 0x8000: prg8k(0, v & 15); break;
                case 0x9000: mr[0] = v; mapMirror((v & 1) ? MIR_H : MIR_V); break;
                case 0xA000: prg8k(1, v & 15); break;
                case 0xC000: prg8k(2, v & 15); break;
                case 0xE000: mr[1] = v & 15; break;
                case 0xF000: mr[2] = v & 15; break;
            }
            chrN(0, 4, mr[1] | ((mr[0] & 2) << 3));
            chrN(4, 4, mr[2] | ((mr[0] & 4) << 2));
            break;
        case 78:
            prg16(0, v & 7);
            chrN(0, 8, v >> 4);
            mapMirror(mr[31] ? ((v & 8) ? MIR_V : MIR_H) : ((v & 8) ? MIR_1 : MIR_0));
            break;
        case 85:
            vrc7Write(a, v);
            break;
        case 89:
            prg16(0, (v >> 4) & 7);
            chrN(0, 8, (v & 7) | ((v >> 4) & 8));
            mapMirror((v & 8) ? MIR_1 : MIR_0);
            break;
        case 93:
            prg16(0, (v >> 4) & 7);
            break;
        case 94:
            prg16(0, (v >> 2) & 7);
            break;
        case 97:
            prg16(1, v & 15);
            mapMirror((v & 0x80) ? MIR_V : MIR_H);
            break;
        case 107:
            prg32(v >> 1);
            chrN(0, 8, v);
            break;
        case 112:
            switch (a & 0xE001)
            {
                case 0x8000: mr[8] = v & 7; break;
                case 0xA000: mr[mr[8]] = v; break;
                case 0xC000: mr[9] = v; break;
                case 0xE000: mapMirror((v & 1) ? MIR_H : MIR_V); break;
            }
            prg8k(0, mr[0]);
            prg8k(1, mr[1]);
            chrN(0, 2, mr[2] >> 1);
            chrN(2, 2, mr[3] >> 1);
            for (int i = 0; i < 4; i++)
                chr1k(4 + i, mr[4 + i] | ((mr[9] << (4 - i)) & 0x100));
            break;
        case 185:
            chrOff = (v & 3) == 0 || v == 0x13;
            break;
        case 228:
        {
            int chip = (a >> 11) & 3, page = (a >> 6) & 31;
            page |= (chip == 3 ? 2 : chip) << 5;
            if (a & 0x20)
                prg16(0, page), prg16(1, page);
            else
                prg32(page >> 1);
            chrN(0, 8, ((a & 15) << 2) | (v & 3));
            mapMirror((a & 0x2000) ? MIR_H : MIR_V);
            break;
        }
        case 147:
        case 148:
            prg32((v >> 3) & 1);
            chrN(0, 8, v & 7);
            break;
        case 180:
            prg16(1, v & 7);
            break;
        case 232:
            if (a < 0xC000)
                mr[0] = (v >> 3) & 3;
            else
                mr[1] = v & 3;
            prg16(0, (mr[0] << 2) | mr[1]);
            prg16(1, (mr[0] << 2) | 3);
            break;
    }
}

static uint8_t __func_in_RAM(mapRead)(uint16_t a)
{
    uint8_t v = (uint8_t)(a >> 8);

    if (mapper == 5)
        return a < 0x6000 ? mmc5Read(a) : v;
    if (mapper == 19 && a >= 0x5000 && a < 0x6000)
    {
        v = a < 0x5800 ? (uint8_t)irqCount : (uint8_t)((irqCount >> 8) | (irqOn ? 0x80 : 0));
        nesIrq &= (uint8_t)~IRQ_MAP;
    }
    else if ((mapper == 16 || mapper == 159) && a >= 0x6000)
    {
        v = 0;                                          // The EEPROM, which is not here, acknowledges.
    }
    return v;
}

static void mapInit(void)
{
    switch (mapper)
    {
        case 1:
            mr[0] = 0x0C;
            mmc1Set();
            break;
        case 5:
            mr[0] = 3;
            mr[1] = 3;
            mr[9] = 0xFF;
            mr[6] = mr[7] = mr[8] = 0xFF;
            mmc5Prg();
            mmc5Chr();
            break;
        case 4: case 118: case 119:
            mapLines = true;
            // Falls through.
        case 76: case 88: case 95: case 154: case 206:
            mr[0] = 0; mr[1] = 2; mr[2] = 4; mr[3] = 5; mr[4] = 6; mr[5] = 7; mr[6] = 0; mr[7] = 1;
            if (mapper == 154)
                mapMirror(MIR_0);
            mmc3Set();
            break;
        case 48:
            mapLines = true;
            prg8k(2, -2);
            break;
        case 7: case 11: case 34: case 66: case 79: case 107: case 113: case 140: case 144: case 146: case 147: case 148:
            prg32(0);
            break;
        case 228:
            prg32(0);
            break;
        case 9:
            for (int i = 1; i < 4; i++)
                prg8k(i, i - 4);
            break;
        case 10: case 13: case 71: case 70: case 152: case 78: case 89: case 93: case 94: case 68: case 67: case 2: case 3:
            break;
        case 16: case 153: case 159:
            mapCycles = true;
            if (mapper != 153)
                rd[3] = wrRam = NULL;
            break;
        case 18: case 19: case 21: case 22: case 23: case 24: case 25: case 26: case 65: case 69: case 73: case 85:
            mapCycles = true;
            break;
        case 97:
            prg16(0, -1);
            break;
        case 180:
            prg16(0, 0);
            prg16(1, 0);
            break;
        case 232:
            prg16(1, 3);
            break;
        case 80: case 87: case 101: case 184:
            break;
    }
    if (mapper == 67)
        mapCycles = true;
    if (mapper == 7 || mapper == 71 || mapper == 154)
        ;
    if (mapper == 7)
        mapMirror(MIR_0);
    if (mapper == 78)
        mr[31] = 0;
    if (mapper == 13)
    {
        chrN(0, 4, 0);
        chrN(4, 4, 0);
    }
}
