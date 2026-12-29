// napp_lobby.inl - FujiNet for an emulator's plugin, all of it: napp_net.inl, napp_tnfs.inl (files from TNFS servers),
// napp_fuji.inl (the devices programs use), and here the online games: a list of FujiNet's lobby's games for this
// computer, and of a game's tables. The chosen table's address is kept as the app key that the game reads (as FujiNet's
// own lobby program does), the game is had from its server, and the emulator starts it.
//
// Before including it:
//   TN_TITLE, TN_SERVERS, TN_WANT(name)    napp_tnfs.inl's.
//   LB_PLATFORM      this computer's name at the lobby ("nes"). With LB_KINDS it is an expression: the plugin is several.
//   FN_EOL           napp_fuji.inl's, and its options.
//   LB_MAX           the biggest file.
//   LB_ALLOC(n)      optional: where its memory is from (napp_alloc()).
//   LB_FILE()        optional: where the menu's file goes, or NULL; what runs is there too, so a program has no LB_MOUNT.
//   LB_CHECK(name, d, n)   NULL if the emulator can start it, else why not.
// Then: lbMenu(), the menu's line (true: something was chosen, and its menu should close); lbGo: lbData (lbSize bytes, named
// lbName) is to be started now: lbTake() says it was. lbExit(): a program's "back to the lobby": open the menu. lbReady(): the memory for it all, had when it is first wanted.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NN_TLS
#define NN_ROOTS            "fujiroots.h"
#define NN_ESC              lbEsc
#include "napp_net.inl"
static bool lbEsc(void)                                 // The network's calls: the keys are the game's.
{
    napp->idle();
    return false;
}
#define TN_LOBBY            "Online games (FujiNet's lobby)"
#define TN_LOBBY_DO         lbGames
#include "napp_tnfs.inl"

static bool lbMount(const char *server, const char *path);
#define FN_MOUNT(s, p)      lbMount(s, p)
#ifndef FN_RX
#define FN_RX               0x8000                      // What a console's programs ask for is small.
#endif
#define FN_LOBBY_HOST       NULL                        // A program that wants the lobby back: this one is in the menu.
#define FN_LOBBY_PATH       "lobby."
#ifndef FN_RAWKEY
#define FN_RAWKEY           2
#endif
#include "napp_fuji.inl"

#ifndef LB_ALLOC
#define LB_ALLOC(n)         napp_alloc(n)
#endif
#pragma GCC push_options
#pragma GCC optimize ("Os")
#define LB_ITEMS    400                                 // Tables, of all the games.
#define LB_WORK     (TN_WORK > LB_ITEMS * sizeof(const uint8_t *) ? TN_WORK : LB_ITEMS * sizeof(const uint8_t *))

static uint8_t *lbWork, *lbFile[2];                     // The files: what runs, and what is had next.
static uint8_t  lbAt;
static uint8_t *lbData;
static uint32_t lbSize;
static char     lbName[TN_PATH] NN_BIG;
static bool     lbAsked;                                // A program wants the lobby: the menu is opened (lbExit()).
static bool     lbHave, lbGo;                           // lbHave: mounted by a program, to be started when it says so.
static char     lbUser[12];

static bool lbReady(void)
{
    if (lbWork != NULL)
        return true;
#ifdef LB_FILE
    uint8_t *w = LB_ALLOC(LB_WORK + FN_WORK), *f = w + LB_WORK;
    if (w == NULL)
        return false;
#else
    uint8_t *w = LB_ALLOC(LB_WORK), *f = w != NULL ? LB_ALLOC(FN_WORK) : NULL, *a = f != NULL ? LB_ALLOC(LB_MAX) : NULL;
    if (a == NULL)
        return false;
    lbFile[0] = a;                                      // The other one when the first is what runs.
#endif
    fnInit(f);
    lbWork = w;
    return true;
}

static uint8_t *lbTo(void)                              // Where the next file goes: not where the one that runs is.
{
#ifndef LB_FILE
    if (lbFile[lbAt] == NULL)
        lbFile[lbAt] = LB_ALLOC(LB_MAX);
#endif
    return lbFile[lbAt];
}

static void lbTake(bool copied)                         // It has been started, from where it is, or a copy of it.
{
    lbGo = lbHave = false;
    if (!copied)
        lbAt ^= 1;
    fnReset();
}

