// NabuM2Cpm.inl - a small CP/M 2.2 of our own for NabuM2.c: for a disk that has only programs on it and no system, as FujiNet's have.
//   It is no copy of anybody's: the calls are in C, and in the Z80's memory there is only what leads to them (EDh FCh). A disk is
//   the usual 8" one: 26 x 128, two tracks for a system, blocks of 1K, 64 names. A console's codes and the calls at 0040h (the
//   clock, the video memory) are those that fujinet-lib and its games use of Pickles & Trout's CP/M.
//   The prompt: DIR, A:, and a program's name with what it is to be told; nothing else.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC push_options
#pragma GCC optimize ("Os")
#define O_BDOS          0xEC06u
#define O_BIOS          0xF200u
#define O_STUBS         0xF240u
#define O_MORE          0xF2C0u
#define O_CCP           0xF2E0u
#define O_DPH           0xF300u
#define O_DPB           0xF320u
#define O_XLT           0xF330u
#define O_ALV           0xF350u
#define O_DIRBUF        0xF380u
static uint8_t  oX, oY, oEsc, oRow;                     // The console: where; how much of an ESC there is.
static bool     oRev, oGfx, oEdge;                      // oEdge: the last column has been written.
static uint8_t  oLine[80], oAt;                         // The prompt's.
static uint16_t oDma, oTrack, oSector;
static uint8_t  oUser, oFind;
static uint16_t oFcb;
static char     oFirst[10];                             // What is started by itself.

static uint8_t *oRam(uint16_t at)       { return &mRam[at]; }
static uint16_t oW(uint16_t at)         { return (uint16_t)(mRam[at] | mRam[(uint16_t)(at + 1)] << 8); }

// ---- The console ------------------------------------------------------------------------------------------------------------------
static void oCursor(void)
{
    uint16_t at = (uint16_t)(oY * 80 + oX);
    mCrt[14] = (uint8_t)(at >> 8);
    mCrt[15] = (uint8_t)at;
}

static void oDown(void)
{
    if (oY < 23)
    {
        oY++;
        return;
    }
    memmove(mVram, mVram + 80, 23 * 80);
    memset(mVram + 23 * 80, ' ', 80);
}

static void oPut(uint8_t c)
{
    if (oEsc == 1)
    {
        oEsc = c == 'Y' ? 2 : 0;
        return;
    }
    if (oEsc == 2)
    {
        oRow = (uint8_t)(c - 32);
        oEsc = 3;
        return;
    }
    if (oEsc == 3)
    {
        oEsc  = 0;
        oY    = oRow < 24 ? oRow : 23;
        oX    = (uint8_t)(c - 32) < 80 ? (uint8_t)(c - 32) : 79;
        oEdge = false;
        oCursor();
        return;
    }
    uint8_t *here = mVram + oY * 80 + oX;
    switch (c)
    {
    case 0x01: memset(here, ' ', (size_t)(80 - oX)); break;
    case 0x02: memset(here, ' ', (size_t)(1920 - oY * 80 - oX)); break;
    case 0x07: break;                                   // It has no bell.
    case 0x08:
        if (oX > 0 && !oEdge)
            oX--;
        oEdge = false;
        break;
    case 0x09:
        oX = (uint8_t)((oX | 7) + 1 < 80 ? (oX | 7) + 1 : 79);
        break;
    case 0x0A: oDown(); oEdge = false; break;
    case 0x0C: memset(mVram, ' ', 1920); oX = oY = 0; oEdge = false; break;
    case 0x0D: oX = 0; oEdge = false; break;
    case 0x0E: oRev = true; break;
    case 0x0F: oRev = false; break;
    case 0x11: oGfx = true; break;
    case 0x14: oGfx = false; break;
    case 0x19: mCrt[10] = 0x20; break;
    case 0x1A: mCrt[10] = 0; break;
    case 0x1B: oEsc = 1; break;
    default:
        if (c < 32)
            break;
        if (oEdge)                                      // Only now is it the next row's.
        {
            oEdge = false;
            oX    = 0;
            oDown();
        }
        c &= 0x7F;
        if (oGfx && c >= 0x40 && c < 0x60)
            c -= 0x40;
        mVram[oY * 80 + oX] = (uint8_t)(c | (oRev ? 0x80 : 0));
        if (oX == 79)
            oEdge = true;
        else
            oX++;
    }
    oCursor();
}
static void oSay(const char *t)
{
    while (*t != 0)
        oPut((uint8_t)*t++);
}
static bool oKey(void)      { return kIn != kOut; }
static uint8_t oGet(void)   { return kQueue[kOut++ % sizeof(kQueue)]; }

