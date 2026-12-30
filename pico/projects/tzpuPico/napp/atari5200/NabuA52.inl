// NabuA52.inl - what the Atari 5200 has of its own, for the 800XL's driver (napp/atari8/NabuA8.c with A8_5200): where its chips
// are, its cartridges, the BIOS, its controllers (an analog stick, two buttons, a keypad), a FujiNet cartridge's mailbox.
//
// 0000-3FFF RAM, 4000-BFFF the cartridge, C000 GTIA, D400 ANTIC, E800 POKEY, F800 the BIOS (2K, the user's own ROM). No PIA, no
// console keys. The sticks are POKEY's pots, the keypads its keyboard: GTIA's CONSOL says whose.
// The cartridges: 4K to 32K, a 16K of two chips, Bounty Bob's 40K, a Super Cart's 64K to 512K. Which a 16K is, is known from a list
// of the ones there are (MAME's a5200 software list has them), or found out by following its code both ways.
//
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#define A52_BANK        0x8000u
static uint8_t  a52Banks, a52Bank;                      // A Super Cart's 32K banks (1: any other), and the one that is in.
static bool     a52Bob;                                 // Bounty Bob's: 4000 and 5000 are switched, 8000 is not.
static uint8_t  a52BobIn[2];
static uint8_t  a52Consol;
static uint8_t  a52Stick[4];                            // The pots: player 1's across and down, player 2's.
static uint8_t  a52Low;                                 // The lower buttons, a bit each.
static uint8_t  a52Code;                                // The key held.
static bool     a52Paddle, a52Same;                     // The stick stays where it is put; a button is both of them.
static int      a52Speed = 4;                           // How fast it goes there.
static void A8_HOT pkFire(uint8_t bit);
#ifndef A52_MAIL                                        // A FujiNet cartridge's mailbox: the plugin's (napp_fujimb.inl).
#define A52_MAIL        false
#define A52_MAILMEM     NULL
#define A52_MAILRD(a)   0xFF
#endif