static bool lbExit(void)
{
    bool a = lbAsked;
    lbAsked = false;
    return a;
}

static void lbQuiet(uint32_t had, uint32_t size) { (void)had; (void)size; }

static void lbSockets(void)                             // All of them are napp_tnfs.inl's now.
{
    for (int i = 0; i < FN_ALL; i++)
        if (fnU[i].up)
            fnShut(&fnU[i]);
    fnDrop();
}

#ifdef NABU_HOST
static void lbKeep(const char *name, const uint8_t *d, uint32_t n)      // The tests': what came, to look at.
{
    const char *dir = getenv("FNKEEP");
    char        t[400];
    if (dir == NULL)
        return;
    snprintf(t, sizeof(t), "%s/%s-%s", dir, LB_PLATFORM, name);
    FILE *f = fopen(t, "wb");
    if (f != NULL)
        fwrite(d, 1, n, f), fclose(f);
}
#else
#define lbKeep(name, d, n)
#endif

static bool lbMount(const char *server, const char *path)
{
    uint32_t size = 0xFFFFFFFFu;
    char     whole[TN_PATH];
    lbHave = false;
    if (path != NULL)                                   // FujiNet's lobby program: this one is in the menu.
    {
        const char *slash = strrchr(path, '/');
        if (strncasecmp(slash != NULL ? slash + 1 : path, "lobby.", 6) == 0)
            return lbAsked = true;
    }
    if (server == NULL)
        return true;
    uint8_t *to = lbTo();
    snprintf(whole, sizeof(whole), "%s%s", path[0] == '/' ? "" : "/", path);
    const char *why = to == NULL ? "Not enough memory" : tnConnect(server);
    if (why == NULL)
        why = tnHave(whole, to, LB_MAX, &size, lbQuiet);
    tnClose();
    const char *name = strrchr(whole, '/') + 1;
    if (why == NULL)
        why = LB_CHECK(name, to, size);
    if (why != NULL)
    {
        fnLog(why, path);
        return false;
    }
    napp_strlcpy(lbName, name, sizeof(lbName));
    lbData = to;
    lbSize = size;
    lbHave = true;
    return true;
}

// ---------------------------------------------------------------------------
// The lobby
// ---------------------------------------------------------------------------
#define LB_UNIT     0x78                                // N8: hardly a program's.

static int lbAsk(uint8_t cmd, uint8_t a1, uint8_t a2, uint32_t n)       // A command, to its end. 0: stopped.
{
#ifdef FN_PETSCII
    fnAscii = true;
#endif
    int r = fnStart(LB_UNIT, cmd, a1, a2, n);
#ifdef FN_PETSCII
    fnAscii = false;
#endif
    while (r == FN_PENDING)
    {
        int k = key_get();
        if (k == K_ESC || k == K_NO || k == K_LEFT)
        {
            fnDrop();
            fnC.tx = false;
            return 0;
        }
        r = fnPoll();
    }
    return r;
}

static bool lbText(const uint8_t *item, const uint8_t *e, const char *what, char *out, size_t size)
{
    const uint8_t *p = fnJFind(item, e, what), *q;
    size_t         n = 0;
    out[0] = 0;
    if (p == NULL || *p != '"' || (q = fnJStr(p, e)) == NULL)
        return false;
    for (p++, q--; p < q && n + 1 < size;)
    {
        uint32_t c = fnJChar(&p, q);
        out[n++] = c < 128 ? (char)c : '?';
    }
    out[n] = 0;
    return p >= q;                                      // All of it.
}

static int lbNumber(const uint8_t *item, const uint8_t *e, const char *what)
{
    const uint8_t *p = fnJFind(item, e, what);
    int            v = 0;
    while (p != NULL && p < e && *p >= '0' && *p <= '9' && v < 100000)
        v = v * 10 + *p++ - '0';
    return v;
}

static void lbKeyPath(char *t, size_t size, int key)
{
    snprintf(t, size, "FujiNet/000101%02x.key", (unsigned)(key & 255));
}

