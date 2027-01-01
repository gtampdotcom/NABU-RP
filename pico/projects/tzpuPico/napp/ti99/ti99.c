// ti99.c - the TI-99/4A for the NABU picoZ80 as a native program (.nap): the firmware's own driver, NabuTi.c, built
// with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens what the menu takes to be
// a TI cartridge (manifest.txt: kind=ti99). The console's ROMs are the user's, found as the firmware finds them.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#include "napp_fw.h"
#include "NabuTi.c"
#include "NabuTiDisk.inl"

static char tipCart[MAX_IC_FILENAME_LEN + 1];           // "": the console alone, TI BASIC.
static char tipDir[MAX_IC_FILENAME_LEN + 1];            // Where the last file was chosen.
static char tipNear[MAX_IC_FILENAME_LEN + 1];
static int  tipAuto;                                    // The TI's title (1) and its menu (2), passed by itself.
static int  tipKeyDown;

static bool tipOn(const char *text)                     // Is it on the TI's screen?
{
    const uint8_t *v = tiVram + ((tiVReg[2] & 15) << 10 & 0x3C00);
    int            l = (int)strlen(text);
    for (int i = 0; i + l <= 768 && (tiVReg[2] & 15) < 15; i++)
        if (v[i] == (uint8_t)text[0] && memcmp(v + i, text, (size_t)l) == 0)
            return true;
    return false;
}

static void tipType(uint8_t b)
{
    if (tiKeyFor(b, &tiTap[0], &tiTap[1]))
    {
        tiTapPhase = 1;
        tiTapScans = tiTapAge = 0;
    }
}

static void tiAuto(void)                                // Once a frame.
{
    if (tipKeyDown > 0 && --tipKeyDown == 0)
        tiHeldOn = 0;
    if (tipAuto == 0 || tiFrames % 10 != 0 || tiTapPhase != 0)
        return;
    if (tiFrames > 900)
        tipAuto = 0;
    else if (tipAuto == 1 && tipOn("ANY KEY TO BEGIN"))
    {
        tipType(' ');
        tipAuto = 2;
    }
    else if (tipAuto == 2 && tipOn("1 FOR"))
    {
        if (tipCart[0] == '\0' || (tipOn("2 FOR") && !tipOn("3 FOR")))
            tipType(tipCart[0] == '\0' ? '1' : '2');
        tipAuto = 0;
    }
}

// ---- a file from the card: the list ----
static t_NappDirEnt *tipEnt;
static uint16_t     *tipIdx;

static int tipCmp(const void *a, const void *b)
{
    const t_NappDirEnt *x = &tipEnt[*(const uint16_t *)a], *y = &tipEnt[*(const uint16_t *)b];
    return x->isDir != y->isDir ? y->isDir - x->isDir : strcasecmp(x->name, y->name);
}

static int __attribute__((optimize("Os"))) tipRead(t_Z80CPU *cpu, bool carts)   // tipDir's, sorted.
{
    const int max = TI_RAW_MAX / (int)sizeof(t_NappDirEnt) - 32;
    char      first[NAPP_ENT_NAME] = "";
    int       n, count = 0;
    tipEnt = (t_NappDirEnt *)TI_RAW(cpu);
    tipIdx = (uint16_t *)TI_STAGE(cpu);
    for (uint32_t at = 0; count < max && (n = napp->sdList(tipDir, at, tipEnt + count, 32)) > 0; at += (uint32_t)n)
    {
        if (at == 0)
            strcpy(first, tipEnt[0].name);
        else if (strcmp(first, tipEnt[count].name) == 0)        // A card without paging: the first ones again.
            break;
        for (int i = 0, from = count; i < n; i++)
        {
            t_NappDirEnt *e = &tipEnt[from + i];
            bool          dsk = tiExt(e->name, "dsk");
            if (e->name[0] == '.' || (!e->isDir && !(carts ? !dsk && NabuTi_IsFile(e->name, true) : dsk || tiExt(e->name, "zip"))))
                continue;
            if (strlen(tipDir) + strlen(e->name) + 2 > MAX_IC_FILENAME_LEN)
                continue;
            if (&tipEnt[count] != e)
                memcpy(&tipEnt[count], e, sizeof(*e));
            count++;
        }
        napp->idle();
    }
    for (int i = 0; i < count; i++)
        tipIdx[i] = (uint16_t)i;
    qsort(tipIdx, (size_t)count, sizeof(tipIdx[0]), tipCmp);
    return count;
}