// ---- The disk ---------------------------------------------------------------------------------------------------------------------
static uint8_t *oPlace(uint32_t track, uint8_t r)       // A sector of 128 bytes; NULL: there is none.
{
    if (track >= 77 || !dD.in)
        return NULL;
    t_Track *t = &dTrack[track * 2];
    for (int i = 0; t->size == 0 && i < t->n; i++)
        if (t->s[i].r == r)
            return dD.d + t->at + (uint32_t)i * 128;
    return NULL;
}
static uint8_t oSkew(uint32_t i)                        // CP/M's order: every sixth.
{
    static const uint8_t is[26] = { 1, 7, 13, 19, 25, 5, 11, 17, 23, 3, 9, 15, 21, 2, 8, 14, 20, 26, 6, 12, 18, 24, 4, 10, 16, 22 };
    return is[i % 26];
}
static uint8_t *oRec(uint32_t n)    { return oPlace(2 + n / 26, oSkew(n)); }    // Of the files' part.
static uint8_t *oEnt(int i)                             // A name's 32 bytes, of 64.
{
    uint8_t *p = oRec((uint32_t)i >> 2);
    return p != NULL ? p + (i & 3) * 32 : NULL;
}

static bool oIs(const uint8_t *e, const uint8_t *fcb, bool part)        // part: the same 16K of it as well.
{
    if (e == NULL || (e[0] != oUser && fcb[0] != '?'))
        return false;
    for (int i = 1; i < 12; i++)
        if ((fcb[i] & 0x7F) != '?' && ((fcb[i] ^ e[i]) & 0x7F) != 0)
            return false;
    return !part || fcb[12] == '?' || ((e[12] ^ fcb[12]) & 31) == 0;
}
static int oLook(const uint8_t *fcb, bool part, int from)
{
    for (int i = from; i < 64; i++)
        if (oIs(oEnt(i), fcb, part))
            return i;
    return -1;
}

static int oOpen(uint8_t *fcb)
{
    int i = oLook(fcb, true, 0);
    if (i < 0)
        return 0xFF;
    memcpy(fcb + 12, oEnt(i) + 12, 20);
    fcb[14] = 0x80;                                     // Nothing written.
    return i & 3;
}
static int oClose(uint8_t *fcb)
{
    int i = oLook(fcb, true, 0);
    if (i < 0)
        return 0xFF;
    if (!(fcb[14] & 0x80))
    {
        memcpy(oEnt(i) + 12, fcb + 12, 20);
        oEnt(i)[14] = 0;
        dD.dirty = 180;
    }
    return i & 3;
}
static int oMake(uint8_t *fcb)
{
    for (int i = 0; i < 64; i++)
    {
        uint8_t *e = oEnt(i);
        if (e == NULL || e[0] != 0xE5)
            continue;
        memset(fcb + 13, 0, 19);
        memcpy(e, fcb, 32);
        e[0]     = oUser;
        dD.dirty = 180;
        return i & 3;
    }
    return 0xFF;
}
static int oBlock(void)                                 // One that nobody has; 0: the disk is full.
{
    uint8_t used[32] = { 3 };
    for (int i = 0; i < 64; i++)
    {
        const uint8_t *e = oEnt(i);
        for (int k = 16; e != NULL && e[0] < 32 && k < 32; k++)
            used[e[k] >> 3] |= (uint8_t)(1 << (e[k] & 7));
    }
    for (int b = 2; b < 243; b++)
        if (!(used[b >> 3] >> (b & 7) & 1))
            return b;
    return 0;
}

