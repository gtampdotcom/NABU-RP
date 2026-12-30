// NabuVoice.inl - The Voice (1982), the Odyssey 2's speech module, for NabuOdyssey2.c. Two ways:
//   - from recordings of its phrases, as O2EM has them: plugins/odyssey2/voice/E480.WAV to EE96.WAV (8 bits, mono, PCM);
//   - from its ROMs, sp0256b-019.bin, spr128-003.bin and the cartridge's own (spr128-004.bin...): the SP0256 (intv/sp0256.inl).
//   A write to the module: the address is the phrase. E4 and E8 to EF choose whose they are: its own, or a cartridge's.
//   One is said, one waits; T0 is 1 while one waits. Bit 5 of the data at 0: silence.
//   What the hardware does is from MAME's src/devices/bus/odyssey2/voice.cpp (BSD-3-Clause; Wilbert Pol, Fabio Priuli); the
//   recordings' names and banks as in O2EM. How it sounds here: samples as the levels of the AY's voices B and C, which stand.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#define VO_HOT          O2_HOT
#define SP_ROM_AT(i)    voRom[(i) & 0xFFFF]
static const uint8_t *voRom;                            // 64K, as the SP0256 sees them; NULL: no ROMs.
#include "../intv/sp0256.inl"

#define VO_BANKS        9                               // E4, E8 to EF.
#define VO_EACH         128                             // 80h to FFh.
#define VO_LINES        15734u

typedef struct { uint32_t at, n; uint16_t hz; } t_VoWav;
static t_VoWav        voWav[VO_BANKS][VO_EACH] __attribute__((section(".psram.voice")));
static uint8_t        voHave[VO_BANKS];                 // How many; 0xFF: not read yet.
static uint8_t       *voMem;                            // The samples.
static uint32_t       voRoom, voUsed;
static uint8_t        voHow;                            // 0 there is none, 1 recordings, 2 its ROMs.
static uint8_t        voBank, voWait;                   // Whose phrases; the one that waits (0: none).
static const uint8_t *voAt, *voEnd;                     // What it says.
static uint32_t       voStep, voFrac;
static uint8_t        voNow, voLast;                    // This sample; the levels as they are.
static uint8_t        voPair[64];                       // Of a sample, the two voices' levels: B << 4 | C.
static uint16_t       voIdle;
static bool           voUp;                             // The levels are at the middle.

static void voPairs(void)                               // The two that come nearest, by an AY-3-8910's levels as measured.
{
    static const uint16_t is[16] = { 0, 14, 21, 30, 43, 63, 87, 140, 173, 271, 361, 461, 584, 704, 869, 1024 };
    for (int i = 0; i < 64; i++)
    {
        int want = i * 1100 / 63, best = 1 << 20;
        for (int b = 0; b < 16; b++)
            for (int c = 0; c <= b; c++)
            {
                int d = is[b] + is[c] - want;
                d = d < 0 ? -d : d;
                if (d < best)
                    best = d, voPair[i] = (uint8_t)(b << 4 | c);
            }
    }
}

static int voBankOf(uint8_t a)                          // -1: a phrase.
{
    return a == 0xE4 ? 0 : a >= 0xE8 && a <= 0xEF ? a - 0xE7 : -1;
}

// A bank's recordings, from the card (it takes a moment: at the start, where the cartridge is known).
static void __attribute__((optimize("Os"))) voRead(int bank)
{
    if (voHow != 1 || voHave[bank] != 0xFF)
        return;
    const char *root = NabuMenu_StartDir();
    char        path[200];
    int         had = 0;
    for (int i = 0; i < VO_EACH; i++)
    {
        t_VoWav *w = &voWav[bank][i];
        if (w->n == 0)                                  // (Its size, from the folder.)
            continue;
        uint32_t size = w->n;
        uint8_t *d = voMem + voUsed;
        w->n = 0;
        snprintf(path, sizeof(path), "%s%splugins/odyssey2/voice/E%X%02X.WAV", root, root[0] != 0 ? "/" : "", bank == 0 ? 4 : bank + 7, 0x80 + i);
        if (size < 46 || size > voRoom - voUsed || napp->sdRead(path, 0, d, size) != (int)size)
            continue;
        if (memcmp(d, "RIFF", 4) != 0 || memcmp(d + 8, "WAVE", 4) != 0)
            continue;
        uint32_t hz = 0, bits = 0;
        for (uint32_t at = 12; at + 8 <= size;)
        {
            uint32_t n = zip32(d + at + 4);
            if (n > size - at - 8)
                n = size - at - 8;
            if (memcmp(d + at, "fmt ", 4) == 0 && n >= 16)
            {
                hz   = zip32(d + at + 12);
                bits = (d[at + 8] | d[at + 9] << 8) == 1 && d[at + 10] == 1 ? d[at + 22] : 0;
            }
            else if (memcmp(d + at, "data", 4) == 0)
            {
                if (bits == 8 && hz >= 4000 && hz <= VO_LINES)
                {
                    w->at = voUsed + at + 8;
                    w->n  = n;
                    w->hz = (uint16_t)hz;
                    had++;
                }
                break;
            }
            at += 8 + n + (n & 1);
        }
        voUsed += (size + 3) & ~3u;
    }
    voHave[bank] = (uint8_t)had;
    debugf("Odyssey2: The Voice: %d recordings E%X, %u bytes so far", had, bank == 0 ? 4 : bank + 7, (unsigned)voUsed);
}

