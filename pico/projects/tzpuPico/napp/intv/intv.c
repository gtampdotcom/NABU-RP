// intv.c - the Intellivision for the NABU picoZ80 as a native program (.nap). Built from what the chips are
// documented to do (the CP1610's instruction set, the STIC's registers and cards, the AY-3-8914): no code of an
// emulator is used, but for the Intellivoice's SP0256 (below). A plugin only: the firmware has no copy.
//
//   CP1610: its 8 registers, the flags (S Z O C), SDBD, interrupts (the STIC's, at the start of each vertical
//   blank, to 1004h), the instructions' cycles. 14934 cycles a frame (894.886 kHz, 262 lines of 57).
//   STIC: 20x12 cards from BACKTAB (0200h), colour stack mode (and its coloured squares) or foreground/background
//   mode, GROM (256 cards) and GRAM (64), the border, its extension and the delays; 8 MOBs (sizes, flips, two
//   cards high, priority) and their collisions (with each other, the background and the border). The display is
//   on for a frame only if the program wrote 0020h in its vertical blank, as on the real one: the STIC's registers
//   and GRAM take writes only then, and while it shows the cards the CPU waits for the bus.
//   Sound: the AY-3-8914's registers (01F0h-01FDh) are the NABU's AY-3-8910's (the same clock), in its order.
//   Hand controllers (01FEh right, 01FFh left): joystick 1 (or the arrows) is the left disc, its button the top
//   side buttons; <<< or YES the lower left, >>> or NO the lower right; the digits are the keypad, RETURN Enter,
//   TAB or ESC Clear. Joystick 2 is the right controller's disc. SYM swaps the joysticks.
//   BIOS: exec.bin (8K) and grom.bin (2K), the user's, in plugins/intv/ (or the menu's folder, or the root).
//   The Intellivoice (0080h-0081h), if its ROM is there too (ivoice.bin or sp0256-012.bin, 2K): the SP0256 and the
//   SPB640's FIFO, sp0256.inl (MAME's, BSD-3-Clause: Joseph Zbiciak, Tim Lindner); its speech is channel C's volume
//   while it talks (as the TI-99's), played by a timer, the game's channel C again when it stops.
//   Cartridges: .rom (Intellicart: it says where it goes), .bin/.int/.itv (16-bit words, big-endian) with a .cfg
//   (jzIntv's [mapping] and [memattr]) next to it, or else placed as the usual mappings, the one whose header
//   (at 5000h) points into it. A .zip in its folder: the cartridge in it (a list if there are more than one).
//   Pictures: the F18A or PICO9918 (NabuPic.inl: 160 pixels made 240, 192 lines), or a TMS9918A (Graphics II,
//   pixel for pixel: a card's line has the two colours it has there).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"

#define PIC_COLOURS     16
#define PIC_PIX         uint8_t
#ifdef NFW_QUEUE
#define PIC_DEFER                                       // What is seen changes in the blank (NabuPic.inl picCommit, picOut).
#define PIC_OUT
#endif
#include "../../src/drivers/NABU/NabuPic.inl"

#if defined(__arm__)
#define IV_HOT          __attribute__((section(".time_critical.intv")))
#else
#define IV_HOT
#endif

#define IV_LINES        262
#define IV_LINE_CYC     57                      // 14934 a frame.
#define IV_VBL_END      67                      // The vertical blank's lines: 3790 cycles (the STIC's registers open).
#define IV_STALL        110                     // Cycles the STIC holds the bus at each row of cards,
#define IV_STALL_FRAME  42                      // and before the first.
#define SW              176                     // The screen as kept: 8 of border, 160, 8; 16 lines, 192, 16.
#define SH              224
#define PF_X            8
#define PF_Y            16
#define F_FG            0x10                    // In a line being made: a card's foreground pixel,
#define F_BORDER        0x20                    // the border.
#define TMS_H           192
#define TMS_BYTES       6144
#define TMS_COLOURS     0x2000
#define TMS_NAMES       0x1800
#define TMS_BYTE_US     8
#define TMS_LINE_PER    7

static bool      ivOn, tms;
static uint32_t  ivFrames;


// FujiNet: its cartridge's mailbox at 9C00h, the online games' list, TNFS servers' files.
static const char *appCheck(const uint8_t *d, uint32_t n)
{
    return n >= 0x400 && (d[0] == 0xA8 || n <= 0x20000) ? NULL : "Not an Intellivision cartridge";
}
static bool appWant(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && (strcasecmp(dot, ".rom") == 0 || strcasecmp(dot, ".bin") == 0 || strcasecmp(dot, ".int") == 0);
}
#define NN_BIG              __attribute__((section(".psram.net")))
#define TN_TITLE            "Intellivision: network"
#define TN_SERVERS          "fujinet.online", "apps.irata.online", NULL
#define TN_WANT(n)          appWant(n)
#define LB_PLATFORM         "intv"
#define LB_MAX              0x22000
#define LB_CHECK(name, d, n) appCheck(d, n)
#define FN_EOL              0x0A
#include "napp_lobby.inl"
#define MB_SLICE            512
#define MB_PAINT(ok)        ivMbDone(ok)
static void ivMbDone(bool ok);
#include "napp_fujimb.inl"
#define IV_MB               0x9C00

// Memory: every address's word, and what each 256-word page is.
static uint16_t *M;                             // 64K words (work).
static uint8_t   pgRd[256], pgWr[256];          // PG_x.
enum { PG_NONE, PG_MEM, PG_IO, PG_RAM8, PG_GRAM, PG_FUJI };
static uint8_t   grom[2048], gram[512];

// The cartridge: where its words go (from WHY to START).
#define IV_SEGS         32
typedef struct { uint32_t at; uint16_t addr; uint32_t words; } t_IvSeg;
static t_IvSeg   seg[IV_SEGS];
static int       segs;
typedef struct { uint16_t lo, hi; uint8_t bits; } t_IvRam;
static t_IvRam   ram[8];
static int       rams;
static bool      romFile;                       // An Intellicart .rom: the words at seg[].at are in place.
static const char *mapName;

// CP1610.
static uint16_t  R[8];
static uint8_t   fS, fZ, fO, fC, fI, fD;
static int32_t   budget;
static bool      irq, halted;

// STIC.
static uint16_t  stic[64];
static bool      open_, dispReq, dispOn, fgbg;
static int       ivY;
static uint8_t   done[SW * SH] __attribute__((aligned(4)));     // The frame. In SRAM: in PSRAM it is slow.
static bool      frReady;

// Controllers and sound.
static uint8_t   psg[16];
static uint8_t   padL, padR;                    // Their codes (bits set: pressed).
static int       fireBtn;                       // 0 top, 1 lower left, 2 lower right: what the joystick's button is.

// The pictures.
static const uint32_t ivRgb[16] = {
    0x000000, 0x002DFF, 0xFF3D10, 0xC9CFAB, 0x386B3F, 0x00A756, 0xFAEA50, 0xFFFCFF,
    0xBDACC8, 0x24B8FF, 0xFFB41F, 0x546E00, 0xFF4E57, 0xA496FF, 0x75CC80, 0xB51A58 };
static uint8_t   xMap[256];
static uint8_t  *tmsWant, *tmsHas;
static uint8_t   tmsOf[16], tmsDist[256];
static uint16_t  tmsAt, tmsNext, tmsSame;
static bool      tmsDirty, tmsAddr;
static int       tmsY, tmsLate;
#ifndef NABU_HOST
static uint64_t  tmsBase, tmsByteAt;
static uint32_t  tmsLine;
#endif

#ifdef NABU_HOST
static void ivHostFrame(void);                  // mame/picoz80nap_intv.c, after this.
#endif

// ---------------------------------------------------------------------------
// The bus
// ---------------------------------------------------------------------------
static void ivPsgWr(int r, uint16_t v);

static uint16_t ivSticRd(uint16_t a)
{
    a &= 0x3F;
    if (!open_)
        return a;                                               // Not the STIC's then.
    uint16_t v = stic[a];
    if (a < 0x08)  return (uint16_t)((v & 0x07FF) | 0x3800);
    if (a < 0x10)  return (uint16_t)((v & 0x0FFF) | 0x3000);
    if (a < 0x18)  return (uint16_t)(v & 0x3FFF);
    if (a < 0x20)  return (uint16_t)((v & 0x03FF) | 0x3C00);
    if (a == 0x21 && open_)
        fgbg = false;                           // A read in the blank: colour stack mode.
    if (a >= 0x28 && a <= 0x2C) return (uint16_t)((v & 0x000F) | 0x3FF0);
    if (a == 0x30 || a == 0x31) return (uint16_t)((v & 0x0007) | 0x3FF8);
    if (a == 0x32) return (uint16_t)((v & 0x0003) | 0x3FFC);
    return 0x3FFF;
}

static void ivSticWr(uint16_t a, uint16_t v)
{
    a &= 0x3F;
    if (!open_)
        return;
    if (a == 0x20)
        dispReq = true;
    else if (a == 0x21)
        fgbg = true;
    stic[a] = v;
}

static uint16_t ivPad(uint8_t code)
{
    return (uint16_t)(~code & 0xFF);
}

#include "sp0256.inl"

static uint16_t IV_HOT ivRd(uint16_t a)
{
    uint8_t p = pgRd[a >> 8];
    if (p == PG_MEM)
        return M[a];
    if (p == PG_IO)                             // 0000-03FF
    {
        if (a < 0x40)
            return ivSticRd(a);
        if ((a == 0x80 || a == 0x81) && spRomV != NULL)
            return spRd(a);                     // The Intellivoice.
        if (a >= 0x100 && a < 0x1F0)
            return (uint16_t)(M[a] & 0xFF);
        if (a >= 0x1F0 && a < 0x200)
        {
            int r = a - 0x1F0;
            if (r == 14) return ivPad(padR);
            if (r == 15) return ivPad(padL);
            return psg[r];
        }
        if (a >= 0x200 && a < 0x360)
            return M[a];
        return 0xFFFF;
    }
    if (p == PG_GRAM)                           // 3000-3FFF
        return a < 0x3800 ? grom[a & 0x7FF] : open_ ? gram[a & 0x1FF] : (uint16_t)(a & 0x1FF);
    if (p == PG_RAM8)
        return (uint16_t)(M[a] & 0xFF);
    return 0xFFFF;
}