// path: the file chosen, "" for the first line (none). False: none was. The keys are the menu's (key_menu).
static bool __attribute__((optimize("Os"))) tipPick(t_Z80CPU *cpu, const char *title, const char *none, bool carts, char *path)
{
    int  count = -1, sel = 0, top = 0, cols = con_cols();
    char line[NAPP_ENT_NAME + 8], from[NAPP_ENT_NAME] = "";
    for (;;)
    {
        int up = tipDir[0] != '\0' ? 1 : 0;
        if (count < 0)
        {
            con_clear();
            con_inverse(!con_colour(CON_TITLE));
            snprintf(line, sizeof(line), " %s", title);
            con_text(0, 0, cols, line);
            con_inverse(0);
            con_colour(CON_NORMAL);
            con_text(0, 2, cols, "  Reading the folder ...");
            con_show();
            count = tipRead(cpu, carts);
            sel   = top = 0;
            for (int i = 0; i < count && from[0] != '\0'; i++)
                if (strcmp(tipEnt[tipIdx[i]].name, from) == 0)
                    sel = i + 1 + up;
            from[0] = '\0';
            con_text(0, 2, cols, "");
        }
        int items = count + 1 + up;
        if (sel < top)
            top = sel;
        if (sel > top + 18)
            top = sel - 18;
        con_colour(CON_GREY);
        con_text(0, 1, cols, "");
        con_text(1, 1, cols - 1, (int)strlen(tipDir) > cols - 2 ? tipDir + strlen(tipDir) - (size_t)(cols - 2) : tipDir);
        for (int i = 0; i < 19; i++)
        {
            int n = top + i;
            const t_NappDirEnt *e = n > up && n < items ? &tipEnt[tipIdx[n - 1 - up]] : NULL;
            snprintf(line, sizeof(line), "  %s%s", n >= items ? "" : n == 0 ? none : e == NULL ? ".. the folder above" : e->name, e != NULL && e->isDir ? "/" : "");
            con_colour(n == sel ? CON_SELECT : CON_NORMAL);
            con_inverse(n == sel);
            con_text(0, 3 + i, cols, line);
            con_inverse(0);
        }
        con_colour(CON_GREY);
        con_text(0, 23, cols, " Enter or button: take   Esc: back");
        con_show();
        int k;
        while ((k = key_get()) == 0)
            if (napp_help_asked())
                return false;
        if (k == K_ESC)
            return false;
        if (k == K_UP)
            sel = sel > 0 ? sel - 1 : items - 1;
        else if (k == K_DOWN)
            sel = sel + 1 < items ? sel + 1 : 0;
        else if (k == K_LEFT || k == K_BACK)
            sel = sel > 19 ? sel - 19 : 0;
        else if (k == K_RIGHT || k == K_FWD)
            sel = sel + 19 < items ? sel + 19 : items - 1;
        else if (k > ' ' && k < 127)                    // The next one that begins with it.
        {
            for (int i = 1; i <= count; i++)
            {
                int n = (sel - 1 - up + i + count) % count;
                if (toupper(tipEnt[tipIdx[n]].name[0]) == toupper(k))
                {
                    sel = n + 1 + up;
                    break;
                }
            }
        }
        else if (k == K_ENTER)
        {
            if (sel == 0)
            {
                path[0] = '\0';
                return true;
            }
            if (sel == up)
            {
                char *slash = strrchr(tipDir, '/');
                snprintf(from, sizeof(from), "%s", slash != NULL ? slash + 1 : tipDir);
                *(slash != NULL ? slash : tipDir) = '\0';
                count = -1;
                continue;
            }
            const t_NappDirEnt *e = &tipEnt[tipIdx[sel - 1 - up]];
            size_t              l = strlen(tipDir);
            if (e->isDir)
            {
                snprintf(tipDir + l, sizeof(tipDir) - l, "%s%s", l > 0 ? "/" : "", e->name);
                count = -1;
                continue;
            }
            snprintf(path, MAX_IC_FILENAME_LEN + 1, "%s%s%s", tipDir, l > 0 ? "/" : "", e->name);
            return true;
        }
    }
}

