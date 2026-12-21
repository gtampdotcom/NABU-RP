// update.c - Plugin Update: the plugins of a store against those on the card (<menu folder>/plugins/): which are new, which are updated (another build: the header's CRC
// differs; the manifest's version= says which is newer). All of them, or the ones marked, come to the card. A file
// is checked whole (it is a .nap, its CRC-32 is right) before it replaces the card's.
// The screensavers (the store's screensavers folder, <menu folder>/screensavers/) are a list of their own, shown by an
// action: .nap files or programs (.nabu, .mx2, ...), which have no version: new, changed or current.
// All of it is on the screen, for a joystick with one button: the actions first, then the plugins.
//   Up/Down  move (from one end to the other too)        RETURN or the button  do the action, or mark or unmark the plugin
// The keys for the same: A get all new and updated   G get the marked   SPACE mark   R check again   ESC leave (button 2 too)
// The store: a PC's server.py over WiFi if one answers, else the website (HTTPS; site.py makes it), else the network
// adapter's (RetroNET, its "plugins" folder).
//   V the screensavers, or the plugins again
//   S the next of the three   P the PC's address (kept; AUTO: found by itself)   Left or ESC stops what comes over WiFi
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp.h"
#define NN_TLS
#include "../napp_net.inl"

#define UP_MAX      128                     // Plugins listed.
#define UP_ACT      2                       // The actions' first row.
#define UP_TOP      11                      // The list's first row,
#define UP_ROWS     10                      // and how many.
#define UP_CHUNK    1024                    // A RetroNET read.
#define UP_PORT     5818                    // server.py's.
#define WEB_HOST    "gtampdotcom.github.io"
#define WEB_PATH    "/NABU-RP/"
#define UP_TRIES    3                       // A file over WiFi.

enum { ACT_ALL, ACT_MARKED, ACT_KIND, ACT_AGAIN, ACT_SOURCE, ACT_PC, ACT_LEAVE, ACTS };
enum { ST_NEW, ST_UPDATE, ST_CHANGED, ST_CURRENT, ST_OLDER, ST_FIRMWARE, ST_BAD };
static const char *const stName[] = { "new", "update", "changed", "current", "older", "firmware", "not a nap" };

typedef struct
{
    char        name[NAPP_ENT_NAME];        // The file's ("doom.nap").
    uint32_t    size;                       // In the store.
    char        title[NAPP_NAME_LEN];       // Its header's.
    char        have[12], ver[12];          // version= on the card ("" none, "-" not there) and in the store.
    uint8_t     st;                         // ST_x.
    bool        mark;
    bool        raw;                        // A screensaver that is no .nap:
    uint32_t    crc;                        // its CRC-32, whole (0 not known: the adapter's).
} t_Plug;

// What the list is of: the plugins or the screensavers, the folder's name in the store and on the card.
enum { KIND_PLUGINS, KIND_SAVERS };
static int               kind;
static const char *const folder[] = { "plugins", "screensavers" };
static const char *const what[]   = { "plugin", "screensaver" };

static t_Plug  *plug;
static int      n, top;
static int      sel;                        // An ACT_x, or ACTS + a plugin.
static uint8_t *buf;                        // Where a file comes, whole.
static uint32_t bufLen;
static char     local[200], msg[120];
static uint32_t pcIp;
static uint16_t pcPort;
enum { SRC_PC, SRC_WEB, SRC_HCCA, SRCS, SRC_ANY = SRCS };
static int      source = SRC_ANY;           // Which to ask,
static int      from;                       // and whose the list is (or who was asked last).