// The mailbox is memory (a byte a word) that both write: the program its command, then a new number; then the answer, then the
// number again: 3 it, 4 the answer's, 5 the device, 6 the command, 7 how many parameters (10 their sizes, 20 they), 8 the data's
// length (it is at 40); B how it went, C the answer's length (140), E 6 or 15h.
static void ivMbDone(bool ok)
{
    uint16_t *b = M + IV_MB;
    for (int i = 0; i < mb.rxN; i++)
        b[0x140 + i] = mb.rx[i];
    b[0x0A] = ok ? 2 : 3;
    b[0x0B] = 0;
    b[0x0C] = (uint16_t)(mb.rxN & 255);
    b[0x0D] = (uint16_t)(mb.rxN >> 8);
    b[0x0E] = ok ? 0x06 : 0x15;
    b[0x04] = mb.seq;
}

static void ivMbWr(uint16_t a, uint16_t v)
{
    uint16_t *b = M + IV_MB;
    M[a] = v & 0xFF;
    if (a != IV_MB + 3 || M[a] == 0 || M[a] == b[4] || mb.busy)
        return;
    uint32_t n = b[8] | (uint32_t)b[9] << 8;
    mb.dev    = (uint8_t)b[5];
    mb.cmd    = (uint8_t)b[6];
    mb.params = (uint8_t)(b[7] > 8 ? 8 : b[7]);
    mb.txN    = 0;
    for (int i = 0; i < mb.params; i++)
    {
        int s = b[0x10 + i] > 4 ? 4 : b[0x10 + i];
        mb.tx[mb.txN++] = (uint8_t)s;
        for (int k = 0; k < s; k++)
            mb.tx[mb.txN++] = (uint8_t)b[0x20 + i * 4 + k];
    }
    for (uint32_t i = 0; i < n && i < 256; i++)
        mb.tx[mb.txN++] = (uint8_t)b[0x40 + i];
    b[0x0A] = 1;
    mbRun((uint8_t)v);
}

static void IV_HOT ivWr(uint16_t a, uint16_t v)
{
    uint8_t p = pgWr[a >> 8];
    if (p == PG_MEM)
        M[a] = v;
    else if (p == PG_IO)
    {
        if (a < 0x40)
            ivSticWr(a, v);
        else if ((a == 0x80 || a == 0x81) && spRomV != NULL)
            spWr(a, v);
        else if (a >= 0x100 && a < 0x1F0)
            M[a] = (uint16_t)(v & 0xFF);
        else if (a >= 0x1F0 && a < 0x1FE)
            ivPsgWr(a - 0x1F0, v);
        else if (a >= 0x200 && a < 0x360)
            M[a] = v;
    }
    else if (p == PG_GRAM)
    {
        if (a >= 0x3800 && open_)
            gram[a & 0x1FF] = (uint8_t)v;
    }
    else if (p == PG_RAM8)
        M[a] = (uint16_t)(v & 0xFF);
    else if (p == PG_FUJI)
        ivMbWr(a, v);
}

// ---------------------------------------------------------------------------
// CP1610
// ---------------------------------------------------------------------------
static inline void szf(uint16_t r)
{
    fS = (uint8_t)(r >> 15);
    fZ = r == 0;
}

static inline uint16_t ivAdd(uint16_t a, uint16_t b, int c)
{
    uint32_t r = (uint32_t)a + b + (uint32_t)c;
    fC = (uint8_t)((r >> 16) & 1);
    fO = (uint8_t)(((~(a ^ b) & (a ^ r)) >> 15) & 1);
    szf((uint16_t)r);
    return (uint16_t)r;
}

static inline uint16_t ivSub(uint16_t a, uint16_t b)          // a - b
{
    return ivAdd(a, (uint16_t)~b, 1);
}

static bool ivCond(int c)
{
    bool t;
    switch (c & 7)
    {
        case 0:  t = true; break;
        case 1:  t = fC; break;
        case 2:  t = fO; break;
        case 3:  t = !fS; break;
        case 4:  t = fZ; break;
        case 5:  t = (fS ^ fO) != 0; break;
        case 6:  t = fZ || (fS ^ fO) != 0; break;
        default: t = (fS ^ fC) != 0; break;
    }
    return (c & 8) ? !t : t;
}

static uint16_t ivShift(int type, uint16_t r, bool two)
{
    uint16_t v = r;
    switch (type)
    {
        case 0:                                                 // SWAP
            v = two ? (uint16_t)((r & 0xFF) | (r << 8)) : (uint16_t)((r >> 8) | (r << 8));
            fS = (uint8_t)((v >> 7) & 1);
            fZ = v == 0;
            return v;
        case 1:                                                 // SLL
            v = (uint16_t)(r << (two ? 2 : 1));
            break;
        case 2:                                                 // RLC
            if (two)
            {
                v = (uint16_t)((r << 2) | (fC << 1) | fO);
                fC = (uint8_t)(r >> 15);
                fO = (uint8_t)((r >> 14) & 1);
            }
            else
            {
                v = (uint16_t)((r << 1) | fC);
                fC = (uint8_t)(r >> 15);
            }
            break;
        case 3:                                                 // SLLC
            v = (uint16_t)(r << (two ? 2 : 1));
            fC = (uint8_t)(r >> 15);
            if (two)
                fO = (uint8_t)((r >> 14) & 1);
            break;
        case 4:                                                 // SLR
            v = (uint16_t)(r >> (two ? 2 : 1));
            fS = (uint8_t)((v >> 7) & 1);
            fZ = v == 0;
            return v;
        case 5:                                                 // SAR
            v = (uint16_t)((int16_t)r >> (two ? 2 : 1));
            fS = (uint8_t)((v >> 7) & 1);
            fZ = v == 0;
            return v;
        case 6:                                                 // RRC
            if (two)
            {
                v = (uint16_t)((r >> 2) | (fC << 14) | (fO << 15));
                fO = (uint8_t)((r >> 1) & 1);
            }
            else
                v = (uint16_t)((r >> 1) | (fC << 15));
            fC = (uint8_t)(r & 1);
            fS = (uint8_t)((v >> 7) & 1);
            fZ = v == 0;
            return v;
        default:                                                // SARC
            v = (uint16_t)((int16_t)r >> (two ? 2 : 1));
            fC = (uint8_t)(r & 1);
            if (two)
                fO = (uint8_t)((r >> 1) & 1);
            fS = (uint8_t)((v >> 7) & 1);
            fZ = v == 0;
            return v;
    }
    szf(v);
    return v;
}

#ifdef NABU_HOST
static FILE *ivTrace;                                           // INTV_TRACE=n: the first n instructions, to
static long  ivTraceN;                                          // SEGAREF/trace.txt; INTV_TRACE_AT=hex: from
static long  ivTraceAt = -1;                                    // that address's first instruction.
#endif

