/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuSciK.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - SCI1's kernel: what the scripts call (part of NabuSci)
//
//                  What each call does follows ScummVM's SCI engine (GPLv2 or later).
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

// From the includer.
static uint32_t sciHostTicks(void);                  // 60 a second
static void     sciHostLog(const char *text);

static const char *const sciKNames[] = { "Load", "UnLoad", "ScriptID", "DisposeScript", "Clone", "DisposeClone", "IsObject", "RespondsTo", "DrawPic", "Show", "PicNotValid", "Animate", "SetNowSeen", "NumLoops", "NumCels", "CelWide", "CelHigh", "DrawCel", "AddToPic", "NewWindow", "GetPort", "SetPort", "DisposeWindow", "DrawControl", "HiliteControl", "EditControl", "TextSize", "Display", "GetEvent", "GlobalToLocal", "LocalToGlobal", "MapKeyToDir", "DrawMenuBar", "MenuSelect", "AddMenu", "DrawStatus", "Parse", "Said", "SetSynonyms", "HaveMouse", "SetCursor", "SaveGame", "RestoreGame", "RestartGame", "GameIsRestarting", "DoSound", "NewList", "DisposeList", "NewNode", "FirstNode", "LastNode", "EmptyList", "NextNode", "PrevNode", "NodeValue", "AddAfter", "AddToFront", "AddToEnd", "FindKey", "DeleteKey", "Random", "Abs", "Sqrt", "GetAngle", "GetDistance", "Wait", "GetTime", "StrEnd", "StrCat", "StrCmp", "StrLen", "StrCpy", "Format", "GetFarText", "ReadNumber", "BaseSetter", "DirLoop", "CanBeHere", "OnControl", "InitBresen", "DoBresen", "Platform", "SetJump", "SetDebug", "InspectObj", "ShowSends", "ShowObjs", "ShowFree", "MemoryInfo", "StackUsage", "Profiler", "GetMenu", "SetMenu", "GetSaveFiles", "GetCWD", "CheckFreeSpace", "ValidPath", "CoordPri", "StrAt", "DeviceInfo", "GetSaveDir", "CheckSaveGame", "ShakeScreen", "FlushResources", "SinMult", "CosMult", "SinDiv", "CosDiv", "Graph", "Joystick", "ShiftScreen", "Palette", "MemorySegment", "Intersections", "Memory", "ListOps", "FileIO", "DoAudio", "DoSync", "AvoidPath", "Sort", "ATan", "Lock", "StrSplit", "GetMessage", "IsItSkip", "MergePoly", "ResCheck", "AssertPalette", "TextColors", "TextFonts", "Record", "PlayBack", "ShowMovie", "SetVideoMode", "SetQuitStr", "DbugStr", "Empty", "Empty" };
#define SCI_KN  ((int)(sizeof(sciKNames) / sizeof(sciKNames[0])))

// Kernel call n's name. SCI0 has four file calls after SetCursor, DoAvoider for Platform, and stops at 0x72.
// SCI01 and later (QfG2, KQ1 SCI: EGA as SCI0 is) have SCI1's table: sciKern0 is what vocab 999 lists.
static bool sciKern0;
static const char *sciKNameOf(int n)
{
    static const char *const file0[4] = { "FOpen", "FPuts", "FGets", "FClose" };
    if (n < 0 || n >= SCI_KN)
        return "";
    if (!sciKern0)
        return n == 0x71 ? (sciV11 ? "PalVary" : "MoveCursor") : n == 0x7C && sciV11 ? "Message" : n == 0x26 && sciV11 ? "Empty" : sciKNames[n];
    if (n >= 0x72)
        return "";
    if (n >= 0x29 && n < 0x2D)
        return file0[n - 0x29];
    if (n == 0x55)
        return "DoAvoider";
    return sciKNames[n < 0x29 ? n : n - 4];
}

typedef uint16_t (*t_SciK)(int argc, uint16_t argp);
static t_SciK   sciKFn[SCI_KN];
static uint16_t sciKArgp;
static uint32_t sciKSeen[(SCI_KN + 31) / 32];
static uint32_t sciLastWait, sciWaitUntil;
static int      sciEventCounter;                    // GetEvent calls since the last Wait.
static int      sciTimePolls;                       // GetTime calls this frame.
static uint32_t sciTickSkew;                        // Ticks that went by inside kernel calls (kGetTime).
static uint16_t sciGame;                             // The game object.
static uint8_t  sciRestarting;                       // 1: restarted, 2: restored
static uint32_t sciRand = 0x12345;

#define K(i)    sciW((uint16_t)(argp + 2 + 2 * (i)))
#define KS(i)   ((int16_t)K(i))

// Selectors the kernel uses, found by name.
static int sel_x, sel_y, sel_z, sel_view, sel_loop, sel_cel, sel_priority, sel_signal, sel_nsTop, sel_nsLeft, sel_nsBottom,
           sel_nsRight, sel_brTop, sel_brLeft, sel_brBottom, sel_brRight, sel_underBits, sel_illegalBits, sel_xStep, sel_yStep,
           sel_client, sel_dx, sel_dy, sel_bMoveCnt, sel_bI1, sel_bI2, sel_bDi, sel_bXAxis, sel_bIncr, sel_completed,
           sel_xLast, sel_yLast, sel_type, sel_message, sel_modifiers, sel_play, sel_canBeHere, sel_cantBeHere, sel_doit,
           sel_delete, sel_lsTop, sel_lsLeft, sel_lsBottom, sel_lsRight, sel_moveSpeed, sel_cycleSpeed, sel_heading,
           sel_mover, sel_cycler, sel_number, sel_handle, sel_loop2, sel_vol, sel_flags, sel_text, sel_font, sel_mode,
           sel_state, sel_value, sel_max, sel_cursor, sel_elements, sel_size, sel_scaleSignal, sel_motionCue, sel_dataInc,
           sel_min, sel_sec, sel_frame, sel_name, sel_nodePtr, sel_key, sel_back, sel_fore, sel_parseLang, sel_printLang,
           sel_subtitleLang;

