// net.c - Network files: the file store of the network adapter (RetroNET on the HCCA), browsed, and a file of it run
// or copied to the SD card. It is in the firmware itself (napp/mknet.py, NabuNet.c), so it needs no card: what it runs
// is fetched into memory, with the plugin that opens it and the system ROMs it needs if the card has not got them.
//   Up/Down, Left/Right a page   RETURN or fire: a folder, or a file's choices (Run, Download to SD card)
//   R run   D download (a folder with all in it)   ESC up, and from the top back to the menu
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp.h"

#define NF_MAX      1500                    // Entries of a folder.
#define NF_TOP      2                       // The list's first row,
#define NF_ROWS     19                      // and how many.
#define NF_MSG      22
#define NF_CHUNK    1024                    // A RetroNET read.
#define NF_SDBUF    (32 * 1024)             // What goes to the card at once.
#define NF_PLUGINS  64
#define NF_RAMPATH  104                     // Paths in memory: the firmware's limit is 111.
#define NF_DEPTH    10
#define NF_MAGIC    0x3146464Eu             // "NFF1": the place kept over a reset.

typedef struct
{
    uint32_t magic;
    uint16_t sel, top;
    char     path[240];
} t_Pos;

static t_NappDirEnt *ent;
static int      n, sel, top;
static char     cwd[NAPP_PATH_LEN];         // The store's folder, '\' between, "" its top.
static char     msg[120];
static bool     listed, card, cancelled;
static uint8_t *buf;                        // NF_SDBUF.
static char   (*plugs)[NAPP_ENT_NAME];      // The store's plugins.
static bool     plugsRead;

// ---------------------------------------------------------------------------
// The screen.
// ---------------------------------------------------------------------------
static void sizeText(char *out, size_t size, const t_NappDirEnt *e)
{
    if (e->isDir)
        snprintf(out, size, "<DIR>");
    else if (e->size < 100000)
        snprintf(out, size, "%u", (unsigned)e->size);
    else
        snprintf(out, size, "%uK", (unsigned)((e->size + 1023) / 1024));
}

static void note(const char *s)
{
    con_text(0, NF_MSG, con_cols(), s);
    con_show();
}

static void draw(void)
{
    int  w = con_cols();
    char line[NAPP_PATH_LEN + 24], size[12];
    int  len = (int)strlen(cwd), room = w - 18;
    con_inverse(1);
    snprintf(line, sizeof(line), " Network files  %s\\%s", len > room ? "~" : "", len > room ? cwd + len - room + 2 : cwd);
    con_text(0, 0, w, line);
    con_inverse(0);
    con_text(0, 1, w, "");
    if (sel < top)
        top = sel;
    if (sel >= top + NF_ROWS)
        top = sel - NF_ROWS + 1;
    for (int r = 0; r < NF_ROWS; r++)
    {
        int i = top + r;
        if (i >= n)
        {
            con_text(0, NF_TOP + r, w, "");
            continue;
        }
        con_inverse(i == sel);
        con_text(0, NF_TOP + r, 1, "");
        con_text(1, NF_TOP + r, w - 9, ent[i].name);
        sizeText(size, sizeof(size), &ent[i]);
        if (i == 0 && strcmp(ent[i].name, "..") == 0)
            size[0] = 0;
        con_text(w - 8, NF_TOP + r, 8, "");
        con_text(w - 1 - (int)strlen(size), NF_TOP + r, (int)strlen(size), size);
        con_inverse(0);
    }
    con_text(0, 21, w, "");
    con_text(0, NF_MSG, w, msg);
    con_text(0, 23, w, w >= 80 ? "RETURN choose   R run   D download to the SD card   L list again   ESC back"
                               : "RET choose R run D download ESC back");
    con_show();
}