static uint8_t oMove(uint8_t *fcb, bool write)          // The record fcb[32] of the part that is open.
{
    uint8_t cr = fcb[32], *al = &fcb[16 + (cr >> 3 & 15)];
    if (write && *al == 0)
    {
        int b = oBlock();
        if (b == 0)
            return 2;
        *al = (uint8_t)b;
        int i = oLook(fcb, true, 0);                    // It is taken from now on.
        if (i >= 0)
            oEnt(i)[16 + (cr >> 3 & 15)] = (uint8_t)b;
    }
    if (*al == 0 || (!write && cr >= fcb[15]))
        return 1;
    uint8_t *p = oRec((uint32_t)*al * 8 + (cr & 7));
    if (p == NULL)
        return 1;
    for (int i = 0; i < 128; i++)
        if (write)
            p[i] = mRam[(uint16_t)(oDma + i)];
        else
            mRam[(uint16_t)(oDma + i)] = p[i];
    if (write)
    {
        fcb[14] = 0;
        if (cr >= fcb[15])
            fcb[15] = (uint8_t)(cr + 1);
        dD.dirty = 180;
    }
    return 0;
}

static uint8_t oNext(uint8_t *fcb, uint8_t part, bool write)            // Another 16K of it.
{
    if (oClose(fcb) == 0xFF && write)
        return 0xFF;
    fcb[12] = part;
    if (oOpen(fcb) != 0xFF)
        return 0;
    return write && oMake(fcb) != 0xFF ? 0 : 1;
}

static uint8_t oSeq(uint8_t *fcb, bool write)
{
    if (fcb[32] >= 128)
    {
        uint8_t was = fcb[12], why = fcb[12] < 31 ? oNext(fcb, (uint8_t)(fcb[12] + 1), write) : 1;
        if (why != 0)
        {
            fcb[12] = was;
            return 1;
        }
        fcb[32] = 0;
    }
    uint8_t why = oMove(fcb, write);
    if (why == 0)
        fcb[32]++;
    return why;
}

static uint8_t oRand(uint8_t *fcb, bool write)
{
    uint32_t n = fcb[33] | (uint32_t)fcb[34] << 8;
    if (fcb[35] != 0 || n >= 4096)
        return 6;
    if (fcb[12] != n >> 7 && oNext(fcb, (uint8_t)(n >> 7), write) != 0)
        return write ? 5 : 4;
    fcb[32] = n & 127;
    return oMove(fcb, write);
}

static void oSize(uint8_t *fcb)
{
    uint32_t most = 0;
    for (int i = 0; i < 64; i++)
        if (oIs(oEnt(i), fcb, false))
        {
            uint32_t n = (oEnt(i)[12] & 31) * 128u + oEnt(i)[15];
            most = n > most ? n : most;
        }
    fcb[33] = (uint8_t)most, fcb[34] = (uint8_t)(most >> 8), fcb[35] = 0;
}

static uint8_t oSearch(int from)
{
    int i = oLook(oRam(oFcb), true, from);
    oFind = (uint8_t)(i < 0 ? 64 : i + 1);
    if (i < 0)
        return 0xFF;
    memcpy(oRam(oDma & 0xFF80 ? oDma : 0x80), oRec((uint32_t)i >> 2), 128);
    return i & 3;
}

// ---- The calls --------------------------------------------------------------------------------------------------------------------
static uint32_t oLogged(void)   { return dD.in ? 1 : 0; }