// One instruction (or the interrupt): its cycles.
static int IV_HOT ivStep(void)
{
    if (halted)
        return 4;
#ifdef NABU_HOST
    if (ivTraceAt >= 0 && R[7] == ivTraceAt)
        ivTraceAt = -1;
    if (ivTraceN > 0 && ivTraceAt < 0)
    {
        ivTraceN--;
        fprintf(ivTrace, "%04X %03X  %04X %04X %04X %04X %04X %04X %04X  %c%c%c%c%c%c y%d\n", R[7], ivRd(R[7]) & 0x3FF, R[0], R[1], R[2],
                R[3], R[4], R[5], R[6], fS ? 'S' : '-', fZ ? 'Z' : '-', fO ? 'O' : '-', fC ? 'C' : '-', fI ? 'I' : '-', fD ? 'D' : '-', ivY);
        if (ivTraceN == 0)
            fclose(ivTrace);
    }
#endif
    uint16_t op = ivRd(R[7]++) & 0x3FF;
    bool     dbd = fD;
    fD = 0;
    int      cyc = 6;
    bool     intr = true;                                       // Interruptible after it.
    if (op < 0x040)
    {
        int n = op & 7;
        switch (op >> 3)
        {
            case 0:
                switch (op)
                {
                    case 0: halted = true; cyc = 4; break;      // HLT
                    case 1: fD = 1; cyc = 4; intr = false; break;   // SDBD
                    case 2: fI = 1; cyc = 4; intr = false; break;   // EIS
                    case 3: fI = 0; cyc = 4; intr = false; break;   // DIS
                    case 4:                                         // J, JSR (and E, D)
                    {
                        uint16_t w2 = ivRd(R[7]++), w3 = ivRd(R[7]++);
                        uint16_t to = (uint16_t)(((w2 & 0xFC) << 8) | (w3 & 0x3FF));
                        int      rr = (w2 >> 8) & 3;
                        if (rr != 3)
                            R[4 + rr] = R[7];
                        if ((w2 & 3) == 1)
                            fI = 1;
                        else if ((w2 & 3) == 2)
                            fI = 0;
                        R[7] = to;
                        cyc  = 12;
                        break;
                    }
                    case 5: cyc = 4; break;                         // TCI
                    case 6: fC = 0; cyc = 4; intr = false; break;   // CLRC
                    default: fC = 1; cyc = 4; intr = false; break;  // SETC
                }
                break;
            case 1: R[n]++; szf(R[n]); break;                       // INCR
            case 2: R[n]--; szf(R[n]); break;                       // DECR
            case 3: R[n] = (uint16_t)~R[n]; szf(R[n]); break;       // COMR
            case 4: R[n] = ivAdd((uint16_t)~R[n], 0, 1); break;     // NEGR
            case 5: R[n] = ivAdd(R[n], 0, fC); break;               // ADCR
            case 6:
                if (n < 4)                                          // GSWD
                {
                    uint16_t f = (uint16_t)((fS << 3) | (fZ << 2) | (fO << 1) | fC);
                    R[n] = (uint16_t)((f << 12) | (f << 4));
                }
                break;                                              // NOP, SIN
            default:                                                // RSWD
                fS = (uint8_t)((R[n] >> 7) & 1);
                fZ = (uint8_t)((R[n] >> 6) & 1);
                fO = (uint8_t)((R[n] >> 5) & 1);
                fC = (uint8_t)((R[n] >> 4) & 1);
                break;
        }
    }
    else if (op < 0x080)                                            // Shifts
    {
        int r = op & 3;
        bool two = (op & 4) != 0;
        R[r] = ivShift((op >> 3) & 7, R[r], two);
        cyc  = two ? 8 : 6;
        intr = false;
    }
    else if (op < 0x200)                                            // Register to register
    {
        int s = (op >> 3) & 7, d = op & 7;
        uint16_t v = R[s];
        switch (op >> 6)
        {
            case 2: R[d] = v; szf(v); break;                        // MOVR
            case 3: R[d] = ivAdd(R[d], v, 0); break;                // ADDR
            case 4: R[d] = ivSub(R[d], v); break;                   // SUBR
            case 5: (void)ivSub(R[d], v); break;                    // CMPR
            case 6: R[d] &= v; szf(R[d]); break;                    // ANDR
            default: R[d] ^= v; szf(R[d]); break;                   // XORR
        }
        if (d >= 6 && (op >> 6) != 5)
            cyc = 7;
    }
    else if (op < 0x240)                                            // Branches
    {
        uint16_t disp = ivRd(R[7]++);
        bool     go   = (op & 0x10) ? false : ivCond(op & 15);      // BEXT: no external conditions here.
        cyc = 7;
        if (go)
        {
            R[7] = (op & 0x20) ? (uint16_t)(R[7] - disp - 1) : (uint16_t)(R[7] + disp);
            cyc  = 9;
        }
    }
    else
    {
        int g = (op >> 6) & 7, m = (op >> 3) & 7, r = op & 7;
        if (g == 1)                                                 // MVO
        {
            uint16_t a;
            if (m == 0)
            {
                a   = ivRd(R[7]++);
                cyc = 11;
            }
            else
            {
                a   = R[m];
                cyc = 9;
                if (m >= 4)
                    R[m]++;
            }
            ivWr(a, R[r]);
            intr = false;
        }
        else
        {
            uint16_t v;
            if (m == 0)
            {
                v   = ivRd(ivRd(R[7]++));
                cyc = 10;
            }
            else if (m == 6)                                        // Pull
            {
                v   = ivRd(--R[6]);
                cyc = 11;
            }
            else if (dbd)
            {
                uint16_t lo = ivRd(R[m]) & 0xFF;
                if (m >= 4)
                    R[m]++;
                uint16_t hi = ivRd(R[m]) & 0xFF;
                if (m >= 4)
                    R[m]++;
                v   = (uint16_t)(lo | (hi << 8));
                cyc = 10;
            }
            else
            {
                v = ivRd(R[m]);
                if (m >= 4)
                    R[m]++;
                cyc = 8;
            }
            switch (g)
            {
                case 2: R[r] = v; break;                            // MVI
                case 3: R[r] = ivAdd(R[r], v, 0); break;            // ADD
                case 4: R[r] = ivSub(R[r], v); break;               // SUB
                case 5: (void)ivSub(R[r], v); break;                // CMP
                case 6: R[r] &= v; szf(R[r]); break;                // AND
                default: R[r] ^= v; szf(R[r]); break;               // XOR
            }
        }
    }
    if (intr && irq && fI && !fD)                                   // The STIC's interrupt: to 1004h.
    {
        irq = false;
        ivWr(R[6]++, R[7]);
        R[7] = 0x1004;
        cyc += 7;
    }
    return cyc;
}

static void IV_HOT ivRun(int cycles)
{
    budget += cycles;
    while (budget > 0)
        budget -= ivStep();
}

// ---------------------------------------------------------------------------
// Sound: the AY-3-8914's registers on the NABU's AY-3-8910.
// ---------------------------------------------------------------------------
static const uint8_t psgMask[14] = { 0xFF, 0xFF, 0xFF, 0xFF, 0x0F, 0x0F, 0x0F, 0xFF, 0xFF, 0x1F, 0x0F, 0x3F, 0x3F, 0x3F };
static const uint8_t psgTo[14]   = { 0, 2, 4, 11, 1, 3, 5, 12, 7, 6, 13, 8, 9, 10 };

static bool     vcTalk;                                             // Channel C is the Intellivoice's.
static uint32_t vcFrac;
#ifdef NABU_HOST
static FILE    *vcDump;                                             // INTV_VOICE: its samples (int16, 9286 Hz).
static FILE    *vcPlay;                                             // and what is played, at each call of the timer.
static int      vcJit, vcOwed;                                      // INTV_JITTER: so many lines at once, as on the chip.
#endif

// Its samples are made with the lines, and those come in bursts on the chip: none while a frame is drawn and sent,
// then many at once. So they wait in a queue, and a timer plays them.
#define VC_HZ       9286                                            // 3.12 MHz / 336.
#define VC_RING     2048                                            // 220 ms.
#define VC_AHEAD    384                                             // 41 ms, more than two frames, before the first.
static uint8_t           vcRing[VC_RING];
static volatile uint32_t vcIn, vcOut;                               // The lines', the timer's.
static volatile bool     vcGo;                                      // The timer plays.
static volatile bool     vcDry;                                     // It had nothing to.
static uint32_t          vcGaps;                                    // So many times in the middle of speech.
static volatile bool     vcEnd;                                     // All of it is made: the rest as it is.
static uint32_t          vcSkip;
static uint64_t          vcT0;                                      // This speech: since when, its samples,
static uint32_t          vcMade;                                    // for the log: how well the emulation keeps up.

// Where the time goes: to the log, of every 5 seconds (ivProfLine) and of each speech.
enum { PR_RUN, PR_RENDER, PR_VOICE, PR_SHOW, PR_PIC, PR_WAIT, PR_SYNC, PR_REST, PR_N };
typedef struct { uint32_t us[PR_N], lines, shown, worst; uint64_t t0; } t_IvProf;
static t_IvProf          prAll, prTalk;
static uint64_t          prLast;

static void IV_HOT ivProf(int what)                                 // Since the last one, it was this.
{
    uint64_t now = napp->micros();
    uint32_t d   = (uint32_t)(now - prLast);
    prLast = now;
    prAll.us[what] += d;
    if (what == PR_PIC)
    {
        prAll.shown++;
        if (d > prAll.worst)
            prAll.worst = d;
    }
}

static void ivProfSay(const char *name, const t_IvProf *from)
{
    uint32_t ms = (uint32_t)((napp->micros() - from->t0) / 1000), p[PR_N];
    char     text[200];
    if (ms == 0)
        return;
    for (int i = 0; i < PR_N; i++)
        p[i] = (prAll.us[i] - from->us[i]) / 10 / ms;
    snprintf(text, sizeof(text), "NabuIntv: %s %u ms, speed %u%%: cpu %u render %u voice %u show %u pic %u wait %u sync %u rest %u; %u pictures, worst %u us",
             name, (unsigned)ms, (unsigned)((prAll.lines - from->lines) * 1000u / 157u / ms), (unsigned)p[PR_RUN], (unsigned)p[PR_RENDER],
             (unsigned)p[PR_VOICE], (unsigned)p[PR_SHOW], (unsigned)p[PR_PIC], (unsigned)p[PR_WAIT], (unsigned)p[PR_SYNC], (unsigned)p[PR_REST],
             (unsigned)(prAll.shown - from->shown), (unsigned)prAll.worst);
    napp->log(text);
}
static int               vcTimer = -1;                              // -1: none (an old firmware): played as made.

static void ivPsgOut(int r)
{
    uint8_t v = psg[r], to = psgTo[r];
    if (r == 8)
        v = (uint8_t)(0x40 | (v & 0x3F) | (vcTalk ? 0x24 : 0));    // The NABU's port directions: A out, B in.
    if (vcTalk && to == 10)
        return;
    else if (r >= 11)
        v = (v & 0x30) ? 0x10 : (uint8_t)(v & 15);                  // Its envelope, or the level.
    if (to == 13)
        NabuConsole_PsgForget(13);                                  // Written again: the envelope starts again.
    NabuConsole_Psg(&nfwCpu, to, v);
}

static void ivPsgWr(int r, uint16_t v)
{
    psg[r] = (uint8_t)(v & psgMask[r]);
    ivPsgOut(r);
}

static void ivSoundAgain(void)                                      // After the help, which silenced it.
{
    for (int r = 0; r < 14; r++)
    {
        if (r == 10)
            continue;                                               // Not the envelope's shape: not again.
        NabuConsole_PsgForget(psgTo[r]);
        ivPsgOut(r);
    }
}

static void IV_HOT ivVoiceTick(void *ctx)                           // In the timer's interrupt.
{
    (void)ctx;
    if (!vcGo)
        return;
    uint32_t at = vcOut;
    if (at == vcIn)
    {
        vcDry = true;                                               // The level stays; some ahead again first.
        vcGo = false;
        return;
    }
    uint8_t  v    = vcRing[at % VC_RING];
    uint32_t left = vcIn - at;
    // Little left, the emulation does not keep up: a sample in 16 lasts twice as long.
    uint32_t each = vcEnd || left >= VC_AHEAD / 2 ? 0 : 16;
    if (each != 0 && ++vcSkip >= each)
        vcSkip = 0;
    else
        vcOut = at + 1;
#ifdef NABU_HOST
    if (vcPlay != NULL)
        fputc(v, vcPlay);
#endif
    napp->out(NABU_IO_PSG_ADDR, 10);                                // (An interrupt's register is its own: NabuNative.c.)
    napp->out(NABU_IO_PSG_DATA, v);
}