// A few choices in the middle of the screen: which one, -1 for ESC. The joystick does it too.
static int choose(const char *title, const char *const *what, int count)
{
    int w = con_cols() - 4, at = 0;
    if (w > 44)
        w = 44;
    int x = (con_cols() - w) / 2;
    for (;;)
    {
        con_inverse(1);
        con_text(x, 8, w, "");
        con_text(x + 1, 8, w - 2, title);
        con_inverse(0);
        for (int i = -1; i <= count; i++)
        {
            char line[60];
            snprintf(line, sizeof(line), "%s %s", i == at ? " >" : "  ", i >= 0 && i < count ? what[i] : "");
            con_inverse(i == at);
            con_text(x + 1, 10 + i, w - 2, line);
            con_inverse(1);
            con_text(x, 10 + i, 1, "");
            con_text(x + w - 1, 10 + i, 1, "");
            con_inverse(0);
        }
        con_inverse(1);
        con_text(x, 11 + count, w, "");
        con_inverse(0);
        con_show();
        int k = key_wait();
        if (k == K_UP && at > 0)
            at--;
        else if (k == K_DOWN && at + 1 < count)
            at++;
        else if (k == K_ENTER || k == K_YES)
            return at;
        else if (k == K_ESC || k == K_NO || k == K_LEFT)
            return -1;
        else
            for (int i = 0; i < count; i++)
                if (toupper(k) == toupper((unsigned char)what[i][0]))
                    return i;
    }
}

// ---------------------------------------------------------------------------
// The store.
// ---------------------------------------------------------------------------
static bool isExt(const char *name, const char *ext)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, ext) == 0;
}

static bool join(char *out, size_t size, const char *dir, const char *name, char sep)
{
    char s[2] = { sep, 0 };
    return snprintf(out, size, "%s%s%s", dir, dir[0] != 0 ? s : "", name) < (int)size && strlen(out) < 250;
}

static const char *baseOf(const char *store)
{
    const char *b = strrchr(store, '\\');
    return b != NULL ? b + 1 : store;
}

static void keep(void)
{
    t_Pos *p = (t_Pos *)napp->netPos;
    if (strlen(cwd) >= sizeof(p->path))
        return;
    p->magic = NF_MAGIC;
    p->sel   = (uint16_t)sel;
    p->top   = (uint16_t)top;
    strcpy(p->path, cwd);
}

static void load(const char *on)
{
    uint16_t count = 0;
    int      at = 1;
    note("Asking the adapter ...");
    strcpy(ent[0].name, "..");                          // At the top: back to the menu.
    ent[0].isDir = 1;
    ent[0].size  = 0;
    rn_init();
    listed = rn_list(cwd, "*", 3, &count);
    if (!listed)
        snprintf(msg, sizeof(msg), "The adapter did not answer. L: again");
    for (uint16_t i = 0; listed && i < count && at < NF_MAX; i++)
    {
        if (!rn_item(i, &ent[at]))
        {
            snprintf(msg, sizeof(msg), "The adapter stopped answering. L: again");
            break;
        }
        if (ent[at].name[0] != 0 && strcmp(ent[at].name, ".") != 0 && strcmp(ent[at].name, "..") != 0)
            at++;
    }
    n = at;
    napp_sort(&ent[1], n - 1);
    sel = top = 0;
    for (int i = 0; on != NULL && i < n; i++)
        if (strcasecmp(ent[i].name, on) == 0)
            sel = i;
}

// A file's bytes to where add() says. NULL, or what went wrong.
static const char *readAll(const char *store, uint8_t *to, uint32_t size)
{
    uint8_t     h;
    uint32_t    at = 0;
    const char *err = NULL;
    uint32_t    t0 = napp->millis();
    if (!rn_open(store, false, &h))
        return "cannot open it";
    while (err == NULL && at < size)
    {
        uint16_t got = 0, want = (uint16_t)(size - at < NF_CHUNK ? size - at : NF_CHUNK);
        if (!rn_read(h, at, to + at, want, &got))
            err = "no answer";
        else if (got == 0)
            err = "cut short";
        at += got;
        if ((at & 0x1FFF) < NF_CHUNK || at >= size)
        {
            char     line[120];
            uint32_t ms = napp->millis() - t0;
            int      w  = con_cols() - 22;
            snprintf(line, sizeof(line), "%.*s  %u%%", w, baseOf(store), (unsigned)(at * 100ull / size));
            if (ms > 3000 && at < size)
                snprintf(line + strlen(line), 24, "  %u s", (unsigned)((uint64_t)ms * (size - at) / at / 1000 + 1));
            note(line);
            int k = key_get();
            if (k == K_ESC || k == K_NO)
            {
                cancelled = true;
                err = "stopped";
            }
        }
    }
    rn_close(h);
    return err;
}