// ---------------------------------------------------------------------------
// A .nap's header and manifest.
// ---------------------------------------------------------------------------
static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// What the first 512 bytes say: false if they are not a .nap's. ver: its version= ("" none).
static bool napInfo(const uint8_t *h, int len, char *ver, char *title, uint16_t *abi, uint32_t *crc)
{
    ver[0] = 0;
    if (len < (int)sizeof(t_NappHeader) || le32(h) != NAPP_MAGIC)
        return false;
    uint16_t hdr = (uint16_t)(h[6] | h[7] << 8);
    if (abi != NULL)
        *abi = (uint16_t)(h[4] | h[5] << 8);
    if (crc != NULL)
        *crc = le32(h + 28);
    if (title != NULL)
    {
        memcpy(title, h + 32, NAPP_NAME_LEN);
        title[NAPP_NAME_LEN - 1] = 0;
    }
    int end = hdr < len ? hdr : len;
    for (int i = (int)sizeof(t_NappHeader); i < end && h[i] != 0; )
    {
        int e = i;
        while (e < end && h[e] != 0 && h[e] != '\n')
            e++;
        if (e - i > 8 && memcmp(h + i, "version=", 8) == 0)
        {
            int k = e - i - 8 < 11 ? e - i - 8 : 11;
            memcpy(ver, h + i + 8, (size_t)k);
            ver[k] = 0;
        }
        i = e + 1;
    }
    return true;
}

// "0.10" against "0.9": by each number in turn.
static int verCmp(const char *a, const char *b)
{
    while (*a != 0 || *b != 0)
    {
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y)
            return x < y ? -1 : 1;
        while (*a != 0 && !isdigit((unsigned char)*a))
            a++;
        while (*b != 0 && !isdigit((unsigned char)*b))
            b++;
    }
    return 0;
}