static SCI_HOT void sciSelInit(void)
{
    static const struct { int *p; const char *n; } t[] = {
        { &sel_x, "x" }, { &sel_y, "y" }, { &sel_z, "z" }, { &sel_view, "view" }, { &sel_loop, "loop" }, { &sel_cel, "cel" },
        { &sel_priority, "priority" }, { &sel_signal, "signal" }, { &sel_nsTop, "nsTop" }, { &sel_nsLeft, "nsLeft" },
        { &sel_nsBottom, "nsBottom" }, { &sel_nsRight, "nsRight" }, { &sel_brTop, "brTop" }, { &sel_brLeft, "brLeft" },
        { &sel_brBottom, "brBottom" }, { &sel_brRight, "brRight" }, { &sel_underBits, "underBits" },
        { &sel_illegalBits, "illegalBits" }, { &sel_xStep, "xStep" }, { &sel_yStep, "yStep" }, { &sel_client, "client" },
        { &sel_dx, "dx" }, { &sel_dy, "dy" }, { &sel_bMoveCnt, "b-moveCnt" }, { &sel_bI1, "b-i1" }, { &sel_bI2, "b-i2" },
        { &sel_bDi, "b-di" }, { &sel_bXAxis, "b-xAxis" }, { &sel_bIncr, "b-incr" }, { &sel_completed, "completed" },
        { &sel_xLast, "xLast" }, { &sel_yLast, "yLast" }, { &sel_type, "type" }, { &sel_message, "message" },
        { &sel_modifiers, "modifiers" }, { &sel_play, "play" }, { &sel_canBeHere, "canBeHere" },
        { &sel_cantBeHere, "cantBeHere" }, { &sel_doit, "doit" }, { &sel_delete, "delete" }, { &sel_lsTop, "lsTop" },
        { &sel_lsLeft, "lsLeft" }, { &sel_lsBottom, "lsBottom" }, { &sel_lsRight, "lsRight" },
        { &sel_moveSpeed, "moveSpeed" }, { &sel_cycleSpeed, "cycleSpeed" }, { &sel_heading, "heading" },
        { &sel_mover, "mover" }, { &sel_cycler, "cycler" }, { &sel_number, "number" }, { &sel_handle, "handle" },
        { &sel_loop2, "loop" }, { &sel_vol, "vol" }, { &sel_flags, "flags" }, { &sel_text, "text" }, { &sel_font, "font" },
        { &sel_mode, "mode" }, { &sel_state, "state" }, { &sel_value, "value" }, { &sel_max, "max" },
        { &sel_cursor, "cursor" }, { &sel_elements, "elements" }, { &sel_size, "size" },
        { &sel_scaleSignal, "scaleSignal" }, { &sel_motionCue, "motionCue" }, { &sel_dataInc, "dataInc" },
        { &sel_min, "min" }, { &sel_sec, "sec" }, { &sel_frame, "frame" }, { &sel_name, "name" },
        { &sel_nodePtr, "nodePtr" }, { &sel_key, "key" }, { &sel_back, "back" }, { &sel_fore, "fore" },
        { &sel_parseLang, "parseLang" }, { &sel_printLang, "printLang" }, { &sel_subtitleLang, "subtitleLang" },
    };
    for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++)
        *t[i].p = sciSelFind(t[i].n);
}

// ---------------------------------------------------------------------------
// Strings in the heap; text resources
// ---------------------------------------------------------------------------
static SCI_HOT char *sciStr(uint16_t a) { return (char *)sciHeap + a; }

// String index of text resource module, or "".
static SCI_HOT const char *sciText(int module, int index)
{
    uint32_t len;
    uint8_t *t = sciLoad(SR_TEXT, module, &len);
    if (t == NULL)
        return "";
    uint32_t at = 0;
    while (index-- > 0 && at < len)
        at += (uint32_t)strlen((const char *)t + at) + 1;
    return at < len ? (const char *)t + at : "";
}

// ---------------------------------------------------------------------------
// Scripts and objects
// ---------------------------------------------------------------------------
static SCI_HOT uint16_t kLoad(int argc, uint16_t argp)
{
    int type = K(0) & 0x7F, num = K(1);
    (void)sciLoad(type, num, NULL);                  // Into the cache only, as Sierra's hunk.
    return (uint16_t)((type << 11) | num);
}

static SCI_HOT uint16_t kNop(int argc, uint16_t argp) { (void)argc; (void)argp; return 0; }

// Objects hold their class's address, so a script whose classes others' objects still use must stay, as
// Sierra's lockers keep it (QfG1: room 67's fox is a class of script 812, which each room change disposes).
// It is freed when nothing uses it any more.
static int16_t sciZombie[16];
static int     sciZombieN;

static bool sciUses(uint16_t o, const t_SciScript *s)
{
    uint16_t a = sciV11 ? 0 : sciW(o), b = SCI_SUPER(o);    // SCI1.1's species is a class's number.
    return (a >= s->base && a < s->base + s->size && sciScriptOf(a) == s) || (b >= s->base && b < s->base + s->size && sciScriptOf(b) == s);
}

#define SCI_OBJS11(t, o) for (uint16_t o = (uint16_t)((t)->base + 4 + 2 * (t)->nlocals); o + 18u <= (uint32_t)(t)->base + (t)->size && \
                                  sciW(o) == 0x1234 && sciW((uint16_t)(o + 2)) >= 9; o = (uint16_t)(o + 2 * sciW((uint16_t)(o + 2))))
static bool sciScriptUsed11(t_SciScript *s)
{
    bool cls = false;
    SCI_OBJS11(s, o)
        if (SCI_INFO(o) & SI_CLASS)
            cls = true;
    if (!cls)
        return false;
    for (int k = 0; k < sciScrN; k++)
    {
        t_SciScript *t = &sciScr[k];
        if (t != s)
            SCI_OBJS11(t, o)
                if (sciUses(o, s))
                    return true;
    }
    for (uint16_t a = SH_FREE; sciW(a) != 0; a = (uint16_t)(a + (sciW(a) & 0xFFFE)))   // and the clones.
    {
        uint16_t c = (uint16_t)(a + 2);
        if ((sciW(a) & 1) && (sciW(a) & 0xFFFE) >= 20 && sciW(c) == 0x1234 && (SCI_INFO(c) & SI_CLONE) &&
            !sciScriptOf(c) && !sciIsDead(c) && sciUses(c, s))
            return true;
    }
    return false;
}

static bool sciScriptUsed(t_SciScript *s)
{
    if (sciV11)
        return sciScriptUsed11(s);
    const uint8_t *P = sciImg + s->img;
    bool cls = false;
    for (uint32_t at = sciScr0; at + 4 <= s->size && !cls; )
    {
        uint16_t type = sciLe16(P + at), size = sciLe16(P + at + 2);
        if (type == 0 || size < 4)
            break;
        cls = type == 6;
        at += size;
    }
    if (!cls)
        return false;
    for (int k = 0; k < sciScrN; k++)               // The objects of the other scripts,
    {
        t_SciScript *t = &sciScr[k];
        if (t == s)
            continue;
        const uint8_t *Q = sciImg + t->img;
        for (uint32_t at = sciScr0; at + 4 <= t->size; )
        {
            uint16_t type = sciLe16(Q + at), size = sciLe16(Q + at + 2);
            if (type == 0 || size < 4)
                break;
            if ((type == 1 || type == 6) && sciUses((uint16_t)(t->base + at + 12), s))
                return true;
            at += size;
        }
    }
    for (uint16_t a = SH_FREE; sciW(a) != 0; a = (uint16_t)(a + (sciW(a) & 0xFFFE)))   // and the clones.
    {
        uint16_t c = (uint16_t)(a + 10);
        if ((sciW(a) & 1) && (sciW(a) & 0xFFFE) >= 18 && sciW((uint16_t)(a + 2)) == 0x1234 && (sciW((uint16_t)(c + 4)) & SI_CLONE) &&
            !sciScriptOf(c) && !sciIsDead(c) && sciUses(c, s))
            return true;
    }
    return false;
}

static bool sciScriptRunning(const t_SciScript *s)
{
    for (int i = 0; i < sciXsN; i++)
        if (sciXs[i].codeBase == s->base)
            return true;
    return false;
}

// Frees those kept that nothing runs or uses now.
static void sciZombieSweep(void)
{
    for (bool more = true; more; )
    {
        more = false;
        for (int i = 0; i < sciZombieN; i++)
        {
            t_SciScript *z = sciScriptNum(sciZombie[i]);
            if (z == NULL || (!sciScriptRunning(z) && !sciScriptUsed(z)))
            {
                if (z)
                    sciScriptDispose(sciZombie[i]);
                sciZombie[i--] = sciZombie[--sciZombieN];
                more = true;
            }
        }
    }
}