// A file of the store into memory, at path there.
static const char *fetch(const char *store, const char *path)
{
    static char why[48];
    int32_t     size = -1;
    rn_init();
    if (!rn_size(store, &size))
        return "no answer";
    if (size < 0)
        return "not in the store";
    uint8_t *to = napp->netAdd(path, (uint32_t)size);
    if (to == NULL)
    {
        snprintf(why, sizeof(why), "too big (%uK, room for %uK)", (unsigned)((size + 1023) / 1024), (unsigned)(napp->netRoom() / 1024));
        return why;
    }
    return readAll(store, to, (uint32_t)size);
}

// Where a file of the store is in memory: hcca/<its folders>/<its name>, the last of them if that is too long.
static void ramPath(char *out, const char *store)
{
    const char *from = store;
    while (strlen(from) + 5 >= NF_RAMPATH && strchr(from, '\\') != NULL)
        from = strchr(from, '\\') + 1;
    snprintf(out, NF_RAMPATH, "hcca/%s", from);
    for (char *c = out; *c != 0; c++)
        if (*c == '\\')
            *c = '/';
}

// The store's plugins: the firmware is told what each opens.
static void readPlugins(void)
{
    uint16_t count = 0;
    int      m = 0;
    if (plugsRead)
        return;
    note("Looking for its plugin ...");
    rn_init();
    if (!rn_list("plugins", "*.nap", 1, &count))
        return;
    for (uint16_t i = 0; i < count && m < NF_PLUGINS; i++)
    {
        t_NappDirEnt e;
        if (!rn_item(i, &e))
            return;
        if (!e.isDir && isExt(e.name, ".nap"))
            napp_strlcpy(plugs[m++], e.name, NAPP_ENT_NAME);
    }
    plugsRead = true;
    for (int i = 0; i < m; i++)
    {
        char     store[160], path[NF_RAMPATH];
        uint8_t  h;
        uint16_t got = 0;
        snprintf(store, sizeof(store), "plugins\\%s", plugs[i]);
        ramPath(path, store);
        if (!rn_open(store, false, &h))
            continue;
        if (rn_read(h, 0, buf, NF_CHUNK, &got))
            napp->netPlugin(path, buf, got);
        rn_close(h);
    }
}

// ---------------------------------------------------------------------------
// The system ROMs: from the store, if the card has not got them.
// ---------------------------------------------------------------------------
static const struct
{
    const char *key;                        // The kind, or the plugin's name.
    const char *roms[4];                    // One of each, "a|b".
} sysRoms[] = {
    { "coleco",  { "coleco.rom" } },
    { "msx",     { "msxbios.rom" } },
    { "msx2",    { "msx2.rom", "msx2ext.rom", "nextor.rom" } },
    { "vectrex", { "vectrex.rom" } },
    { "ti99",    { "994arom.bin", "994agrom.bin", "spchrom.bin" } },
    { "intv",    { "exec.bin", "grom.bin", "ivoice.bin|sp0256-012.bin" } },
    { "c64",     { "basic.901226-01.bin|basic.bin|basic.rom", "kernal.901227-03.bin|kernal.901227-02.bin|kernal.901227-01.bin|kernal.bin|kernal.rom",
                   "characters.901225-01.bin|chargen.bin|characters.bin|char.rom" } },
    { "apple2e", { "AppleIIe.rom|apple2e.rom|apple2ee.rom|apple2eu.rom", "apple2e-character.rom|342-0265-a.chr|apple2eu-character.rom",
                   "AppleIIe_DiskII.rom|disk2-16boot.rom|341-0027-a.p5|DISK2.rom" } },
};

