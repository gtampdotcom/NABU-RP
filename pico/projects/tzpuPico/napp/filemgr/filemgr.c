// filemgr.c - SD card <-> network adapter store file manager, a native RP2350 program for the NABU picoZ80.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
//
// Two panels: the SD card, and the store of the network adapter on the HCCA (RetroNET, DJ Sures' NABU Internet
// Adapter). Files and folders (with all in them) are copied either way, one or all those marked with SPACE. In the
// store, files and folders can also be deleted, renamed and made; the SD card can only be written to (the firmware
// has no delete there), and a folder there is made by a file going into it: empty ones are not copied to it.
#include "napp.h"

#define MAX_ENT     1000
#define LIST_TOP    2
#define LIST_ROWS   19
#define MSG_ROW     22
#define HELP_ROW    23
#define CHUNK       1024                    // A RetroNET read or append.
#define SDBUF       (32 * 1024)             // What goes to the card at once.
#define POOL        (24 * 1024)             // The names of the folders being copied, all the way down.
#define DEPTH       12                      // Folders in folders that are copied.

enum { P_SD = 0, P_STORE = 1 };

typedef struct
{
    char          path[NAPP_PATH_LEN];
    t_NappDirEnt *ent;
    uint8_t      *mark;                     // Marked with SPACE, by entry.
    int           marked;
    int           count;                    // With ".." first when not at the top.
    int           sel, top;
    bool          ok;
    const char   *err;
} t_Panel;

static t_Panel  pan[2];
static int      cur;                        // The panel with the cursor.
static char     msg[100];
static uint8_t *buf;

// ---------------------------------------------------------------------------
// Paths.
// ---------------------------------------------------------------------------
static char sepOf(int p)
{
    return p == P_SD ? '/' : '\\';
}

static bool join(char *out, int p, const char *dir, const char *name)
{
    size_t a = strlen(dir), b = strlen(name);
    if (a + b + 2 > NAPP_PATH_LEN || (p == P_STORE && a + b + 1 > 255))
        return false;
    memcpy(out, dir, a);
    if (a > 0)
        out[a++] = sepOf(p);
    memcpy(out + a, name, b + 1);
    return true;
}

static void parent(int p, char *path)
{
    char *s = strrchr(path, sepOf(p));
    if (s != NULL)
        *s = 0;
    else
        path[0] = 0;
}

static const char *lastName(int p, const char *path)
{
    const char *s = strrchr(path, sepOf(p));
    return s != NULL ? s + 1 : path;
}

