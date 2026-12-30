// napp_box.inl - what the emulators of small consoles share (channelf, odyssey2, studio2): a sound of the AY's registers, by the
// line of the machine and played by a timer; its ROMs and cartridges from files and zips; the joysticks, and the keys as they come.
// After NabuPic.inl and NabuZip.inl. BOX_HOT: the section of what runs by the line.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

// ---------------------------------------------------------------------------
// The sound: boxPut(register, value) as a line goes, and boxMade++ after each line. 15734 lines a second.
// ---------------------------------------------------------------------------
#define BOX_RING        2048
#define BOX_HZ          15734
#define BOX_AHEAD       340
static uint32_t       boxRing[BOX_RING];                // Line << 16 | register << 8 | value.
static volatile uint32_t boxIn, boxOut;
static volatile uint16_t boxMade, boxPlayed;            // Lines.
static volatile bool  boxGo;
static uint8_t        boxHas[16];
static int            boxTimer = -1;

static void BOX_HOT boxPut(uint8_t reg, uint8_t v)
{
    if (boxHas[reg] == v)
        return;
    uint32_t in = boxIn;
    if (in - boxOut >= BOX_RING)
        return;
    boxHas[reg] = v;
    boxRing[in % BOX_RING] = (uint32_t)boxMade << 16 | (uint32_t)reg << 8 | v;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    boxIn = in + 1;
}

static void BOX_HOT boxPeriod(int voice, uint32_t p)
{
    p = p < 1 ? 1 : p > 4095 ? 4095 : p;
    boxPut((uint8_t)(voice * 2), (uint8_t)p);
    boxPut((uint8_t)(voice * 2 + 1), (uint8_t)(p >> 8));
}

static void BOX_HOT boxTick(void *ctx)                  // In the timer's interrupt: a line of it.
{
    static uint8_t skip;
    (void)ctx;
    int16_t left = (int16_t)(boxMade - boxPlayed);
    if (!boxGo)
    {
        if (left > BOX_AHEAD || left < 0)
            boxPlayed = (uint16_t)(boxMade - BOX_AHEAD);
        else if (left < BOX_AHEAD)
            return;
        boxGo = true;
    }
    if (left <= 0)
    {
        boxGo = false;
        return;
    }
    if (left < BOX_AHEAD / 2 && (++skip & 15) == 0)     // Little left: one in 16 lasts twice as long.
        ;
    else
        boxPlayed = (uint16_t)(boxPlayed + (left > BOX_AHEAD * 2 ? 4 : left > BOX_AHEAD + 80 && (++skip & 15) == 0 ? 2 : 1));
    uint32_t at = boxOut;
    for (int n = 0; at != boxIn && n < 16; n++, at++)
    {
        uint32_t v = boxRing[at % BOX_RING];
        if ((int16_t)((uint16_t)(v >> 16) - boxPlayed) > 0)
            break;
        napp->out(NABU_IO_PSG_ADDR, (uint8_t)((v >> 8) & 15));  // (An interrupt's register is its own: NabuNative.c.)
        napp->out(NABU_IO_PSG_DATA, (uint8_t)v);
    }
    boxOut = at;
}

static void boxQuiet(bool on)                           // The menu is there: no sound, and after it all of it again.
{
    boxOut = boxIn;
    memset(boxHas, 0xFF, sizeof(boxHas));
    if (on)
        for (int n = 0; n < 3; n++)
            NabuConsole_Psg(&nfwCpu, (uint8_t)(8 + n), 0);
}