static bool lbNamed(bool again)                         // The player's name: the lobby's app key 0, shared by all the computers.
{
    char path[40];
    lbKeyPath(path, sizeof(path), 0);
    int n = napp->sdRead(path, 0, lbUser, 8);
    lbUser[n > 0 ? n : 0] = 0;
    if (n >= 2 && !again)
        return true;
    char name[9];
    if (!tnType(name, sizeof(name), "Your name for the games", "2 to 8 letters: the others see it", "") || strlen(name) < 2)
        return false;
    strcpy(lbUser, name);
    napp->sdWrite(path, name, (uint32_t)strlen(name));
    return true;
}

static void lbWait(const char *what)
{
    con_clear();
    tnHead(TN_LOBBY);
    tnFoot(what, " Left, Esc: stop");
    con_show();
}

// A list's page: rows by row(i, left, right). The one chosen, or -1.
static int lbList(const char *head, const char *keys, int n, int *sel, void (*row)(int i, char *left, char *right))
{
    con_clear();
    for (;;)
    {
        int  top = *sel / TN_ROWS * TN_ROWS;
        char left[84], right[24];
        tnHead(head);
        for (int i = 0; i < TN_ROWS; i++)
        {
            if (top + i >= n)
            {
                con_text(0, 3 + i, con_cols(), "");
                continue;
            }
            left[0] = right[0] = 0;
            row(top + i, left, right);
            tnRow(3 + i, left, right, top + i == *sel);
        }
        tnFoot("", keys);
        con_show();
        int k = key_wait();
        if (k == K_ESC || k == K_NO || k == K_LEFT)
            return -1;
        if (k == K_ENTER || k == K_YES)
            return *sel;
        tnMove(k, sel, n);
    }
}

static const uint8_t **lbItem, *lbEnd;                  // The tables, in the answer.
static int             lbItems, lbGameN, lbTableN;
static short           lbFirst[64] NN_BIG, lbTable[LB_ITEMS] NN_BIG;  // A game's first table; the tables of the one chosen.

static bool lbSame(int a, int b)
{
    char x[40], y[40];
    lbText(lbItem[a], lbEnd, "/g", x, sizeof(x));
    lbText(lbItem[b], lbEnd, "/g", y, sizeof(y));
    return strcmp(x, y) == 0;
}

static void lbGameRow(int i, char *left, char *right)
{
    if (i == lbGameN)
    {
        snprintf(left, 84, "Your name: %s", lbUser);
        return;
    }
    int now = 0;
    for (int k = 0; k < lbItems; k++)
        if (lbSame(k, lbFirst[i]))
            now += lbNumber(lbItem[k], lbEnd, "/p");
    lbText(lbItem[lbFirst[i]], lbEnd, "/g", left, 40);
    if (now > 0)
        snprintf(right, 24, "%d playing", now);
}

static void lbTableRow(int i, char *left, char *right)
{
    const uint8_t *it = lbItem[lbTable[i]];
    lbText(it, lbEnd, "/s", left, 60);
    snprintf(right, 24, "%d/%d", lbNumber(it, lbEnd, "/p"), lbNumber(it, lbEnd, "/m"));
}