// ---------------------------------------------------------------------------
// Listing.
// ---------------------------------------------------------------------------
static void load(int p, const char *keep)
{
    t_Panel *P = &pan[p];
    int      at = 0;
    P->err = NULL;
    if (P->path[0] != 0)
    {
        strcpy(P->ent[0].name, "..");
        P->ent[0].isDir = 1;
        P->ent[0].size  = 0;
        at = 1;
    }
    int n = 0;
    if (p == P_SD)
    {
        n = napp_dir(P->path, &P->ent[at], MAX_ENT - at);
        if (n < 0)
        {
            P->err = "Cannot read the folder";
            n = 0;
        }
    }
    else
    {
        uint16_t count = 0;
        rn_init();
        if (!rn_list(P->path, "*", 3, &count))
        {
            P->err = "No answer from the adapter";
            count  = 0;
        }
        for (uint16_t i = 0; i < count && n < MAX_ENT - at; i++)
        {
            if (!rn_item(i, &P->ent[at + n]))
            {
                P->err = "The adapter stopped answering";
                break;
            }
            if (P->ent[at + n].name[0] != 0 && strcmp(P->ent[at + n].name, ".") != 0 && strcmp(P->ent[at + n].name, "..") != 0)
                n++;
        }
        napp_sort(&P->ent[at], n);
    }
    P->ok    = P->err == NULL;
    P->count = at + n;
    memset(P->mark, 0, MAX_ENT);
    P->marked = 0;
    P->sel   = P->top = 0;
    if (keep != NULL)
    {
        for (int i = 0; i < P->count; i++)
        {
            if (strcasecmp(P->ent[i].name, keep) == 0)
            {
                P->sel = i;
                break;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Drawing.
// ---------------------------------------------------------------------------
static void sizeText(char *out, const t_NappDirEnt *e)
{
    if (e->isDir)
        strcpy(out, "<DIR>");
    else if (e->size < 100000)
        snprintf(out, 8, "%u", (unsigned)e->size);
    else if (e->size < 10000u * 1024)
        snprintf(out, 8, "%uK", (unsigned)((e->size + 1023) / 1024));
    else
        snprintf(out, 8, "%uM", (unsigned)((e->size + 1048575) / 1048576));
}

static void drawPanel(int p, int x, int w)
{
    t_Panel *P = &pan[p];
    char     head[128];
    snprintf(head, sizeof(head), "%s:%c%s", p == P_SD ? "SD" : "STORE", sepOf(p), P->path);
    con_inverse(p == cur);
    con_text(x, 1, w, head);
    con_inverse(0);

    if (P->sel < P->top)
        P->top = P->sel;
    if (P->sel >= P->top + LIST_ROWS)
        P->top = P->sel - LIST_ROWS + 1;
    for (int r = 0; r < LIST_ROWS; r++)
    {
        int i = P->top + r;
        if (i >= P->count)
        {
            con_fill(x, LIST_TOP + r, w, ' ');
            if (r == 0 && P->err != NULL)
                con_text(x, LIST_TOP, w, P->err);
            else if (r == 0 && P->count == 0)
                con_text(x, LIST_TOP, w, "(empty)");
            continue;
        }
        const t_NappDirEnt *e = &P->ent[i];
        char size[8];
        sizeText(size, e);
        int nameW = w - 7;
        con_inverse(p == cur && i == P->sel);
        con_text(x, LIST_TOP + r, 1, P->mark[i] ? "*" : " ");
        con_text(x + 1, LIST_TOP + r, nameW - 1, e->name);
        con_text(x + nameW, LIST_TOP + r, 7, "");
        con_at(x + w - (int)strlen(size), LIST_TOP + r);
        con_puts(size);
        con_inverse(0);
    }
}

static void draw(void)
{
    int W = con_cols();
    con_text(0, 0, W, W == 80 ? "NABU-RP File Manager - SD card and network adapter store" : "NABU-RP File Manager");
    if (W == 80)
    {
        drawPanel(P_SD, 0, 39);
        drawPanel(P_STORE, 41, 39);
        for (int y = 1; y < LIST_TOP + LIST_ROWS; y++)
            con_text(40, y, 1, "|");
    }
    else
        drawPanel(cur, 0, 40);
    con_text(0, MSG_ROW, W, msg);
    con_text(0, HELP_ROW, W, W == 80 ? "TAB RETURN ESC  SPACE=mark *=all C=copy D=del N=ren M=mkdir R=refresh Q=quit"
                                     : "TAB SPC=mark C=copy D=del N=ren M=dir Q");
    con_show();
}

static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    draw();
}

// Y or N on the message line.
static bool ask(const char *q)
{
    say("%s (Y/N)", q);
    for (;;)
    {
        int k = key_wait();
        if (k == 'y' || k == 'Y' || k == K_YES)
            return true;
        if (k == 'n' || k == 'N' || k == K_NO || k == K_ESC)
            return false;
    }
}

// A line typed on the message line. false: ESC.
static bool input(const char *prompt, char *out, size_t size)
{
    size_t n = strlen(out);
    for (;;)
    {
        say("%s %s_", prompt, out);
        int k = key_wait();
        if (k == K_ENTER)
            return n > 0;
        if (k == K_ESC)
            return false;
        if ((k == K_BS || k == K_DEL || k == K_LEFT) && n > 0)
            out[--n] = 0;
        else if (k >= 32 && k < 127 && n + 1 < size && k != '/' && k != '\\' && k != ':' && k != '*' && k != '?')
        {
            out[n++] = (char)k;
            out[n]   = 0;
        }
    }
}

// ---------------------------------------------------------------------------
// Copying.
// ---------------------------------------------------------------------------
static void progress(const char *name, uint32_t done, uint32_t size)
{
    char line[100];
    snprintf(line, sizeof(line), "Copying %s  %u/%u", name, (unsigned)done, (unsigned)size);
    con_text(0, MSG_ROW, con_cols(), line);
    con_show();
}

static const char *sdToStore(const char *src, const char *dst, uint32_t size, const char *name)
{
    uint8_t h;
    rn_init();
    rn_delete(dst);
    if (!rn_open(dst, true, &h))
        return "Cannot make the file in the store";
    const char *err = NULL;
    for (uint32_t at = 0; at < size && err == NULL;)
    {
        uint32_t n = size - at < SDBUF ? size - at : SDBUF;
        int got = napp->sdRead(src, at, buf, n);
        if (got != (int)n)
        {
            err = "Cannot read the SD card";
            break;
        }
        for (uint32_t i = 0; i < n; i += CHUNK)
        {
            uint16_t c = (uint16_t)(n - i < CHUNK ? n - i : CHUNK);
            if (!rn_append(h, buf + i, c))
            {
                err = "The adapter stopped answering";
                break;
            }
            progress(name, at + i + c, size);
        }
        at += n;
    }
    int32_t now = -1;
    if (err == NULL && (!rn_handle_size(h, &now) || now != (int32_t)size))
        err = "The store's copy has the wrong size";
    rn_close(h);
    return err;
}

static const char *storeToSd(const char *src, const char *dst, const char *name)
{
    uint8_t h;
    int32_t size = -1;
    rn_init();
    if (!rn_open(src, false, &h))
        return "Cannot open the file in the store";
    if (!rn_handle_size(h, &size) || size < 0)
    {
        rn_close(h);
        return "Cannot read the file's size";
    }
    const char *err = NULL;
    uint32_t    at = 0, fill = 0;
    bool        made = false;
    while (err == NULL && (at < (uint32_t)size || !made))
    {
        uint16_t got = 0;
        uint32_t want = (uint32_t)size - at;
        if (want > CHUNK)
            want = CHUNK;
        if (want > 0 && !rn_read(h, at, buf + fill, (uint16_t)want, &got))
            err = "The adapter stopped answering";
        else if (want > 0 && got == 0)
            err = "The store's file ended early";
        at   += got;
        fill += got;
        if (err == NULL && (fill + CHUNK > SDBUF || at >= (uint32_t)size))
        {
            uint32_t start = at - fill;
            bool ok = made ? napp->sdWriteAt(dst, start, buf, fill) : napp->sdWrite(dst, buf, fill);
            if (!ok)
                err = "Cannot write to the SD card";
            made = true;
            fill = 0;
        }
        progress(name, at, (uint32_t)size);
    }
    rn_close(h);
    if (err == NULL)
    {
        uint32_t now = 0;
        bool     dir = false;
        if (!napp->sdSize(dst, &now, &dir) || now != (uint32_t)size)
            err = "The SD card's copy has the wrong size";
    }
    return err;
}

// ---------------------------------------------------------------------------
// Copying many: the marked entries, folders with all in them.
// ---------------------------------------------------------------------------
static char          jSrc[NAPP_PATH_LEN], jDst[NAPP_PATH_LEN];    // Where the copy is, both sides.
static int           jFrom, jTo;
static bool          jReplace, jCancel;
static int           jFiles, jDirs, jSkipped;
static uint32_t      jBytes;
static const char   *jErr;
static char          jErrName[NAPP_ENT_NAME];
static uint8_t      *pool;                  // A folder's entries: isDir, size (4), name and its 0.
static uint32_t      poolLen, poolTop;
static t_NappDirEnt *scratch;               // Where a folder is listed first: the other panel's, read again after.

// name at the end of path. Its old length, or -1: too long.
static int push(char *path, int side, const char *name)
{
    int    n = (int)strlen(path);
    size_t m = strlen(name);
    if ((size_t)n + m + 2 > NAPP_PATH_LEN || (side == P_STORE && (size_t)n + m + 1 > 255))
        return -1;
    if (n > 0)
        path[n] = sepOf(side), path[n + 1] = 0;
    strcat(path, name);
    return n;
}

static bool exists(int side, const char *path)
{
    if (side == P_SD)
    {
        uint32_t size;
        bool     dir;
        return napp->sdSize(path, &size, &dir);
    }
    int32_t size = -1;
    return rn_size(path, &size) && size >= 0;
}

static void fail(const char *name, const char *err)
{
    jErr = err;
    napp_strlcpy(jErrName, name, sizeof(jErrName));
}

static void copyFile(const char *name, uint32_t size)
{
    if (!jReplace && exists(jTo, jDst))
    {
        jSkipped++;
        return;
    }
    const char *err = jFrom == P_SD ? sdToStore(jSrc, jDst, size, name) : storeToSd(jSrc, jDst, name);
    if (err != NULL)
    {
        fail(name, err);
        return;
    }
    jFiles++;
    jBytes += size;
}

// The folder jDst, in the store. On the card it comes with its first file.
static void makeDir(const char *name)
{
    jDirs++;
    if (jTo == P_SD)
        return;
    bool yes = false;
    if (rn_dir_exists(jDst, &yes) && yes)
        return;
    rn_mkdir(jDst);
    if (!rn_dir_exists(jDst, &yes) || !yes)
        fail(name, "Cannot make the folder in the store");
}

// What is in the folder jSrc, onto the pool. How many, or -1.
static int listDir(void)
{
    int n;
    if (jFrom == P_SD)
    {
        n = napp_dir(jSrc, scratch, MAX_ENT);
        if (n < 0)
            return -1;
    }
    else
    {
        uint16_t count = 0;
        rn_init();
        if (!rn_list(jSrc, "*", 3, &count))
            return -1;
        n = 0;
        for (uint16_t i = 0; i < count && n < MAX_ENT; i++)
        {
            if (!rn_item(i, &scratch[n]))
                return -1;
            if (scratch[n].name[0] != 0 && strcmp(scratch[n].name, ".") != 0 && strcmp(scratch[n].name, "..") != 0)
                n++;
        }
    }
    int kept = 0;
    for (int i = 0; i < n; i++)
    {
        uint32_t len = (uint32_t)strlen(scratch[i].name) + 1;
        if (poolTop + 5 + len > poolLen)
            return -2;
        uint8_t *q = pool + poolTop;
        q[0] = scratch[i].isDir;
        memcpy(q + 1, &scratch[i].size, 4);
        memcpy(q + 5, scratch[i].name, len);
        poolTop += 5 + len;
        kept++;
    }
    return kept;
}

static void copyOne(const char *name, bool isDir, uint32_t size, int depth);

static void copyTree(const char *name, int depth)
{
    if (depth >= DEPTH)
    {
        fail(name, "Folders too deep");
        return;
    }
    uint32_t start = poolTop;
    int      n = listDir();
    if (n < 0)
    {
        poolTop = start;
        fail(name, n == -2 ? "Too many files in the folders" : "Cannot read the folder");
        return;
    }
    uint32_t at = start;
    for (int i = 0; i < n && jErr == NULL && !jCancel; i++)
    {
        uint8_t    *q = pool + at;
        uint32_t    size;
        const char *nm = (const char *)q + 5;
        memcpy(&size, q + 1, 4);
        at += 5 + (uint32_t)strlen(nm) + 1;
        copyOne(nm, q[0] != 0, size, depth + 1);
    }
    poolTop = start;
}

static void copyOne(const char *name, bool isDir, uint32_t size, int depth)
{
    if (key_get() == K_ESC)
    {
        jCancel = true;
        return;
    }
    int a = push(jSrc, jFrom, name), b = push(jDst, jTo, name);
    if (a < 0 || b < 0)
        fail(name, "The path is too long");
    else if (isDir)
    {
        makeDir(name);
        if (jErr == NULL)
            copyTree(name, depth);
    }
    else
        copyFile(name, size);
    if (a >= 0)
        jSrc[a] = 0;
    if (b >= 0)
        jDst[b] = 0;
}

static void copy(void)
{
    t_Panel *P  = &pan[cur];
    int      to = cur ^ 1;
    if (P->count == 0 || (P->marked == 0 && strcmp(P->ent[P->sel].name, "..") == 0))
        return;
    if (!pan[to].ok)
    {
        say("The other side cannot be read: R to try again");
        return;
    }
    if (P->marked == 0)
        P->mark[P->sel] = 1;

    // Those that are there already: replace them, or skip them. A folder that is there is copied into.
    int there = 0, which = -1, items = 0, last = -1;
    for (int i = 0; i < P->count; i++)
    {
        if (!P->mark[i])
            continue;
        items++;
        last = i;
        for (int j = 0; j < pan[to].count; j++)
        {
            if (strcasecmp(pan[to].ent[j].name, P->ent[i].name) == 0)
            {
                there++;
                which = i;
                break;
            }
        }
    }
    jReplace = true;
    if (there > 0)
    {
        if (there == 1)
            say("%s is there already: R replace, S skip what is there, ESC stop", P->ent[which].name);
        else
            say("%d of them are there already: R replace, S skip what is there, ESC stop", there);
        for (;;)
        {
            int k = key_wait();
            if (k == 'r' || k == 'R' || k == 'y' || k == 'Y' || k == K_YES)
                break;
            if (k == 's' || k == 'S' || k == 'n' || k == 'N' || k == K_NO)
            {
                jReplace = false;
                break;
            }
            if (k == K_ESC)
            {
                if (P->marked == 0)
                    P->mark[P->sel] = 0;
                say("");
                return;
            }
        }
    }

    jFrom = cur;
    jTo   = to;
    jCancel = false;
    jErr  = NULL;
    jFiles = jDirs = jSkipped = 0;
    jBytes = 0;
    poolTop = 0;
    scratch = pan[to].ent;                  // Read again below.
    char lastName_[NAPP_ENT_NAME];
    napp_strlcpy(lastName_, P->ent[last].name, sizeof(lastName_));
    uint32_t t0 = napp->millis();
    for (int i = 0; i < P->count && jErr == NULL && !jCancel; i++)
    {
        if (!P->mark[i])
            continue;
        napp_strlcpy(jSrc, P->path, sizeof(jSrc));
        napp_strlcpy(jDst, pan[to].path, sizeof(jDst));
        copyOne(P->ent[i].name, P->ent[i].isDir != 0, P->ent[i].size, 0);
        if (jErr == NULL && !jCancel)
            P->mark[i] = 0;                 // Done: what is still marked is what is left.
    }
    uint32_t ms = napp->millis() - t0;
    P->marked = 0;
    for (int i = 0; i < P->count; i++)
        P->marked += P->mark[i];
    load(to, lastName_);

    // Short enough for 40 columns.
    if (jErr != NULL)
        say("%s: %s (%d copied)", jErrName, jErr, jFiles);
    else if (jCancel)
        say("Stopped: %d copied, %d skipped", jFiles, jSkipped);
    else if (items == 1 && jDirs == 0 && jFiles == 1)
        say("Copied %s, %u bytes in %u.%u s", lastName_, (unsigned)jBytes, (unsigned)(ms / 1000), (unsigned)(ms % 1000 / 100));
    else if (jSkipped > 0)
        say("Copied %d, skipped %d, %u bytes", jFiles, jSkipped, (unsigned)jBytes);
    else
        say("Copied %d files, %u bytes in %u.%u s", jFiles, (unsigned)jBytes, (unsigned)(ms / 1000), (unsigned)(ms % 1000 / 100));
}

static void toggle(void)
{
    t_Panel *P = &pan[cur];
    if (P->count == 0)
        return;
    if (strcmp(P->ent[P->sel].name, "..") != 0)
    {
        P->mark[P->sel] ^= 1;
        P->marked += P->mark[P->sel] ? 1 : -1;
    }
    if (P->sel + 1 < P->count)
        P->sel++;
    msg[0] = 0;
    if (P->marked > 0)
        snprintf(msg, sizeof(msg), "%d marked: C copies them", P->marked);
}

static void markAll(void)
{
    t_Panel *P = &pan[cur];
    bool     on = P->marked == 0;
    P->marked = 0;
    for (int i = 0; i < P->count; i++)
    {
        P->mark[i] = on && strcmp(P->ent[i].name, "..") != 0;
        P->marked += P->mark[i];
    }
    msg[0] = 0;
    if (P->marked > 0)
        snprintf(msg, sizeof(msg), "%d marked: C copies them", P->marked);
}

// ---------------------------------------------------------------------------
// The store's own.
// ---------------------------------------------------------------------------
static void doDelete(void)
{
    t_Panel            *P = &pan[cur];
    const t_NappDirEnt *e = &P->ent[P->sel];
    char                path[NAPP_PATH_LEN], q[100];
    if (P->count == 0 || strcmp(e->name, "..") == 0)
        return;
    if (cur == P_SD)
    {
        say("Files on the SD card cannot be deleted from here");
        return;
    }
    if (!join(path, cur, P->path, e->name))
        return;
    snprintf(q, sizeof(q), "Delete %s%s?", e->name, e->isDir ? " and all in it" : "");
    if (!ask(q))
    {
        say("");
        return;
    }
    bool ok = e->isDir ? rn_rmdir(path) : rn_delete(path);
    int  sel = P->sel;
    load(cur, NULL);
    P->sel = sel < P->count ? sel : P->count - 1;
    if (P->sel < 0)
        P->sel = 0;
    say(ok ? "Deleted" : "The adapter did not answer");
}

static void doMkdir(void)
{
    char name[64] = "", path[NAPP_PATH_LEN];
    if (cur == P_SD)
    {
        say("Folders on the SD card are made by copying into them");
        return;
    }
    if (!input("New folder:", name, sizeof(name)) || !join(path, cur, pan[cur].path, name))
    {
        say("");
        return;
    }
    bool ok = rn_mkdir(path);
    load(cur, name);
    say(ok ? "Made %s" : "Could not make %s", name);
}

static void doRename(void)
{
    t_Panel            *P = &pan[cur];
    const t_NappDirEnt *e = &P->ent[P->sel];
    char                name[64], from[NAPP_PATH_LEN], to[NAPP_PATH_LEN];
    if (P->count == 0 || strcmp(e->name, "..") == 0)
        return;
    if (cur == P_SD)
    {
        say("Files on the SD card cannot be renamed from here");
        return;
    }
    if (e->isDir)
    {
        say("Folders cannot be renamed");
        return;
    }
    napp_strlcpy(name, e->name, sizeof(name));
    if (!input("New name:", name, sizeof(name)) || !join(from, cur, P->path, e->name) || !join(to, cur, P->path, name))
    {
        say("");
        return;
    }
    bool ok = rn_move(from, to);
    load(cur, name);
    say(ok ? "Renamed to %s" : "Could not rename to %s", name);
}

// ---------------------------------------------------------------------------
// Going about.
// ---------------------------------------------------------------------------
static void enter(void)
{
    t_Panel            *P = &pan[cur];
    const t_NappDirEnt *e = &P->ent[P->sel];
    if (P->count == 0)
        return;
    if (strcmp(e->name, "..") == 0)
    {
        char was[NAPP_ENT_NAME];
        napp_strlcpy(was, lastName(cur, P->path), sizeof(was));
        parent(cur, P->path);
        say("Reading...");
        load(cur, was);
    }
    else if (e->isDir)
    {
        char path[NAPP_PATH_LEN];
        if (!join(path, cur, P->path, e->name))
        {
            say("The path is too long");
            return;
        }
        strcpy(P->path, path);
        say("Reading...");
        load(cur, NULL);
    }
    else
        return;
    say("");
}

static void up(void)
{
    t_Panel *P = &pan[cur];
    if (P->path[0] == 0)
        return;
    P->sel = 0;                             // "..".
    enter();
}

NAPP_MAIN
{
    napp_init(api);
    key_joy(true);                          // Joystick 1 as the arrows, its button as RETURN.
    con_init(0);
    buf        = napp_alloc(SDBUF);
    pan[0].ent = napp_alloc(sizeof(t_NappDirEnt) * MAX_ENT);
    pan[1].ent = napp_alloc(sizeof(t_NappDirEnt) * MAX_ENT);
    pan[0].mark = napp_alloc(MAX_ENT);
    pan[1].mark = napp_alloc(MAX_ENT);
    poolLen     = POOL;
    pool        = napp_alloc(poolLen);
    if (pool == NULL)
        pool = napp_alloc(poolLen = POOL / 4);
    if (buf == NULL || pan[0].ent == NULL || pan[1].ent == NULL || pan[0].mark == NULL || pan[1].mark == NULL || pool == NULL)
    {
        con_text(0, 0, con_cols(), "Not enough memory");
        con_show();
        key_wait();
        return 1;
    }
    napp_strlcpy(pan[P_SD].path, api->startDir, sizeof(pan[P_SD].path));
    pan[P_STORE].path[0] = 0;

    say("Reading the SD card...");
    load(P_SD, NULL);
    say("Asking the network adapter...");
    load(P_STORE, NULL);
    say(pan[P_STORE].ok ? "" : "No network adapter answered: the SD card only. R to try again");

    for (;;)
    {
        t_Panel *P = &pan[cur];
        int      k = key_wait();
        switch (k)
        {
            case K_UP:
                if (P->sel > 0)
                    P->sel--;
                break;
            case K_DOWN:
                if (P->sel + 1 < P->count)
                    P->sel++;
                break;
            case K_LEFT:
            case K_BACK:
                P->sel = P->sel > LIST_ROWS ? P->sel - LIST_ROWS : 0;
                break;
            case K_RIGHT:
            case K_FWD:
                P->sel = P->sel + LIST_ROWS < P->count ? P->sel + LIST_ROWS : (P->count > 0 ? P->count - 1 : 0);
                break;
            case K_TAB:
                cur ^= 1;
                msg[0] = 0;
                break;
            case K_ENTER:
            case K_YES:
                enter();
                break;
            case K_ESC:
            case K_BS:
            case K_DEL:
                up();
                break;
            case 'c':
            case 'C':
                copy();
                break;
            case ' ':
                toggle();
                break;
            case '*':
                markAll();
                break;
            case 'd':
            case 'D':
                doDelete();
                break;
            case 'n':
            case 'N':
                doRename();
                break;
            case 'm':
            case 'M':
                doMkdir();
                break;
            case 'r':
            case 'R':
                say("Reading...");
                load(cur, NULL);
                say(pan[cur].err != NULL ? pan[cur].err : "");
                break;
            case 'q':
            case 'Q':
                return 0;
            default:
                break;
        }
        draw();
    }
}