// The CRC-32 so far (c, 0 at the start) and these bytes.
static uint32_t crcMore(uint32_t c, const uint8_t *p, uint32_t len)
{
    static uint32_t table[256];
    if (table[1] == 0)
        for (uint32_t i = 0; i < 256; i++)
        {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    c = ~c;
    while (len-- > 0)
        c = table[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return ~c;
}

static uint32_t crc32(const uint8_t *p, uint32_t len)
{
    return crcMore(0, p, len);
}

// ---------------------------------------------------------------------------
// The two sides.
// ---------------------------------------------------------------------------
static void storePath(char *out, size_t size, const char *name)
{
    snprintf(out, size, "%s\\%s", folder[kind], name);
}

static void cardPath(char *out, size_t size, const char *name)
{
    snprintf(out, size, "%s%s/%s", local, folder[kind], name);
}

// The store's first len bytes of a file (its size too): false if the adapter did not give them.
static bool storeHead(const char *name, uint8_t *out, uint16_t len, uint16_t *got)
{
    char    path[160];
    uint8_t h;
    storePath(path, sizeof(path), name);
    *got = 0;
    if (!rn_open(path, false, &h))
        return false;
    bool ok = rn_read(h, 0, out, len, got);
    rn_close(h);
    return ok;
}

// Where p stands now: the card's copy against the store's (p->ver, its API version and CRC).
static void against(t_Plug *p, uint16_t abi, uint32_t crc)
{
    uint8_t  mine[512];
    char     path[300];
    uint32_t myCrc = 0;
    cardPath(path, sizeof(path), p->name);
    int got = napp->sdRead(path, 0, mine, sizeof(mine));
    strcpy(p->have, "-");
    bool there = got > 0 && napInfo(mine, got, p->have, NULL, NULL, &myCrc);
    if (got > 0 && !there)
        strcpy(p->have, "?");
    if (abi > napp->abi)
        p->st = ST_FIRMWARE;                // It would not run on this firmware.
    else if (!there)
        p->st = got > 0 ? ST_UPDATE : ST_NEW;
    else if (myCrc == crc)
        p->st = ST_CURRENT;
    else
    {
        int c = verCmp(p->ver, p->have);
        p->st = c > 0 ? ST_UPDATE : c < 0 ? ST_OLDER : ST_CHANGED;
    }
}

// The same from the store's header (512 bytes in h).
static void status(t_Plug *p, const uint8_t *h, int len)
{
    uint16_t abi;
    uint32_t crc;
    if (napInfo(h, len, p->ver, p->title, &abi, &crc))
        against(p, abi, crc);
    else
        p->st = ST_BAD;
}

// The same for a screensaver that is no .nap: by its size, then every byte (the store's CRC-32, or the file itself over
// the HCCA, where it is not known).
static void againstRaw(t_Plug *p)
{
    static uint8_t part[UP_CHUNK];
    char           path[300];
    uint32_t       size = 0, mine = 0, crc = p->crc;
    bool           dir = false;
    cardPath(path, sizeof(path), p->name);
    p->st = ST_NEW;
    if (!napp->sdSize(path, &size, &dir) || dir)
        return;
    p->st = ST_CHANGED;
    if (size != p->size)
        return;
    for (uint32_t at = 0; at < size; )
    {
        int got = napp->sdRead(path, at, part, size - at < UP_CHUNK ? size - at : UP_CHUNK);
        if (got <= 0)
            return;
        mine = crcMore(mine, part, (uint32_t)got);
        at += (uint32_t)got;
    }
    if (from == SRC_HCCA)
    {
        uint8_t h;
        crc = 0;
        storePath(path, sizeof(path), p->name);
        if (!rn_open(path, false, &h))
            return;
        for (uint32_t at = 0; at < size; )
        {
            uint16_t got = 0;
            if (!rn_read(h, at, part, (uint16_t)(size - at < UP_CHUNK ? size - at : UP_CHUNK), &got) || got == 0)
                break;
            crc = crcMore(crc, part, got);
            at += got;
        }
        rn_close(h);
    }
    if (mine == crc)
        p->st = ST_CURRENT;
}

static int byName(const void *a, const void *b)
{
    return strcasecmp(((const t_Plug *)a)->name, ((const t_Plug *)b)->name);
}

static void draw(void);

static void note(const char *s)
{
    con_text(0, 22, con_cols(), s);
    con_show();
}

static bool isExt(const char *name, const char *ext)
{
    const char *dot = strrchr(name, '.');
    return dot != NULL && strcasecmp(dot, ext) == 0;
}

// A name from the network goes into a path on the card: letters, digits, _ - . and it ends in .nap. A screensaver's has
// spaces and a few more too, and it ends in what the menu starts.
static bool goodName(const char *s)
{
    static const char *const saver[] = { ".nap", ".nabu", ".pak", ".mx1", ".mx2", ".rom" };
    size_t l = strlen(s);
    bool   ok = false;
    for (unsigned i = 0; i < (kind == KIND_SAVERS ? sizeof(saver) / sizeof(saver[0]) : 1); i++)
        ok |= isExt(s, saver[i]);
    if (!ok || l >= NAPP_ENT_NAME || s[0] == '.' || s[0] == ' ')
        return false;
    for (; *s != 0; s++)
        if (!isalnum((unsigned char)*s) && strchr(kind == KIND_SAVERS ? "_-. ()'!,+" : "_-.", *s) == NULL)
            return false;
    return true;
}

// A file of the PC's or the website's, whole, into buf: what the link spoils is had again.
static const char *netFile(const char *name, uint32_t *size, void (*step)(uint32_t at, uint32_t size))
{
    char        path[64 + 3 * NAPP_ENT_NAME];
    const char *err = NULL;
    bool        web = from == SRC_WEB;
    snprintf(path, sizeof(path), "%s%s/", web ? WEB_PATH : "/", folder[kind]);
    for (char *o = path + strlen(path); *name != 0; o += strlen(o), name++)     // (A space and such as %20.)
        snprintf(o, 4, isalnum((unsigned char)*name) || strchr("_-.", *name) != NULL ? "%c" : "%%%02X", (unsigned char)*name);
    for (int i = 0; i < UP_TRIES; i++)
    {
        err = nnGet(web, web ? WEB_HOST : nnText(pcIp), pcIp, pcPort, path, buf, bufLen - 1, size, step);
        if (err == NULL || (strcmp(err, "the link failed") != 0 && strcmp(err, "cut short") != 0 && strcmp(err, "no answer") != 0))
            break;
    }
    return err;
}

// The index of the PC (server.py) or the website, each line against the card: NULL, or why not.
static const char *scanNet(void)
{
    uint32_t    size = 0;
    const char *err = NULL;
    note(from == SRC_WEB ? "Asking the website ..." : "Looking for a PC on the WiFi ...");
    if (!nnReady())
        return "not joined to a WiFi network";
    if (from == SRC_WEB)
    {
        pcPort = 443;
        if ((pcIp = nnLookup(WEB_HOST)) == 0)
            return "no internet";
    }
    else
    {
        pcPort = UP_PORT;
        pcIp   = (uint32_t)napp_cfg_get("pc", 0);
        if (pcIp == 0 && !nnFind(UP_PORT, "NABU-STORE?", "NABU-STORE! ", &pcIp, &pcPort))
            return "no server answered";
    }
    if ((err = netFile("index.txt", &size, NULL)) != NULL)
        return err;
    buf[size] = 0;
    for (char *p = (char *)buf; *p != 0 && n < UP_MAX; )
    {
        char *f[6] = { p, "", "", "", "", "" }, *end = strchr(p, '\n');
        if (end != NULL)
            *end++ = 0;
        else
            end = p + strlen(p);
        for (int i = 1; i < 6 && (p = strchr(p, '\t')) != NULL; i++)
        {
            *p++ = 0;
            f[i] = p;
        }
        p = end;
        if (!goodName(f[0]))
            continue;
        t_Plug *q = &plug[n++];
        memset(q, 0, sizeof(*q));
        napp_strlcpy(q->name, f[0], sizeof(q->name));
        napp_strlcpy(q->ver, f[4], sizeof(q->ver));
        napp_strlcpy(q->title, f[5], sizeof(q->title));
        q->size = (uint32_t)strtoul(f[1], NULL, 10);
        q->crc  = (uint32_t)strtoul(f[3], NULL, 16);
        q->raw  = !isExt(q->name, ".nap");
        if (q->raw)
            againstRaw(q);
        else
            against(q, (uint16_t)strtoul(f[2], NULL, 10), q->crc);
    }
    return NULL;
}

// The adapter's list, and each file's header.
static bool scanHcca(void)
{
    uint16_t files = 0;
    note("Asking the adapter ...");
    rn_init();
    if (!rn_list(folder[kind], kind == KIND_SAVERS ? "*" : "*.nap", 1, &files))
        return false;
    for (int i = 0; i < files && n < UP_MAX; i++)
    {
        t_NappDirEnt e;
        if (!rn_item((uint16_t)i, &e) || e.isDir)
            continue;
        if (kind == KIND_SAVERS ? !goodName(e.name) : !isExt(e.name, ".nap"))
            continue;
        memset(&plug[n], 0, sizeof(plug[n]));
        napp_strlcpy(plug[n].name, e.name, sizeof(plug[n].name));
        plug[n].size = e.size;
        plug[n].raw  = !isExt(e.name, ".nap");
        n++;
    }
    for (int i = 0; i < n; i++)
    {
        uint8_t  h[512];
        uint16_t got = 0;
        snprintf(msg, sizeof(msg), "Checking %d of %d: %s", i + 1, n, plug[i].name);
        note(msg);
        if (plug[i].raw)
            againstRaw(&plug[i]);
        else if (!storeHead(plug[i].name, h, sizeof(h), &got))
            plug[i].st = ST_BAD;
        else
            status(&plug[i], h, got);
    }
    return true;
}

static const char *const srcName[SRCS] = { "PC", "Website", "HCCA" };
static const char *srcText(void)
{
    static char t[48];
    if (from == SRC_HCCA)
        snprintf(t, sizeof(t), "HCCA, the adapter's %s\\", folder[kind]);
    else
        snprintf(t, sizeof(t), "%s%s", from == SRC_PC ? "WiFi, " : "", from == SRC_PC ? nnText(pcIp) : WEB_HOST);
    return t;
}

// The store's plugins or screensavers, each against the card's.
static void scan(void)
{
    uint32_t t0 = napp->millis();
    n = sel = top = 0;
    bool got = false;
    for (int s = 0; s < SRCS && !got; s++)
    {
        char line[120];
        if (source != SRC_ANY && source != s)
            continue;
        from = s;
        const char *err = s == SRC_HCCA ? (scanHcca() ? NULL : kind == KIND_SAVERS ? "no answer or no folder" : "no answer") : scanNet();
        got = err == NULL;
        if (got)
            break;
        snprintf(msg, sizeof(msg), "%s: %s", srcName[s], err);
        snprintf(line, sizeof(line), "PluginUpdate: %s", msg);
        napp->log(line);
    }
    if (!got)
    {
        if (source == SRC_ANY)
            snprintf(msg, sizeof(msg), kind == KIND_SAVERS ? "No store with screensavers answered." : "No PC, website or adapter answered.");
        return;
    }
    qsort(plug, (size_t)n, sizeof(plug[0]), byName);
    int nw = 0, up = 0;
    for (int i = 0; i < n; i++)
    {
        nw += plug[i].st == ST_NEW;
        up += plug[i].st == ST_UPDATE || plug[i].st == ST_CHANGED;
    }
    if (n == 0)
        snprintf(msg, sizeof(msg), "No %ss in the store's folder.", what[kind]);
    else
        snprintf(msg, sizeof(msg), "%d in the store: %d new, %d updated.", n, nw, up);
    char line[160];
    snprintf(line, sizeof(line), "PluginUpdate: %s: %s %u ms", srcText(), msg, (unsigned)(napp->millis() - t0));
    napp->log(line);
}

static const char *getting;
static void progress(uint32_t at, uint32_t size)
{
    char line[80];
    snprintf(line, sizeof(line), "Getting %s  %u%%%s", getting, (unsigned)(at * 100ull / (size != 0 ? size : 1)), from != SRC_HCCA ? "   Left: stop" : "");
    note(line);
}

// The whole file into buf, from the adapter.
static const char *fromHcca(t_Plug *p, uint32_t *out)
{
    char     path[300];
    uint8_t  h;
    int32_t  size = -1;
    storePath(path, sizeof(path), p->name);
    rn_init();
    if (!rn_open(path, false, &h))
        return "cannot open it";
    if (!rn_handle_size(h, &size) || size < (p->raw ? 1 : (int32_t)sizeof(t_NappHeader)))
    {
        rn_close(h);
        return "no size";
    }
    if ((uint32_t)size > bufLen)
    {
        rn_close(h);
        return "too big";
    }
    const char *err = NULL;
    uint32_t    at = 0;
    while (err == NULL && at < (uint32_t)size)
    {
        uint16_t got  = 0;
        uint32_t want = (uint32_t)size - at;
        if (want > UP_CHUNK)
            want = UP_CHUNK;
        if (!rn_read(h, at, buf + at, (uint16_t)want, &got))
            err = "no answer";
        else if (got == 0)
            err = "cut short";
        at += got;
        if ((at & 0x7FFF) < UP_CHUNK || at == (uint32_t)size)
            progress(at, (uint32_t)size);
    }
    rn_close(h);
    *out = at;
    return err;
}

// One from the store to the card: whole in memory, checked, then written. NULL, or what went wrong.
static const char *fetch(t_Plug *p)
{
    uint32_t    size = 0, t0 = napp->millis();
    char        path[300], line[120];
    getting = p->name;
    progress(0, 1);
    const char *err = from == SRC_HCCA ? fromHcca(p, &size) : netFile(p->name, &size, progress);
    if (err != NULL)
        return err;
    uint32_t t1 = napp->millis();
    char     ver[12];
    uint16_t abi;
    uint32_t crc;
    if (p->raw)
    {
        if (size != p->size || (from != SRC_HCCA && crc32(buf, size) != p->crc))
            return "bad CRC";
    }
    else
    {
        if (!napInfo(buf, (int)size, ver, NULL, &abi, &crc))
            return "not a .nap";
        uint16_t hdr = (uint16_t)(buf[6] | buf[7] << 8);
        if (hdr > (uint32_t)size || (crc != 0 && crc32(buf + hdr, (uint32_t)size - hdr) != crc))
            return "bad CRC";
    }
    snprintf(line, sizeof(line), "Writing %s", p->name);
    note(line);
    cardPath(path, sizeof(path), p->name);
    if (!napp->sdWrite(path, buf, (uint32_t)size))
        return "card write failed";
    uint32_t now = 0;
    bool     dir = false;
    if (!napp->sdSize(path, &now, &dir) || now != (uint32_t)size)
        return "card copy short";
    if (p->raw)
        p->st = ST_CURRENT;
    else
        status(p, buf, size < 512 ? (int)size : 512);
    snprintf(line, sizeof(line), "PluginUpdate: %s: %uK came in %u ms, written in %u", p->name, (unsigned)(size / 1024), (unsigned)(t1 - t0), (unsigned)(napp->millis() - t1));
    napp->log(line);
    return NULL;
}

static int count(bool all)
{
    int c = 0;
    for (int i = 0; i < n; i++)
        c += all ? (plug[i].st == ST_NEW || plug[i].st == ST_UPDATE || plug[i].st == ST_CHANGED) : plug[i].mark;
    return c;
}

// The new and updated ones, or the marked: what came, in msg.
static void get(bool all)
{
    int want = count(all), ok = 0;
    if (want == 0)
    {
        snprintf(msg, sizeof(msg), all ? "Nothing new or updated." : "Nothing marked.");
        return;
    }
    const char *err = NULL, *bad = NULL;
    for (int i = 0; i < n; i++)
    {
        t_Plug *p = &plug[i];
        bool    go = all ? (p->st == ST_NEW || p->st == ST_UPDATE || p->st == ST_CHANGED) : p->mark;
        if (!go)
            continue;
        if (p->st == ST_FIRMWARE || p->st == ST_BAD)
        {
            err = p->st == ST_FIRMWARE ? "newer firmware" : "not a .nap";
            bad = p->name;
            continue;
        }
        const char *e = fetch(p);
        char        line[200];
        snprintf(line, sizeof(line), "PluginUpdate: %s: %s", p->name, e != NULL ? e : "");
        if (e != NULL)
            napp->log(line);
        if (e != NULL)
        {
            err = e;
            bad = p->name;
            if (strcmp(e, "stopped") == 0)
                break;
        }
        else
        {
            p->mark = false;
            ok++;
        }
        draw();
    }
    if (err != NULL)
        snprintf(msg, sizeof(msg), "Got %d of %d. %.12s: %.20s", ok, want, bad, err);
    else
        snprintf(msg, sizeof(msg), "Got %d %s%s.", ok, what[kind], ok == 1 ? "" : "s");
    napp->log(msg);
}

// ---------------------------------------------------------------------------
// The screen.
// ---------------------------------------------------------------------------
static void draw(void)
{
    static const char *const act[ACTS] = { "Get all new and updated", "Get the marked", NULL, "Check again", NULL, "The PC's address", "Back to the menu" };
    static const char *const next[SRCS] = { "Use the website", "Use the HCCA", "Use a PC on the WiFi" };
    static const uint8_t stCol[] = { CON_GREEN, CON_BLUE, CON_TITLE, CON_GREY, CON_MAGENTA, CON_RED, CON_RED };
    int  w = con_cols(), col = con_colour(CON_TITLE);      // As the boot menu: the title yellow, the bar cyan.
    char line[120];
    con_inverse(!col);
    con_text(0, 0, w, " Plugin Update");
    con_inverse(0);
    con_colour(CON_GREY);
    snprintf(line, sizeof(line), "From: %s", n == 0 ? "" : srcText());
    con_text(0, 1, w, line);
    for (int i = 0; i < ACTS; i++)
    {
        snprintf(line, sizeof(line), "  %s", i == ACT_SOURCE ? next[from] : i == ACT_KIND ? (kind == KIND_SAVERS ? "Show the plugins" : "Show the screensavers") : act[i]);
        if (i <= ACT_MARKED)
            snprintf(line + strlen(line), sizeof(line) - strlen(line), " (%d)", count(i == ACT_ALL));
        con_colour(i == sel ? CON_SELECT : CON_NORMAL);
        con_inverse(i == sel);
        con_text(0, UP_ACT + i, w, line);
        con_inverse(0);
    }
    con_colour(CON_TITLE);
    con_text(0, UP_TOP - 2, w, "");
    con_text(0, UP_TOP - 1, w, kind == KIND_SAVERS ? "   Screensaver" : "   Plugin       Card   Store  ");
    int at = sel >= ACTS ? sel - ACTS : 0;
    if (at < top)
        top = at;
    if (at >= top + UP_ROWS)
        top = at - UP_ROWS + 1;
    for (int r = 0; r < UP_ROWS; r++)
    {
        int i = top + r;
        line[0] = 0;
        if (i < n)
        {
            const t_Plug *p = &plug[i];
            char nm[27];
            snprintf(nm, sizeof(nm), kind == KIND_SAVERS ? "%.26s" : "%.12s", p->name);
            char *dot = strrchr(nm, '.');
            if (dot != NULL && (p->raw ? strlen(p->name) < sizeof(nm) : strcasecmp(dot, ".nap") == 0))
                *dot = 0;
            if (kind == KIND_SAVERS)
                snprintf(line, sizeof(line), "%c%c %-26s %s", i + ACTS == sel ? '>' : ' ', p->mark ? '*' : ' ', nm, stName[p->st]);
            else
                snprintf(line, sizeof(line), "%c%c %-12s %-6.6s %-6.6s %s", i + ACTS == sel ? '>' : ' ', p->mark ? '*' : ' ', nm,
                         p->have[0] != 0 ? p->have : "?", p->ver[0] != 0 ? p->ver : "?", stName[p->st]);
        }
        con_colour(i + ACTS == sel && i < n ? CON_SELECT : i < n ? stCol[plug[i].st] : CON_NORMAL);
        con_inverse(i + ACTS == sel && i < n);
        con_text(0, UP_TOP + r, w, line);
        con_inverse(0);
    }
    con_colour(CON_NORMAL);
    con_text(0, 21, w, "");
    con_text(0, 22, w, msg);
    con_colour(CON_GREY);
    con_text(0, 23, w, sel >= ACTS ? "RETURN or button: mark  Left: to the top" : "Arrows, joystick: choose  RETURN, button");
    con_show();
}

NAPP_MAIN
{
    napp_init(api);
    key_menu(true);                                         // Joystick 1; button 2, where there is one, is ESC.
    con_init(0);
    con_clear();
    const char *sd = napp->startDir != NULL ? napp->startDir : "";
    snprintf(local, sizeof(local), "%s%s", sd, sd[0] != 0 ? "/" : "");
    plug   = napp_alloc(sizeof(t_Plug) * UP_MAX);
    bufLen = (uint32_t)napp_left() & ~7u;
    buf    = napp_alloc(bufLen);
    msg[0] = 0;
    draw();
    scan();
    draw();
    for (;;)
    {
        int k = key_wait(), last = ACTS + n - 1, act = -1;
        msg[0] = 0;
        if (k == K_UP)
            sel = sel > 0 ? sel - 1 : last;
        else if (k == K_DOWN)
            sel = sel < last ? sel + 1 : 0;
        else if (k == K_LEFT || k == K_BACK)
            sel = sel >= ACTS + UP_ROWS ? sel - UP_ROWS : 0;
        else if (k == K_RIGHT || k == K_FWD)
            sel = sel < ACTS && n > 0 ? ACTS : sel + UP_ROWS < last ? sel + UP_ROWS : last;
        else if ((k == ' ' || k == K_ENTER || k == K_YES) && sel >= ACTS)
        {
            plug[sel - ACTS].mark = !plug[sel - ACTS].mark;
            if (sel < last)
                sel++;
        }
        else if (k == K_ENTER || k == K_YES)
            act = sel;
        else if (k == 'a' || k == 'A')
            act = ACT_ALL;
        else if (k == 'g' || k == 'G')
            act = ACT_MARKED;
        else if (k == 'r' || k == 'R')
            act = ACT_AGAIN;
        else if (k == 'v' || k == 'V')
            act = ACT_KIND;
        else if (k == 's' || k == 'S')
            act = ACT_SOURCE;
        else if (k == 'p' || k == 'P')
            act = ACT_PC;
        else if (k == K_ESC || k == K_NO)
            act = ACT_LEAVE;
        if (act == ACT_LEAVE)
            break;
        if (act == ACT_ALL || act == ACT_MARKED)
            get(act == ACT_ALL);
        else if (act == ACT_KIND)
        {
            kind = !kind;
            scan();
            sel = ACT_KIND;
        }
        else if (act == ACT_AGAIN)
            scan();
        else if (act == ACT_SOURCE)
        {
            source = (from + 1) % SRCS;
            scan();
        }
        else if (act == ACT_PC)
        {
            uint32_t ip = (uint32_t)napp_cfg_get("pc", 0);
            if (nnIp == 0)
                nnReady();
            if (nnAsk(22, &ip))
            {
                napp_cfg_set("pc", (int)ip);
                source = SRC_PC;
                scan();
            }
        }
        draw();
    }
    return 0;
}