// False: it waits, and is asked again.
static bool oBdos(void)
{
    uint8_t *fcb = oRam(zDE < 0xFFD0 ? zDE : 0x5C);
    uint8_t  user = fcb[0];
    uint16_t v = 0;
    switch (zC)
    {
    case 0: z.pc = 0; z.sp += 2; return true;
    case 1: case 3:
        if (!oKey())
            return false;
        v = oGet();
        if (zC == 1)
            oPut((uint8_t)v);
        break;
    case 2: oPut(zE); break;
    case 6:
        if (zE < 0xFE)
            oPut(zE);
        else if (zE == 0xFE)
            v = oKey() ? 0xFF : 0;
        else
            v = oKey() ? oGet() : 0;
        break;
    case 7: v = mRam[3]; break;
    case 8: mRam[3] = zE; break;
    case 9:
        for (uint16_t at = zDE, n = 0; mRam[at] != '$' && n < 4096; at++, n++)
            oPut(mRam[at]);
        break;
    case 10:
    {
        uint8_t *b = oRam(zDE);                         // How many there are, is kept in it until RETURN.
        if (mOwn && oFind != 0x80)
            b[1] = 0, oFind = 0x80;
        while (oKey())
        {
            uint8_t c = oGet();
            if (c == 13)
            {
                oFind = 0;
                oPut(13);
                goto done;
            }
            if (c == 8 || c == 127)
            {
                if (b[1] > 0)
                    b[1]--, oSay("\b \b");
            }
            else if (c >= 32 && b[1] < b[0])
                b[2 + b[1]++] = c, oPut(c);
        }
        return false;
    }
    case 11: v = oKey() ? 0xFF : 0; break;
    case 12: v = 0x22; break;
    case 13: oDma = 0x80; mRam[4] = 0; break;
    case 14: v = zE == 0 ? 0 : 0xFF; break;
    case 15: v = oOpen(fcb); break;
    case 16: v = oClose(fcb); break;
    case 17: oFcb = zDE; v = oSearch(0); break;
    case 18: v = oSearch(oFind); break;
    case 19:
        v = 0xFF;
        for (int i = 0; i < 64; i++)
            if (oIs(oEnt(i), fcb, false))
                oEnt(i)[0] = 0xE5, v = 0, dD.dirty = 180;
        break;
    case 20: v = oSeq(fcb, false); break;
    case 21: v = oSeq(fcb, true); break;
    case 22: v = oMake(fcb); break;
    case 23:
        v = 0xFF;
        for (int i = 0; i < 64; i++)
            if (oIs(oEnt(i), fcb, false))
            {
                for (int k = 1; k < 12; k++)
                    oEnt(i)[k] = fcb[16 + k] & 0x7F;
                v = 0, dD.dirty = 180;
            }
        break;
    case 24: v = (uint16_t)oLogged(); break;
    case 26: oDma = zDE; break;
    case 27: v = O_ALV; break;
    case 30:
        for (int i = 0; i < 64; i++)
            if (oIs(oEnt(i), fcb, false))
                memcpy(oEnt(i) + 1, fcb + 1, 11), dD.dirty = 180;
        break;
    case 31: v = O_DPB; break;
    case 32:
        if (zE == 0xFF)
            v = oUser;
        else
            oUser = zE & 15;
        break;
    case 33: v = oRand(fcb, false); break;
    case 34: case 40: v = oRand(fcb, true); break;
    case 35: oSize(fcb); break;
    case 36:
    {
        uint32_t n = (fcb[12] & 31) * 128u + fcb[32];
        fcb[33] = (uint8_t)n, fcb[34] = (uint8_t)(n >> 8), fcb[35] = 0;
        break;
    }
    }
done:
    if (zC >= 15 && zC <= 40 && zC != 26)
        fcb[0] = user;
    zHL = v;
    zA  = zL;
    zB  = zH;
    return true;
}

static bool oBios(int n)
{
    switch (n)
    {
    case 0: case 1:                                     // Again: the prompt.
        z.pc = O_CCP;
        z.sp = O_BDOS;
        return true;
    case 2: zA = oKey() ? 0xFF : 0; break;
    case 3:
        if (!oKey())
            return false;
        zA = oGet();
        break;
    case 4: oPut(zC); break;
    case 7: zA = 26; break;
    case 8: oTrack = 0; break;
    case 9: zHL = zC == 0 ? O_DPH : 0; break;
    case 10: oTrack = zBC; break;
    case 11: oSector = zBC; break;
    case 12: oDma = zBC; break;
    case 13: case 14:
    {
        uint8_t *p = oPlace(oTrack, (uint8_t)oSector);
        for (int i = 0; p != NULL && i < 128; i++)
            if (n == 13)
                mRam[(uint16_t)(oDma + i)] = p[i];
            else
                p[i] = mRam[(uint16_t)(oDma + i)], dD.dirty = 180;
        zA = p != NULL ? 0 : 1;
        break;
    }
    case 15: zA = 0; break;
    case 16: zHL = zDE != 0 ? mRam[(uint16_t)(zDE + zBC)] : zBC; break;
    }
    return true;
}

static void oMore(void)                                 // 0040h: B is which.
{
    uint32_t t = (uint32_t)(((uint64_t)mFrames * 1000 + (uint64_t)picY * 1000 / 262) / 599);    // 1/100 s since it was started.
    switch (zB)
    {
    case 14: zDE = (uint16_t)t; zHL = (uint16_t)(t >> 16); break;
    case 21: mBank |= 0x80; mMaps(); break;
    case 22: mBank &= 0x7F; mMaps(); break;
    }
}

