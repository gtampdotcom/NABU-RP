// NabuXtMouse.inl - a two-button mouse for the PC, and its driver, INT 33h, as a Microsoft one's (version 8): in the
// BIOS, so nothing has to be loaded. Included by NabuXt.c.
//
// The mouse is a NABU joystick: joystick 2 always, joystick 1 by the plugin's setting (MS_AUTO: while a program uses the
// mouse and not the game port; MS_KEYS: the arrow keys and one for fire instead). It goes slowly at first, then faster. Fire is the left button, SYM and then fire the right.
//
// The pointer is not drawn into the PC's memory: NabuXtVidPic.inl puts it over the picture, so a program that draws
// under it leaves no marks. A program's own routine (function 0Ch) is called from an interrupt (74h, a PS/2 mouse's).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

enum { MS_AUTO, MS_MOUSE, MS_PORT, MS_KEYS, MS_STICKS };
typedef struct { int16_t x0, y0, x1, y1; } t_MsBox;
typedef struct                                          // What functions 16h and 17h keep.
{
    int32_t  x, y;                                      // The pointer, in 1/256.
    int16_t  minX, maxX, minY, maxY, w, h;              // Where it may go; the screen, as the driver counts it.
    int16_t  show;                                      // 0: it is seen; less: hidden so many times.
    int16_t  hotX, hotY;
    uint16_t ratioX, ratioY, sens[3], page;             // Mickeys to 8 of its dots.
    uint16_t pic[32];                                   // Its shape: 16 lines to AND, 16 to XOR.
    uint16_t cellAnd, cellXor;                          // In text: the character's.
    uint8_t  hard;                                      // In text: the cursor's lines instead.
    uint16_t mask, hSeg, hOff;                          // The program's routine, and what it is for.
    int16_t  micX, micY;                                // Moved since function 0Bh.
    uint16_t downs[2], ups[2];
    int16_t  downX[2], downY[2], upX[2], upY[2];
    t_MsBox  away;                                      // Function 10h's: not seen in it.
    uint8_t  off;                                       // Function 1Fh's.
} t_Mouse;
static t_Mouse ms;
_Static_assert(sizeof(t_Mouse) <= 256, "function 15h's size");

static struct { uint8_t ev, btn; } msQ[8];              // For the program's routine.
static bool     msIn;                                   // It is running.
static uint16_t msStubCall;                             // The ROM's CALL FAR: its address.
static uint8_t  msStick = MS_AUTO;
static uint8_t  msBtn;                                  // Down: 1 left, 2 right.
static uint8_t  msHeld;                                 // Frames that a direction is held.
static bool     msRight[2];                             // This press of the fire button is the right one's.
static bool     msShown;                                // It was seen since the last picture: hidden to draw, no more.
static uint8_t  msDown[5];                               // MS_KEYS: what each holds down, by its scan code; 0: nothing.
static uint8_t  msLast, msWait;                          // The last arrow pressed repeats, as a keyboard's does.
static uint32_t msUsedAt;                               // The frame a program last asked where it is.

static const uint16_t msArrow[32] = {
    0x3FFF, 0x1FFF, 0x0FFF, 0x07FF, 0x03FF, 0x01FF, 0x00FF, 0x007F, 0x003F, 0x001F, 0x01FF, 0x10FF, 0x30FF, 0xF87F, 0xF87F, 0xFCFF,
    0x0000, 0x4000, 0x6000, 0x7000, 0x7800, 0x7C00, 0x7E00, 0x7F00, 0x7F80, 0x7C00, 0x6C00, 0x4600, 0x0600, 0x0300, 0x0300, 0x0000 };

static bool msSeen(void) { return ms.show >= 0 && !ms.off; }

static bool msText(void) { return svMode == 0 && !vidGraphics() && !(pcCard == PC_HERC && (hgMode & 2)); }

static int msStep(void)                                 // Across, the driver's dots to one of the screen's.
{
    if (msText())
        return vidCols() <= 40 ? 16 : 8;
    return vidKind() == VK_TD160 ? 4 : vidCols() <= 40 ? 2 : 1;
}

static bool msIsShown(void)                             // For the picture.
{
    int x = ms.x >> 8, y = ms.y >> 8;
    return (msSeen() || msShown) && !(x >= ms.away.x0 && x <= ms.away.x1 && y >= ms.away.y0 && y <= ms.away.y1);
}

// Where it is, as a program is told: in text a character's first dot.
static int msX(void) { return (ms.x >> 8) & ~(msStep() - 1); }
static int msY(void) { return (ms.y >> 8) & ~(msText() ? 7 : 0); }

static void msClamp(void)
{
    ms.x = ms.x < ms.minX * 256 ? ms.minX * 256 : ms.x > ms.maxX * 256 + 255 ? ms.maxX * 256 + 255 : ms.x;
    ms.y = ms.y < ms.minY * 256 ? ms.minY * 256 : ms.y > ms.maxY * 256 + 255 ? ms.maxY * 256 + 255 : ms.y;
}