// The Intellivoice: its samples (9286 Hz), one at most each line, as channel C's volume (tone and noise off); the
// game's channel C again once it stops.
static void IV_HOT ivVoiceLine(void)
{
    // Halfway between the AY's levels (each 3 dB, 15 as 255); the samples low, where its steps are fine: the least
    // error for the Intellivoice's speech (about 10 dB, the most 4 bits of it give).
    static const uint8_t edge[15] = { 0, 3, 4, 5, 7, 10, 14, 19, 27, 39, 54, 77, 109, 154, 218 };

    if (spRomV == NULL)
        return;
    if (!spBusy())
    {
        if (vcTalk)
        {
            if (vcTimer >= 0 && vcOut != vcIn)                      // Not all played yet (a short word: not begun).
            {
                vcEnd = true;
                vcGo  = true;
                return;
            }
            vcGo   = false;
            vcTalk = false;
            vcDry  = false;                                         // As it should at the end.
            uint32_t ms = (uint32_t)((napp->micros() - vcT0) / 1000);
            if (vcTimer >= 0 && (vcGaps > 0 || vcMade * 100u / VC_HZ * 1000u < ms * 90u))
            {
                char text[80];
                snprintf(text, sizeof(text), "NabuIntv: speech %u ms long took %u ms, %u gaps",
                         (unsigned)(vcMade * 1000u / VC_HZ), (unsigned)ms, (unsigned)vcGaps);
                napp->log(text);
            }
            ivProfSay("speech", &prTalk);
            vcGaps = 0;
            NabuConsole_PsgForget(7);
            NabuConsole_PsgForget(10);
            ivPsgOut(8);
            ivPsgOut(13);
        }
        return;
    }
    vcFrac += (uint32_t)(3120000ull * 65536u / 336u / 15700u);      // 9286 a second; 894886 / 57 lines a second.
    if (vcFrac < 65536)
        return;
    vcFrac -= 65536;
    int16_t smp = spSample();
#ifdef NABU_HOST
    if (vcDump != NULL)
        fwrite(&smp, 2, 1, vcDump);
#endif
    int s = (smp >> 6) + 48;
    s = s < 0 ? 0 : s > 255 ? 255 : s;
    int vol = 0;
    while (vol < 15 && s >= edge[vol])
        vol++;
    if (!vcTalk)
    {
        vcTalk = true;
        vcEnd  = false;
        vcMade = 0;
        vcT0   = napp->micros();
        prTalk = prAll;
        prTalk.t0 = vcT0;
        ivPsgOut(8);
    }
    vcEnd = false;
    vcMade++;
    if (vol < 1)
        vol = 1;
    if (vcTimer < 0)
    {
        NabuConsole_Psg(&nfwCpu, 10, (uint8_t)vol);
        return;
    }
    if (vcDry)
    {
        vcDry = false;
        vcGaps++;
    }
    uint32_t in = vcIn;
    if (in - vcOut < VC_RING)
    {
        vcRing[in % VC_RING] = (uint8_t)vol;
        vcIn = ++in;
    }
    if (!vcGo && in - vcOut >= VC_AHEAD)
        vcGo = true;
}

static void ivVoiceStart(void)
{
    vcGo  = false;
    vcIn  = vcOut = 0;
    vcDry = false;
    vcGaps = 0;
    if (spRomV != NULL && vcTimer < 0 && NAPP_HAS(napp, timerStart))
        vcTimer = napp->timerStart(VC_HZ, ivVoiceTick, NULL);
}

// ---------------------------------------------------------------------------
// The hand controllers.
// ---------------------------------------------------------------------------
static uint8_t ivDisc(uint8_t d)                                    // NFW_ bits: up 1, down 2, left 4, right 8.
{
    bool u = d & NFW_UP, dn = d & NFW_DOWN, l = d & NFW_LEFT, r = d & NFW_RIGHT;
    if (u && r)  return 0x16;
    if (u && l)  return 0x1C;
    if (dn && r) return 0x13;
    if (dn && l) return 0x19;
    if (u)       return 0x04;
    if (dn)      return 0x01;
    if (l)       return 0x08;
    if (r)       return 0x02;
    return 0;
}

static void ivControls(void)
{
    static const uint8_t keypad[10] = { 0x48, 0x81, 0x41, 0x21, 0x82, 0x42, 0x22, 0x84, 0x44, 0x24 };
    static const uint8_t side[3]    = { 0xA0, 0x60, 0xC0 };
    (void)NabuConsole_NesPad(0);                                    // The keys are read by it.
    uint64_t now = napp->micros();
    for (int p = 0; p < 2; p++)
    {
        int     n = p ^ nfwSwap;
        uint8_t s = nfwStick(n), k = n == 0 ? nfwKeys : 0, c = ivDisc((uint8_t)((s | k) & 0x0F));
        if (s & NFW_BTN_L)
            c |= side[fireBtn];
        if (p == 0)
        {
            if (k & NFW_BTN_L)          c |= 0x60;                  // <<< YES: lower left.
            if (k & NFW_BTN_R)          c |= 0xC0;                  // >>> NO: lower right.
            if (now < nfwAUntil)        c |= 0xA0;                  // Space: top.
            if (now < nfwDigitUntil)    c |= keypad[nfwDigit];
            if (now < nfwStartUntil)    c |= 0x28;                  // Enter
            if (now < nfwSelectUntil)   c |= 0x88;                  // Clear
        }
        if (p == 0)
            padL = c;
        else
            padR = c;
    }
}

// ---------------------------------------------------------------------------
// The STIC's picture.
// ---------------------------------------------------------------------------
static uint8_t rev8(uint8_t b)
{
    b = (uint8_t)((b >> 4) | (b << 4));
    b = (uint8_t)(((b & 0xCC) >> 2) | ((b & 0x33) << 2));
    return (uint8_t)(((b & 0xAA) >> 1) | ((b & 0x55) << 1));
}

// A line of the cards into l (SW + 8 bytes), 4 pixels at a time. What a row's cards are: once for its 8 lines.
typedef struct { const uint8_t *pat; uint32_t fg, bg; uint32_t sq[4]; } t_IvCard;
static uint32_t ivNib[16];                                          // 4 bits as 4 bytes' masks, the left one first.

static void IV_HOT ivCards(t_IvCard *k, int row, int *stack)
{
    int cs = *stack;
    for (int col = 0; col < 20; col++, k++)
    {
        uint16_t w = M[0x200 + row * 20 + col];
        uint8_t  fg, bg;
        if (fgbg)
        {
            fg     = (uint8_t)(w & 7);
            bg     = (uint8_t)(((w >> 9) & 3) | ((w >> 11) & 4) | ((w >> 9) & 8));      // Bits 9, 10, 13, 12.
            k->pat = (w & 0x800) ? &gram[((w >> 3) & 0x3F) * 8] : &grom[((w >> 3) & 0x3F) * 8];
        }
        else if ((w & 0x1800) == 0x1000)                            // Coloured squares.
        {
            uint8_t sq[4] = { (uint8_t)(w & 7), (uint8_t)((w >> 3) & 7), (uint8_t)((w >> 6) & 7),
                              (uint8_t)(((w >> 9) & 3) | ((w >> 11) & 4)) };
            for (int i = 0; i < 4; i++)
                k->sq[i] = (sq[i] == 7 ? (uint32_t)(stic[0x28 + cs] & 15) : (uint32_t)(sq[i] | F_FG)) * 0x01010101u;
            k->pat = NULL;
            continue;
        }
        else
        {
            if (w & 0x2000)
                cs = (cs + 1) & 3;
            fg     = (uint8_t)((w & 7) | ((w >> 9) & 8));
            bg     = (uint8_t)(stic[0x28 + cs] & 15);
            k->pat = (w & 0x800) ? &gram[((w >> 3) & 0x3F) * 8] : &grom[((w >> 3) & 0xFF) * 8];
        }
        k->fg = (uint32_t)(fg | F_FG) * 0x01010101u;
        k->bg = bg * 0x01010101u;
    }
    *stack = cs;
}

// The MOBs: where each one's lines are, and its bits.
typedef struct { int top, end, x, ys; uint8_t i, pw, rows; bool yf, xf, vis, inter; const uint8_t *pat; unsigned at, mask; } t_IvMob;

static int ivMobs(t_IvMob *m, int hd, int vd)
{
    int n = 0;
    for (int i = 7; i >= 0; i--)
    {
        uint16_t xr = stic[i], yr = stic[8 + i], ar = stic[16 + i];
        int      x = xr & 0xFF;
        m->vis   = (xr & 0x200) != 0;
        m->inter = (xr & 0x100) != 0;
        if (x == 0 || x >= 168 || (!m->vis && !m->inter))
            continue;
        bool yres = (yr & 0x80) != 0;
        int  card = (ar & 0x800) ? (ar >> 3) & 0x3F : (ar >> 3) & 0xFF;
        if (yres)
            card &= ~1;
        m->i    = (uint8_t)i;
        m->xf   = (yr & 0x400) != 0;
        m->yf   = (yr & 0x800) != 0;
        m->rows = yres ? 16 : 8;
        m->ys   = (yr >> 8) & 3;
        m->pw   = (xr & 0x400) ? 2 : 1;
        m->pat  = (ar & 0x800) ? gram : grom;
        m->mask = (ar & 0x800) ? 0x1FF : 0x7FF;
        m->at   = (unsigned)card * 8;
        m->x    = x + hd;
        m->top  = ((yr & 0x7F) + vd) * 2;
        m->end  = m->top + (m->rows << m->ys);
        m++;
        n++;
    }
    return n;
}