// ---- The prompt -------------------------------------------------------------------------------------------------------------------
static const char *oName(const char *t, uint8_t *fcb)   // A name into an FCB; what is after it.
{
    memset(fcb, 0, 16);
    memset(fcb + 1, ' ', 11);
    while (*t == ' ')
        t++;
    if (t[0] != 0 && t[1] == ':')
        fcb[0] = (uint8_t)(t[0] - 'A' + 1), t += 2;
    int at = 1, end = 9;
    for (; *t > ' '; t++)
    {
        if (*t == '.')
            at = 9, end = 12;
        else if (*t == '*')
            while (at < end)
                fcb[at++] = '?';
        else if (at < end)
            fcb[at++] = (uint8_t)*t;
    }
    return t;
}

static void oRun(char *line)                            // A line of the prompt's.
{
    uint8_t fcb[36] = { 0 };
    for (char *p = line; *p != 0; p++)
        *p = (char)(*p >= 'a' && *p <= 'z' ? *p - 32 : *p);
    const char *rest = oName(line, fcb);
    oSay("\r\n");
    if (fcb[1] == ' ' || (fcb[0] > 1))
    {
        if (fcb[0] > 1)
            oSay("NO DISK\r\n");
        return;
    }
    if (memcmp(fcb + 1, "DIR        ", 11) == 0)
    {
        oName(rest, fcb);
        if (fcb[1] == ' ')
            memset(fcb + 1, '?', 11);
        int n = 0;
        for (int i = 0; i < 64; i++)
        {
            if (!oIs(oEnt(i), fcb, true) || (oEnt(i)[10] & 0x80))
                continue;
            oSay(n % 5 == 0 ? n > 0 ? "\r\n" : "" : " : ");
            for (int k = 1; k < 12; k++)
            {
                if (k == 9)
                    oPut(' ');
                oPut(oEnt(i)[k] & 0x7F);
            }
            n++;
        }
        oSay(n > 0 ? "\r\n" : "NO FILE\r\n");
        return;
    }
    if (fcb[9] == ' ')
        memcpy(fcb + 9, "COM", 3);
    fcb[0] = 0;
    uint16_t keep = oDma, at = 0x100;
    bool     fits = true;
    if (oOpen(fcb) == 0xFF)
    {
        for (char *p = line; *p > ' '; p++)
            oPut((uint8_t)*p);
        oSay("?\r\n");
        return;
    }
    for (oDma = at; oSeq(fcb, false) == 0; oDma = at)
    {
        at += 128;
        if (at > O_BDOS - 0x186)
        {
            fits = false;
            break;
        }
    }
    oDma = keep;
    if (!fits)
    {
        oSay("TOO LARGE\r\n");
        return;
    }
    const char *more = oName(rest, oRam(0x5C));
    oName(more, oRam(0x6C));
    mRam[0x7C] = 0;
    size_t n = strlen(rest);
    mRam[0x80] = (uint8_t)n;
    memcpy(oRam(0x81), rest, n + 1);
    oDma  = 0x80;
    oFind = 0;
    z.sp  = O_BDOS - 6;
    mRam[z.sp] = mRam[z.sp + 1] = 0;                    // Its RET is a warm start.
    zC   = 0;
    z.pc = 0x100;
}

static void oPrompt(void)                               // At O_CCP, again and again.
{
    if (oFirst[0] != 0 && mFrames > 30)                 // By itself, once.
    {
        char line[12];
        strcpy(line, oFirst);
        oFirst[0] = 0;
        oSay(line);
        oAt = 0xFF;
        oRun(line);
        return;
    }
    if (oAt == 0xFF)
    {
        bool text = false;                              // On a row of its own.
        for (int i = 0; i < 80; i++)
            text = text || mVram[oY * 80 + i] != ' ';
        if (text)
            oSay("\r\n");
        oX = 0;
        oRev = oGfx = false;
        mCrt[10] = 0;
        mBank &= 0x7F;
        mMaps();
        oSay("A>");
        oAt = 0;
    }
    while (oFirst[0] == 0 && oKey())
    {
        uint8_t c = oGet();
        if (c == 13)
        {
            oLine[oAt] = 0;
            oAt = 0xFF;
            oRun((char *)oLine);
            return;
        }
        if ((c == 8 || c == 127) && oAt > 0)
            oAt--, oSay("\b \b");
        else if (c >= 32 && c < 127 && oAt < sizeof(oLine) - 4)
            oLine[oAt++] = c, oPut(c);
    }
    z.t += 200;
}