// DisposeScript: frees it now, or, while it runs or others' objects use its classes, when that ends (as
// ScummVM frees a running script when it returns: a room's own dispose method disposes its script).
static void sciScriptRelease(int n)
{
    t_SciScript *s = sciScriptNum(n);
    if (s == NULL)
        return;
    if (sciScriptRunning(s) || sciScriptUsed(s))
    {
        for (int i = 0; i < sciZombieN; i++)
            if (sciZombie[i] == n)
                return;
        if (sciZombieN < (int)(sizeof(sciZombie) / sizeof(sciZombie[0])))
            sciZombie[sciZombieN++] = (int16_t)n;
        return;
    }
    sciScriptDispose(n);
    sciZombieSweep();
}

// ScriptID: those due to go that can go now go first (so a room comes back fresh); one wanted again stays.
static void sciScriptWanted(int n)
{
    sciZombieSweep();
    for (int i = 0; i < sciZombieN; i++)
        if (sciZombie[i] == n)
            sciZombie[i--] = sciZombie[--sciZombieN];
}

static SCI_HOT uint16_t kScriptID(int argc, uint16_t argp)
{
    if (sciZombieN)
        sciScriptWanted(K(0));
    t_SciScript *s = sciScriptLoad(K(0));
    int i = argc > 1 ? K(1) : 0;
    if (s == NULL)
        return 0;
    if (s->nexports == 0)
        return 0;
    return sciExport(s, i);
}

static SCI_HOT uint16_t kDisposeScript(int argc, uint16_t argp)
{
    if (sciZombieN)
        sciZombieSweep();
    sciScriptRelease(K(0));
    return argc > 1 ? K(1) : 0;
}

static SCI_HOT uint16_t kClone(int argc, uint16_t argp)
{
    uint16_t p = K(0);
    if (!sciIsObj(p))
        return 0;
    int      n = sciVarCount(p);
    if (sciV11)                                     // The header is in the object.
    {
        uint16_t c = sciAllocH((uint16_t)(2 * n));
        if (c == 0)
            return 0;
        memcpy(sciHeap + c, sciHeap + p, (size_t)(2 * n));
        bool cls = (SCI_INFO(p) & SI_CLASS) != 0;
        sciSetW((uint16_t)(c + 14), SI_CLONE);
        sciSetW((uint16_t)(c + 10), c);
        if (cls)
            sciSetW((uint16_t)(c + 12), p);
        return c;
    }
    uint16_t c = sciAllocH((uint16_t)(8 + 2 * n));
    if (c == 0)
        return 0;
    c += 8;
    memcpy(sciHeap + c - 8, sciHeap + p - 8, (size_t)(8 + 2 * n));
    sciSetW((uint16_t)(c - 4), (uint16_t)(p + sciW((uint16_t)(p - 4)) - c));     // Its methods are still the parent's.
    bool cls = (sciW((uint16_t)(p + 4)) & SI_CLASS) != 0;
    sciSetW((uint16_t)(c + 4), SI_CLONE);
    sciSetW(c, c);
    if (cls)
        sciSetW((uint16_t)(c + 2), p);
    return c;
}

static SCI_HOT uint16_t kDisposeClone(int argc, uint16_t argp)
{
    uint16_t c = K(0);
    if (sciIsObj(c) && (SCI_INFO(c) & SI_CLONE) && c >= SH_FREE + 10 && !sciScriptOf(c) && !sciIsDead(c))
    {
        if (sciDeadN == SCI_DEAD)
            sciDeadFlush();
        sciDead[sciDeadN++] = c;
    }
    return 0;
}

static SCI_HOT uint16_t kIsObject(int argc, uint16_t argp) { return sciIsObj(K(0)) && !sciIsDead(K(0)); }

static SCI_HOT uint16_t kRespondsTo(int argc, uint16_t argp)
{
    uint16_t o = K(0);
    return sciIsObj(o) && (sciVarAddr(o, K(1)) || sciMethod(o, K(1)));
}

// ---------------------------------------------------------------------------
// Lists: a list is {first, last}, a node {prev, next, key, value}, in the heap.
// ---------------------------------------------------------------------------
#define LN_PREV 0
#define LN_NEXT 2
#define LN_KEY  4
#define LN_VAL  6

static SCI_HOT uint16_t kNewList(int argc, uint16_t argp) { return sciAllocH(4); }

static SCI_HOT uint16_t kDisposeList(int argc, uint16_t argp)
{
    uint16_t l = K(0);
    if (l < SH_FREE)
        return 0;
    for (uint16_t n = sciW(l), c = 0; n && c < 2000; c++)
    {
        uint16_t nx = sciW((uint16_t)(n + LN_NEXT));
        sciFreeH(n);
        n = nx;
    }
    sciFreeH(l);
    return 0;
}

static SCI_HOT uint16_t kNewNode(int argc, uint16_t argp)
{
    uint16_t n = sciAllocH(8);
    if (n)
    {
        sciSetW((uint16_t)(n + LN_VAL), K(0));
        sciSetW((uint16_t)(n + LN_KEY), argc > 1 ? K(1) : K(0));
    }
    return n;
}

static SCI_HOT uint16_t kFirstNode(int argc, uint16_t argp) { return K(0) ? sciW(K(0)) : 0; }
static SCI_HOT uint16_t kLastNode(int argc, uint16_t argp)  { return K(0) ? sciW((uint16_t)(K(0) + 2)) : 0; }
static SCI_HOT uint16_t kEmptyList(int argc, uint16_t argp) { return !K(0) || !sciW(K(0)); }
static SCI_HOT uint16_t kNextNode(int argc, uint16_t argp)  { return K(0) ? sciW((uint16_t)(K(0) + LN_NEXT)) : 0; }
static SCI_HOT uint16_t kPrevNode(int argc, uint16_t argp)  { return K(0) ? sciW((uint16_t)(K(0) + LN_PREV)) : 0; }
static SCI_HOT uint16_t kNodeValue(int argc, uint16_t argp) { return K(0) ? sciW((uint16_t)(K(0) + LN_VAL)) : 0; }

static SCI_HOT void sciListAdd(uint16_t l, uint16_t n, uint16_t after, bool front)
{
    if (front || (!after && !front && 0))
        after = 0;
    uint16_t next;
    if (front)
    {
        next = sciW(l);
        sciSetW((uint16_t)(n + LN_PREV), 0);
        sciSetW((uint16_t)(n + LN_NEXT), next);
        if (next) sciSetW((uint16_t)(next + LN_PREV), n); else sciSetW((uint16_t)(l + 2), n);
        sciSetW(l, n);
        return;
    }
    if (!after)                                     // To the end
        after = sciW((uint16_t)(l + 2));
    if (!after)
    {
        sciSetW((uint16_t)(n + LN_PREV), 0);
        sciSetW((uint16_t)(n + LN_NEXT), 0);
        sciSetW(l, n);
        sciSetW((uint16_t)(l + 2), n);
        return;
    }
    next = sciW((uint16_t)(after + LN_NEXT));
    sciSetW((uint16_t)(n + LN_PREV), after);
    sciSetW((uint16_t)(n + LN_NEXT), next);
    sciSetW((uint16_t)(after + LN_NEXT), n);
    if (next) sciSetW((uint16_t)(next + LN_PREV), n); else sciSetW((uint16_t)(l + 2), n);
}