// Line py's MOBs over s (the cards, with F_FG and F_BORDER): the lowest number on top; the collisions of those that
// interact.
static void IV_HOT ivMobLine(const t_IvMob *m, int n, int py, uint8_t *s)
{
    uint8_t t[SW], k[SW];
    int     lo = SW, hi = 0;
    for (; n > 0; n--, m++)
    {
        if (py < m->top || py >= m->end)
            continue;
        int     row  = (py - m->top) >> m->ys, sr = m->yf ? m->rows - 1 - row : row;
        uint8_t bits = m->pat[(m->at + (unsigned)sr) & m->mask];
        if (bits == 0)
            continue;
        if (m->xf)
            bits = rev8(bits);
        int from = m->x, to = m->x + 8 * m->pw;
        if (to > SW)
            to = SW;
        if (from >= to)
            continue;
        if (lo > hi)
        {
            memset(t, 0, SW);
            memset(k, 0, SW);
        }
        if (from < lo) lo = from;
        if (to > hi)   hi = to;
        for (int px = from; px < to; px++)
        {
            if (!(bits & (0x80 >> ((px - from) >> (m->pw - 1)))))
                continue;
            if (m->inter)
                k[px] |= (uint8_t)(1 << m->i);
            if (m->vis)
                t[px] = (uint8_t)(m->i + 1);
        }
    }
    for (int px = lo; px < hi; px++)
    {
        uint8_t b = k[px];
        if (b != 0)
        {
            uint16_t hit = 0;
            if (s[px] & F_FG)
                hit |= 0x100;
            if (s[px] & F_BORDER)
                hit |= 0x200;
            bool many = (b & (b - 1)) != 0;
            if (hit != 0 || many)
                for (int i = 0; i < 8; i++)
                    if (b & (1 << i))
                        stic[0x18 + i] |= (uint16_t)(hit | (many ? (b & ~(1 << i)) : 0));
        }
        if (t[px] != 0 && !(s[px] & F_BORDER))
        {
            uint16_t ar = stic[16 + t[px] - 1];
            if (!((ar & 0x2000) && (s[px] & F_FG)))                 // Its priority: behind the cards' foreground.
                s[px] = (uint8_t)((s[px] & ~15) | (ar & 7) | ((ar >> 9) & 8));
        }
    }
}

// The frame, into done. A line at a time, in SRAM: whole pictures of it in PSRAM took 17 ms.
static void IV_HOT ivRender(void)
{
    static uint32_t cardL[(SW + 8) / 4], lineL[(SW + 8) / 4];       // The cards' line, and with the MOBs.
    t_IvCard  card[20];
    t_IvMob   mob[8];
    uint8_t  *l = (uint8_t *)cardL;
    if (!dispOn)
    {
        memset(done, 0, SW * SH);
        return;
    }
    if (ivNib[1] == 0)
        for (int i = 0; i < 16; i++)
            ivNib[i] = (i & 8 ? 0xFFu : 0) | (i & 4 ? 0xFF00u : 0) | (i & 2 ? 0xFF0000u : 0) | (i & 1 ? 0xFF000000u : 0);
    uint32_t border = (uint32_t)((stic[0x2C] & 15) | F_BORDER) * 0x01010101u;
    int      hd = stic[0x30] & 7, vd = stic[0x31] & 7, cs = 0, row = -1;
    bool     extL = stic[0x32] & 1, extT = (stic[0x32] & 2) != 0;
    int      mobs = ivMobs(mob, hd, vd);
    for (int y = 0; y < SH / 2; y++)
    {
        int by = y - PF_Y / 2, cy = by - vd;                        // The playfield's line, the cards'.
        memset(l, (int)(border & 0xFF), SW);
        if (by >= 0 && by < 96 && cy >= 0)
        {
            if (cy >> 3 != row)
            {
                row = cy >> 3;
                ivCards(card, row, &cs);
            }
            if (!(extT && by < 8))
            {
                uint8_t *d = l + PF_X + hd;
                for (int col = 0; col < 20; col++, d += 8)
                {
                    const t_IvCard *k = &card[col];
                    uint32_t a, b;
                    if (k->pat != NULL)
                    {
                        uint8_t bits = k->pat[cy & 7];
                        a = k->bg ^ ((k->bg ^ k->fg) & ivNib[bits >> 4]);
                        b = k->bg ^ ((k->bg ^ k->fg) & ivNib[bits & 15]);
                    }
                    else
                    {
                        a = k->sq[(cy & 4) ? 2 : 0];
                        b = k->sq[(cy & 4) ? 3 : 1];
                    }
                    memcpy(d, &a, 4);
                    memcpy(d + 4, &b, 4);
                }
                memset(l + PF_X + 160, (int)(border & 0xFF), 8);
                if (extL)
                    memset(l + PF_X, (int)(border & 0xFF), 8);
            }
        }
        for (int py = y * 2; py < y * 2 + 2; py++)
        {
            const uint32_t *from = cardL;
            for (int i = 0; i < mobs; i++)
            {
                if (py >= mob[i].top && py < mob[i].end)
                {
                    memcpy(lineL, cardL, SW);
                    ivMobLine(mob, mobs, py, (uint8_t *)lineL);
                    from = lineL;
                    break;
                }
            }
            uint32_t *to = (uint32_t *)(void *)&done[py * SW];
            for (int i = 0; i < SW / 4; i++)
                to[i] = from[i] & 0x0F0F0F0Fu;
        }
    }
}

static void ivFrameDone(void)
{
    frReady = true;
}

// The last frame into NabuPic.inl's picture: 160 pixels made 240 (two of every three doubled), the border around.
static void ivShow(void)
{
    for (int y = 0; y < PIC_LINES; y++)
    {
        int      sy = y - 24 + PF_Y;
        uint8_t *d = picBuf[y];
        if (sy < 0 || sy >= SH)
        {
            memset(d, done[PF_Y * SW], 256);                    // The border's colour, as the top of the screen.
            continue;
        }
        const uint8_t *s = &done[sy * SW];
        if (sy > 0 && y > 0 && memcmp(s, s - SW, SW) == 0)          // As the one above: most are, a card's are double.
        {
            memcpy(d, picBuf[y - 1], 256);
            continue;
        }
        for (int x = 0; x < 256; x++)
            d[x] = s[xMap[x]];
    }
    picBorder = done[PF_Y * SW];
}

// ---------------------------------------------------------------------------
// A TMS9918A: the frame in Graphics II, pixel for pixel (the 160 in the middle).
// ---------------------------------------------------------------------------
static void ivTmsColours(void)
{
    for (int i = 0; i < 16; i++)
    {
        uint32_t c = ivRgb[i], best = 0xFFFFFFFF;
        int      r = (int)((c >> 16) & 255), g = (int)((c >> 8) & 255), b = (int)(c & 255);
        for (int k = 1; k < 16; k++)
        {
            uint16_t t = tmsColours[k];
            int dr = r - (int)((t >> 8) * 17), dg = g - (int)(((t >> 4) & 15) * 17), db = b - (int)((t & 15) * 17);
            uint32_t d = (uint32_t)(3 * dr * dr + 4 * dg * dg + 2 * db * db);
            if (d < best)
            {
                best     = d;
                tmsOf[i] = (uint8_t)k;
            }
        }
    }
    for (int a = 0; a < 16; a++)
    {
        for (int b = 0; b < 16; b++)
        {
            uint16_t x = tmsColours[a], y = tmsColours[b];
            int dr = (int)(x >> 8) - (int)(y >> 8), dg = (int)((x >> 4) & 15) - (int)((y >> 4) & 15), db = (int)(x & 15) - (int)(y & 15);
            int d = 3 * dr * dr + 4 * dg * dg + 2 * db * db;
            tmsDist[a * 16 + b] = (uint8_t)(d > 255 ? 255 : d);
        }
    }
}

static void ivTmsBuild(void)
{
    for (int y = 0; y < TMS_H; y++)
    {
        const uint8_t *s = &done[(PF_Y + y) * SW];
        for (int cx = 0; cx < 32; cx++)
        {
            uint8_t px[8], n[16] = { 0 }, a = 1, b = 0, pat = 0;
            for (int i = 0; i < 8; i++)
            {
                int sx = cx * 8 + i - 40;                           // 48 is the playfield's first.
                px[i] = tmsOf[s[sx < 0 ? 0 : sx >= SW ? SW - 1 : sx]];
                n[px[i]]++;
            }
            for (int k = 1; k < 16; k++)
                if (n[k] > n[a])
                    a = (uint8_t)k;
            for (int k = 1; k < 16; k++)
                if (k != a && n[k] > 0 && (b == 0 || n[k] > n[b]))
                    b = (uint8_t)k;
            if (b == 0)
                b = a;
            else
            {
                for (int i = 0; i < 8; i++)
                    if (px[i] == a || (px[i] != b && tmsDist[px[i] * 16 + a] < tmsDist[px[i] * 16 + b]))
                        pat |= (uint8_t)(0x80 >> i);
            }
            unsigned at = (unsigned)(((y >> 3) * 32 + cx) * 8 + (y & 7));
            tmsWant[at]             = pat;
            tmsWant[TMS_BYTES + at] = (uint8_t)((a << 4) | b);
        }
    }
    tmsDirty = true;
    tmsSame  = 0;
}

static bool IV_HOT ivTmsSend(t_Z80CPU *cpu)
{
    if (!tmsDirty)
        return false;
    unsigned i = tmsAt;
    for (int n = 0; n < 512; n++, i++)
    {
        if (i >= 2 * TMS_BYTES)
            i = 0;
        if (tmsWant[i] == tmsHas[i])
        {
            if (++tmsSame >= 2 * TMS_BYTES)
            {
                tmsAt    = (uint16_t)i;
                tmsDirty = false;
                return false;
            }
            continue;
        }
        tmsSame = 0;
        unsigned a = i < TMS_BYTES ? i : TMS_COLOURS + i - TMS_BYTES;
        if (!tmsAddr || tmsNext != a)
        {
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)a);
            (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)((a >> 8) | 0x40));
            tmsAddr = true;
        }
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, tmsWant[i]);
        tmsHas[i] = tmsWant[i];
        tmsNext   = (uint16_t)(a + 1);
        tmsAt     = (uint16_t)(i + 1);
        return true;
    }
    tmsAt = (uint16_t)i;
    return true;
}