static void boxSoundStart(t_Z80CPU *cpu)
{
    boxQuiet(true);
    NabuConsole_Psg(cpu, 7, 0x40 | 0x3F);
    if (boxTimer < 0 && NAPP_HAS(napp, timerStart))
        boxTimer = napp->timerStart(BOX_HZ, boxTick, NULL);
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
static uint32_t boxCrc(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n-- > 0)
    {
        c ^= *p++;
        for (int i = 0; i < 8; i++)
            c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return ~c;
}

// A console's ROM, size bytes: names (NULL last) in nabu/plugins/<box>/, nabu/<box>/ and nabu/; or name and crc in <box>.zip there
// (MAME's set; work: 64K).
static const char *boxZip;                              // Its name, if it is not <box>.zip.
static bool __attribute__((optimize("Os"))) boxRom(const char *box, const char *const *names, const char *inZip, uint32_t crc, uint8_t *to, uint32_t size, uint8_t *work)
{
    static const char *const dirs[] = { "%splugins/%s/%s", "%s%s/%s", "%s%.0s%s" };
    const char *root = NabuMenu_StartDir();
    char        base[80], path[200], zip[32];
    snprintf(base, sizeof(base), "%s%s", root, root[0] != 0 ? "/" : "");
    snprintf(zip, sizeof(zip), "%s.zip", boxZip != NULL ? boxZip : box);
    for (int d = 0; d < 3; d++)
    {
        for (int i = 0; names[i] != NULL; i++)
        {
            snprintf(path, sizeof(path), dirs[d], base, box, names[i]);
            if (nfwRead(path, to, (int)size) == (int)size)
                return true;
        }
        snprintf(path, sizeof(path), dirs[d], base, box, zip);
        int n = inZip != NULL ? nfwRead(path, work, 0x10000) : 0;
        if (n > 0 && zipRead(work, (uint32_t)n, inZip, crc, to, size))
            return true;
    }
    return false;
}

// A cartridge that was read into file (size bytes, room for room): it, or the first in the zip that it is of least to most bytes,
// unpacked after it. NULL: none.
static uint8_t * __attribute__((optimize("Os"))) boxCart(uint8_t *file, uint32_t size, uint32_t room, uint32_t least, uint32_t most, uint32_t *got)
{
    *got = size;
    if (size < 30 || zip32(file) != 0x04034B50)
        return size >= least && size <= most ? file : NULL;
    int            files = 0;
    const uint8_t *dir = zipDir(file, size, &files);
    for (int i = 0; dir != NULL && i < files && dir + 46 <= file + size && zip32(dir) == 0x02014B50; i++)
    {
        uint32_t from = zip32(dir + 42), pk = zip32(dir + 20), n = zip32(dir + 24), at = (size + 0x100) & ~3u;
        int      how = dir[10] | (dir[11] << 8);
        if (n >= least && n <= most && from + 30 <= size && at + n <= room)
        {
            from += 30u + (file[from + 26] | (file[from + 27] << 8)) + (file[from + 28] | (file[from + 29] << 8));
            if (from <= size && pk <= size - from && ((how == 0 && pk == n) || how == 8))
            {
                if (how == 0)
                    memcpy(file + at, file + from, n);
                if (how == 0 || zipInflate(file + from, pk, file + at, n))
                {
                    *got = n;
                    return file + at;
                }
            }
        }
        dir += 46 + (dir[28] | (dir[29] << 8)) + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// The controls
// ---------------------------------------------------------------------------
static uint8_t boxHeld;                                 // Right left up down >>> <<< NO YES.
static uint8_t boxPad[2];                               // Each player's NFW_... (the first's with the arrows).

// Once in a picture: every other key goes to key(). False: the menu was asked for.
static bool boxControls(t_Z80CPU *cpu, void (*key)(int b))
{
    for (int b; (b = NabuConsole_Key()) >= 0;)
    {
        if (b >= 0xE0 && b < 0xE8)
            boxHeld |= (uint8_t)(1 << (b - 0xE0));
        else if (b >= 0xF0 && b < 0xF8)
            boxHeld &= (uint8_t)~(1 << (b - 0xF0));
        else if (b == 0xEA)                             // TV/NABU.
        {
            NabuMenu_Return(cpu);
            return false;
        }
        else
            key(b);
    }
    uint8_t k = boxHeld;
    boxPad[0] = (uint8_t)(nfwStick(nfwSwap) | (k & 4 ? NFW_UP : 0) | (k & 8 ? NFW_DOWN : 0) | (k & 2 ? NFW_LEFT : 0) | (k & 1 ? NFW_RIGHT : 0));
    boxPad[1] = nfwStick(nfwSwap ^ 1);
    return true;
}

// ---------------------------------------------------------------------------
// The picture's start. rgb: PIC_COLOURS of them.
// ---------------------------------------------------------------------------
static void boxPicture(t_Z80CPU *cpu, const uint16_t *rgb)
{
    memset(picBuf, 0, sizeof(picBuf));
    memcpy(picRgb, rgb, sizeof(picRgb));
    picRgbNew = true;
    PIC_BEGIN();
    picTimeStart();
    picStart(cpu);
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = true;
        picLine[y].hs = 0;
        picLine[y].v  = 0;
    }
    f18Restore = true;
}