// Extended BASIC, for a disk that starts with it: in plugins/ti99, beside the disk, or where TOSEC has it.
static bool __attribute__((optimize("Os"))) tipXb(const char *disk, char *path)
{
    static const char *const is[] = { "extendedbasic", "tiextendedbasic", "extbasic", "xbasic" };
    const char *start = NabuMenu_StartDir(), *slash = strrchr(disk, '/');
    char        dir[MAX_IC_FILENAME_LEN + 1], name[NAPP_ENT_NAME], first[NAPP_ENT_NAME];
    bool        isDir = false;
    uint32_t    size;
    for (int d = 0; d < 2; d++)
    {
        t_NappDirEnt ent[4];
        int          n;
        if (d == 0)
            snprintf(dir, sizeof(dir), "%s%splugins/ti99", start != NULL ? start : "", start != NULL && start[0] != '\0' ? "/" : "");
        else
            snprintf(dir, sizeof(dir), "%.*s", slash != NULL ? (int)(slash - disk) : 0, disk);
        for (uint32_t at = 0; at < 400 && (n = napp->sdList(dir, at, ent, 4)) > 0; at += (uint32_t)n)
        {
            if (at == 0)
                strcpy(first, ent[0].name);
            else if (strcmp(first, ent[0].name) == 0)
                break;
            for (int i = 0; i < n; i++)
            {
                int l = 0;
                if (ent[i].isDir || tiExt(ent[i].name, "dsk") || !NabuTi_IsFile(ent[i].name, true))
                    continue;
                for (const char *p = ent[i].name; *p != '\0' && *p != '.' && *p != '('; p++)
                    if (isalpha((unsigned char)*p))
                        name[l++] = (char)tolower((unsigned char)*p);
                name[l] = '\0';
                for (int k = 0; k < 4; k++)
                    if (strncmp(name, is[k], strlen(is[k])) == 0 && strlen(dir) + strlen(ent[i].name) + 2 <= MAX_IC_FILENAME_LEN)
                    {
                        sprintf(path, "%s/%s", dir, ent[i].name);
                        return true;
                    }
            }
        }
    }
    while (slash != NULL && slash > disk && *--slash != '/')
        ;
    int n = slash == NULL ? 999 : snprintf(path, MAX_IC_FILENAME_LEN + 1, "%.*s/Command Modules/Extended Basic v110 (1981)(Texas Instruments)[PHM 3026].zip", (int)(slash - disk), disk);
    return n <= MAX_IC_FILENAME_LEN && napp->sdSize(path, &size, &isDir) && !isDir;
}