static SCI_HOT uint16_t kAddAfter(int argc, uint16_t argp)
{
    uint16_t l = K(0), after = K(1), n = K(2);
    if (argc > 3) sciSetW((uint16_t)(n + LN_KEY), K(3));
    if (!l || !n) return 0;
    if (after) sciListAdd(l, n, after, false); else sciListAdd(l, n, 0, true);
    return 0;
}

static SCI_HOT uint16_t kAddToFront(int argc, uint16_t argp)
{
    uint16_t l = K(0), n = K(1);
    if (argc > 2) sciSetW((uint16_t)(n + LN_KEY), K(2));
    if (l && n) sciListAdd(l, n, 0, true);
    return 0;
}

static SCI_HOT uint16_t kAddToEnd(int argc, uint16_t argp)
{
    uint16_t l = K(0), n = K(1);
    if (argc > 2) sciSetW((uint16_t)(n + LN_KEY), K(2));
    if (l && n) sciListAdd(l, n, 0, false);
    return 0;
}

static SCI_HOT uint16_t kFindKey(int argc, uint16_t argp)
{
    uint16_t l = K(0), key = K(1);
    if (!l) return 0;
    for (uint16_t n = sciW(l), c = 0; n && c < 2000; n = sciW((uint16_t)(n + LN_NEXT)), c++)
        if (sciW((uint16_t)(n + LN_KEY)) == key)
            return n;
    return 0;
}

static SCI_HOT uint16_t kDeleteKey(int argc, uint16_t argp)
{
    uint16_t l = K(0), n = kFindKey(argc, argp);
    if (!n) return 0;
    uint16_t p = sciW((uint16_t)(n + LN_PREV)), nx = sciW((uint16_t)(n + LN_NEXT));
    if (p) sciSetW((uint16_t)(p + LN_NEXT), nx); else sciSetW(l, nx);
    if (nx) sciSetW((uint16_t)(nx + LN_PREV), p); else sciSetW((uint16_t)(l + 2), p);
    sciFreeH(n);
    return 1;
}

// ---------------------------------------------------------------------------
// Numbers
// ---------------------------------------------------------------------------
static SCI_HOT uint16_t kRandom(int argc, uint16_t argp)
{
    if (argc == 2)
    {
        int lo = KS(0), hi = KS(1);
        sciRand = sciRand * 1103515245u + 12345u;
        if (hi < lo) { int t = lo; lo = hi; hi = t; }
        return (uint16_t)(lo + (int)((sciRand >> 8) % (uint32_t)(hi - lo + 1)));
    }
    if (argc == 1)
        sciRand = K(0);
    return (uint16_t)sciRand;
}

static SCI_HOT uint16_t kAbs(int argc, uint16_t argp) { int v = KS(0); return (uint16_t)(v < 0 ? -v : v); }

static SCI_HOT int sciIsqrt(uint32_t v)
{
    uint32_t r = 0, b = 1u << 30;
    while (b > v) b >>= 2;
    while (b) { if (v >= r + b) { v -= r + b; r = (r >> 1) + b; } else r >>= 1; b >>= 2; }
    return (int)r;
}

static SCI_HOT uint16_t kSqrt(int argc, uint16_t argp) { int v = KS(0); return (uint16_t)sciIsqrt((uint32_t)(v < 0 ? -v : v)); }

// Sierra's angle: 0 up, clockwise, in degrees, from a table of tangents (as ScummVM's kGetAngle for SCI1).
static SCI_HOT int sciAngle(int x1, int y1, int x2, int y2)
{
    static const uint8_t tan[45] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20,
        21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44 };
    (void)tan;
    int dx = x2 - x1, dy = y1 - y2;                 // up is positive
    if (dx == 0 && dy == 0)
        return 0;
    // atan2 in degrees, 0 = up, clockwise
    int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy, a;
    // octant approximation via ratio table: a = atan(min/max) in degrees
    int mn = adx < ady ? adx : ady, mx = adx < ady ? ady : adx;
    // atan(t) for t in [0,1], degrees, ~ 45*t - t*(t-1)*(14+3.83t); fine-grained by integer math
    int t1000 = mx ? mn * 1000 / mx : 0;
    int deg = (t1000 * (45000 + (1000 - t1000) * 15)) / 1000000;     // within a degree
    a = adx < ady ? deg : 90 - deg;                 // angle from up
    if (dx >= 0 && dy >= 0) return a;
    if (dx >= 0 && dy < 0)  return 180 - a;
    if (dx < 0 && dy < 0)   return 180 + a;
    return (360 - a) % 360;
}

static SCI_HOT uint16_t kGetAngle(int argc, uint16_t argp) { return (uint16_t)sciAngle(KS(0), KS(1), KS(2), KS(3)); }

static SCI_HOT uint16_t kGetDistance(int argc, uint16_t argp)
{
    int dx = KS(2) - KS(0), dy = KS(3) - KS(1);
    if (argc > 4)
        dy = dy * 1;                                 // perspective: not used
    return (uint16_t)sciIsqrt((uint32_t)(dx * dx + dy * dy));
}

static SCI_HOT int sciSin(int deg)                   // x 1000
{
    static const int16_t s[91] = { 0,17,35,52,70,87,105,122,139,156,174,191,208,225,242,259,276,292,309,326,342,358,375,391,407,
        423,438,454,469,485,500,515,530,545,559,574,588,602,616,629,643,656,669,682,695,707,719,731,743,755,766,777,788,799,809,
        819,829,839,848,857,866,875,883,891,899,906,914,921,927,934,940,946,951,956,961,966,970,974,978,982,985,988,990,993,995,
        996,998,999,999,1000,1000 };
    deg %= 360; if (deg < 0) deg += 360;
    if (deg <= 90) return s[deg];
    if (deg <= 180) return s[180 - deg];
    if (deg <= 270) return -s[deg - 180];
    return -s[360 - deg];
}

static SCI_HOT uint16_t kSinMult(int argc, uint16_t argp) { return (uint16_t)(sciSin(KS(0)) * KS(1) / 1000); }
static SCI_HOT uint16_t kCosMult(int argc, uint16_t argp) { return (uint16_t)(sciSin(KS(0) + 90) * KS(1) / 1000); }
static SCI_HOT uint16_t kSinDiv(int argc, uint16_t argp)  { int s = sciSin(KS(0)); return (uint16_t)(s ? KS(1) * 1000 / s : 0); }
static SCI_HOT uint16_t kCosDiv(int argc, uint16_t argp)  { int s = sciSin(KS(0) + 90); return (uint16_t)(s ? KS(1) * 1000 / s : 0); }

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------
static SCI_HOT uint16_t kWait(int argc, uint16_t argp)
{
    uint32_t now = sciHostTicks(), was = now - sciLastWait;
    int      ticks = KS(0);
    sciLastWait = now;
    sciEventCounter = 0;
    if (sciDepth == 0)                              // At least the rest of the frame, even at speed 0 (as ScummVM's
    {                                               // 60 a second): its main loop would never give the frame back.
        if (ticks < 0)
            ticks = 0;
        sciWaitUntil = now + (uint32_t)ticks - (was < (uint32_t)ticks ? was : (uint32_t)ticks);
        sciYield = true;
    }
    return (uint16_t)was;
}