// The screen's size by the BIOS's mode, or a Hercules', which has none: the pointer hidden, in its middle.
static void msNewMode(void)
{
    uint8_t m = bda8(0x49);
    ms.w = 640;
    ms.h = 200;
    if (svMode != 0)
    {
        for (int i = 0; i < SV_MODES; i++)
            if (svModes[i].mode == svMode)
            {
                ms.w = (int16_t)svModes[i].w;
                ms.h = (int16_t)svModes[i].h;
            }
    }
    else if (pcCard == PC_HERC && (hgMode & 2))
    {
        ms.w = 720;
        ms.h = 348;
    }
    else if (!vidGraphics())
        ms.h = (int16_t)((pcVga ? vidRows() : 25) * 8);
    else if (m == 0x0F || m == 0x10)
        ms.h = 350;
    else if (m == 0x11 || m == 0x12)
        ms.h = 480;
    ms.minX = ms.minY = 0;
    ms.maxX = (int16_t)(ms.w - 1);
    ms.maxY = (int16_t)(ms.h - 1);
    ms.x    = ms.w * 128;
    ms.y    = ms.h * 128;
    ms.show = -1;
    msShown = false;
    ms.hotX = ms.hotY = 0;
    ms.away = (t_MsBox){ 1, 1, 0, 0 };
    memcpy(ms.pic, msArrow, sizeof(ms.pic));
    ms.cellAnd = 0x77FF;
    ms.cellXor = 0x7700;
    ms.hard    = 0;
}

static void msRows(void)                                // Text has another number of rows.
{
    int16_t h = (int16_t)(vidRows() * 8);
    if (ms.maxY == ms.h - 1)
        ms.maxY = (int16_t)(h - 1);
    ms.h = h;
    msClamp();
}

static void msReset(void)                               // Functions 0 and 21h.
{
    msNewMode();
    ms.ratioX  = 8;
    ms.ratioY  = 16;
    ms.sens[0] = ms.sens[1] = 50;
    ms.sens[2] = 64;
    ms.page    = 0;
    ms.mask    = 0;
    ms.micX = ms.micY = 0;
    ms.off     = 0;
    for (int i = 0; i < 2; i++)
        ms.downs[i] = ms.ups[i] = 0;
    msQIn = msQOut = 0;
    msIn  = false;
}

static void msStart(void)                               // The PC starts.
{
    memset(&ms, 0, sizeof(ms));
    msReset();
    msArmed  = true;
    msUsedAt = pcFrames - 1000;
    msBtn = msHeld = 0;
    memset(msDown, 0, sizeof(msDown));
    msLast = 0;
}

// DOS has given all of INT 20h to 3Fh an IRET as it started: the driver's again, if no other was loaded.
static void msDosHook(void)
{
    uint8_t *v  = &pcRam[0x33 * 4];
    uint32_t at = ((uint32_t)(v[2] | (v[3] << 8)) << 4) + (uint32_t)(v[0] | (v[1] << 8));
    msArmed = false;
    if (at == 0 || pcRead8(at & 0xFFFFF) == 0xCF)
        vidVector(0x33, PC_ROM_SEG, romVec[0x33]);
}

// ---------------------------------------------------------------------------
// The joysticks
// ---------------------------------------------------------------------------
static bool msMine(void)                                // Joystick 1 is the mouse now, not the game port's.
{
    if (msStick != MS_AUTO)
        return msStick == MS_MOUSE;
    if (msSeen() || ms.mask != 0)
        return true;
    return pcFrames - msUsedAt < 120 && pcFrames - joyAt >= 120;
}

// Joystick 1 as keys: left, down, right, up, fire.
#define MS_FIRES            6
static const uint8_t msFireKey[MS_FIRES] = { 0x39, 0x1C, 0x1D, 0x38, 0x2A, 0x01 };     // Space Enter Ctrl Alt Shift Esc.
static uint8_t msFire;                                  // The setting.

static void msKeys(uint8_t v)
{
    static const uint8_t key[4] = { 0x4B, 0x50, 0x4D, 0x48 };
    for (int i = 0; i < 5; i++)
    {
        bool on = (v >> i) & 1;
        if (on == (msDown[i] != 0))
            continue;
        if (!on)
        {
            kbPut((uint8_t)(msDown[i] | 0x80));
            if (msLast == msDown[i])
                msLast = 0;
            msDown[i] = 0;
            continue;
        }
        msDown[i] = i < 4 ? key[i] : msFireKey[msFire];
        kbPut(msDown[i]);
        if (i < 4)
        {
            msLast = msDown[i];
            msWait = 30;                                // Half a second, then 15 a second.
        }
    }
}