static void ivTmsStart(t_Z80CPU *cpu)
{
    static const uint8_t regs[8] = { 0x02, 0xC0, 0x06, 0xFF, 0x03, 0x36, 0x07, 0x01 };
    memset(tmsWant, 0, 2 * TMS_BYTES);
    memset(tmsHas, 0, 2 * TMS_BYTES);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x80);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x81);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x00);
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x40);
    for (unsigned a = 0; a < 0x3800; a++)
    {
        uint8_t v = 0;
        if (a >= TMS_NAMES && a < TMS_NAMES + 768)
            v = (uint8_t)(a - TMS_NAMES);
        else if (a == 0x1B00)
            v = 0xD0;                                           // No sprites.
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_DATA, v);
    }
    for (int i = 0; i < 8; i++)
    {
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, regs[i]);
        (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)(0x80 | i));
    }
    tmsAt   = tmsNext = tmsSame = 0;
    tmsAddr = false;
    tmsY    = tmsLate = 0;
    ivTmsColours();
    tmsDirty = false;
#ifndef NABU_HOST
    tmsBase   = time_us_64();
    tmsLine   = 0;
    tmsByteAt = 0;
#endif
}

static void ivTmsBorder(t_Z80CPU *cpu)
{
    uint8_t c = tmsOf[done[PF_Y * SW]];
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, (uint8_t)(0xF0 | c));
    (void)NabuPC_VDP(cpu, false, NABU_IO_VDP_CTRL, 0x87);
    tmsAddr = false;                                            // A register's write is the address's too.
}

// ---------------------------------------------------------------------------
// A line of the Intellivision's (and of the F18A's).
// ---------------------------------------------------------------------------
static void IV_HOT ivScan(void)
{
    if (ivY == 0)                                               // The vertical blank: the interrupt, the STIC open.
    {
        irq     = true;
        halted  = false;
        open_   = true;
        dispReq = false;
        ivControls();
    }
    ivProf(PR_REST);
    ivRun(IV_LINE_CYC);
    ivProf(PR_RUN);
    if (ivY == IV_VBL_END - 1)
    {
        irq    = false;
        dispOn = dispReq;
        open_  = !dispOn;                                       // Shut while it shows the cards.
        ivRender();
        ivFrameDone();
        ivFrames++;
        ivProf(PR_RENDER);
    }
    if (dispOn && ivY == IV_VBL_END)
        budget -= IV_STALL_FRAME + IV_STALL * ((stic[0x31] & 7) == 0 ? 13 : 12);   // The STIC has the bus for the cards.
#ifdef NABU_HOST
    if (vcJit > 0)
    {
        if (++vcOwed >= vcJit)
            for (; vcOwed > 0; vcOwed--)
                ivVoiceLine();
    }
    else
#endif
    ivVoiceLine();
    ivProf(PR_VOICE);
    prAll.lines++;
    if (++ivY >= IV_LINES)
        ivY = 0;
}

static void IV_HOT ivTmsLine(t_Z80CPU *cpu)
{
    ivScan();
    if (++tmsY >= 262)
        tmsY = 0;
    if (tmsY == 0)
    {
        if (frReady && (!tmsDirty || ++tmsLate >= 3))
        {
            ivTmsBuild();
            ivTmsBorder(cpu);
            frReady = false;
            tmsLate = 0;
        }
#ifdef NABU_HOST
        ivHostFrame();
#endif
    }
#ifdef NABU_HOST
    for (int i = 0; i < TMS_LINE_PER; i++)
        (void)ivTmsSend(cpu);
#endif
}

static void IV_HOT ivLine(t_Z80CPU *cpu)
{
    if (ivOn && tms)
    {
        ivTmsLine(cpu);
        return;
    }
    if (!ivOn)
        return;
    bool step = picStep(cpu);
    ivProf(PR_SYNC);
    if (!step)
        return;
    PIC_LINE(cpu);
    ivScan();
    if (picY == 240)
    {
        bool due = PIC_DUE();
        if (frReady && due)
        {
            ivShow();
            frReady = false;
        }
        ivProf(PR_SHOW);
        if (due)
        {
            PIC_SHOW(cpu);
            ivProf(PR_PIC);
        }
        static t_IvProf since;
        if (since.t0 == 0 || prLast - since.t0 >= 5000000u)
        {
            if (since.t0 != 0)
                ivProfSay("5 s", &since);
            prAll.worst = 0;
            since    = prAll;
            since.t0 = prLast;
        }
#ifdef NABU_HOST
        ivHostFrame();
#endif
    }
}

#ifndef NABU_HOST
static void IV_HOT ivRunLine(t_Z80CPU *cpu)
{
    ivLine(cpu);
    if (!tms)
    {
        picPace();
        ivProf(PR_WAIT);
        return;
    }
    tmsLine++;
    uint64_t now = time_us_64(), due = tmsBase + (uint64_t)tmsLine * 16688u / 262u;
    if (now > due + 50000)
    {
        tmsBase = now;
        tmsLine = 0;
        due     = now;
    }
    while ((now = time_us_64()) < due)
    {
        if (now >= tmsByteAt && ivTmsSend(cpu))
            tmsByteAt = now + TMS_BYTE_US;
    }
}
#else
static void ivRunLine(t_Z80CPU *cpu) { ivLine(cpu); }
#endif