static SCI_HOT uint16_t kGetTime(int argc, uint16_t argp)
{
    uint32_t t = sciHostTicks();
    if (++sciTimePolls > 8)                         // A loop waiting for the time: the frame back to the host. Inside
    {                                               // a kernel call, where it cannot be, a tick goes by.
        sciTimePolls = 0;
        if (sciDepth == 0)
        {
            sciWaitUntil = t + 1;
            sciYield     = true;
        }
        else
            sciTickSkew++;
    }
    if (argc == 0 || K(0) == 0)
        return (uint16_t)t;
    uint32_t s = t / 60;
    if (K(0) == 1) return (uint16_t)(((s / 3600 % 12) << 12) | ((s / 60 % 60) << 6) | (s % 60));
    if (K(0) == 2) return (uint16_t)(((s / 3600 % 24) << 11) | ((s / 60 % 60) << 5) | ((s % 60) >> 1));
    return 0;
}

// ---------------------------------------------------------------------------
// Strings
// ---------------------------------------------------------------------------
static SCI_HOT uint16_t kStrEnd(int argc, uint16_t argp) { return (uint16_t)(K(0) + strlen(sciStr(K(0)))); }
static SCI_HOT uint16_t kStrCat(int argc, uint16_t argp) { strcat(sciStr(K(0)), sciStr(K(1))); return K(0); }
static SCI_HOT uint16_t kStrLen(int argc, uint16_t argp) { return (uint16_t)strlen(sciStr(K(0))); }

static SCI_HOT uint16_t kStrCmp(int argc, uint16_t argp)
{
    int r = argc > 2 ? strncmp(sciStr(K(0)), sciStr(K(1)), K(2)) : strcmp(sciStr(K(0)), sciStr(K(1)));
    return (uint16_t)(r < 0 ? -1 : r > 0 ? 1 : 0);
}

static SCI_HOT uint16_t kStrCpy(int argc, uint16_t argp)
{
    char *d = sciStr(K(0));
    const char *s = sciStr(K(1));
    if (argc > 2)
    {
        int n = KS(2);
        if (n >= 0) { strncpy(d, s, (size_t)n); }
        else memcpy(d, s, (size_t)-n);
    }
    else
        memmove(d, s, strlen(s) + 1);
    return K(0);
}

static SCI_HOT uint16_t kStrAt(int argc, uint16_t argp)
{
    uint16_t a = (uint16_t)(K(0) + K(1));
    uint8_t  v = sciHeap[a];
    if (argc > 2)
        sciHeap[a] = (uint8_t)K(2);
    return v;
}

static SCI_HOT uint16_t kReadNumber(int argc, uint16_t argp)
{
    const char *s = sciStr(K(0));
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '$') return (uint16_t)strtol(s + 1, NULL, 16);
    return (uint16_t)atoi(s);
}

static SCI_HOT uint16_t kGetFarText(int argc, uint16_t argp)
{
    const char *t = sciText(K(0), K(1));
    if (argc > 2 && K(2))
    {
        strcpy(sciStr(K(2)), t);
        return K(2);
    }
    return 0;
}

static SCI_HOT uint16_t kFormat(int argc, uint16_t argp)
{
    char        out[1024];
    int         o = 0, ai = 2;
    const char *f;
    if (K(1) < 1000)
    {
        f = sciText(K(1), K(2));
        ai = 3;
    }
    else
        f = sciStr(K(1));
    while (*f && o < (int)sizeof(out) - 64)
    {
        if (*f != '%')
        {
            out[o++] = *f++;
            continue;
        }
        f++;
        char spec[16];
        int  sl = 0;
        spec[sl++] = '%';
        while ((*f == '-' || *f == '0' || *f == '=' || (*f >= '1' && *f <= '9')) && sl < 10)
        {
            char c = *f++;
            spec[sl++] = c == '=' ? '-' : c;    // '=' centres in Sierra's; near enough
        }
        char conv = *f ? *f++ : 0;
        uint16_t v = ai < argc ? K(ai) : 0;
        switch (conv)
        {
        case 'd': case 'u': case 'x': case 'X': case 'c':
            spec[sl++] = conv; spec[sl] = 0;
            o += snprintf(out + o, sizeof(out) - (size_t)o, spec, conv == 'd' ? (int)(int16_t)v : (int)v);
            ai++;
            break;
        case 's':
        {
            const char *s;
            if (v < 1000 && ai + 1 < argc) { s = sciText(v, K(ai + 1)); ai += 2; }
            else { s = sciStr(v); ai++; }
            spec[sl++] = 's'; spec[sl] = 0;
            o += snprintf(out + o, sizeof(out) - (size_t)o, spec, s);
            break;
        }
        case '%':
            out[o++] = '%';
            break;
        default:
            break;
        }
    }
    out[o] = 0;
    strcpy(sciStr(K(0)), out);
    return K(0);
}

// ---------------------------------------------------------------------------
// Memory and the machine
// ---------------------------------------------------------------------------
static SCI_HOT uint16_t kMemory(int argc, uint16_t argp)
{
    switch (K(0))
    {
    case 1: case 2: return sciAllocH(K(1));
    case 3: sciFreeH(K(1)); return 0;
    case 4: memmove(sciHeap + K(1), sciHeap + K(2), K(3)); return 0;
    case 5: return sciW(K(1));
    case 6: sciSetW(K(1), K(2)); return 0;
    }
    return 0;
}

// Sierra's scripts compare it signed (QfG1: "not enough room" above 32K free): no more than 0x7FFE, as ScummVM.
// The largest block is the free heap less 2, as ScummVM gives it: games say "memory fragmented" otherwise.
static SCI_HOT uint16_t kMemoryInfo(int argc, uint16_t argp)
{
    uint16_t f = sciHeapFree();
    f = f > 0x7FEA ? 0x7FEA : f < 2 ? 2 : f;
    return (uint16_t)(argc > 0 && K(0) == 0 ? f - 2 : f);
}
static SCI_HOT uint16_t kHaveMouse(int argc, uint16_t argp)  { return 1; }
static SCI_HOT uint16_t kGameIsRestarting(int argc, uint16_t argp) { uint16_t r = sciRestarting; if (argc == 0 || K(0)) sciRestarting = 0; return r; }
static SCI_HOT uint16_t kOne(int argc, uint16_t argp) { return 1; }

static SCI_HOT uint16_t kGetCWD(int argc, uint16_t argp) { strcpy(sciStr(K(0)), "C:\\"); return K(0); }

static SCI_HOT uint16_t kDeviceInfo(int argc, uint16_t argp)
{
    switch (K(0))
    {
    case 0: case 1: strcpy(sciStr(K(argc > 2 ? 2 : 1)), "C"); return K(argc > 2 ? 2 : 1);
    case 2: return strcmp(sciStr(K(1)), sciStr(K(2))) == 0;
    case 3: return 0;
    }
    return 0;
}

static uint16_t sciSaveDir;
static SCI_HOT uint16_t kGetSaveDir(int argc, uint16_t argp)
{
    if (!sciSaveDir) { sciSaveDir = sciAllocH(8); strcpy(sciStr(sciSaveDir), "C:\\"); }
    return sciSaveDir;
}