// What the arrows are for a game, kept in arrows.cfg beside the plugin: lines of 11 characters, the hash of its file's name and
// 0-2. The newest 90 (the oldest goes). set: -1 to read it.
static uint32_t tipGame;
static void tipGameIs(const char *file)
{
    const char *slash = strrchr(file, '/');
    tipGame = 2166136261u;
    for (const char *p = slash != NULL ? slash + 1 : file; *p != '\0'; p++)
        tipGame = (tipGame ^ (uint8_t)*p) * 16777619u;
}
static void __attribute__((noinline, optimize("Os"))) tipArrows(int set)
{
    enum { LINE = 11, MOST = 90 };
    char       *text = (char *)TI_STAGE(&nfwCpu), path[MAX_IC_FILENAME_LEN + 1], id[12];
    const char *start = NabuMenu_StartDir();
    snprintf(path, sizeof(path), "%s%splugins/ti99-arrows.cfg", start, start[0] != '\0' ? "/" : "");
    int n = napp->sdRead(path, 0, text, LINE * MOST) / LINE, at = 0;
    if (n < 0)
        n = 0;
    snprintf(id, sizeof(id), "%08lX=", (unsigned long)tipGame);
    while (at < n && memcmp(text + at * LINE, id, 9) != 0)
        at++;
    if (set < 0)
    {
        if (at < n && text[at * LINE + 9] >= '0' && text[at * LINE + 9] <= '2')
            tiArrows = (uint8_t)(text[at * LINE + 9] - '0');
        return;
    }
    if (at == n && n == MOST)
        at = 0;
    if (at < n)                                         // Out; it goes to the end.
        memmove(text + at * LINE, text + (at + 1) * LINE, (size_t)(--n - at) * LINE);
    snprintf(id + 9, 3, "%d", set);
    id[10] = '\n';
    memcpy(text + n * LINE, id, LINE);
    napp->sdWrite(path, text, (uint32_t)(n + 1) * LINE);
}

static const char *tipLoad(t_Z80CPU *cpu, const char *cart)     // The cartridge, and the TI on.
{
    const char *why = cart[0] == '\0' ? NabuTi_Load(cpu, "", NabuMenu_StartDir()) : NabuTi_Load(cpu, cart, NabuMenu_StartDir());
    if (why != NULL)
        return why;
    if (cart != tipCart)
        strcpy(tipCart, cart);
    // The controller takes the end of the VDP's memory, as in a TI; this one (a copy without its loader) wants all of it.
    tdOut = memcmp(TI_IMG(cpu) + TI_BANKS_AT + 0x15, "WORM ATTACK", 11) == 0;
    NabuTi_Start(cpu);
    tipArrows(-1);
    return NULL;
}

static const char *tiPlug(t_Z80CPU *cpu, const char *file)
{
    if (nfwBanks * MEMORY_PAGE_SIZE < (uint32_t)(TI_LZW(cpu) - nfwPsram.RAM) + 0x40000u)
        return "Not enough memory for";
    const char *slash = strrchr(file, '/');
    snprintf(tipDir, sizeof(tipDir), "%.*s", slash != NULL ? (int)(slash - file) : 0, file);
    snprintf(tipNear, sizeof(tipNear), "%s", file);
    tiNear = tipNear;
    tipGameIs(file);
    tdStart(cpu, file);
    if (!tiExt(file, "dsk") && !tiExt(file, "zip"))
        return tipLoad(cpu, file);
    char        cart[MAX_IC_FILENAME_LEN + 1];
    bool        is;
    const char *why = tdInsert(cpu, 0, file, &is);
    if (!is)                                            // A zip with a cartridge.
        return tipLoad(cpu, file);
    if (why != NULL)
        return why;
    tipAuto = 1;
    if (tdHas("LOAD") && tipXb(file, cart))             // It starts by itself in Extended BASIC.
        return tipLoad(cpu, cart);
    con_init_menu(0);
    key_menu(true);
    is = tipPick(cpu, "The cartridge for this disk", "None: TI BASIC", true, cart);
    key_menu(false);
    con_menu_end();
    nfwClearVram();
    if ((why = tipLoad(cpu, is ? cart : "")) == NULL)
        tiRedraw(cpu);
    return why;
}

// ---- the menu ----
static const struct { const char *name; uint8_t key; } tipKeys[] = {
    { "SPACE", ' ' }, { "ENTER", '\r' }, { "1", '1' }, { "2", '2' }, { "3", '3' }, { "4", '4' }, { "5", '5' }, { "6", '6' }, { "7", '7' }, { "8", '8' }, { "9", '9' },
    { "Y", 'Y' }, { "N", 'N' }, { "REDO", 0xE4 }, { "BACK", 0x1B }, { "PROC'D", 0xE7 }, { "CLEAR", 0xE6 }, { "AID", '\t' } };