static bool onCard(const char *name, const char *key)
{
    char     path[NAPP_PATH_LEN], own[64];
    uint32_t size;
    bool     dir;
    if (!card)
        return false;
    snprintf(own, sizeof(own), "plugins/%s/%s", strcasecmp(key, "msx2") == 0 ? "msx" : key, name);
    for (int i = 0; i < 3; i++)
    {
        join(path, sizeof(path), i < 2 ? napp->startDir : "", i == 0 ? own : name, '/');
        if (napp->sdSize(path, &size, &dir) && !dir)
            return true;
    }
    return false;
}

// One of names, looked for in the file's folder, those above it, then key's and bios.
static const char *sysRom(const char *names, const char *store, const char *key)
{
    static const char *const more[] = { NULL, "bios", "roms", "nabu", NULL };
    char one[48], dir[NAPP_PATH_LEN], path[NAPP_PATH_LEN], to[NF_RAMPATH];
    for (int pass = 0; pass < 2; pass++)                // The card's first, whatever its name.
    {
        for (const char *p = names; *p != 0; )
        {
            size_t l = strcspn(p, "|");
            snprintf(one, sizeof(one), "%.*s", (int)l, p);
            p += l + (p[l] == '|');
            if (pass == 0)
            {
                if (onCard(one, key))
                    return NULL;
                continue;
            }
            napp_strlcpy(dir, store, sizeof(dir));
            for (int i = -1; i < 4; )
            {
                if (i < 0)
                {
                    char *s = strrchr(dir, '\\');
                    if (s != NULL)
                        *s = 0;
                    else
                    {
                        dir[0] = 0;
                        i = 0;
                    }
                }
                else
                {
                    napp_strlcpy(dir, i == 0 ? key : more[i], sizeof(dir));
                    i++;
                }
                int32_t size = -1;
                if (!join(path, sizeof(path), dir, one, '\\') || !rn_size(path, &size) || size <= 0)
                    continue;
                snprintf(to, sizeof(to), "hcca/sys/%s", one);
                return fetch(path, to);
            }
        }
    }
    return NULL;                                        // Not there: the program says so, if it needs it.
}

// ---------------------------------------------------------------------------
// Running one.
// ---------------------------------------------------------------------------
static bool isSegment(const char *name)                 // Six hex digits: one of a set.
{
    for (int i = 0; i < 6; i++)
        if (!isxdigit((unsigned char)name[i]))
            return false;
    return name[6] == '.';
}

// The other files of its folder: a game that is a folder.
static const char *fetchFolder(const char *store)
{
    char        dir[NAPP_PATH_LEN], one[NAPP_PATH_LEN], path[NF_RAMPATH];
    uint16_t    count = 0;
    const char *base = baseOf(store);
    napp_strlcpy(dir, store, sizeof(dir));
    if (base > store)
        dir[base - store - 1] = 0;
    else
        dir[0] = 0;
    rn_init();
    if (!rn_list(dir, "*", 1, &count))
        return "no answer";
    t_NappDirEnt *e = ent;                              // The list on the screen: read again if it does not start.
    int           m = 0;
    uint32_t      all = 0;
    for (uint16_t i = 0; i < count && m < NF_MAX; i++)
    {
        if (!rn_item(i, &e[m]))
            return "no answer";
        if (!e[m].isDir && strcasecmp(e[m].name, base) != 0)
            all += (e[m++].size + 63) & ~63u;
    }
    if (all > napp->netRoom())
        return "its folder is too big";
    for (int i = 0; i < m; i++)
    {
        if (!join(one, sizeof(one), dir, e[i].name, '\\'))
            return "name too long";
        ramPath(path, one);
        const char *err = fetch(one, path);
        if (err != NULL)
            return err;
    }
    return NULL;
}