#include "NabuSciG.inl"

// ---------------------------------------------------------------------------
// The table
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// Messages (SCI1.1): resources of records {noun, verb, cond, seq, talker, text, a reference to more}. A
// cursor (a stack of tuples, the reference's on top) walks a message's lines, as ScummVM's MessageState.
// ---------------------------------------------------------------------------
typedef struct { uint8_t n, v, c, s; } t_SciMsgT;
typedef struct { int16_t module; uint8_t depth; t_SciMsgT t[8]; } t_SciMsgSt;
static t_SciMsgSt sciMsgCur, sciMsgPushed[4];
static int        sciMsgPushedN;
static t_SciMsgT  sciMsgLast;
static int16_t    sciMsgLastMod;

// The record of t in module's messages: its text (as in the resource, which may move), its talker and reference.
static const char *sciMsgFind(int module, const t_SciMsgT *t, int *talker, t_SciMsgT *ref, uint32_t *max)
{
    uint32_t len;
    const uint8_t *r = sciLoad(SR_MESSAGE, module, &len);
    if (r == NULL || len < 10)
        return NULL;
    int ver = (int)(sciLe32(r) / 1000);
    if (ver < 2 || ver > 5)
        return NULL;
    uint32_t hs = ver == 2 ? 6 : ver == 3 ? 8 : 10, rs = ver == 2 ? 4 : ver == 3 ? 10 : 11, cnt = sciLe16(r + hs - 2);
    for (uint32_t i = 0; i < cnt && hs + (i + 1) * rs <= len; i++)
    {
        const uint8_t *p = r + hs + i * rs;
        if (p[0] != t->n || p[1] != t->v || (ver > 2 && (p[2] != t->c || p[3] != t->s)))
            continue;
        uint32_t off = ver == 2 ? sciLe16(p + 2) : sciLe16(p + 5);
        if (off >= len)
            return NULL;
        *talker = ver == 2 ? 0 : p[4];
        memset(ref, 0, sizeof(*ref));
        if (ver >= 4)
        {
            ref->n = p[7]; ref->v = p[8]; ref->c = p[9]; ref->s = 1;
        }
        *max = len - off;
        return (const char *)r + off;
    }
    return NULL;
}

// The line the cursor is at, following references (recurse); a message that is done falls back to the one under it.
static const char *sciMsgRecord(t_SciMsgSt *st, bool recurse, int *talker, t_SciMsgT *ref, uint32_t *max)
{
    while (st->depth)
    {
        t_SciMsgT *t = &st->t[st->depth - 1];
        const char *m = sciMsgFind(st->module, t, talker, ref, max);
        if (m == NULL)
        {
            if (recurse && st->depth > 1)
            {
                st->depth--;
                continue;
            }
            return NULL;
        }
        if (recurse && (ref->n || ref->v || ref->c) && st->depth < 8)
        {
            t->s++;
            st->t[st->depth++] = *ref;
            continue;
        }
        return m;
    }
    return NULL;
}

// The text as shown: \XX a byte, \x x itself, and stage directions ("(ANGRILY)") left out.
static void sciMsgOut(uint16_t buf, const char *m, uint32_t max)
{
    char *o = sciStr(buf);
    uint32_t n = 0, i = 0, len = 0;
    while (len < max && m[len])
        len++;
    while (i < len && n < 1000)
    {
        static const char hex[] = "0123456789ABCDEF";
        if (m[i] == '\\' && i + 2 < len && strchr(hex, toupper((unsigned char)m[i + 1])) && strchr(hex, toupper((unsigned char)m[i + 2])))
        {
            int a = toupper((unsigned char)m[i + 1]), b = toupper((unsigned char)m[i + 2]);   // Sierra's: A is 11
            a = a >= 'A' ? a - 'A' + 11 : a - '0';
            b = b >= 'A' ? b - 'A' + 11 : b - '0';
            o[n++] = (char)(a * 16 + b);
            i += 3;
            continue;
        }
        if (m[i] == '\\' && i + 1 < len)
        {
            o[n++] = m[i + 1];
            i += 2;
            continue;
        }
        if (m[i] == '(')
        {
            uint32_t j = i + 1;
            bool stage = false;
            for (; j < len; j++)
            {
                if (m[j] == ')')
                {
                    stage = true;
                    break;
                }
                if ((m[j] >= 'a' && m[j] <= 'z') || (m[j] >= '0' && m[j] <= '9'))
                    break;
            }
            if (stage)
            {
                i = j + 1;
                while (i < len && (m[i] == '\n' || m[i] == '\r' || m[i] == ' '))
                    i++;
                continue;
            }
        }
        o[n++] = m[i++];
    }
    o[n] = 0;
}

static uint16_t sciMsgNext(uint16_t buf)
{
    int talker = 0;
    t_SciMsgT ref;
    uint32_t max;
    if (buf == 0)
    {
        t_SciMsgSt st = sciMsgCur;
        return sciMsgRecord(&st, true, &talker, &ref, &max) ? (uint16_t)talker : 0;
    }
    const char *m = sciMsgRecord(&sciMsgCur, true, &talker, &ref, &max);
    if (m == NULL)
    {
        t_SciMsgT t = { 0, 0, 0, 0 };
        if (sciMsgCur.depth)
            t = sciMsgCur.t[sciMsgCur.depth - 1];
        snprintf(sciStr(buf), 48, "Msg %d: %d %d %d %d not found", sciMsgCur.module, t.n, t.v, t.c, t.s);
        return 0;
    }
    sciMsgOut(buf, m, max);
    sciMsgLast = sciMsgCur.t[sciMsgCur.depth - 1];
    sciMsgLastMod = sciMsgCur.module;
    sciMsgCur.t[sciMsgCur.depth - 1].s++;
    return (uint16_t)talker;
}

static uint16_t kMessage(int argc, uint16_t argp)
{
    int func = K(0), module = argc >= 2 ? K(1) : 0, talker;
    t_SciMsgT t = { 0, 0, 0, 0 }, ref;
    t_SciMsgSt st;
    uint32_t max;
    if (argc >= 6)
    {
        t.n = (uint8_t)K(2); t.v = (uint8_t)K(3); t.c = (uint8_t)K(4); t.s = (uint8_t)K(5);
    }
    st.module = (int16_t)module; st.depth = 1; st.t[0] = t;
    switch (func)
    {
    case 0:                                         // get
        sciMsgCur = st;
        return sciMsgNext(argc == 7 ? K(6) : 0);
    case 1:                                         // next
        return sciMsgNext(argc == 2 ? K(1) : 0);
    case 2:                                         // size
    {
        const char *m = sciMsgRecord(&st, true, &talker, &ref, &max);
        uint32_t n = 0;
        while (m && n < max && m[n])
            n++;
        return m ? (uint16_t)(n + 1) : 0;
    }
    case 3: case 4: case 5:                         // the reference's noun, verb, cond
        if (sciMsgRecord(&st, false, &talker, &ref, &max) == NULL)
            return 0xFFFF;
        return func == 3 ? ref.n : func == 4 ? ref.v : ref.c;
    case 6:                                         // push
        if (sciMsgPushedN < 4)
            sciMsgPushed[sciMsgPushedN++] = sciMsgCur;
        return 0;
    case 7:                                         // pop
        if (sciMsgPushedN)
            sciMsgCur = sciMsgPushed[--sciMsgPushedN];
        return 0;
    case 8:                                         // the last one returned
    {
        uint16_t b = K(1);
        if (b >= SH_FREE)
        {
            sciSetW(b, (uint16_t)sciMsgLastMod);
            sciSetW((uint16_t)(b + 2), sciMsgLast.n);
            sciSetW((uint16_t)(b + 4), sciMsgLast.v);
            sciSetW((uint16_t)(b + 6), sciMsgLast.c);
            sciSetW((uint16_t)(b + 8), sciMsgLast.s);
        }
        return 0;
    }
    }
    return 0;
}