#define TIP_KEYS    (int)(sizeof(tipKeys) / sizeof(tipKeys[0]))
static int         tipKey;
static char        tipPress[20] = "Press SPACE now";
static const char *tipSays[4];                          // Why a disk, the cartridge could not be read.
static const char *tipKeyIs(void)   { return tipKeys[tipKey].name; }
static void tipKeyDo(int d)
{
    tipKey = (tipKey + (d < 0 ? TIP_KEYS - 1 : 1)) % TIP_KEYS;
    snprintf(tipPress, sizeof(tipPress), "Press %s now", tipKeys[tipKey].name);
}
static void tipPressDo(int d)
{
    uint8_t k = tipKeys[tipKey].key;
    (void)d;
    tipAuto = 0;
    if (k >= 0xE0)
    {
        tiHeld[k - 0xE0][0] = tiKeyOf(tiSpecial[k - 0xE0]);
        tiHeld[k - 0xE0][1] = K_FCTN;
        tiHeldOn            = (uint8_t)(1 << (k - 0xE0));
        tipKeyDown          = 12;
    }
    else
        tipType(k);
    napp_help_close();
}
static const char *tipDiskIs(int n) { return tdRom == NULL ? "Needs disk.bin" : tipSays[n] != NULL ? tipSays[n] : tdDisk[n].d == NULL ? "None" : tdDisk[n].name; }
static void tipDiskDo(int n)
{
    char path[MAX_IC_FILENAME_LEN + 1], title[24];
    bool is;
    snprintf(title, sizeof(title), "Disk %d", n + 1);
    if (tdRom == NULL || !tipPick(&nfwCpu, title, "No disk", false, path))
        return;
    if ((tipSays[n] = tdInsert(&nfwCpu, n, path, &is)) == NULL)
        napp_help_close();
}
static const char *tipDisk1(void)   { return tipDiskIs(0); }
static const char *tipDisk2(void)   { return tipDiskIs(1); }
static const char *tipDisk3(void)   { return tipDiskIs(2); }
static void tipDisk1Do(int d)       { (void)d; tipDiskDo(0); }
static void tipDisk2Do(int d)       { (void)d; tipDiskDo(1); }
static void tipDisk3Do(int d)       { (void)d; tipDiskDo(2); }
static const char *tipCartIs(void)
{
    const char *slash = strrchr(tipCart, '/');
    return tipSays[3] != NULL ? tipSays[3] : tipCart[0] == '\0' ? "None: TI BASIC" : slash != NULL ? slash + 1 : tipCart;
}
static void tipCartDo(int d)
{
    char path[MAX_IC_FILENAME_LEN + 1];
    (void)d;
    if (!tipPick(&nfwCpu, "The cartridge", "None: TI BASIC", true, path))
        return;
    uint32_t was = tipGame;
    tipGameIs(path);
    if ((tipSays[3] = tipLoad(&nfwCpu, path)) != NULL)
    {
        tipGame = was;
        tipLoad(&nfwCpu, tipCart);                      // The one it had, again.
    }
    else
        napp_help_close();
    tipAuto = 1;
}
static void tipResetDo(int d)       { (void)d; tipLoad(&nfwCpu, tipCart); tipAuto = 1; napp_help_close(); }
static const char *tipArrowsIs(void)
{
    static const char *const is[] = { "FCTN + E S D X", "E S D X", "Joystick 1" };
    return is[tiArrows];
}
static void tipArrowsDo(int d)
{
    tiArrows = (uint8_t)((tiArrows + (d < 0 ? 2 : 1)) % 3);
    tipArrows(tiArrows);
}
static void tipPause(bool on)
{
    if (on)
    {
        tiHeldOn = 0;
        tdSave(true);
        tiVLeave(&nfwCpu);
    }
}
#define NAPD_PAUSE(c, on)   tipPause(on)