// NULL: never, it ends this program. Else why not.
static const char *run(const char *store)
{
    static char why[60];
    char        path[NF_RAMPATH], opener[NAPP_PATH_LEN], kind[24];
    ramPath(path, store);
    const char *no = napp->netInfo(path, NAPP_NET_WHY);
    if (no != NULL)
        return no;
    const char *op = napp_opens(path), *k = napp->netInfo(path, NAPP_NET_KIND);
    bool        zip = isExt(store, ".zip") && (op == NULL || strchr(op, '/') == NULL);
    snprintf(kind, sizeof(kind), "%s", k != NULL ? k : "");
    if (op == NULL || zip || napp->netInfo(path, NAPP_NET_NEEDS) != NULL)
    {
        readPlugins();
        op  = napp_opens(path);
        zip = zip && (op == NULL || strchr(op, '/') == NULL);
        if ((no = napp->netInfo(path, NAPP_NET_NEEDS)) != NULL)
        {
            snprintf(why, sizeof(why), "Needs %s.nap: not in the store's plugins", no);
            return why;
        }
        if (op == NULL)
            return "Nothing opens this file";
    }
    snprintf(opener, sizeof(opener), "%s", op);

    napp->netClear(path);
    const char *err = fetch(store, path);
    if (err == NULL && (strcmp(kind, "agi") == 0 || strcmp(kind, "sci") == 0 || strcmp(kind, "anotherworld") == 0 || isSegment(baseOf(store))))
        err = fetchFolder(store);
    if (err != NULL)
        return err;
    if (zip && (op = napp->netInfo(path, NAPP_NET_ZIP)) != NULL)
        snprintf(opener, sizeof(opener), "%s", op);
    const char *slash = strrchr(opener, '/');
    if (strncmp(opener, "hcca/", 5) == 0)               // Its plugin, from the store.
    {
        char from[160];
        snprintf(from, sizeof(from), "plugins\\%s", slash + 1);
        if ((err = fetch(from, opener)) != NULL)
        {
            snprintf(why, sizeof(why), "%.20s: %.36s", slash + 1, err);
            return why;
        }
    }
    char key[40];
    snprintf(key, sizeof(key), "%.39s", slash != NULL ? slash + 1 : opener);
    if (strrchr(key, '.') != NULL)
        *strrchr(key, '.') = 0;
    if (strcmp(key, "basic") == 0)
        strcpy(key, strncasecmp(store, "msx2\\", 5) == 0 || strstr(store, "\\msx2\\") != NULL ? "msx2" : "msx");
    if (strcmp(key, "galaga") == 0 && zip)              // A zip the firmware opens itself.
        strcpy(key, strncasecmp(store, "msx2\\", 5) == 0 ? "msx2" : "coleco");
    for (size_t i = 0; i < sizeof(sysRoms) / sizeof(sysRoms[0]); i++)
    {
        if (strcasecmp(key, sysRoms[i].key) != 0)
            continue;
        for (int r = 0; r < 4 && sysRoms[i].roms[r] != NULL; r++)
        {
            if (strcmp(sysRoms[i].roms[r], "nextor.rom") == 0 && !isExt(store, ".dsk") && !isExt(store, ".mxd"))
                continue;
            if ((err = sysRom(sysRoms[i].roms[r], store, key)) != NULL)
                return err;
        }
    }
    if (strcasecmp(key, "intv") == 0)                   // Its memory map, if there is one.
    {
        char    cfg[NAPP_PATH_LEN], to[NF_RAMPATH];
        int32_t size = -1;
        napp_strlcpy(cfg, store, sizeof(cfg) - 4);
        if (strrchr(cfg, '.') != NULL)
            strcpy(strrchr(cfg, '.'), ".cfg");
        ramPath(to, cfg);
        if (rn_size(cfg, &size) && size > 0)
            fetch(cfg, to);
    }
    keep();
    napp_boot(path);
    return "Cannot start it";
}

// ---------------------------------------------------------------------------
// To the card: the menu's folder, then as in the store.
// ---------------------------------------------------------------------------
static int  gotFiles;

static bool cardPath(char *out, const char *store)
{
    if (!join(out, NAPP_PATH_LEN, napp->startDir, store, '/') || strlen(out) > 111)
        return false;
    for (char *c = out; *c != 0; c++)
        if (*c == '\\')
            *c = '/';
    return true;
}