// ---------------------------------------------------------------------------
// The cartridge
// ---------------------------------------------------------------------------
static uint32_t __attribute__((optimize("Os"))) a52Crc(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n-- > 0)
    {
        c ^= *p++;
        for (int i = 0; i < 8; i++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

// The 16K cartridges of two chips.
static const uint32_t a52Two[] = {
    0x4019ECEC, 0xB3B8E314, 0x04807705, 0x536A70FE, 0xF1F42BBD, 0xFD541C80, 0xBD52623B, 0x6A687F9C, 0x04B299A4, 0x0AF19345,
    0xCFD4A7F9, 0xD9AE4518, 0xBFD30C01, 0x59983C40, 0x2C676662, 0xECFA624F, 0x84DF4925, 0x931A454A, 0xC597C087, 0x2A640143,
    0x752F5EFD, 0x8873EF51, 0xABC2D1E4, 0xA18A9A40, 0xAEA6D2C2, 0x0F996184, 0x4336C2CC, 0xECBD1853, 0x10F33C90, 0xA97606AB,
    0xB68D61E8, 0x73B5B6FB, 0x7D819A9F, 0x69F23548, 0x75F566DF, 0x1D1CEE27, 0xB8FAAEC3, 0xE8B130C4, 0xCE07D9AD,
};

// An instruction's length, 0 for one that a program has not.
static int a52Len(uint8_t op)
{
    static const uint8_t not[] = { 0x04, 0x0C, 0x14, 0x1C, 0x34, 0x3C, 0x44, 0x54, 0x5C, 0x64, 0x74, 0x7C, 0x80, 0x89, 0x9C, 0x9E,
                                   0xD4, 0xDC, 0xF4, 0xFC, 0x1A, 0x3A, 0x5A, 0x7A, 0xDA, 0xFA };
    int lo = op & 0x1F;
    if ((op & 3) == 3 || op == 0 || (lo == 2 && op != 0xA2) || lo == 0x12 || memchr(not, op, sizeof(not)) != NULL)
        return 0;
    if (op == 0x20 || lo == 0x19)
        return 3;
    if (op == 0x40 || op == 0x60 || (op & 15) == 8 || (op & 15) == 10)
        return 1;
    return (op & 15) >= 12 ? 3 : 2;
}

// Its code followed from its start with the two chips' layout or one's: what is reached, less what cannot be right.
static int __attribute__((optimize("Os"))) a52Follow(const uint8_t *f, bool two, uint8_t *seen)
{
    uint16_t todo[64];
    int      n = 1, good = 0;
    memset(seen, 0, 0x1000);
    todo[0] = (uint16_t)(f[0x3FFE] | (f[0x3FFF] << 8));
    while (n > 0 && good < 3000)
    {
        uint32_t pc = todo[--n];
        for (;;)
        {
            if (pc >= 0xF800 || pc < 0x4000)            // The BIOS, or RAM: not to be followed.
                break;
            if (pc >= 0xBFFD)
                return -1;
            uint32_t at = pc - 0x4000;
            if (seen[at >> 3] & (1 << (at & 7)))
                break;
            seen[at >> 3] |= (uint8_t)(1 << (at & 7));
#define A52_AT(a)   f[two ? (((a) & 0x4000) ? 0x2000 : 0) + ((a) & 0x1FFF) : ((a) & 0x3FFF)]
            uint8_t op = A52_AT(at);
            int     len = a52Len(op);
            if (len == 0)
                return good > 60 ? good / 4 : 0;
            uint8_t  lo = A52_AT(at + 1), hi = A52_AT(at + 2);
            uint16_t to = (uint16_t)(lo | (hi << 8));
            good++;
            if (op == 0x40 || op == 0x60 || op == 0x6C)
                break;
            if ((op & 0x1F) == 0x10)
                to = (uint16_t)(pc + 2 + (int8_t)lo);
            else if (op != 0x20 && op != 0x4C)
                to = 0;
            if (to >= 0xC000 && to < 0xF800)
                return good / 4;
            if (op == 0x4C)
            {
                pc = to;
                continue;
            }
            if (to != 0 && n < 64)
                todo[n++] = to;
            pc += (uint32_t)len;
        }
    }
    return good;
}

// The file (n bytes, "room" there) as the console sees it: 32K banks. NULL, or why not. work: 4K.
static const char *a52Open(uint8_t *f, uint32_t n, uint32_t room)
{
    uint32_t type = 0;
    a52Bob   = false;
    a52Banks = 1;
    if (n > 16 && memcmp(f, "CART", 4) == 0)
    {
        type = (uint32_t)((f[4] << 24) | (f[5] << 16) | (f[6] << 8) | f[7]);
        n   -= 16;
        memmove(f, f + 16, n);
        if (!(type == 4 || type == 6 || type == 7 || type == 16 || type == 19 || type == 20 || (type >= 71 && type <= 74) || type == 159))
            return "Not an Atari 5200's kind:";
    }
    if (n == 0xA000)
    {
        if (type != 7)                                  // The 8K that stays is first: to the end with it.
        {
            if (room < 0xC000)
                return "Not enough memory for";
            memcpy(f + 0xA000, f, 0x2000);
            memmove(f, f + 0x2000, 0xA000);
        }
        a52Bob = true;
        return NULL;
    }
    if (n < 0x1000 || n > 0x80000 || (n & (n - 1)) != 0)
        return "Not an Atari 5200 cartridge:";
    if (n > A52_BANK)
    {
        a52Banks = (uint8_t)(n / A52_BANK);
        return NULL;
    }
    if (room < A52_BANK + 0x1000)
        return "Not enough memory for";
    bool two = type == 6;
    if (n == 0x4000 && type == 0)
    {
        uint32_t crc = a52Crc(f, n);
        for (unsigned i = 0; i < sizeof(a52Two) / sizeof(a52Two[0]); i++)
            two = two || a52Two[i] == crc;
        if (!two)
        {
            int one = a52Follow(f, false, f + A52_BANK), both = a52Follow(f, true, f + A52_BANK);
            two = both > one;
            A8_LOG("NabuA52: 16K, CRC %08X: one chip %d, two %d", (unsigned)crc, one, both);
        }
    }
    if (two && n == 0x4000)
    {
        memcpy(f + 0x4000, f + 0x2000, 0x2000);
        memcpy(f + 0x6000, f + 0x2000, 0x2000);
        memcpy(f + 0x2000, f, 0x2000);
    }
    else
        for (; n < A52_BANK; n *= 2)
            memcpy(f + n, f, n);
    A8_LOG("NabuA52: a cartridge, %s", two ? "of two chips" : "of one");
    return NULL;
}

static bool a52Fuji(const uint8_t *f)                   // A FujiNet program: it says so before its header.
{
    return !a52Bob && memcmp(f + (a52Banks - 1u) * A52_BANK + 0x7FE0, "FUJI", 4) == 0;
}

static uint8_t A8_HOT a52Rom(uint16_t a)
{
    if (!a52Bob)
        return a8File[a52Bank * A52_BANK + (a - 0x4000)];
    if (a >= 0x8000)
        return a8File[0x8000 + (a & 0x1FFF)];
    return a < 0x6000 ? a8File[((a & 0x1000) << 2) + (a52BobIn[(a >> 12) & 1] << 12) + (a & 0xFFF)] : 0xFF;
}

static void A8_HOT a8Banks(void)
{
    for (int p = 0; p < 256; p++)
    {
        a8Map[p]  = a8WMap[p] = NULL;
        a8IoPg[p] = 0;
        if (p < 0x40)
            a8Map[p] = a8WMap[p] = &s6Ram[p << 8];
        else if (p < 0xC0)
        {
            if (!a52Bob)
                a8Map[p] = a8File + a52Bank * A52_BANK + ((p - 0x40) << 8);
            else if (p >= 0x80)
                a8Map[p] = a8File + 0x8000 + ((p & 0x1F) << 8);
            else if (p < 0x60 && (p & 15) != 15)
                a8Map[p] = a8File + ((p & 0x10) << 10) + (a52BobIn[(p >> 4) & 1] << 12) + ((p & 15) << 8);
        }
        else if (p < 0xF0)
            a8IoPg[p] = 1;
        else
            a8Map[p] = &a8Os[(p - 0xC0) << 8];
    }
    if (a52Bob)
        a8IoPg[0x4F] = a8IoPg[0x5F] = 1;
    else if (a52Banks > 1)
    {
        a8Map[0xBF]  = NULL;                            // Its switch.
        a8IoPg[0xBF] = 1;
    }
    if (A52_MAIL)
    {
        for (int p = 0; p < 5; p++)
            a8Map[0xB0 + p] = A52_MAILMEM + (p << 8);
        a8Map[0xB5] = a8Map[0xB6] = a8Map[0xB7] = NULL;
    }
}

static void a52CartAt(uint16_t a)                       // An address of a switch: a Super Cart's, Bounty Bob's.
{
    int n = a & 0xFF;
    if (a52Bob && (a >> 8) != 0xBF)
    {
        if (n < 0xF6 || n > 0xF9)
            return;
        a52BobIn[(a >> 12) & 1] = (uint8_t)(n - 0xF6);
    }
    else if (a52Banks > 1 && (a >> 8) == 0xBF && n >= 0xC0)
    {
        uint8_t to = n >= 0xE0 ? 0xFF : n >= 0xD0 ? (uint8_t)((a52Bank & 12) | ((n >> 2) & 3)) : (uint8_t)((a52Bank & 3) | (n & 12));
        to &= (uint8_t)(a52Banks - 1);
        if (to == a52Bank)
            return;
        a52Bank = to;
    }
    else
        return;
    a8Banks();
}

static uint8_t A8_HOT a52CartRd(uint16_t a)
{
    if (A52_MAIL && a >= 0xB500 && a < 0xB800)          // The mailbox: what is read is what it is told.
        return A52_MAILRD(a);
    a52CartAt(a);
    return a >= 0x4000 && a < 0xC000 ? a52Rom(a) : 0xFF;
}

// ---------------------------------------------------------------------------
// The controllers
// ---------------------------------------------------------------------------
#define A52_MID         114
#define A52_FAR         108
#define A52_KEYTIME     8                               // A key typed: held 6 pictures, then up 2.
enum { K5_HASH = 1, K5_0, K5_STAR, K5_RESET, K5_9, K5_8, K5_7, K5_PAUSE, K5_6, K5_5, K5_4, K5_START, K5_3, K5_2, K5_1 };

static void a52Centre(void)
{
    memset(a52Stick, A52_MID, sizeof(a52Stick));
    a52Low = 0;
}

static uint8_t A8_HOT a52Pot(int r)
{
    return r < 4 && (a52Consol & 4) ? a52Stick[r] : r < 4 ? 228 : A52_MID;
}

static bool A8_HOT a52Lower(void)
{
    return (a52Low >> (a52Consol & 3)) & 1;
}

static void A8_HOT a52Repeat(void)                      // A key held comes again and again (its scan has no debounce); player 1's.
{
    if (A8_KEY_HELD && (a52Consol & 3) == 0 && (pkSkctl & 2))
    {
        pkKbcode = (uint8_t)((a52Code << 1) | 0x21 | (a52Lower() ? 0xC0 : 0));
        pkFire(0x40);
    }
}

static void a52Press(int code)
{
    a52Code   = (uint8_t)code;
    pkKeyTime = A52_KEYTIME;
    a52Repeat();
}

static void a52Power(bool cold)
{
    if (cold)
        memset(s6Ram, 0, 0x4000);
    a52Bank     = (uint8_t)(a52Banks - 1);
    a52BobIn[0] = a52BobIn[1] = 0;
    a52Consol   = 0;
}

static int a52KeyFor(int b)
{
    static const uint8_t digit[10] = { K5_0, K5_1, K5_2, K5_3, K5_4, K5_5, K5_6, K5_7, K5_8, K5_9 };
    if (b >= '0' && b <= '9')
        return digit[b - '0'];
    switch (b)
    {
        case '*': case '-': case ',': return K5_STAR;
        case '#': case '=': case '.': return K5_HASH;
        case '\r': case '\n': case 's': case 'S': return K5_START;
        case 'p': case 'P': return K5_PAUSE;
        case 'r': case 'R': return K5_RESET;
        case 0x1B: return K5_STAR;
        default: return 0;
    }
}

// The NABU's keys and joysticks, once a picture.
static void a8Frame(t_Z80CPU *cpu)
{
    static uint8_t keys, space, lower;                  // The arrows and the buttons' keys held; the letter keys' pictures left.
    static const uint8_t bit[4] = { 8, 4, 1, 2 };       // Right, left, up, down.
    if (pkKeyTime > 0)
        pkKeyTime--;
    space -= space > 0;
    lower -= lower > 0;
    while (pkKeyTime == 0)
    {
        int b = NabuConsole_Key(), k;
        if (b < 0)
            break;
        if (b >= 0xE0 && b < 0xE4)
            keys |= bit[b - 0xE0];
        else if (b >= 0xF0 && b < 0xF4)
            keys &= (uint8_t)~bit[b - 0xF0];
        else if (b == 0xE4 || b == 0xE5)                // >>> the upper button, <<< the lower.
            keys |= b == 0xE4 ? 0x10 : 0x20;
        else if (b == 0xF4 || b == 0xF5)
            keys &= (uint8_t)(b == 0xF4 ? ~0x10 : ~0x20);
        else if (b == 0xE7)                             // YES: START, NO: RESET, PAUSE.
            a52Press(K5_START);
        else if (b == 0xE6)
            a52Press(K5_RESET);
        else if (b == 0xE9)
            a52Press(K5_PAUSE);
        else if (b == 0xE8)
            kSym = true;
        else if (b == 0xEA)
        {
            NabuMenu_Return(cpu);
            return;
        }
        else if (b < 0x80 && kSym)
        {
            kSym = false;
            if (b == '9')
                a8Narrow = !a8Narrow;
            else if (b == '0')
                nfwSwapDo(0);
        }
        else if (b == ' ')
            space = 10;
        else if (b == 'b' || b == 'B')
            lower = 10;
        else if (b == 0x84)                             // Button 2 of joystick 1, let go: a tap.
            lower = 10;
        else if ((k = a52KeyFor(b)) != 0)
            a52Press(k);
    }
    uint8_t was = a52Low;
    for (int p = 0; p < 2; p++)
    {
        int     n = p ^ nfwSwap;
        uint8_t j = NabuConsole_Joy(n), d = 0, *pot = &a52Stick[p * 2];
        if (j & NAPP_JOY_UP)    d |= 1;
        if (j & NAPP_JOY_DOWN)  d |= 2;
        if (j & NAPP_JOY_LEFT)  d |= 4;
        if (j & NAPP_JOY_RIGHT) d |= 8;
        if (j & NAPP_JOY_FIRE)  d |= 16;
        if (p == 0)
            d |= (uint8_t)(keys | (space > 0 ? 16 : 0) | (lower > 0 ? 32 : 0));
        if (a52Same && (d & 48))
            d |= 48;
        for (int i = 0; i < 2; i++)                     // Across (4, 8), down (1, 2).
        {
            int by = i == 0 ? ((d >> 3) & 1) - ((d >> 2) & 1) : ((d >> 1) & 1) - (d & 1);
            int to = a52Paddle ? pot[i] + by * a52Speed : A52_MID + by * A52_FAR;
            pot[i] = (uint8_t)(to < A52_MID - A52_FAR ? A52_MID - A52_FAR : to > A52_MID + A52_FAR ? A52_MID + A52_FAR : to);
        }
        gtTrig[p] = (d & 16) ? 0 : 1;
        a52Low = (uint8_t)((a52Low & ~(1 << p)) | ((d & 32) ? 1 << p : 0));
    }
    gtTrig[2] = gtTrig[3] = 1;
    if ((a52Low & ~was) & (1 << (a52Consol & 3)))       // The lower button is the keyboard's SHIFT, CTRL and BREAK as well.
        pkFire(0x80);
    a52Repeat();
}