// ResCheck(type, number): is the resource there?
static uint16_t kResCheck(int argc, uint16_t argp)
{
    int vol;
    uint32_t at;
    int type = K(0) & 0x7F, num = K(1);
    if (type >= SR_TYPES)
        return 0;
    return (uint16_t)(sciPatFind(type, num) >= 0 || sciFind(type, num, &vol, &at));
}

// SCI1.1 kernels without hardware here. kDoAudio: no digital audio, so the games show their text; kDoSync:
// no sync data, so the scripts stop waiting for it (syncCue -1), as ScummVM does when the resource is missing.
static uint16_t kDoAudio(int argc, uint16_t argp)
{
    switch (K(0))
    {
    case 1: case 2: return 0;                       // WPlay, Play: no length
    case 6: return 0xFFFF;                          // Position: not playing
    case 9: return 0;                               // Language: SCI1.1 asks if digital audio is there
    }
    return 0;
}

static uint16_t kDoSync(int argc, uint16_t argp)
{
    if (K(0) == 0 && argc > 1 && sciIsObj(K(1)))
    {
        int cue = sciSelFind("syncCue");
        if (cue >= 0)
            sciSet(K(1), cue, 0xFFFF);
    }
    return sciAcc;
}

// kPalVary: the target palette straight away (there is no time to fade it here); reverse leaves it.
static uint16_t kPalVary(int argc, uint16_t argp)
{
    static uint16_t step;
    switch (K(0))
    {
    case 0:                                         // Init(palette, ticks [, stepStop, direction])
    case 4:                                         // ChangeTarget(palette)
        if (argc > 1 && sciPalFromResource(K(1), true))
        {
            step = argc > 3 && K(0) == 0 ? K(3) : 64;
            return K(0) == 0 ? 1 : step;
        }
        return 0;
    case 1: step = 0; return 0;                     // Reverse
    case 2: return step;                            // GetCurrentStep
    case 3: step = 0; return 0;                     // Deinit
    }
    return 0;
}

// kPlatform: a DOS machine with a low-resolution screen.
static uint16_t kPlatform(int argc, uint16_t argp)
{
    if (argc == 0)
        return 0;
    switch (K(0))
    {
    case 0: case 4: return 1;
    case 5: return 1;
    }
    return 0;
}

// kStrSplit(dest, text, sep): the English part of a text that carries more languages (#F, %S, ...).
static uint16_t kStrSplit(int argc, uint16_t argp)
{
    const char *t = sciStr(K(1));
    char *d = sciStr(K(0));
    int n = 0;
    while (t[n] && !((t[n] == '#' || t[n] == '%') && t[n + 1] && strchr("FSIGJjP", t[n + 1])))
        n++;
    memmove(d, t, (size_t)n);
    d[n] = 0;
    return K(0);
}

static SCI_HOT void sciKInit(void)
{
    static const struct { const char *n; t_SciK f; } t[] = {
        { "Load", kLoad }, { "UnLoad", kNop }, { "ScriptID", kScriptID }, { "DisposeScript", kDisposeScript },
        { "Clone", kClone }, { "DisposeClone", kDisposeClone }, { "IsObject", kIsObject }, { "RespondsTo", kRespondsTo },
        { "NewList", kNewList }, { "DisposeList", kDisposeList }, { "NewNode", kNewNode }, { "FirstNode", kFirstNode },
        { "LastNode", kLastNode }, { "EmptyList", kEmptyList }, { "NextNode", kNextNode }, { "PrevNode", kPrevNode },
        { "NodeValue", kNodeValue }, { "AddAfter", kAddAfter }, { "AddToFront", kAddToFront }, { "AddToEnd", kAddToEnd },
        { "FindKey", kFindKey }, { "DeleteKey", kDeleteKey }, { "Random", kRandom }, { "Abs", kAbs }, { "Sqrt", kSqrt },
        { "GetAngle", kGetAngle }, { "GetDistance", kGetDistance }, { "Wait", kWait }, { "GetTime", kGetTime },
        { "StrEnd", kStrEnd }, { "StrCat", kStrCat }, { "StrCmp", kStrCmp }, { "StrLen", kStrLen }, { "StrCpy", kStrCpy },
        { "Format", kFormat }, { "GetFarText", kGetFarText }, { "ReadNumber", kReadNumber }, { "StrAt", kStrAt },
        { "SinMult", kSinMult }, { "CosMult", kCosMult }, { "SinDiv", kSinDiv }, { "CosDiv", kCosDiv },
        { "Memory", kMemory }, { "MemoryInfo", kMemoryInfo }, { "HaveMouse", kHaveMouse },
        { "GameIsRestarting", kGameIsRestarting }, { "GetCWD", kGetCWD }, { "DeviceInfo", kDeviceInfo },
        { "GetSaveDir", kGetSaveDir }, { "ValidPath", kOne }, { "CheckFreeSpace", kOne }, { "Lock", kNop },
        { "FlushResources", kNop }, { "SetQuitStr", kNop }, { "DbugStr", kNop }, { "SetDebug", kNop },
        { "StackUsage", kNop }, { "Profiler", kNop }, { "ShowFree", kNop }, { "InspectObj", kNop }, { "ShowSends", kNop },
        { "ShowObjs", kNop }, { "Joystick", kNop }, { "SetSynonyms", kSetSynonyms }, { "Parse", kParse }, { "Said", kSaid },
        { "Message", kMessage }, { "ResCheck", kResCheck }, { "Empty", kNop },
        { "DoAudio", kDoAudio }, { "DoSync", kDoSync }, { "PalVary", kPalVary }, { "Platform", kPlatform },
        { "StrSplit", kStrSplit },
        SCI_GFX_KERNEL
    };
    for (int i = 0; i < SCI_KN; i++)
    {
        sciKFn[i] = NULL;
        const char *n = sciKNameOf(i);
        if (i == 0x4D && sel_cantBeHere >= 0) n = "CantBeHere";
        for (unsigned j = 0; j < sizeof(t) / sizeof(t[0]); j++)
            if (strcmp(t[j].n, n) == 0)
                sciKFn[i] = t[j].f;
    }
}