static const char *toCard(const char *store)
{
    char     dst[NAPP_PATH_LEN];
    uint8_t  h;
    int32_t  size = -1;
    uint32_t at = 0, fill = 0;
    bool     made = false;
    if (!cardPath(dst, store))
        return "name too long";
    rn_init();
    if (!rn_size(store, &size) || size < 0 || !rn_open(store, false, &h))
        return "cannot open it";
    const char *err = NULL;
    while (err == NULL && (at < (uint32_t)size || !made))
    {
        uint16_t got = 0, want = (uint16_t)((uint32_t)size - at < NF_CHUNK ? (uint32_t)size - at : NF_CHUNK);
        if (want > 0 && !rn_read(h, at, buf + fill, want, &got))
            err = "no answer";
        else if (want > 0 && got == 0)
            err = "cut short";
        at   += got;
        fill += got;
        if (err == NULL && (fill + NF_CHUNK > NF_SDBUF || at >= (uint32_t)size))
        {
            if (!(made ? napp->sdWriteAt(dst, at - fill, buf, fill) : napp->sdWrite(dst, buf, fill)))
                err = "card write failed";
            made = true;
            fill = 0;
        }
        if ((at & 0x1FFF) < NF_CHUNK || at >= (uint32_t)size)
        {
            char line[100];
            snprintf(line, sizeof(line), "Downloading %.*s  %u%%", con_cols() - 20, baseOf(store), size > 0 ? (unsigned)(at * 100ull / (uint32_t)size) : 100);
            note(line);
            int k = key_get();
            if ((k == K_ESC || k == K_NO) && at < (uint32_t)size)
            {
                cancelled = true;
                err = "stopped, it is not whole";
            }
        }
    }
    rn_close(h);
    uint32_t now = 0;
    bool     dir = false;
    if (err == NULL && (!napp->sdSize(dst, &now, &dir) || now != (uint32_t)size))
        err = "card copy short";
    if (err == NULL)
        gotFiles++;
    return err;
}

// A folder with all in it. The list is the adapter's last one, so it is asked for again after a file or folder.
static const char *folderToCard(const char *store, int depth)
{
    uint16_t count = 0;
    if (depth > NF_DEPTH)
        return "folders too deep";
    for (uint16_t i = 0; ; i++)
    {
        t_NappDirEnt e;
        char         one[NAPP_PATH_LEN];
        rn_init();
        if (!rn_list(store, "*", 3, &count))
            return "no answer";
        if (i >= count)
            return NULL;
        if (!rn_item(i, &e))
            return "no answer";
        if (e.name[0] == 0 || strcmp(e.name, ".") == 0 || strcmp(e.name, "..") == 0)
            continue;
        if (!join(one, sizeof(one), store, e.name, '\\'))
            return "name too long";
        const char *err = e.isDir ? folderToCard(one, depth + 1) : toCard(one);
        if (err != NULL)
            return err;
    }
}

static void download(const t_NappDirEnt *e)
{
    static const char *const yesNo[] = { "Replace it", "Cancel" }, *const files[] = { "Download all of it", "Cancel" };
    char     store[NAPP_PATH_LEN], dst[NAPP_PATH_LEN], title[60];
    uint32_t size;
    bool     dir;
    if (!card)
    {
        snprintf(msg, sizeof(msg), "There is no SD card.");
        return;
    }
    if (!join(store, sizeof(store), cwd, e->name, '\\') || !cardPath(dst, store))
    {
        snprintf(msg, sizeof(msg), "The name is too long for the card.");
        return;
    }
    if (e->isDir)
    {
        snprintf(title, sizeof(title), "Folder %.30s", e->name);
        if (choose(title, files, 2) != 0)
            return;
    }
    else if (napp->sdSize(dst, &size, &dir))
    {
        if (choose("It is on the card already", yesNo, 2) != 0)
            return;
    }
    draw();
    gotFiles  = 0;
    cancelled = false;
    const char *err = e->isDir ? folderToCard(store, 0) : toCard(store);
    if (err != NULL)
        snprintf(msg, sizeof(msg), "%.20s: %s", e->name, err);
    else if (e->isDir)
        snprintf(msg, sizeof(msg), "%d file%s to %s", gotFiles, gotFiles == 1 ? "" : "s", dst);
    else
        snprintf(msg, sizeof(msg), "It is on the card: %s", dst);
    napp->log(msg);
}