// Is there a Voice? mem: room for it. The ROMs first: they are the real thing.
static void __attribute__((optimize("Os"))) voOpen(uint8_t *mem, uint32_t room, int cartRom)
{
    static t_NappDirEnt ents[24];
    const char *root = NabuMenu_StartDir();
    char        dir[100], path[200];
    int         found = 0;
    voHow  = 0;
    voMem  = mem;
    voRoom = room;
    voUsed = 0;
    voRom  = NULL;
    memset(voHave, 0, sizeof(voHave));
    memset(voWav, 0, sizeof(voWav));
    voPairs();
    if (room < 0x20000)
        return;
    snprintf(dir, sizeof(dir), "%s%splugins/odyssey2/", root, root[0] != 0 ? "/" : "");
    memset(mem, 0, 0x10000);
    snprintf(path, sizeof(path), "%ssp0256b-019.bin", dir);
    if (nfwRead(path, mem + 0x1000, 0x800) == 0x800)
    {
        snprintf(path, sizeof(path), "%sspr128-003.bin", dir);
        if (nfwRead(path, mem + 0x4000, 0x4000) == 0x4000)
        {
            if (cartRom > 0)
            {
                snprintf(path, sizeof(path), "%sspr128-%03d.bin", dir, cartRom);
                (void)nfwRead(path, mem + 0x8000, 0x4000);
            }
            voRom = mem;
            voHow = 2;
            debugf("Odyssey2: The Voice, by its ROMs");
            return;
        }
    }
    strcat(dir, "voice");
    for (uint32_t start = 0; start < 2000;)             // What there is, and how big.
    {
        int n = napp->sdList(dir, start, ents, 24), more = 0;
        for (int i = 0; i < n; i++)
        {
            char    *end;
            uint32_t v = (uint32_t)strtoul(ents[i].name, &end, 16);
            int      bank = voBankOf((uint8_t)(v >> 8)), at = (int)(v & 0xFF) - 0x80;
            if (ents[i].isDir || end != ents[i].name + 4 || strcasecmp(end, ".wav") != 0 || bank < 0 || v > 0xFFFF || at < 0 || at >= VO_EACH)
                continue;
            if (voWav[bank][at].n == 0)
                found++, more++;
            voWav[bank][at].n = ents[i].size;
            voHave[bank] = 0xFF;
        }
        if (n <= 0 || (more == 0 && start > 300))       // (A card without paging gives the first ones again.)
            break;
        start += (uint32_t)n;
    }
    if (found > 0)
        voHow = 1;
    debugf("Odyssey2: The Voice: %d recordings", found);
}

static void voReset(void)
{
    voBank = 0;
    voWait = 0;
    voAt   = voEnd = NULL;
    voFrac = 0;
    if (voHow == 2)
        spReset();
}

static void VO_HOT voNext(void)                         // The one that waits, if nothing is said.
{
    if (voWait == 0 || voAt != NULL)
        return;
    int bank = voBankOf(voWait);
    int i    = voWait - 0x80;
    voWait = 0;
    if (bank >= 0)
    {
        voBank = (uint8_t)bank;
        return;
    }
    if (i < 0 || i >= VO_EACH)
        return;
    if (voHave[voBank] == 0xFF)
        voRead(voBank);
    const t_VoWav *w = &voWav[voBank][i];
    if (w->n == 0)
        return;
#ifdef NABU_HOST
    debugf("O2 voice: says E%X%02X at %u", voBank == 0 ? 4 : voBank + 7, 0x80 + i, (unsigned)o2Frames);
#endif
    voAt   = voMem + w->at;
    voEnd  = voAt + w->n;
    voStep = w->hz * 65536u / VO_LINES;
}

static void VO_HOT voPut(uint8_t a, uint8_t v)          // A write to 80h to FFh.
{
    if (voHow == 0 || (a == 0xA0 && v != 0x20))         // (Some games' writes to the 8244's A0 come here too: not a word.)
        return;
    if (!(v & 0x20))
    {
        voReset();
        return;
    }
    if (voHow == 2)
    {
        spWr(0x80, a);
        return;
    }
    if (voWait != 0)                                    // One waits already.
        return;
    voWait = a;
    voNext();
}

static inline bool VO_HOT voT0(void)
{
    return voHow == 2 ? spLrq == 0 : voWait != 0;
}

// Once a line: its sample, 128 is the middle. The voices stand there while it speaks, and go down slowly after it.
static void VO_HOT voLine(void)
{
    if (voHow == 0)
        return;
    if (voHow == 2 ? spBusy() : voAt != NULL)
    {
        voIdle = 0;
        if (!voUp)                                      // To the middle first, or it would be a click.
        {
            voNow = (uint8_t)(voNow + 2);
            voUp  = voNow >= 126;
        }
        if (voUp || voHow == 2)                         // (The chip goes on: a game asks it at once if it is there.)
            voFrac += voHow == 2 ? 9286u * 65536u / VO_LINES : voStep;
        if (voFrac >= 65536)
        {
            voFrac -= 65536;
            if (voHow == 2)
            {
                int s = (spSample() >> 7) + 128;
                if (voUp)
                    voNow = (uint8_t)(s < 0 ? 0 : s > 255 ? 255 : s);
            }
            else
            {
                voNow = *voAt++;
                if (voAt >= voEnd)
                {
                    voAt = NULL;
                    voNext();
                }
            }
        }
    }
    else
    {
        if (voNow == 0)
            return;
        if (++voIdle < 0x800)                           // The next word may be near.
            voNow = 128;
        else if ((voIdle & 31) == 0)
            voNow--, voUp = false;
    }
    uint8_t p = voPair[voNow >> 2];
    if (p != voLast)
    {
        voLast = p;
        boxPut(9, p >> 4);
        boxPut(10, p & 15);
    }
}