static void msEvent(uint8_t ev)
{
    if (ms.off || !(ev & ms.mask))
        return;
    if (ev == 1 && msQIn != msQOut)                     // It moved, and the one that waits will say where to.
        return;
    if ((uint8_t)(msQIn - msQOut) >= 8)
        return;
    msQ[msQIn & 7].ev  = ev;
    msQ[msQIn & 7].btn = msBtn;
    msQIn++;
}

static void msButtons(uint8_t b)
{
    uint8_t was = msBtn;
    for (int i = 0; i < 2; i++)
    {
        uint8_t bit = (uint8_t)(1 << i);
        if (!((was ^ b) & bit))
            continue;
        msBtn ^= bit;
        if (b & bit)
        {
            ms.downs[i]++;
            ms.downX[i] = (int16_t)msX();
            ms.downY[i] = (int16_t)msY();
        }
        else
        {
            ms.ups[i]++;
            ms.upX[i] = (int16_t)msX();
            ms.upY[i] = (int16_t)msY();
        }
        msEvent((uint8_t)((b & bit ? 2 : 4) << (i * 2)));
    }
}

static uint8_t msFires(void)
{
    uint8_t b = 0;
    if ((pcJoy & 0x10) && msMine())
        b |= msRight[0] ? 2 : 1;
    if (pcJoy2 & 0x10)
        b |= msRight[1] ? 2 : 1;
    return b;
}

static void msJoy(int n, uint8_t v)                     // A joystick's byte from the NABU's keyboard.
{
    uint8_t *j = n == 0 ? &pcJoy : &pcJoy2;
    bool     press = (v & 0x10) && !(*j & 0x10);
    *j = v;
    if (n == 0 && msStick == MS_KEYS)
    {
        msKeys(v);
        return;
    }
    if (press)
    {
        msRight[n] = kbSym && (n == 1 || msMine());
        if (msRight[n])
            kbSym = false;
    }
    msButtons(msFires());
}

static void msFrame(void)                               // 60 times a second.
{
    bool    mine = msMine();
    uint8_t d    = (uint8_t)(((mine ? pcJoy : 0) | pcJoy2) & 0x0F);
    pcJoyPort = mine || msStick == MS_KEYS ? 0 : pcJoy;
    if (msLast != 0 && --msWait == 0)
    {
        msWait = 4;
        if (kbIn == kbOut)                              // Only if the last was taken.
            kbPut(msLast);
    }
    msButtons(msFires());
    if (d == 0)
    {
        msHeld = 0;
        return;
    }
    int n = msHeld < 6 ? 2 : msHeld < 14 ? 4 : msHeld < 24 ? 8 : 12;    // Mickeys: 2 are a dot of 320.
    if (msHeld < 255)
        msHeld++;
    int dx = ((d & 4) ? n : 0) - ((d & 1) ? n : 0), dy = ((d & 2) ? n : 0) - ((d & 8) ? n : 0);   // Left down right up.
    if (ms.off)
        return;
    ms.micX = (int16_t)(ms.micX + dx);
    ms.micY = (int16_t)(ms.micY + dy);
    ms.x += dx * 2048 / ms.ratioX;
    ms.y += dy * 2048 / ms.ratioY;
    msClamp();
    msEvent(1);
}

// ---------------------------------------------------------------------------
// The program's routine: INT 74h, whose code in the ROM (msRom) is held to it by C.
// ---------------------------------------------------------------------------
static int msIrq(void)                                  // From pcIrq(): something waits for it. The vector, or -1.
{
    if (msIn || pic8Isr != 0 || pic8Imr == 0xFF)
        return -1;
    msIn = true;
    return 0x74;
}

static void msCall(void)                                // The registers for it; none now: past the call.
{
    if (msQIn == msQOut || ms.mask == 0)
    {
        msQOut = msQIn;
        cIp    = (uint16_t)(cIp + 5);
        return;
    }
    poke16(&pcRom[msStubCall + 1], ms.hOff);
    poke16(&pcRom[msStubCall + 3], ms.hSeg);
    AX = msQ[msQOut & 7].ev;
    BX = msQ[msQOut & 7].btn;
    CX = (uint16_t)msX();
    DX = (uint16_t)msY();
    SI = (uint16_t)ms.micX;
    DI = (uint16_t)ms.micY;
    msQOut++;
}

static void msRom(void)
{
    static const uint8_t stub[] = { 0x60, 0x1E, 0x06, 0xFC, 0xFB, 0x0F, 0xFF, CB_MS, 0x9A, 0, 0, 0, 0, 0xFA, 0x0F, 0xFF, CB_MS1,
                                    0x07, 0x1F, 0x61, 0xCF };
    romVec[0x74] = romPut(stub, sizeof(stub));
    msStubCall   = (uint16_t)(romVec[0x74] + 8);
}