static SCI_HOT uint16_t sciKernel(int n, int argc, uint16_t argp)
{
    if (n < 0 || n >= SCI_KN)
        return 0;
#ifdef SCI_TRACE
    if (sciTrace)
    {
        printf("%*sk%s(", sciXsN, "", sciKNameOf(n));
        for (int i = 0; i < argc && i < 8; i++) printf("%s%04X", i ? " " : "", K(i));
        printf(")\n");
    }
#endif
    if (sciKFn[n])
        return sciKFn[n](argc, argp);
    if (!(sciKSeen[n / 32] & (1u << (n % 32))))
    {
        char msg[64];
        sciKSeen[n / 32] |= 1u << (n % 32);
        snprintf(msg, sizeof(msg), "kernel %s (%02X) not done", sciKNameOf(n), n);
        sciHostLog(msg);
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Starting
// ---------------------------------------------------------------------------
// Do a script's blocks go from at to a 0 type, each a known type that fits?
static SCI_HOT bool sciBlocksOk(const uint8_t *r, uint32_t len, uint32_t at)
{
    while (at + 2 <= len)
    {
        uint16_t type = sciLe16(r + at);
        if (type == 0)
            return true;
        if (at + 4 > len)
            return false;
        uint16_t size = sciLe16(r + at + 2);
        if (type > 10 || size < 4 || at + size > len)
            return false;
        at += size;
    }
    return false;
}

// SCI1's lofs: absolute or relative, as ScummVM's detectLofsType finds it: a script's lofsa and lofss, an
// operand beyond the script is relative, one that relative would take outside it is absolute.
// 1 absolute, 0 relative, -1 not known.
static SCI_HOT int sciLofsScan(int num)
{
    // Operands of opcodes 0x00-0x3F: v a byte or a word (by the low bit), b a byte.
    static const char *const ops[0x40] = {
        [0x17] = "v", [0x18] = "v", [0x19] = "v", [0x1A] = "v", [0x1C] = "v", [0x1F] = "v", [0x20] = "vb", [0x21] = "vb",
        [0x22] = "vb", [0x23] = "vvb", [0x25] = "b", [0x28] = "v", [0x2B] = "vb", [0x2C] = "v", [0x2D] = "bv",
        [0x30] = "v", [0x31] = "v", [0x32] = "v", [0x33] = "v", [0x34] = "v", [0x35] = "v", [0x36] = "v", [0x37] = "v",
        [0x38] = "v", [0x39] = "v", [0x3A] = "v" };
    uint32_t n;
    const uint8_t *d = sciLoad(SR_SCRIPT, num, &n);
    if (d == NULL)
        return -1;
    for (uint32_t at = sciScr0; at + 4 <= n; )
    {
        uint16_t type = sciLe16(d + at), size = sciLe16(d + at + 2);
        if (type == 0 || size < 4 || at + size > n)
            break;
        for (uint32_t pc = at + 4; type == 2 && pc < at + size; )
        {
            int ext = d[pc++], op = ext >> 1, b = ext & 1;
            uint16_t arg0 = 0;
            const char *k = op >= 0x40 ? "v" : ops[op] ? ops[op] : "";
            for (int i = 0; k[i]; i++)
            {
                uint16_t v = (k[i] == 'v' && !b) ? sciLe16(d + pc) : d[pc];
                pc += (k[i] == 'v' && !b) ? 2 : 1;
                if (i == 0)
                    arg0 = v;
            }
            if (op == 0x39 || op == 0x3A)
            {
                int32_t to = (int32_t)pc + (int16_t)arg0;
                if (arg0 >= n)
                    return 0;
                if (to < 0 || to >= (int32_t)n)
                    return 1;
            }
        }
        at += size;
    }
    return -1;
}

static SCI_HOT bool sciStart(void)
{
    sciErr = NULL;
    sciHalt = sciYield = false;
    sciResCount = 0;
    sciPoolUsed = 0;
    if (!sciMapLoad())
    {
        sciErr = "no RESOURCE.MAP";
        return false;
    }
    sciPatScan();
    sciHeapInit();
    if (sciImg == NULL)                             // Script images: the top of the cache.
    {
        sciImgSize = SCI_IMG_SIZE;
        sciPoolSize -= sciImgSize;
        sciImg = sciPool + sciPoolSize;
    }
    sciScrN = 0;
    sciZombieN = 0;
    sciAnimBusy = false;
    sciCodeBase = 0xFFFF;
    memset(sciClassAddr, 0, sizeof(sciClassAddr));
    uint32_t len;
    uint8_t *v = sciLoad(SR_VOCAB, 996, &len);
    if (v == NULL)
    {
        sciErr = "no vocab 996";
        return false;
    }
    sciClassN = (int)(len / 4) > SCI_CLASSES ? SCI_CLASSES : (int)(len / 4);
    for (int i = 0; i < sciClassN; i++)
        sciClassScript[i] = sciLe16(v + 4 * i + 2);
    sciScr0 = 0;
    sciSndEarly = -1;
    sciKern0 = sciVer == 0;
    {
        // The kernel's names: SCI0's list has FOpen, SCI01's and later ones' do not.
        uint32_t lk;
        const uint8_t *k = sciLoad(SR_VOCAB, 999, &lk);
        if (k != NULL && lk > 0x40)
        {
            bool f = false;
            for (uint32_t i = 0; i + 5 <= lk && !f; i++)
                f = memcmp(k + i, "FOpen", 5) == 0;
            sciKern0 = f;
        }
    }
    {
        // Early SCI0 (KQ4): script 0's blocks are whole from byte 2, not from 0.
        uint32_t l0;
        const uint8_t *r0 = sciLoad(SR_SCRIPT, 0, &l0);
        if (r0 != NULL && sciVer == 0 && !sciBlocksOk(r0, l0, 0) && sciBlocksOk(r0, l0, 2))
            sciScr0 = 2;
    }
    sciSelInit();
    sciKInit();
    sciLofsAbs = sciWideExports = sciVer != 0;      // SCI1 middle and later; SCI0: relative, words
    if (sciVer != 0 && !sciV11)                     // Early SCI1 may be relative (KQ5): as its code says.
    {
        int lt = sciLofsScan(0);
        if (lt < 0)
            lt = sciLofsScan(994);
        if (lt >= 0)
            sciLofsAbs = lt != 0;
    }
    sciGfxInit();
    sciVocInit();
    t_SciScript *s0 = sciScriptLoad(0);
    if (s0 == NULL)
    {
        sciErr = "no script 0";
        return false;
    }
    if (!sciV11 && s0->exports >= 4 && s0->nexports)           // The export block's size says: 2 or 4 bytes an export (KQ5 EGA: 2).
    {
        uint16_t sz = sciW((uint16_t)(s0->exports - 4));
        if (sz == 6 + 4 * s0->nexports)
            sciWideExports = true;
        else if (sz == 6 + 2 * s0->nexports || sz == 7 + 2 * s0->nexports)
            sciWideExports = false;
    }
    sciGame = sciExport(s0, 0);
    if (sciVer != 0 && !sciV11 && !sciIsObj(sciGame))          // Early SCI1 (LSL1 VGA, SQ4, QfG2...): exports of a word each.
    {
        sciWideExports = false;
        sciGame = sciExport(s0, 0);
        if (!sciIsObj(sciGame))
        {
            sciWideExports = true;
            sciGame = sciExport(s0, 0);
        }
    }
    sciXsN = sciXsBase = 0;
    sciLastWait = sciHostTicks();
    // play, from the bottom of the stack
    sciSetW(SH_STACK, (uint16_t)sel_play);
    sciSetW(SH_STACK + 2, 0);
    sciSend(sciGame, sciGame, SH_STACK + 4, 2, SH_STACK);
    return !sciHalt;
}