static bool lbGames(uint8_t *to, uint32_t max, uint32_t *size, char *name, size_t nameLen, const char **said)
{
#ifdef LB_KINDS                                         // LB_PLATFORM is an expression.
    char url[80];
    snprintf(url, sizeof(url), "N:https://lobby.fujinet.online/view?platform=%s", LB_PLATFORM);
#else
    static const char url[] = "N:https://lobby.fujinet.online/view?platform=" LB_PLATFORM;
#endif
    t_FnUnit *u = &fnU[LB_UNIT - 0x71];
    int       game = 0;
    if (!lbNamed(false))
        return false;
    lbWait("Asking the lobby ...");
    memcpy(fnInBuf, url, sizeof(url));
    int r = lbAsk('O', 4, 0, sizeof(url));
    if (r == FN_OK)
        r = lbAsk('S', 0, 0, 0);
    if (r != FN_OK || u->code != 200 || u->rxN == 0)
    {
        *said = r == 0 ? "Stopped" : nnIp == 0 ? "No WiFi" : u->code == 404 ? "No games are online now" : "The lobby does not answer";
        fnShut(u);
        return false;
    }
    // The answer stays in the unit while the lists are shown.
    lbItem  = (const uint8_t **)lbWork;
    lbItems = lbGameN = 0;
    lbEnd   = u->rx + u->rxN;
    const uint8_t *p = fnJWs(u->rx, lbEnd);
    if (p < lbEnd && *p == '[' && fnJPast(p, lbEnd, 0) != NULL)
        for (p = fnJWs(p + 1, lbEnd); *p == '{' && lbItems < LB_ITEMS; p = fnJWs(p + 1, lbEnd))
        {
            if (lbNumber(p, lbEnd, "/o") != 0)          // Online.
                lbItem[lbItems++] = p;
            p = fnJWs(fnJPast(p, lbEnd, 0), lbEnd);
            if (*p != ',')
                break;
        }
    for (int i = 0; i < lbItems && lbGameN < 64; i++)
    {
        int k = 0;
        while (k < lbGameN && !lbSame(i, lbFirst[k]))
            k++;
        if (k == lbGameN)
            lbFirst[lbGameN++] = (short)i;
    }
    if (lbItems == 0)
    {
        *said = "No games are online now";
        fnShut(u);
        return false;
    }
    for (;;)
    {
        game = lbList("Choose a game", " Enter, button: its tables   Left: back", lbGameN + 1, &game, lbGameRow);
        if (game < 0)
            break;
        if (game == lbGameN)
        {
            lbNamed(true);
            continue;
        }
        char title[40], path[40], server[80], client[TN_PATH + 80];
        int  table = 0;
        lbTableN = 0;
        for (int i = 0; i < lbItems; i++)
            if (lbSame(i, lbFirst[game]))
                lbTable[lbTableN++] = (short)i;
        lbText(lbItem[lbFirst[game]], lbEnd, "/g", title, sizeof(title));
        table = lbList(title, " Enter, button: play   Left: back", lbTableN, &table, lbTableRow);
        if (table < 0)
            continue;
        const uint8_t *it = lbItem[lbTable[table]];
        int            key = lbNumber(it, lbEnd, "/t");
        if (!lbText(it, lbEnd, "/u", server, 65) || !lbText(it, lbEnd, "/c", client, sizeof(client)) || !fnStarts(client, "tnfs://"))
        {
            *said = "This one cannot be had from here";
            break;
        }
        fnShut(u);
        lbSockets();
        lbKeyPath(path, sizeof(path), key);
        napp->sdWrite(path, server, (uint32_t)strlen(server));
        char *host = client + 7, *file = strchr(host, '/');
        lbWait("Connecting ...");
        con_text(1, 4, con_cols() - 1, title);
        con_show();
        if (file == NULL)
            break;
        *file = 0;
        *said = tnConnect(host);
        *file = '/';
        *size = 0xFFFFFFFFu;
        if (*said == NULL)
            *said = tnHave(file, to, max, size, tnShow);
        tnClose();
        if (*said != NULL)
            return false;
        napp_strlcpy(name, strrchr(file, '/') + 1, nameLen);
        return true;
    }
    fnShut(u);
    return false;
}

static bool lbMenu(void)
{
    uint32_t size = 0;
    char     name[TN_PATH];
#ifdef LB_FILE
    uint8_t *to = lbReady() ? LB_FILE() : NULL;
#else
    uint8_t *to = lbReady() ? lbTo() : NULL;
#endif
    if (to == NULL)
    {
        napp_say(TN_TITLE, "Not enough memory", "");
        return false;
    }
    if (!tnBrowse(lbWork, to, LB_MAX, &size, name, sizeof(name)))
        return false;
    lbKeep(name, to, size);
    const char *why = LB_CHECK(name, to, size);
    if (why != NULL)
    {
        napp_say(TN_TITLE, why, name);                  // What runs goes on.
        return false;
    }
    napp_strlcpy(lbName, name, sizeof(lbName));
    lbData = to;
    lbSize = size;
    lbHave = false;
    lbGo   = true;
    return true;
}

static const char *lbBrowse(void)   { return "Browse"; }        // The menu's line.
static void lbBrowseDo(int d)
{
    (void)d;
    if (lbMenu())
        napp_help_close();
}
#define LB_SETTING          { "Online games", lbBrowse, lbBrowseDo }
#pragma GCC pop_options