// ---------------------------------------------------------------------------
// INT 33h
// ---------------------------------------------------------------------------
static void msSwap(int16_t *lo, int16_t *hi)            // Functions 7 and 8: CX and DX, the less first.
{
    int16_t a = (int16_t)CX, b = (int16_t)DX;
    *lo = a < b ? a : b;
    *hi = a < b ? b : a;
    msClamp();
}

static void msCounts(const uint16_t *n, const int16_t *x, const int16_t *y, uint16_t *zero)
{
    int i = BX == 1;
    AX = msBtn;
    BX = n[i];
    CX = (uint16_t)x[i];
    DX = (uint16_t)y[i];
    zero[i] = 0;
}

static void int33(void)
{
    uint32_t es = (uint32_t)cS[S_ES] << 4;
    switch (AX)
    {
    case 0x00:
    case 0x21:
        msReset();
        AX = 0xFFFF;
        BX = 2;
        break;
    case 0x01:
        ms.away = (t_MsBox){ 1, 1, 0, 0 };
        if (ms.show < 0)
            ms.show++;
        msShown = msShown || msSeen();
        break;
    case 0x02:
        msShown = msShown || msSeen();
        ms.show--;
        break;
    case 0x03:
        msUsedAt = pcFrames;
        BX = msBtn;
        CX = (uint16_t)msX();
        DX = (uint16_t)msY();
        break;
    case 0x04:
        ms.x = (int16_t)CX * 256;
        ms.y = (int16_t)DX * 256;
        msClamp();
        break;
    case 0x05: msUsedAt = pcFrames; msCounts(ms.downs, ms.downX, ms.downY, ms.downs); break;
    case 0x06: msUsedAt = pcFrames; msCounts(ms.ups, ms.upX, ms.upY, ms.ups); break;
    case 0x07: msSwap(&ms.minX, &ms.maxX); break;
    case 0x08: msSwap(&ms.minY, &ms.maxY); break;
    case 0x09:
        ms.hotX = (int16_t)BX;
        ms.hotY = (int16_t)CX;
        for (int i = 0; i < 32; i++)
            ms.pic[i] = cRd16(S_ES, (uint16_t)(DX + i * 2));
        break;
    case 0x0A:
        ms.hard    = BX & 1;
        ms.cellAnd = CX;
        ms.cellXor = DX;
        break;
    case 0x0B:
        msUsedAt = pcFrames;
        CX = (uint16_t)ms.micX;
        DX = (uint16_t)ms.micY;
        ms.micX = ms.micY = 0;
        break;
    case 0x0C:
    case 0x14:                                          // The same, and the one before given back.
    {
        uint16_t mask = CX, off = DX, seg = cS[S_ES];
        if (AX == 0x14)
        {
            CX       = ms.mask;
            DX       = ms.hOff;
            cS[S_ES] = ms.hSeg;
        }
        ms.mask = mask & 0x7F;
        ms.hOff = off;
        ms.hSeg = seg;
        msQOut  = msQIn;
        break;
    }
    case 0x0F:
        if (CX != 0 && DX != 0)
        {
            ms.ratioX = CX;
            ms.ratioY = DX;
        }
        break;
    case 0x10: ms.away = (t_MsBox){ (int16_t)CX, (int16_t)DX, (int16_t)SI, (int16_t)DI }; break;
    case 0x15: BX = sizeof(ms); break;
    case 0x16: svWrite(es + DX, (const uint8_t *)&ms, sizeof(ms)); break;
    case 0x17:
        for (unsigned i = 0; i < sizeof(ms); i++)
            ((uint8_t *)&ms)[i] = cRd8(S_ES, (uint16_t)(DX + i));
        if (ms.ratioX == 0 || ms.ratioY == 0)           // Not what was kept.
            msReset();
        msQOut = msQIn;
        break;
    case 0x1A: ms.sens[0] = BX; ms.sens[1] = CX; ms.sens[2] = DX; break;
    case 0x1B: BX = ms.sens[0]; CX = ms.sens[1]; DX = ms.sens[2]; break;
    case 0x1D: ms.page = BX; break;
    case 0x1E: BX = ms.page; break;
    case 0x1F: ms.off = 1; BX = 0; cS[S_ES] = 0; break;
    case 0x20: ms.off = 0; AX = 0xFFFF; break;
    case 0x23: BX = 0; break;                           // English.
    case 0x24: BX = 0x0800; CX = 0x0400; break;         // 8.00, a PS/2's.
    case 0x26: BX = 0; CX = (uint16_t)(ms.w - 1); DX = (uint16_t)(ms.h - 1); break;
    case 0x2A: AX = (uint16_t)ms.show; BX = (uint16_t)ms.hotX; CX = (uint16_t)ms.hotY; DX = 4; break;
    default: break;
    }
}