static void mTrap(void)                                 // An EDh FCh: which it is, is where it is.
{
    uint16_t at = (uint16_t)(z.pc - 2);
    bool     done = true;
    if (!mOwn)
        return;
    if (at == O_BDOS)
        done = oBdos();
    else if (at == O_CCP)
    {
        z.pc = O_CCP;
        oPrompt();
        return;
    }
    else if (at == O_MORE)
        oMore();
    else if (at >= O_STUBS && at < O_STUBS + 68)
        done = oBios((at - O_STUBS) >> 2);
    z.t += done ? 120 : 400;
    if (!done)
        z.pc = at;
}

// The program that the file's name has in it, or the only one: it is started by itself.
static bool ownFind(const char *file)
{
    char        one[10] = "";
    int         n = 0;
    const char *slash = strrchr(file, '/');
    file = slash != NULL ? slash + 1 : file;
    oFirst[0] = 0;
    for (int i = 0; i < 64; i++)
    {
        const uint8_t *e = oEnt(i);
        int            k = 0, same = 0;
        if (e == NULL || e[0] != 0 || e[12] != 0 || (e[9] & 0x7F) != 'C' || (e[10] & 0x7F) != 'O' || (e[11] & 0x7F) != 'M')
            continue;
        for (; k < 8 && (e[1 + k] & 0x7F) > ' '; k++)
            one[k] = (char)(e[1 + k] & 0x7F);
        one[k] = 0;
        n++;
        while (same < k && (file[same] & 0xDF) == (one[same] & 0xDF))
            same++;
        if (k > 0 && same == k)
        {
            strcpy(oFirst, one);
            return true;
        }
    }
    if (n == 1)
        strcpy(oFirst, one);
    return n == 1;
}

static void ownStart(void)
{
    static const uint8_t dpb[15] = { 26, 0, 3, 7, 0, 242, 0, 63, 0, 0xC0, 0, 16, 0, 2, 0 };
    mRam[0] = 0xC3, mRam[1] = 0x03, mRam[2] = O_BIOS >> 8;
    mRam[3] = mRam[4] = 0;
    mRam[5] = 0xC3, mRam[6] = O_BDOS & 0xFF, mRam[7] = O_BDOS >> 8;
    mRam[0x40] = 0xC3, mRam[0x41] = O_MORE & 0xFF, mRam[0x42] = O_MORE >> 8;
    for (int i = 0; i < 17; i++)
    {
        uint16_t at = (uint16_t)(O_STUBS + i * 4);
        mRam[O_BIOS + i * 3] = 0xC3, mRam[O_BIOS + i * 3 + 1] = (uint8_t)at, mRam[O_BIOS + i * 3 + 2] = (uint8_t)(at >> 8);
        mRam[at] = 0xED, mRam[at + 1] = 0xFC, mRam[at + 2] = 0xC9;
    }
    static const uint16_t traps[3] = { O_BDOS, O_MORE, O_CCP };
    for (int i = 0; i < 3; i++)
        mRam[traps[i]] = 0xED, mRam[traps[i] + 1] = 0xFC, mRam[traps[i] + 2] = 0xC9;
    memset(oRam(O_DPH), 0, 16);
    mRam[O_DPH] = O_XLT & 0xFF, mRam[O_DPH + 1] = O_XLT >> 8;
    mRam[O_DPH + 8] = O_DIRBUF & 0xFF, mRam[O_DPH + 9] = O_DIRBUF >> 8;
    mRam[O_DPH + 10] = O_DPB & 0xFF, mRam[O_DPH + 11] = O_DPB >> 8;
    mRam[O_DPH + 14] = O_ALV & 0xFF, mRam[O_DPH + 15] = O_ALV >> 8;
    memcpy(oRam(O_DPB), dpb, 15);
    for (uint32_t i = 0; i < 26; i++)
        mRam[O_XLT + i] = oSkew(i);
    oX = oY = oEsc = 0;
    oRev = oGfx = oEdge = false;
    oUser = oFind = 0;
    oDma  = 0x80;
    oAt   = 0xFF;
    memset(mVram, ' ', sizeof(mVram));
    oCursor();
    mFrames = 0;
    z.sp = O_BDOS;
    z.pc = O_CCP;
}
#pragma GCC pop_options