static void start(const t_NappDirEnt *e)
{
    char store[NAPP_PATH_LEN], name[NAPP_ENT_NAME];
    napp_strlcpy(name, e->name, sizeof(name));          // (The list may go: fetchFolder.)
    draw();
    if (!join(store, sizeof(store), cwd, name, '\\'))
        return;
    cancelled = false;
    const char *why = run(store);
    char        text[120];
    snprintf(text, sizeof(text), "%.40s: %s", name, why);
    napp->log(text);
    int s = sel, t = top;
    load(NULL);
    if (s < n)
        sel = s, top = t;
    if (listed)
        snprintf(msg, sizeof(msg), "%s", why);
}

static void up(void)
{
    char  was[NAPP_PATH_LEN];
    char *s = strrchr(cwd, '\\');
    napp_strlcpy(was, s != NULL ? s + 1 : cwd, sizeof(was));
    *(s != NULL ? s : cwd) = 0;
    load(was);
}

NAPP_MAIN
{
    napp_init(api);
    key_joy(true);
    con_init(0);
    con_clear();
    if (!NAPP_HAS(napp, netPos))
        return 1;                                       // Older firmware: it is not its own.
    napp->netClear(NULL);
    ent   = napp_alloc(sizeof(t_NappDirEnt) * NF_MAX);
    buf   = napp_alloc(NF_SDBUF);
    plugs = napp_alloc(NF_PLUGINS * NAPP_ENT_NAME);
    uint32_t size;
    bool     dir;
    card = napp->sdSize(napp->startDir != NULL && napp->startDir[0] != 0 ? napp->startDir : "/", &size, &dir);
    n = 0;
    msg[0] = 0;
    t_Pos *pos = (t_Pos *)napp->netPos;
    int    s = 0, t = 0;
    if (pos->magic == NF_MAGIC)                         // Back from what it ran.
    {
        napp_strlcpy(cwd, pos->path, sizeof(cwd));
        s = pos->sel;
        t = pos->top;
    }
    draw();
    load(NULL);
    if (s < n)
        sel = s, top = t;
    const char *err = napp_boot_err();
    if (listed && err[0] != 0)
        snprintf(msg, sizeof(msg), "%s", err);
    for (;;)
    {
        draw();
        int           k = key_wait();
        t_NappDirEnt *e = &ent[sel];
        bool          back = sel == 0;
        msg[0] = 0;
        if (k == K_UP && sel > 0)
            sel--;
        else if (k == K_DOWN && sel + 1 < n)
            sel++;
        else if (k == K_LEFT || k == K_BACK)
            sel = sel > NF_ROWS ? sel - NF_ROWS : 0;
        else if (k == K_RIGHT || k == K_FWD)
            sel = sel + NF_ROWS < n ? sel + NF_ROWS : n - 1;
        else if (k == 'l' || k == 'L')
        {
            plugsRead = false;
            load(NULL);
        }
        else if (k == K_ESC || k == K_NO || k == K_BS || ((k == K_ENTER || k == K_YES) && back))
        {
            if (cwd[0] == 0)
                break;
            up();
        }
        else if ((k == K_ENTER || k == K_YES) && e->isDir)
        {
            char to[NAPP_PATH_LEN];
            if (join(to, sizeof(to), cwd, e->name, '\\'))
            {
                napp_strlcpy(cwd, to, sizeof(cwd));
                load(NULL);
            }
        }
        else if (k == K_ENTER || k == K_YES)
        {
            static const char *const two[] = { "Run", "Download to the SD card", "Cancel" }, *const one[] = { "Run", "Cancel" };
            int c = choose(e->name, card ? two : one, card ? 3 : 2);
            if (c == 0)
                start(e);
            else if (c == 1 && card)
                download(e);
        }
        else if ((k == 'r' || k == 'R') && !e->isDir)
            start(e);
        else if ((k == 'd' || k == 'D') && !back)
            download(e);
    }
    keep();
    ((t_Pos *)napp->netPos)->magic = 0;                 // Left: from the top the next time.
    return 0;
}