// ---------------------------------------------------------------------------
// The BIOS and the cartridge
// ---------------------------------------------------------------------------
static bool ivBios(const char *name, uint8_t *to, uint32_t size)
{
    char path[NAPP_PATH_LEN];
    const char *dir = napp->startDir != NULL ? napp->startDir : "";
    snprintf(path, sizeof(path), "%s%splugins/intv/%s", dir, dir[0] != 0 ? "/" : "", name);
    if (napp->sdRead(path, 0, to, size) == (int)size)
        return true;
    return nfwBios(name, to, size);
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

// A .cfg next to the file (jzIntv's): [mapping] "$0000 - $1FFF = $5000", [memattr] "$D000 - $D3FF = RAM 8".
static char ivFile[NAPP_PATH_LEN];              // The cartridge's name: in a zip, as if next to it.

static bool ivCfg(uint32_t words)
{
    static char text[4096];
    char path[NAPP_PATH_LEN];
    const char *file = ivFile[0] != 0 ? ivFile : napp->file, *slash = strrchr(file, '/'), *dot = strrchr(file, '.');
    int len = dot != NULL && (slash == NULL || dot > slash) ? (int)(dot - file) : (int)strlen(file);
    snprintf(path, sizeof(path), "%.*s.cfg", len, file);
    int n = napp->sdRead(path, 0, text, sizeof(text) - 1);
    if (n <= 0)
        return false;
    text[n] = 0;
    int sect = 0;
    segs = rams = 0;
    for (char *line = text; line != NULL && *line != 0; )
    {
        char *end = strchr(line, '\n');
        if (end != NULL)
            *end++ = 0;
        char *semi = strchr(line, ';');
        if (semi != NULL)
            *semi = 0;
        while (*line == ' ' || *line == '\t')
            line++;
        if (line[0] == '[')
            sect = strncasecmp(line, "[mapping]", 9) == 0 ? 1 : strncasecmp(line, "[memattr]", 9) == 0 ? 2 : 0;
        else if (sect != 0 && line[0] == '$')
        {
            unsigned a = 0, b = 0, c = 0;
            char     kind[8] = "";
            int      bits = 16;
            if (sect == 1 && sscanf(line, "$%x - $%x = $%x", &a, &b, &c) == 3 && b >= a && segs < IV_SEGS)
            {
                seg[segs].at    = a;
                seg[segs].addr  = (uint16_t)c;
                seg[segs].words = b - a + 1;
                if (seg[segs].at < words)
                {
                    if (seg[segs].at + seg[segs].words > words)
                        seg[segs].words = words - seg[segs].at;
                    segs++;
                }
            }
            else if (sect == 2 && sscanf(line, "$%x - $%x = %7s %d", &a, &b, kind, &bits) >= 3 && strcasecmp(kind, "RAM") == 0 && rams < 8)
            {
                ram[rams].lo   = (uint16_t)a;
                ram[rams].hi   = (uint16_t)b;
                ram[rams].bits = (uint8_t)(bits <= 8 ? 8 : 16);
                rams++;
            }
        }
        line = end;
    }
    mapName = "cfg";
    return segs > 0;
}

// The usual mappings, each ranges filled in order (address, words).
typedef struct { const char *name; uint16_t r[4][2]; } t_IvMap;
static const t_IvMap ivMaps[] = {
    { "0", { { 0x5000, 0x2000 }, { 0xD000, 0x1000 }, { 0xF000, 0x1000 } } },
    { "1", { { 0x5000, 0x2000 }, { 0xD000, 0x3000 } } },
    { "2", { { 0x5000, 0x2000 }, { 0x9000, 0x3000 }, { 0xD000, 0x1000 } } },
    { "3", { { 0x5000, 0x2000 }, { 0x8800, 0x0800 }, { 0x9000, 0x2000 }, { 0xD000, 0x1000 } } },
    { "5", { { 0x5000, 0x3000 }, { 0x9000, 0x3000 } } },
    { "6", { { 0x6000, 0x2000 } } },
    { "7", { { 0x4800, 0x2000 } } },
    { "8", { { 0x5000, 0x1000 }, { 0x7000, 0x1000 } } },
    { "9", { { 0x5000, 0x2000 }, { 0x9000, 0x2000 }, { 0xD000, 0x1000 }, { 0xF000, 0x1000 } } },
};

static int ivMapPlace(const t_IvMap *m, uint32_t words)
{
    uint32_t at = 0;
    segs = 0;
    for (int i = 0; i < 4 && m->r[i][1] != 0 && at < words; i++)
    {
        uint32_t n = m->r[i][1];
        if (n > words - at)
            n = words - at;
        seg[segs].at    = at;
        seg[segs].addr  = m->r[i][0];
        seg[segs].words = n;
        segs++;
        at += n;
    }
    return at >= words;
}

static bool ivInSegs(uint16_t a)
{
    for (int i = 0; i < segs; i++)
        if (a >= seg[i].addr && (uint32_t)a < seg[i].addr + seg[i].words)
            return true;
    return a >= 0x1000 && a < 0x2000;                           // The EXEC's.
}

// What a raw file's words would be at an address, placed as segs says.
static int ivWordAt(const uint8_t *r, uint16_t a)
{
    for (int i = 0; i < segs; i++)
        if (a >= seg[i].addr && (uint32_t)a < seg[i].addr + seg[i].words)
            return be16(r + 2 * (seg[i].at + (a - seg[i].addr)));
    return -1;
}

// Which of the usual mappings: the smallest that holds it whose header's pointers (at 5000h, or 4800h) are in it.
static void ivGuess(const uint8_t *r, uint32_t words)
{
    int best = -1, bestScore = -1;
    uint32_t bestRoom = 0xFFFFFFFF;
    for (int k = 0; k < (int)(sizeof(ivMaps) / sizeof(ivMaps[0])); k++)
    {
        uint32_t room = 0;
        for (int i = 0; i < 4; i++)
            room += ivMaps[k].r[i][1];
        if (room < words || !ivMapPlace(&ivMaps[k], words))
            continue;
        int score = 0;
        uint16_t h = ivWordAt(r, 0x5000) >= 0 ? 0x5000 : 0x4800;
        for (int p = 0; p < 6; p++)
        {
            int lo = ivWordAt(r, (uint16_t)(h + 2 * p)), hi = ivWordAt(r, (uint16_t)(h + 2 * p + 1));
            if (lo < 0 || hi < 0)
                continue;
            uint16_t ptr = (uint16_t)((lo & 0xFF) | ((hi & 0xFF) << 8));
            if (ivInSegs(ptr))
                score += p == 2 ? 4 : 1;                        // The program's start counts most.
        }
        if (score > bestScore || (score == bestScore && room < bestRoom))
        {
            best      = k;
            bestScore = score;
            bestRoom  = room;
        }
    }
    if (best < 0)
        best = 0;
    ivMapPlace(&ivMaps[best], words);
    mapName = ivMaps[best].name;
}

// An Intellicart .rom: A8h, its segments (each: the first and last 256-word page, the words, a CRC).
static bool romWide;                                            // Its memory at 8000-9FFF is of 16 bits.
static bool ivRomFile(const uint8_t *r, uint32_t size)
{
    if (size < 3 || r[0] != 0xA8 || (uint8_t)(r[1] ^ r[2]) != 0xFF)
        return false;
    uint32_t at = 3;
    segs = 0;
    for (int i = 0; i < r[1]; i++)
    {
        if (at + 2 > size || segs >= IV_SEGS)
            return false;
        uint32_t lo = r[at], hi = r[at + 1], n = (hi - lo + 1) * 256;
        if (hi < lo || at + 2 + 2 * n + 2 > size)
            return false;
        seg[segs].addr  = (uint16_t)(lo << 8);
        seg[segs].words = n;
        seg[segs].at    = at + 2;                               // Its bytes' place (romFile).
        segs++;
        at += 2 + 2 * n + 2;
    }
    romWide = at + 16 <= size && (r[at + 8] & 0x07) == 3;       // How 8000-87FF is: read, written, 8 bits wide.
    mapName = "rom";
    return true;
}

static uint8_t *biosExec;

static const char *ivWhy(const uint8_t *r, uint32_t size)
{
    bool first = biosExec == NULL;                  // Not a game of the network's, started later.
    if (first)
        biosExec = napp_alloc(8192);
    if (biosExec == NULL)
        return "Not enough memory";
    if (first && (!ivBios("exec.bin", biosExec, 8192) || !ivBios("grom.bin", grom, 2048)))
        return "Needs exec.bin and grom.bin in plugins/intv/";
    if (first)
    {
        uint8_t *v = napp_alloc(2048);                              // The Intellivoice, if its ROM is there.
        spRomV = v != NULL && (ivBios("ivoice.bin", v, 2048) || ivBios("sp0256-012.bin", v, 2048)) ? v : NULL;
    }
    if (size == 2048 && r[0] == 0xE8 && r[1] == 0xBB && r[2] == 0xE8 && r[3] == 0x87)
        return "The Intellivoice's ROM: copy it to plugins/intv/ivoice.bin";
    rams    = 0;
    romFile = ivRomFile(r, size);
    if (!romFile)
    {
        if (size < 2 || size > 0x20000)
            return "Not an Intellivision cartridge";
        uint32_t words = size / 2;
        if (!ivCfg(words))
            ivGuess(r, words);
    }
    return NULL;
}

static void ivMap(const uint8_t *r)
{
    memset(M, 0xFF, 0x20000);
    memset(pgRd, PG_NONE, sizeof(pgRd));
    memset(pgWr, PG_NONE, sizeof(pgWr));
    for (int p = 0; p < 4; p++)
        pgRd[p] = pgWr[p] = PG_IO;
    for (int p = 0x30; p < 0x40; p++)
        pgRd[p] = pgWr[p] = PG_GRAM;
    for (int i = 0; i < 4096; i++)
        M[0x1000 + i] = be16(biosExec + 2 * i);
    for (int p = 0x10; p < 0x20; p++)
        pgRd[p] = PG_MEM;
    for (int i = 0; i < segs; i++)
    {
        for (uint32_t k = 0; k < seg[i].words; k++)
        {
            uint32_t a = seg[i].addr + k;
            if (a >= 0x10000)
                break;
            M[a] = romFile ? be16(r + seg[i].at + 2 * k) : be16(r + 2 * (seg[i].at + k));
            if (pgRd[a >> 8] == PG_NONE)
                pgRd[a >> 8] = PG_MEM;
        }
    }
    for (int i = 0; i < rams; i++)
    {
        for (uint32_t a = ram[i].lo; a <= ram[i].hi && a < 0x10000; a++)
            M[a] = 0;
        for (int p = ram[i].lo >> 8; p <= (ram[i].hi >> 8); p++)
            pgRd[p] = pgWr[p] = ram[i].bits == 8 ? PG_RAM8 : PG_MEM;
    }
    // A FujiNet cartridge: 8000-9FFF is memory, its end the mailbox.
    mbOn = romFile;
    for (int p = 0x80; p < 0xA0; p++)
        mbOn = mbOn && pgRd[p] == PG_NONE;
    if (mbOn)
    {
        memset(pgRd + 0x80, romWide ? PG_MEM : PG_RAM8, 0x20);
        memset(pgWr + 0x80, romWide ? PG_MEM : PG_RAM8, 0x20);
        memset(M + 0x8000, 0, 0x4000);
        pgWr[IV_MB >> 8] = PG_FUJI;
        M[IV_MB]         = 'F';
        M[IV_MB + 1]     = 'N';
        M[IV_MB + 2]     = 1;
        M[IV_MB + 0x0F]  = 1;
    }
    mbStart();
    for (int a = 0x100; a < 0x360; a++)
        M[a] = 0;
}

// ---------------------------------------------------------------------------
// Start, the screen again.
// ---------------------------------------------------------------------------
static void ivPicColours(void)
{
    for (int i = 0; i < 16; i++)
    {
        uint32_t c = ivRgb[i];
        picRgb[i]  = (uint16_t)((((c >> 20) & 15) << 8) | (((c >> 12) & 15) << 4) | ((c >> 4) & 15));
    }
    picRgbNew = true;
}

static void ivPicStart(t_Z80CPU *cpu)
{
    PIC_BEGIN();
    picStart(cpu);
    for (int y = 0; y < PIC_LINES; y++)
    {
        picLine[y].on = false;
        picLine[y].hs = 0;
        picLine[y].v  = (int16_t)y;
    }
    picBorder  = 0;
    picRgbNew  = true;
    f18Restore = true;
}

static void ivStart(t_Z80CPU *cpu, const uint8_t *r, uint32_t size, uint8_t *work)
{
    (void)size;
    uint8_t cols, vdp;
    int8_t  wide;
    NabuMenu_Screen(&cols, &wide, &vdp);
    tms     = wide >= 0 ? wide != 1 : !NabuF18A_Present(cpu);
    M       = (uint16_t *)(void *)work;
    tmsWant = work + 0x20000;
    tmsHas  = tmsWant + 2 * TMS_BYTES;
    ivMap(r);
    memset(gram, 0, sizeof(gram));
    memset(stic, 0, sizeof(stic));
    memset(psg, 0, sizeof(psg));
    memset(R, 0, sizeof(R));
    memset(done, 0, SW * SH);
    R[7]   = 0x1000;
    fS = fZ = fO = fC = fI = fD = 0;
    budget = 0;
    irq    = halted = false;
    ivY    = 0;
    open_  = true;
    dispReq = dispOn = fgbg = false;
    frReady = false;
    ivFrames = 0;
    spReset();
    vcTalk = false;
    vcFrac = 0;
    ivVoiceStart();
    fireBtn = napp_cfg_get("fire", 0);
    if (fireBtn < 0 || fireBtn > 2)
        fireBtn = 0;
    for (int x = 0; x < 256; x++)                               // 8 of border, 160 as 240, 8 of border.
        xMap[x] = (uint8_t)(x < 8 ? x : x < 248 ? PF_X + (x - 8) * 2 / 3 : PF_X + 160 + (x - 248));
    for (int i = 0; i < 14; i++)
        ivPsgWr(i, 0);
    memset(picBuf, 0, sizeof(picBuf));
    memset(picRgb, 0, sizeof(picRgb));
    ivPicColours();
    if (tms)
        ivTmsStart(cpu);
    else
    {
        picTimeStart();
        ivPicStart(cpu);
    }
    ivOn = true;
#ifdef NABU_HOST
    if (getenv("INTV_TRACE") != NULL && getenv("SEGAREF") != NULL)
    {
        char tp[300];
        snprintf(tp, sizeof(tp), "%s/trace.txt", getenv("SEGAREF"));
        ivTrace  = fopen(tp, "w");
        ivTraceN = ivTrace != NULL ? atol(getenv("INTV_TRACE")) : 0;
        if (getenv("INTV_TRACE_AT") != NULL)
            ivTraceAt = strtol(getenv("INTV_TRACE_AT"), NULL, 16);
    }
    if (getenv("INTV_VOICE") != NULL && getenv("SEGAREF") != NULL)
    {
        char vp[300];
        snprintf(vp, sizeof(vp), "%s/voice.raw", getenv("SEGAREF"));
        vcDump = fopen(vp, "wb");
        snprintf(vp, sizeof(vp), "%s/play.raw", getenv("SEGAREF"));
        vcPlay = fopen(vp, "wb");
        vcJit  = getenv("INTV_JITTER") != NULL ? atoi(getenv("INTV_JITTER")) : 0;
    }
#endif
    char line[120];
    snprintf(line, sizeof(line), "NabuIntv: mapping %s, %d segments%s, %s%s", mapName, segs, rams > 0 ? " and RAM" : "", tms ? "TMS9918A" : "F18A",
             spRomV == NULL ? "" : vcTimer >= 0 ? ", Intellivoice" : ", Intellivoice (no timer)");
    napp->log(line);
}

static void ivRedraw(t_Z80CPU *cpu)
{
    ivSoundAgain();
    if (tms)
    {
        ivTmsStart(cpu);
        frReady = true;
        return;
    }
#ifndef NABU_HOST
    {
        int from = picY - 240;
        picBase  = time_us_64() - (uint32_t)((from < 0 ? from + PIC_TV_LINES : from) * PIC_FRAME_US / PIC_TV_LINES);
    }
#endif
    picRedraw(cpu);
    ivPicStart(cpu);
    frReady = true;
}

// ---------------------------------------------------------------------------
// The plugin: napp_cart.inl, its menu on TV/NABU.
// ---------------------------------------------------------------------------
static const char *ivFireName(void)
{
    static const char *const n[3] = { "Top buttons", "Lower left", "Lower right" };
    return n[fireBtn];
}
static void ivFireDo(int d)
{
    fireBtn = (fireBtn + (d < 0 ? 2 : 1)) % 3;
    napp_cfg_set("fire", fireBtn);
}
static const t_NappSetting ivSet[] = {
    { "Fire button (saved)", ivFireName, ivFireDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
    LB_SETTING,
};
static const char *const ivHelp[] = {
    " Joystick 1 or the arrows: the left",
    "   controller's disc; its button: the",
    "   fire button above. Joystick 2: the",
    "   right controller's disc.",
    " Space: top side buttons",
    " <<< or YES: lower left button",
    " >>> or NO: lower right button",
    " 0-9: keypad, RETURN: Enter,",
    "   TAB or ESC: Clear",
    " SYM: swap the joysticks",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};

#define NAPC_TITLE          "Intellivision"
#define NAPC_HINT           ".rom .int .itv, or .bin .zip in intv/"
#define NAPC_ROM_MAX        0x22000
#define NAPC_AFTER          0
#define NAPC_WORK           (0x20000 + 4 * TMS_BYTES)
#define NAPC_WHY(r, n)      ivWhy(r, n)
#define NAPC_START          ivStart
#define NAPC_LINE           ivLine
#define NAPC_RUN            ivRunLine
#define NAPC_HELP           ivHelp
#define NAPC_SET            ivSet
#define NAPC_NSET           3
#define NAPC_REDRAW         ivRedraw
#define NAPC_ZIP            ivZip

// ---------------------------------------------------------------------------
// A .zip in the Intellivision's folder: its cartridge, or the one chosen of those in it ("[!]" first).
// ---------------------------------------------------------------------------
#include "../../src/drivers/NABU/NabuZip.inl"

#define IVZ_MAX         64
#define IVZ_ZIP_MAX     (1024 * 1024)
#define IVZ_ROWS        18

typedef struct { const uint8_t *dir; char name[NAPP_ENT_NAME]; } t_IvZip;

static bool ivZipExt(const char *n)
{
    const char *dot = strrchr(n, '.');
    return dot != NULL && (strcasecmp(dot, ".int") == 0 || strcasecmp(dot, ".bin") == 0 || strcasecmp(dot, ".rom") == 0 ||
                           strcasecmp(dot, ".itv") == 0);
}

static int ivZipChoose(const t_IvZip *z, int n, const char *file)
{
    int sel = 0, top = 0;
    for (int i = 0; i < n; i++)
    {
        if (strstr(z[i].name, "[!]") != NULL)
        {
            sel = i;
            break;
        }
    }
    const char *slash = strrchr(file, '/');
    key_joy(true);
    con_init(0);
    con_clear();
    int w = con_cols(), k;
    for (;;)
    {
        char line[NAPP_ENT_NAME + 4];
        con_inverse(1);
        con_text(0, 0, w, " Intellivision: which cartridge?");
        con_inverse(0);
        con_text(0, 1, w, slash != NULL ? slash + 1 : file);
        if (sel < top)
            top = sel;
        if (sel >= top + IVZ_ROWS)
            top = sel - IVZ_ROWS + 1;
        for (int r = 0; r < IVZ_ROWS; r++)
        {
            int i = top + r;
            line[0] = 0;
            if (i < n)
                snprintf(line, sizeof(line), " %.*s", (int)(strrchr(z[i].name, '.') - z[i].name), z[i].name);
            con_inverse(i == sel);
            con_text(0, 3 + r, w, line);
            con_inverse(0);
        }
        con_text(0, 23, w, w >= 40 ? " RETURN: play it   ESC: the menu" : " RETURN: play  ESC: menu");
        con_show();
        k = key_wait();
        if (k == K_UP && sel > 0)
            sel--;
        else if (k == K_DOWN && sel + 1 < n)
            sel++;
        else if (k == K_LEFT || k == K_BACK)
            sel = sel > IVZ_ROWS ? sel - IVZ_ROWS : 0;
        else if (k == K_RIGHT || k == K_FWD)
            sel = sel + IVZ_ROWS < n ? sel + IVZ_ROWS : n - 1;
        else if (k == K_ENTER || k == K_YES || k == K_ESC || k == K_NO)
            break;
    }
    con_clear();
    con_show();
    key_joy(false);
    return k == K_ESC || k == K_NO ? -1 : sel;
}

static const char *ivZip(const char *file, uint8_t **cart, uint32_t *size)
{
    uint32_t zsize = *size;
    if (zsize > IVZ_ZIP_MAX)
        return "Too big a zip";
    uint8_t *zip = napp_alloc(zsize);
    t_IvZip *z   = napp_alloc(sizeof(t_IvZip) * IVZ_MAX);
    if (zip == NULL || z == NULL)
        return "Not enough memory";
    if (napp->sdRead(file, 0, zip, zsize) != (int)zsize)
        return "Cannot read it";
    int            files, n = 0;
    const uint8_t *dir = zipDir(zip, zsize, &files);
    for (int i = 0; dir != NULL && i < files && n < IVZ_MAX && dir + 46 <= zip + zsize && zip32(dir) == 0x02014B50; i++)
    {
        int len = dir[28] | (dir[29] << 8), base = 0;
        if (dir + 46 + len > zip + zsize)
            break;
        for (int k = 0; k < len; k++)
        {
            if (dir[46 + k] == '/')
                base = k + 1;
        }
        int      nl   = len - base < NAPP_ENT_NAME - 1 ? len - base : NAPP_ENT_NAME - 1;
        uint32_t want = zip32(dir + 24);
        memcpy(z[n].name, dir + 46 + base, (size_t)nl);
        z[n].name[nl] = 0;
        if (nl > 0 && ivZipExt(z[n].name) && want >= 2 && want <= NAPC_ROM_MAX)
            z[n++].dir = dir;
        dir += 46 + len + (dir[30] | (dir[31] << 8)) + (dir[32] | (dir[33] << 8));
    }
    if (n == 0)
        return "No Intellivision cartridge in the zip";
    int c = n == 1 ? 0 : ivZipChoose(z, n, file);
    if (c < 0)
        return "";
    uint32_t want = zip32(z[c].dir + 24), crc = zip32(z[c].dir + 16);
    uint8_t *out  = napp_alloc(want);
    if (out == NULL)
        return "Too big for the plugin's memory";
    if (!zipRead(zip, zsize, z[c].name, crc, out, want))
        return "Cannot unpack the zip";
    const char *slash = strrchr(file, '/');
    snprintf(ivFile, sizeof(ivFile), "%.*s%s", slash != NULL ? (int)(slash - file) + 1 : 0, file, z[c].name);
    char line[NAPP_ENT_NAME + 40];
    snprintf(line, sizeof(line), "NabuIntv: %s from the zip (%d in it)", z[c].name, n);
    napp->log(line);
    *cart = out;
    *size = want;
    return NULL;
}

static bool nfwPicShot(t_NappShot *s);
static bool nfwG2Shot(t_NappShot *s, const uint8_t *pat, const uint8_t *col);
static bool ivShot(t_NappShot *s)
{
    if (!tms)
        return nfwPicShot(s);
    return nfwG2Shot(s, tmsWant, tmsWant + TMS_BYTES);      // A TMS9918A's is not in picBuf.
}
#define NAPP_SHOT           ivShot
#include "napp_cart.inl"