static const char *tipHelp[] = {
    " Arrows: as set; joystick 1: SPACE fires",
    " >>> <<<: FCTN 8 9 (REDO BACK)",
    " NO YES: FCTN 4 6 (CLEAR PROC'D)",
    " ESC: BACK   TAB: AID",
    " PAUSE: QUIT (FCTN =)",
    " Joysticks 1 and 2: the TI's",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const t_NappSetting tipSet[] = {
    { "Key to press", tipKeyIs, tipKeyDo },
    { tipPress, NULL, tipPressDo },
    { "Disk 1", tipDisk1, tipDisk1Do },
    { "Disk 2", tipDisk2, tipDisk2Do },
    { "Disk 3", tipDisk3, tipDisk3Do },
    { "Cartridge", tipCartIs, tipCartDo },
    { "Reset and start it", NULL, tipResetDo },
    { "Arrows", tipArrowsIs, tipArrowsDo },
    { "Joysticks", nfwSwapName, nfwSwapDo },
};
#define NAPD_HELP           ((const char *const *)tipHelp)
#define NAPD_SET            tipSet
#define NAPD_NSET           9
#define NAPD_REDRAW         tiRedraw
#define NAPD_TITLE          "TI-99/4A"
#define NAPD_HINT           ".ctg; in ti99, .dsk .zip .bin .c .d .g"
#define NAPD_BEFORE         (nfwKeyMode = NFW_KEYS_NOJOY, nfwKeysOwn = true)
#define NAPD_START(c, f)    tiPlug(c, f)
#define NAPD_LINE           NabuTi_Line
#define NAPD_RUN            NabuTi_Run
// The picture's line as the VRAM and registers are now, a TMS9918A's or an unlocked F18A's (not: 80 columns, what its processor
// changes on the way down). After pico9918-core
// (https://github.com/visrealm/pico9918-core):
//   Copyright (c) 2021-2026 Troy Schrapel. MIT License. GPU credits: JasonACT (AtariAge).
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
//   documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
//   rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
//   persons to whom the Software is furnished to do so, subject to the following conditions: The above copyright notice and
//   this permission notice shall be included in all copies or substantial portions of the Software.
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
//   WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
//   COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
//   OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
#define TIP_FAR __attribute__((noinline, optimize("Os")))
static unsigned tipBits(int a, bool two)
{
    return (unsigned)(tiVram[a & 0x3FFF] << 8) | (two ? tiVram[(a + 16) & 0x3FFF] : 0);
}

static TIP_FAR void tipSprites(int y, int16_t *px)
{
    const uint8_t *v = tiVram, *r = tiVReg;
    bool o = tiVOpen, tall = o && (r[49] & 0x40), big = r[1] & 2;
    int  mag = r[1] & 1, real = o && (r[49] & 8) ? 0 : 1, max = (tall ? 0xF0 : 0xE0) - real;
    int  ecm = o ? r[49] & 3 : 0, stride = 0x800 >> (r[29] >> 6), pal = !o || ecm > 1 ? 0 : (r[24] & 0x30) & (ecm == 1 ? 0x20 : 0x30);
    int  sat = (r[5] & 0x7F) << 7, pat = (r[6] & 7) << 11, n = o && r[51] < 32 ? r[51] : 32, limit = !o ? 4 : r[30] != 31 ? r[30] : 99, shown = 0;
    uint8_t hit[256] = { 0 };
    for (int i = 0; i < n; i++)
    {
        const uint8_t *s = &v[(sat + i * 4) & 0x3FFF];
        int  sy = s[0], c = s[3];
        if (sy == 0xD0 && !tall)
            break;
        if (sy > max)
            sy -= 256;
        int row = y - real - sy;
        if (row < 0 || row > 31 || (o && (s[0] | s[1] | s[2] | s[3]) == 0))
            continue;
        row >>= mag;
        bool full = o && (c & 0x10) && big, sixteen = big || (o && (c & 0x10));
        int  size = sixteen ? 16 : 8;
        if (row >= size)
            continue;
        if (++shown > limit)
            break;
        if (o && (c & 0x20))
            row = size - 1 - row;
        int      q  = pat + (sixteen ? s[2] & 0xFC : s[2]) * 8 + row;
        unsigned b0 = tipBits(q, sixteen), b1 = ecm > 1 ? tipBits(q + stride, sixteen) : 0, b2 = ecm > 2 ? tipBits(q + 2 * stride, sixteen) : 0;
        int      x  = s[1] - ((c & 0x80) ? 32 : 0), col = ecm == 0 ? c & 15 : ecm == 3 ? (c & 14) << 2 : (c & 15) << ecm;
        for (int k = 0; k < size << mag; k++, x++)
        {
            int k1 = k >> mag, at = !o || !(c & 0x40) ? 15 - k1 : k1 + 16 - size;
            int d  = (int)((b0 >> at & 1) | (b1 >> at & 1) << 1 | (b2 >> at & 1) << 2);
            if ((d == 0 && !full) || x < 0 || x > 255 || hit[x])
                continue;
            hit[x] = 1;
            if (ecm != 0 || col != 0)
                px[x] = (int16_t)(pal | col | (ecm != 0 ? d : 0));
        }
    }
}

static TIP_FAR void tipTiles(int y, bool second, int16_t *px, uint8_t *top)
{
    const uint8_t *v = tiVram, *r = tiVReg;
    bool o = tiVOpen, gm2 = (r[0] & 2) && !(r[1] & 0x18), multi = (r[1] & 0x18) == 8, text = r[1] & 0x10;
    int  ecm = o ? (r[49] >> 4) & 3 : 0, stride = 0x800 >> (r[29] >> 2 & 3), pal = !o ? 0 : second ? (r[24] & 12) << 2 : (r[24] & 3) << 4;
    if (ecm != 0)
        pal = ecm == 1 ? pal & 0x20 : 0;
    bool pos = o && (text || ecm != 0) && (r[50] & 2), always = second && !(r[50] & 1), swap = false;
    int  cols = text ? 40 : 32, sy = y, tall = o && (r[49] & 0x40) ? 240 : 192, sizes = r[29] >> (second ? 4 : 0);
    if (o)
    {
        sy += r[second ? 26 : 28];
        if (sy >= tall)
        {
            sy  -= tall;
            swap = !text && (sizes & 1);
        }
    }
    int rowAt = (sy >> 3) * cols, names = ((r[second ? 10 : 2] & 15) << 10) + rowAt, cr = r[second ? 11 : 3];
    if (swap)
        names ^= 0x800;
    int col = (gm2 ? cr & 0x80 : cr) << 6, pr = multi ? (y >> 2 & 1) + (y >> 3 & 3) * 2 : sy & 7, mask = 255, flip = multi ? 0 : 7 - 2 * pr;
    if (pos)
    {
        if (!text)
            col += names & 0xC00;
        col = (col + rowAt) & 0x3FFF;
    }
    int pat = ((gm2 ? r[4] & 4 : r[4] & 7) << 11) + pr;
    if (gm2)
    {
        int page = ((sy >> 6) & 3 & r[4]) << 11;
        mask = (cr & 0x7F) << 3 | 7;
        col += (page & (cr & 0x60) << 6) + pr;
        pat += page;
    }
    int scroll = o ? r[second ? 25 : 27] : 0, wide = text ? 6 : 8, at = scroll / wide, x0 = (text ? 8 : 0) - scroll % wide;
    for (int t = 0; t <= cols; t++, at++)
    {
        if (at >= cols)
        {
            at -= cols;
            if (!text && (sizes & 2))
            {
                names ^= 0x400;
                if (pos)
                    col = (col + ((names & 0x400) << 1) - 0x400) & 0x3FFF;
            }
        }
        int c = v[(names + at) & 0x3FFF], k = 0, a = 0, b0, b1 = 0, b2 = 0;
        if (gm2 || ecm != 0)
            c &= mask;
        int q = pat + c * 8;
        if (ecm != 0)
        {
            a = v[(col + (pos ? at : c)) & 0x3FFF];
            if (a & 0x20)
                q += flip;
            if (ecm > 1)
                b1 = v[(q + stride) & 0x3FFF];
            if (ecm > 2)
                b2 = v[(q + 2 * stride) & 0x3FFF];
        }
        b0 = v[q & 0x3FFF];
        if (ecm == 0)
        {
            k = text ? (pos ? v[(col + at) & 0x3FFF] : r[7]) : multi ? b0 : v[(col + (gm2 ? c * 8 : c >> 3)) & 0x3FFF];
            if (multi)
                b0 = 0xF0;
        }
        for (int i = 0; i < wide; i++)
        {
            int x = x0 + t * wide + i, s = 7 - i, d;
            if (x < (text ? 8 : 0) || x >= (text ? 248 : 256))
                continue;
            if (ecm == 0)
            {
                d = (b0 >> s & 1) ? k >> 4 : k & 15;
                if (d == 0)
                    continue;
                d |= pal;
            }
            else
            {
                if (a & 0x40)
                    s = text ? 2 + i : i;
                int e = (b0 >> s & 1) | (b1 >> s & 1) << 1 | (b2 >> s & 1) << 2;
                if (e == 0 && (a & 0x10))
                    continue;
                d = pal | (ecm == 3 ? (a & 14) << 2 : (a & 15) << ecm) | e;
            }
            px[x]  = (int16_t)d;
            top[x] = always || (ecm != 0 && (a & 0x80));
        }
    }
}

static TIP_FAR void tipLine(int y, uint16_t *rgb)
{
    const uint8_t  *r   = tiVReg;
    const uint16_t *pal = tiF18 ? tiPal : tmsColours;
    bool    o = tiVOpen;
    int16_t dot[256], one[256];
    uint8_t top[256] = { 0 };
    int     bg = (r[7] & 15) | (o ? (r[24] & 3) << 4 : 0);

    for (int x = 0; x < 256; x++)
        dot[x] = (int16_t)bg;
    if (r[1] & 0x40)
    {
        for (int layer = 0; layer < 5; layer++)         // The bitmap, the first characters, the bitmap, the second ones, the sprites.
        {
            uint8_t up[256] = { 0 };
            memset(one, 0xFF, sizeof(one));
            if (layer == 1 && !(o && (r[50] & 0x10)))
                tipTiles(y, false, one, up);
            else if (layer == 3 && o && (r[49] & 0x80))
                tipTiles(y, true, one, up);
            else if (layer == 4 && (o || !(r[1] & 0x10)))
                tipSprites(y, one);
            else if ((layer == 0 || layer == 2) && o && (r[31] & 0x80) && ((r[31] & 0x40) != 0) == (layer == 2) && y >= r[34] && y - r[34] < r[36])
            {
                int  w = r[35] == 0 ? 64 : (r[35] + 3) >> 2, a = (r[32] << 6) + (y - r[34]) * w, x = r[33];
                bool fat = r[31] & 0x10;
                int  p = fat ? (r[31] & 12) << 2 : (r[31] & 15) << 2;
                for (int i = 0; i < w; i++)
                    for (int k = 0; k < 4; k++, x = (x + 1) & 255)
                    {
                        int d = tiVram[(a + i) & 0x3FFF], c = fat ? d >> (k < 2 ? 4 : 0) & 15 : d >> (6 - 2 * k) & 3;
                        if (c != 0 || !(r[31] & 0x20))
                            one[x] = (int16_t)(p | c);
                    }
            }
            for (int x = 0; x < 256; x++)
                if (one[x] >= 0 && !(layer == 4 && top[x]))
                {
                    dot[x] = one[x];
                    top[x] = up[x];
                }
        }
    }
    for (int x = 0; x < 256; x++)
        rgb[x] = pal[dot[x] & 63];
}

static bool tipShot(t_NappShot *s)
{
    s->w    = 256;
    s->h    = tiVOpen && (tiVReg[49] & 0x40) ? 240 : 192;
    s->line = tipLine;
    return true;
}
#define NAPP_SHOT           tipShot
#include "../napp_drv.inl"
