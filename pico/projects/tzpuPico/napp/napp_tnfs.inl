// napp_tnfs.inl - files from TNFS servers (FujiNet's: UDP, or TCP if that is not answered, port 16384) for an emulator's plugin: a screen to choose a
// server, a folder and a file, and the file had whole. The protocol lets a connection ask for only one block of 512
// bytes at a time, and a server far away takes a quarter of a second for each: so a file comes over eight connections at
// once, a piece each. Before including it: napp_net.inl, and
//   TN_TITLE         the screens' title.
//   TN_SERVERS       the servers offered at first: "name[:port][/folder]", ... , NULL.
//   TN_WANT(name)    whether it is a file to show.
//   TN_LOBBY_DO(to, max, size, name, len, said)          optional, with TN_LOBBY: the lobby is a list of ours (napp_lobby.inl).
//   TN_LOBBY_HOST, TN_LOBBY_PATH, TN_LOBBY (a name)     optional: a file offered before the servers (FujiNet's lobby).
// tnBrowse() is the whole of it; tnHave() a file without the screens.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC push_options
#pragma GCC optimize ("Os")

#define TN_PORT     16384
#define TN_BLOCK    512
#define TN_LINKS    8                       // Connections for a file; the first is the folders' too.
#define TN_SOCK     2                       // The ESP32's sockets: this one and the next, half of the connections each
                                            // (it keeps six datagrams of a socket's until they are asked for).
#define TN_PATH     256
#define TN_MAX      2000                    // A folder's entries.
#define TN_NAMES    0x18000                 // And the bytes of their names.
#define TN_SRV      15
#define TN_SRVLEN   72
#define TN_WORK     (TN_NAMES + TN_MAX * sizeof(t_TnEnt))

enum { TN_MOUNT = 0x00, TN_UMOUNT = 0x01, TN_OPENDIR = 0x10, TN_READDIR = 0x11, TN_CLOSEDIR = 0x12, TN_OPENDIRX = 0x17,
       TN_READDIRX = 0x18, TN_READ = 0x21, TN_STAT = 0x24, TN_SEEK = 0x25, TN_OPEN = 0x29 };
#define TN_AGAIN    0x0B                    // "Ask again in so many ms."
#define TN_EOF      0x21

typedef struct
{
    uint32_t name;                          // In tnNames.
    uint32_t size;                          // 0xFFFFFFFF: not known.
    uint8_t  dir;                           // 2: perhaps (a server that does not say).
} t_TnEnt;

typedef struct                              // A connection.
{
    uint16_t id;
    uint8_t  seq, step, fd, tries;
    uint32_t sent, again;                   // When; how long until it is asked again.
    int      piece;                         // tnFetch's.
    uint32_t at, end;
} t_TnLink;

static t_TnLink  tnLink[TN_LINKS];
static uint32_t  tnIp;
static uint16_t  tnPort;
static bool      tnUp;                      // tnLink[0] is connected.
static char      tnHost[TN_SRVLEN];
static char      tnPath[TN_PATH] NN_BIG;             // In PSRAM: not 0 at first (tnConnect() sets it).
static char      tnServers[TN_SRV][TN_SRVLEN] NN_BIG;
static int       tnCount, tnKey;            // tnKey: pressed while an answer was waited for.
static char     *tnNames;
static uint32_t  tnNamesLen;
static t_TnEnt  *tnEnt;
static int       tnEnts;
static bool      tnDirOpen, tnOld, tnFull;  // tnOld: a server without the longer folder calls.
static uint8_t   tnDirH;
static char      tnWhy[64];
static bool      tnTcp;                     // By TCP: a socket is one connection of the server's, so there are two.
static uint8_t   tnIn[2][1100];             // What came by them, tnInN bytes.
static uint32_t  tnInN[2];
static uint32_t  tnSlow;                    // The longest an answer took here, ms (the first time it was asked for).

static uint32_t tnLe(const uint8_t *p, int n)
{
    uint32_t v = 0;
    while (n-- > 0)
        v = v << 8 | p[n];
    return v;
}

static int tnPut(uint8_t *p, uint32_t v, int n)
{
    for (int i = 0; i < n; i++, v >>= 8)
        p[i] = (uint8_t)v;
    return n;
}

static uint8_t tnSockOf(int i)
{
    return (uint8_t)(TN_SOCK + (tnTcp ? i : i >= TN_LINKS / 2));
}

static void tnSend(int i, uint8_t cmd, const void *d, uint32_t n)
{
    uint8_t out[TN_PATH + 24];
    if (n > sizeof(out) - 4)
        return;
    tnPut(out, tnLink[i].id, 2);
    out[2] = tnLink[i].seq;
    out[3] = cmd;
    memcpy(out + 4, d, n);
    if (tnTcp)
        nnSend(tnSockOf(i), out, n + 4, NULL);
    else
        nnSendTo(tnSockOf(i), tnIp, tnPort, out, n + 4, NULL);
    tnLink[i].sent = napp->millis();
}

// One datagram of the server's on socket s, into nnBuf: its length (5 or more), 0 none.
static int tnRecv(uint8_t s)
{
    uint32_t from = 0, got = 0;
    uint16_t port = 0;
    if (tnTcp)                                          // Its answers have no length: a piece of a file's is known, others come whole.
    {
        uint8_t  *in = tnIn[s - TN_SOCK];
        uint32_t *have = &tnInN[s - TN_SOCK];
        if (*have < sizeof(tnIn[0]) && nnRecv(s, in + *have, sizeof(tnIn[0]) - *have, &got))
            *have += got;
        uint32_t n = *have;
        if (n >= 5 && in[3] == TN_READ && in[4] == 0)
        {
            n = n >= 7 ? 7 + tnLe(in + 5, 2) : 7;
            if (n > sizeof(tnIn[0]))
                n = *have = 0;
        }
        if (n < 5 || *have < n)
            return 0;
        uint32_t len = n < 1000 ? n : 1000;
        memcpy(nnBuf, in, len);
        *have -= n;
        memmove(in, in + n, *have);
        return (int)len;
    }
    if (!nnRecvFrom(s, nnBuf, 1000, &from, &port, &got) || got < 5 || from != tnIp || port != tnPort)
        return 0;
    return (int)got;
}

// A command on connection 0, its answer in nnBuf (tnGot long): what the server says (0 all right), -1 nothing. A key
// pressed meanwhile is kept for the screen; ESC ends the waiting.
static int tnGot;
static int tnCall(uint8_t cmd, const void *d, uint32_t n)
{
    t_TnLink *l = &tnLink[0];
    l->seq++;
    for (int t = 0; t < (cmd == TN_MOUNT && !tnTcp ? 3 : 5); t++)
    {
        uint32_t wait = 1200;
        tnSend(0, cmd, d, n);
        while (napp->millis() - l->sent < wait)
        {
            int k = key_get();
            if (k != 0)
                tnKey = k;
            if (k == K_ESC || k == K_NO)
                return -1;
            tnGot = tnRecv(TN_SOCK);
            if (tnGot == 0 || nnBuf[2] != l->seq || nnBuf[3] != cmd || (cmd != TN_MOUNT && tnLe(nnBuf, 2) != l->id))
                continue;
            nnBuf[tnGot] = 0;
            if (nnBuf[4] != TN_AGAIN)
            {
                if (t == 0 && napp->millis() - l->sent > tnSlow)
                    tnSlow = napp->millis() - l->sent;
                return nnBuf[4];
            }
            wait = napp->millis() - l->sent + (tnGot >= 7 ? tnLe(nnBuf + 5, 2) % 5000 : 500);
        }
    }
    return -1;
}

static uint32_t tnPatience(int tries)                   // How long an answer is waited for before it is asked again.
{
    uint32_t w = tnSlow * 2 + 150;
    w = w < 400 ? 400 : w > 1200 ? 1200 : w;
    return w + 500u * (uint32_t)tries;
}

static const char *tnErr(int e)
{
    switch (e)
    {
    case -1:   return "The server does not answer";
    case 0x01: return "The server does not allow it";
    case 0x02: return "It is not there any more";
    case 0x0D: return "The server does not allow it";
    }
    snprintf(tnWhy, sizeof(tnWhy), "The server says no (error %d)", e);
    return tnWhy;
}

static const uint8_t tnHello[] = { 0x02, 0x01, '/', 0, 0, 0 };     // Version 1.2, the whole of it, no name or password.

static void tnClose(void)
{
    if (tnUp)
    {
        tnLink[0].seq++;
        tnSend(0, TN_UMOUNT, "", 0);
    }
    tnUp = tnDirOpen = tnTcp = false;
    tnInN[0] = tnInN[1] = 0;
    if (nnSocket == NULL)                               // Nothing was connected yet.
        return;
    nnClose(TN_SOCK);
    nnClose(TN_SOCK + 1);
}

static bool tnIpOf(const char *s, uint32_t *ip)         // "192.168.1.20"
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++)
    {
        int n = 0, d = 0;
        for (; *s >= '0' && *s <= '9' && d < 3; d++)
            n = n * 10 + *s++ - '0';
        if (d == 0 || n > 255 || *s++ != (i < 3 ? '.' : 0))
            return false;
        v |= (uint32_t)n << (8 * i);
    }
    *ip = v;
    return v != 0;
}

// Connected to a server of the list, tnPath its folder: NULL, or why not.
static const char *tnConnect(const char *server)
{
    uint8_t st = 0;
    tnClose();
    napp_strlcpy(tnHost, server, sizeof(tnHost));
    char *slash = strchr(tnHost, '/');
    snprintf(tnPath, sizeof(tnPath), "%s", slash != NULL ? slash : "/");
    if (tnPath[strlen(tnPath) - 1] != '/')
        strcat(tnPath, "/");
    if (slash != NULL)
        *slash = 0;
    char *colon = strchr(tnHost, ':');
    tnPort = TN_PORT;
    if (colon != NULL)
    {
        tnPort = (uint16_t)atoi(colon + 1);
        *colon = 0;
    }
    if (!nnReady())
        return nnSocket == NULL ? "This firmware has no WiFi for programs" : "The picoZ80 is not joined to your WiFi";
    if (!tnIpOf(tnHost, &tnIp) && (tnIp = nnLookup(tnHost)) == 0)
        return "No server has that name";
    for (uint8_t s = TN_SOCK; s < TN_SOCK + 2; s++)
        if (!nnSocket(s, 0x01, 2, 0, 0, &st) || st != 0x22)
            return "The WiFi has no socket free";
    memset(tnLink, 0, sizeof(tnLink));
    tnSlow = 0;
    tnLink[0].seq = (uint8_t)napp->micros();
    tnKey = 0;
    int e = tnCall(TN_MOUNT, tnHello, sizeof(tnHello));
    if (e == -1 && tnKey != K_ESC && tnKey != K_NO)     // Not by UDP: a server behind something that passes TCP only.
    {
        nnClose(TN_SOCK);
        tnTcp = nnOpen(TN_SOCK, tnIp, tnPort);
        if (tnTcp)
            e = tnCall(TN_MOUNT, tnHello, sizeof(tnHello));
    }
    if (e != 0)
        return tnErr(e);
    tnLink[0].id = (uint16_t)tnLe(nnBuf, 2);
    tnUp  = true;
    tnOld = false;
    return NULL;
}

// tnPath's folder opened, nothing of it read yet.
static const char *tnOpenDir(void)
{
    uint8_t  d[TN_PATH + 8];
    uint32_t n = (uint32_t)strlen(tnPath) + 1;
    int      e = 0;
    if (tnDirOpen)
        tnCall(TN_CLOSEDIR, &tnDirH, 1);
    tnDirOpen  = tnFull = false;
    tnEnts     = 0;
    tnNamesLen = 0;
    if (!tnOld)
    {
        memset(d, 0, 5);                                // Folders first, by name, no hidden ones; all of them; no pattern.
        memcpy(d + 5, tnPath, n);
        e = tnCall(TN_OPENDIRX, d, n + 5);
        if (e == 0x16 || e == 0x1F || e == 0x26)        // It does not know the call.
            tnOld = true;
    }
    if (tnOld)
        e = tnCall(TN_OPENDIR, tnPath, n);
    if (e != 0)
        return tnErr(e);
    tnDirH    = nnBuf[5];
    tnDirOpen = true;
    return NULL;
}

static void tnAdd(const char *name, uint8_t dir, uint32_t size)
{
    uint32_t n = (uint32_t)strlen(name) + 1;
    if (n == 1 || name[0] == '.' || (dir == 0 && !TN_WANT(name)))
        return;
    if (tnEnts >= TN_MAX || tnNamesLen + n > TN_NAMES)
    {
        tnFull = true;
        return;
    }
    memcpy(tnNames + tnNamesLen, name, n);
    tnEnt[tnEnts++] = (t_TnEnt){ tnNamesLen, size, dir };
    tnNamesLen += n;
}

// The folder's next entries (a datagram of them). tnDirOpen goes false after the last.
static const char *tnMore(void)
{
    uint8_t d[2] = { tnDirH, 0 };
    int     e = tnCall(tnOld ? TN_READDIR : TN_READDIRX, d, tnOld ? 1 : 2);
    bool    last = e != 0 || tnFull;
    if (e != 0 && e != TN_EOF)
    {
        tnDirOpen = false;
        return tnErr(e);
    }
    if (e == 0 && tnOld)
        tnAdd((const char *)nnBuf + 5, TN_WANT((const char *)nnBuf + 5) ? 0 : strchr((const char *)nnBuf + 5, '.') != NULL ? 0 : 2, 0xFFFFFFFFu);
    else if (e == 0)
    {
        int n = nnBuf[5], p = 9;
        last = last || n == 0 || (nnBuf[6] & 1) != 0;
        for (; n > 0 && p + 14 <= tnGot; n--)
        {
            const char *name = (const char *)nnBuf + p + 13;    // tnCall ended it with a 0.
            tnAdd(name, nnBuf[p] & 1, tnLe(nnBuf + p + 1, 4));
            p += 14 + (int)strlen(name);
        }
    }
    if (last)
    {
        tnCall(TN_CLOSEDIR, &tnDirH, 1);
        tnDirOpen = false;
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// A file
// ---------------------------------------------------------------------------
enum { TS_MOUNT, TS_OPEN, TS_SEEK, TS_READ, TS_IDLE, TS_DEAD };

static const char *tnFile;                              // Its path.
static uint32_t    tnPieces[(4096 + 31) / 32] NN_BIG;          // The pieces that are had or being had.
static int         tnPieceN;
static uint32_t    tnPieceLen, tnSize, tnHad;

static void tnStep(int i, int step)                     // Its next question, asked.
{
    t_TnLink *l = &tnLink[i];
    l->step  = (uint8_t)step;
    l->tries = 0;
    l->again = tnPatience(0);
    l->seq++;
}

static void tnAsk(int i)
{
    t_TnLink *l = &tnLink[i];
    uint8_t   d[TN_PATH + 8];
    int       n = 0;
    switch (l->step)
    {
    case TS_MOUNT:
        l->id = 0;
        tnSend(i, TN_MOUNT, tnHello, sizeof(tnHello));
        break;
    case TS_OPEN:                                       // To read; a mode it does not use.
        n  = tnPut(d, 1, 2);
        n += tnPut(d + n, 0, 2);
        memcpy(d + n, tnFile, strlen(tnFile) + 1);
        tnSend(i, TN_OPEN, d, (uint32_t)n + (uint32_t)strlen(tnFile) + 1);
        break;
    case TS_SEEK:
        d[0] = l->fd;
        d[1] = 0;                                       // From its start.
        n    = 2 + tnPut(d + 2, l->at, 4);
        tnSend(i, TN_SEEK, d, (uint32_t)n);
        break;
    case TS_READ:
        d[0] = l->fd;
        n    = 1 + tnPut(d + 1, l->end - l->at < TN_BLOCK ? l->end - l->at : TN_BLOCK, 2);
        tnSend(i, TN_READ, d, (uint32_t)n);
        break;
    }
}

static void tnNextPiece(int i)                          // The first that nobody has.
{
    t_TnLink *l = &tnLink[i];
    for (int p = 0; p < tnPieceN; p++)
        if (!(tnPieces[p >> 5] >> (p & 31) & 1))
        {
            uint32_t was = l->at;
            tnPieces[p >> 5] |= 1u << (p & 31);
            l->piece = p;
            l->at    = (uint32_t)p * tnPieceLen;
            l->end   = l->at + tnPieceLen < tnSize ? l->at + tnPieceLen : tnSize;
            tnStep(i, l->at == was ? TS_READ : TS_SEEK);
            tnAsk(i);
            return;
        }
    l->piece = -1;
    l->step  = TS_IDLE;
}

// A connection that fails: its piece is another's.
static void tnDrop(int i)
{
    t_TnLink *l = &tnLink[i];
    if (l->piece >= 0)
    {
        tnPieces[l->piece >> 5] &= ~(1u << (l->piece & 31));
        tnHad -= l->at - (uint32_t)l->piece * tnPieceLen;
    }
    l->piece = -1;
    l->step  = TS_DEAD;
}

// The whole file to "to": NULL, or why not. show(had) is called now and then.
static const char *tnFetch(const char *path, uint32_t size, uint8_t *to, void (*show)(uint32_t had, uint32_t size))
{
    static const uint8_t cmds[] = { TN_MOUNT, TN_OPEN, TN_SEEK, TN_READ };
    uint32_t shown = 0;
    int      err = -1;
    tnFile = path;
    tnSize = size;
    tnHad  = 0;
    memset(tnPieces, 0, sizeof(tnPieces));
    tnPieceLen = (size / (TN_LINKS * 2) + TN_BLOCK) & ~(uint32_t)(TN_BLOCK - 1);    // Two each: a slow one has one.
    if (tnPieceLen < 8 * TN_BLOCK)
        tnPieceLen = 8 * TN_BLOCK;
    tnPieceN = (int)((size + tnPieceLen - 1) / tnPieceLen);
    int links = TN_LINKS;
    if (tnTcp)
    {
        nnClose(TN_SOCK + 1);
        tnInN[1] = 0;
        links = tnPieceN > 1 && nnOpen(TN_SOCK + 1, tnIp, tnPort) ? 2 : 1;
    }
    for (int i = 0; i < TN_LINKS; i++)
    {
        t_TnLink *l = &tnLink[i];
        l->piece = -1;
        l->at    = 0;
        if (i > 0)
            l->seq = (uint8_t)(tnLink[0].seq + i * 29);     // A mount's answer is known by it.
        tnStep(i, i >= links ? TS_DEAD : i >= tnPieceN ? TS_IDLE : i == 0 ? TS_OPEN : TS_MOUNT);
        if (i > 0)
            l->id = 0;
        tnAsk(i);
    }
    while (tnHad < size)
    {
        int live = 0, k = key_get();
        if (k == K_ESC || k == K_NO || k == K_LEFT)
        {
            err = -2;
            break;
        }
        for (uint8_t s = TN_SOCK; s < TN_SOCK + 2; s++)
        {
            int got = tnRecv(s), n = tnTcp ? 1 : TN_LINKS / 2, i = (s - TN_SOCK) * n, to_i = i + n;
            if (got == 0)
                continue;
            for (; i < to_i; i++)
                if (tnLink[i].step <= TS_READ && nnBuf[2] == tnLink[i].seq && nnBuf[3] == cmds[tnLink[i].step] &&
                    (tnLink[i].step == TS_MOUNT || tnLe(nnBuf, 2) == tnLink[i].id))
                    break;
            if (i == to_i)
                continue;                               // An answer that came twice.
            t_TnLink *l = &tnLink[i];
            if (nnBuf[4] == TN_AGAIN)
            {
                l->again = napp->millis() - l->sent + (got >= 7 ? tnLe(nnBuf + 5, 2) % 5000 : 500);
                continue;
            }
            if (nnBuf[4] != 0)
            {
                err = nnBuf[4];
                tnDrop(i);
                continue;
            }
            switch (l->step)
            {
            case TS_MOUNT:
                l->id = (uint16_t)tnLe(nnBuf, 2);
                tnStep(i, TS_OPEN);
                tnAsk(i);
                break;
            case TS_OPEN:
                l->fd = nnBuf[5];
                tnNextPiece(i);
                break;
            case TS_SEEK:
                tnStep(i, TS_READ);
                tnAsk(i);
                break;
            case TS_READ:
            {
                uint32_t n = got >= 7 ? tnLe(nnBuf + 5, 2) : 0;
                if (n == 0 || n > (uint32_t)got - 7 || n > l->end - l->at)
                {
                    err = TN_EOF;
                    tnDrop(i);
                    break;
                }
                memcpy(to + l->at, nnBuf + 7, n);
                l->at += n;
                tnHad += n;
                if (l->at < l->end)
                {
                    tnStep(i, TS_READ);
                    tnAsk(i);
                }
                else
                    tnNextPiece(i);
                break;
            }
            }
        }
        for (int i = 0; i < TN_LINKS; i++)
        {
            t_TnLink *l = &tnLink[i];
            if (l->step <= TS_READ && napp->millis() - l->sent >= l->again)
            {
                if (++l->tries > 5)
                    tnDrop(i);
                else
                {
                    l->again = tnPatience(l->tries);
                    tnAsk(i);                           // The same number: the server knows it has done it.
                }
            }
            if (l->step == TS_IDLE && l->id != 0)       // One that failed has left a piece.
                tnNextPiece(i);
            live += l->step <= TS_READ;
        }
        if (live == 0)
            break;
        if (napp->millis() - shown > 200)
        {
            shown = napp->millis();
            show(tnHad, size);
        }
    }
    for (int i = 1; i < TN_LINKS; i++)                  // Goodbye: that closes the file as well.
        if (tnLink[i].id != 0)
        {
            tnLink[i].seq++;
            tnSend(i, TN_UMOUNT, "", 0);
            tnLink[i].id = 0;
        }
    if (tnHad >= size)
        return NULL;
    return err == -2 ? "Stopped" : err == TN_EOF ? "It is shorter than the server said" : tnErr(err);
}

// ---------------------------------------------------------------------------
// The screens
// ---------------------------------------------------------------------------
#define TN_ROWS     18                      // Of a list, from row 3.
static void tnHead(const char *line2)
{
    int cols = con_cols();
    con_inverse(!con_colour(CON_TITLE));
    con_text(0, 0, cols, " " TN_TITLE);
    con_inverse(0);
    con_colour(CON_GREEN);
    int n = (int)strlen(line2);                         // Its end, if it is too long.
    con_text(1, 1, cols - 1, n > cols - 2 ? line2 + n - (cols - 2) : line2);
    con_colour(CON_NORMAL);
}

static void tnFoot(const char *said, const char *keys)
{
    con_colour(CON_TITLE);
    con_text(1, 22, con_cols() - 1, said);
    con_colour(CON_GREY);
    con_text(0, 23, con_cols(), keys);
    con_colour(CON_NORMAL);
}

static void tnRow(int y, const char *text, const char *right, bool sel)
{
    char line[84];
    int  cols = con_cols(), r = (int)strlen(right), w = cols - 2 - (r > 0 ? r + 1 : 0), i = 0;
    memset(line, ' ', sizeof(line));
    for (; i < w && text[i] != 0; i++)
        line[1 + i] = text[i] >= ' ' && text[i] < 127 ? text[i] : '?';
    if (text[i] != 0)
        line[i] = '~';                                  // Cut.
    memcpy(line + cols - 1 - r, right, (size_t)r);
    line[cols] = 0;
    con_colour(sel ? CON_SELECT : CON_NORMAL);
    con_inverse(sel);
    con_text(0, y, cols, line);
    con_inverse(0);
    con_colour(CON_NORMAL);
}

static bool tnMove(int k, int *sel, int n)              // The list's keys.
{
    int s = *sel;
    s += k == K_UP ? -1 : k == K_DOWN ? 1 : k == K_RIGHT || k == K_FWD ? TN_ROWS : k == K_BACK ? -TN_ROWS : 0;
    s = s >= n ? n - 1 : s;
    s = s < 0 ? 0 : s;
    if (s == *sel)
        return false;
    *sel = s;
    return true;
}

static void tnListPath(char *out, size_t size)
{
    snprintf(out, size, "%s%splugins/%s", napp->startDir != NULL ? napp->startDir : "", napp->startDir != NULL && napp->startDir[0] != 0 ? "/" : "", "tnfs.txt");
}

// The servers: plugins/tnfs.txt's, a line each, or TN_SERVERS if there is none.
static void tnLoadServers(void)
{
    static const char *const first[] = { TN_SERVERS };
    static char text[2048] NN_BIG;
    char path[200];
    tnListPath(path, sizeof(path));
    int n = napp->sdRead(path, 0, text, sizeof(text) - 1);
    tnCount = 0;
    text[n > 0 ? n : 0] = 0;
    for (char *p = text; *p != 0 && tnCount < TN_SRV;)
    {
        char *e = p;
        while (*e != 0 && *e != '\n' && *e != '\r')
            e++;
        char c = *e;
        *e = 0;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p != 0 && *p != '#')
            napp_strlcpy(tnServers[tnCount++], p, TN_SRVLEN);
        p = c != 0 ? e + 1 : e;
    }
    for (int i = 0; tnCount == 0 && first[i] != NULL; i++)
        napp_strlcpy(tnServers[i], first[i], TN_SRVLEN);
    if (tnCount == 0)
        while (first[tnCount] != NULL)
            tnCount++;
}

static bool tnSaveServers(void)
{
    static char text[TN_SRV * TN_SRVLEN + 80];
    char path[200];
    int  n = snprintf(text, sizeof(text), "# TNFS servers, one a line: name[:port][/folder]\n");
    for (int i = 0; i < tnCount; i++)
        n += snprintf(text + n, sizeof(text) - (size_t)n, "%s\n", tnServers[i]);
    tnListPath(path, sizeof(path));
    return napp->sdWrite(path, text, (uint32_t)n);
}

// A name typed, or put together with the joystick: up and down change the last character, right goes on, left takes it back.
static bool tnType(char *out, int max, const char *what, const char *as, const char *or)
{
    static const char set[] = "abcdefghijklmnopqrstuvwxyz0123456789.-/:_";
    int n = 0;
    out[0] = 0;
    con_clear();
    for (;;)
    {
        char line[TN_SRVLEN + 4];
        tnHead(what);
        snprintf(line, sizeof(line), "%s_", out);
        con_text(1, 4, con_cols() - 1, line);
        con_text(1, 7, con_cols() - 1, as);
        con_text(1, 8, con_cols() - 1, or);
        con_text(1, 10, con_cols() - 1, "Joystick: up, down: the letter");
        con_text(1, 11, con_cols() - 1, "right: the next, left: take it back");
        tnFoot("", " Enter or button: go   Esc: back");
        con_show();
        int k = key_wait();
        const char *at = n > 0 ? strchr(set, out[n - 1]) : NULL;
        int i = at != NULL ? (int)(at - set) : 0, len = (int)sizeof(set) - 1;
        if (k == K_ESC || k == K_NO)
            return false;
        if (k == K_ENTER || k == K_YES)
        {
            if (n > 0)
                return true;
        }
        else if ((k == K_LEFT || k == K_BS || k == K_DEL) && n > 0)
            out[--n] = 0;
        else if ((k == K_RIGHT || ((k == K_UP || k == K_DOWN) && n == 0)) && n < max - 1)
        {
            out[n++] = 'a';
            out[n]   = 0;
        }
        else if (k == K_UP || k == K_DOWN)
            out[n - 1] = set[(i + (k == K_DOWN ? 1 : len - 1)) % len];
        else if (k > ' ' && k < 127 && n < max - 1)
        {
            out[n++] = (char)k;
            out[n]   = 0;
        }
    }
}

static void tnShow(uint32_t had, uint32_t size)
{
    char line[40];
    snprintf(line, sizeof(line), "%uK of %uK", (unsigned)(had / 1024), (unsigned)((size + 1023) / 1024));
    con_text(1, 6, con_cols() - 1, line);
    con_show();
}

// A file of the server that is connected, to "to" (max bytes at most): NULL, or why not. *size 0xFFFFFFFF: to be asked for.
static const char *tnHave(const char *path, uint8_t *to, uint32_t max, uint32_t *size, void (*show)(uint32_t had, uint32_t size))
{
    if (*size == 0xFFFFFFFFu)
    {
        int r = tnCall(TN_STAT, path, (uint32_t)strlen(path) + 1);
        if (r != 0 || tnGot < 15)
            return tnErr(r);
        *size = tnLe(nnBuf + 11, 4);                    // After its mode, owner and group.
    }
    if (*size == 0 || *size > max)
        return *size == 0 ? "It is empty" : "It is too big";
    show(0, *size);
    if (tnDirOpen)                                      // The rest of the folder is not wanted now.
        tnCall(TN_CLOSEDIR, &tnDirH, 1);
    tnDirOpen = false;
    uint32_t    t0 = napp->millis(), sum = 0;
    const char *said = tnFetch(path, *size, to, show);
    uint32_t    ms = napp->millis() - t0;
    char        t[TN_PATH + 120];
    for (uint32_t i = 0; said == NULL && i < *size; i++)
        sum = sum * 31 + to[i];
    snprintf(t, sizeof(t), "TNFS: %s: %u bytes in %u ms, sum %08X: %s%s", said != NULL ? said : "had", (unsigned)*size, (unsigned)ms, (unsigned)sum, tnHost, path);
    napp->log(t);
    return said;
}

// The folders of the server that is connected. True: a file was chosen and is at "to"; its name in name.
static bool tnFolders(uint8_t *to, uint32_t max, uint32_t *size, char *name, size_t nameLen)
{
    const char *said = tnOpenDir();
    int  sel = 0, top = 0;
    bool draw = true;
    tnKey = 0;
    con_clear();
    for (;;)
    {
        if (draw)
        {
            char line[TN_PATH + TN_SRVLEN], r[16];
            snprintf(line, sizeof(line), "%s%s", tnHost, tnPath);
            tnHead(line);
            if (sel < top)
                top = sel;
            if (sel >= top + TN_ROWS)
                top = sel - TN_ROWS + 1;
            for (int i = 0; i < TN_ROWS; i++)
            {
                const t_TnEnt *e = &tnEnt[top + i];
                r[0] = 0;
                if (top + i >= tnEnts)
                {
                    con_text(0, 3 + i, con_cols(), "");
                    continue;
                }
                if (e->dir)
                    strcpy(r, "folder");
                else if (e->size != 0xFFFFFFFFu)
                    snprintf(r, sizeof(r), "%uK", (unsigned)((e->size + 1023) / 1024));
                tnRow(3 + i, tnNames + e->name, r, top + i == sel);
            }
            snprintf(line, sizeof(line), "%d of %d%s", tnEnts > 0 ? sel + 1 : 0, tnEnts, tnDirOpen ? ", more coming ..." : tnFull ? " (there are more)" : "");
            tnFoot(said != NULL ? said : tnEnts == 0 && !tnDirOpen ? "Nothing here that it can start" : line, " Enter, button: open  Left: back  Esc");
            con_show();
            draw = false;
        }
        int k = tnKey;
        tnKey = 0;
        if (k == 0)
            k = key_get();
        if (k == 0 && tnDirOpen)
        {
            const char *why = tnMore();
            said = why != NULL ? why : said;
            draw = true;
            continue;
        }
        if (k == 0)
            continue;
        said = NULL;
        if (k == K_ESC || k == K_NO)
            return false;
        if (k == K_LEFT || k == K_BS || k == K_DEL)     // The folder above, or the servers.
        {
            int n = (int)strlen(tnPath) - 1;
            if (n <= 0)
                return false;
            while (n > 0 && tnPath[n - 1] != '/')
                n--;
            char was[TN_PATH];
            napp_strlcpy(was, tnPath + n, sizeof(was));
            was[strlen(was) - 1] = 0;
            tnPath[n] = 0;
            said = tnOpenDir();
            sel = top = 0;
            while (said == NULL && tnDirOpen && tnEnts < 200 && tnKey == 0)     // On the folder it was in, if that is soon found.
            {
                said = tnMore();
                for (sel = 0; sel < tnEnts && strcmp(tnNames + tnEnt[sel].name, was) != 0; sel++)
                    ;
                if (sel < tnEnts)
                    break;
                sel = 0;
            }
            draw = true;
        }
        else if ((k == K_ENTER || k == K_YES) && sel < tnEnts)
        {
            t_TnEnt     e = tnEnt[sel];
            const char *n = tnNames + e.name;
            draw = true;
            if (strlen(tnPath) + strlen(n) + 2 > sizeof(tnPath))
            {
                said = "Its path is too long";
                continue;
            }
            if (e.dir)
            {
                char was[TN_PATH];
                napp_strlcpy(was, tnPath, sizeof(was));
                strcat(tnPath, n);
                strcat(tnPath, "/");
                tnFoot("...", "");
                con_show();
                said = tnOpenDir();
                sel = top = 0;
                if (said != NULL)                       // Not a folder, or not ours: where we were.
                {
                    const char *why = said;
                    strcpy(tnPath, was);
                    tnOpenDir();
                    said = why;
                }
                continue;
            }
            char path[TN_PATH * 2];
            snprintf(path, sizeof(path), "%s%s", tnPath, n);
            if (e.size == 0 || (e.size > max && e.size != 0xFFFFFFFFu))
            {
                said = e.size == 0 ? "It is empty" : "It is too big";
                continue;
            }
            con_clear();
            tnHead(tnHost);
            con_text(1, 4, con_cols() - 1, n);
            tnFoot("", " Left, Esc: stop");
            con_show();
            bool rest = tnDirOpen;
            said = tnHave(path, to, max, &e.size, tnShow);
            if (said == NULL)
            {
                *size = e.size;
                napp_strlcpy(name, n, nameLen);
                return true;
            }
            con_clear();
            tnUp = false;                               // Its connections are not to be trusted: made again.
            char again[TN_SRVLEN + TN_PATH], srv[TN_SRVLEN];
            snprintf(srv, sizeof(srv), "%s:%u", tnHost, (unsigned)tnPort);
            napp_strlcpy(again, tnPath, sizeof(again));
            const char *why = said;
            const char *no = tnConnect(srv);
            napp_strlcpy(tnPath, again, sizeof(tnPath));
            if (no != NULL)
            {
                said = no;
                tnEnts = 0;
                continue;
            }
            if (rest)
            {
                tnOpenDir();
                sel = top = 0;
            }
            said = why;
        }
        else
            draw = tnMove(k, &sel, tnEnts);
    }
}

// Servers, folders and files on the screen (con_*: in napp_help()'s menu), until one is had or left. work: TN_WORK bytes.
// True: the file, at most max bytes, is at to; its name.
#ifdef TN_LOBBY_DO
static bool TN_LOBBY_DO(uint8_t *to, uint32_t max, uint32_t *size, char *name, size_t nameLen, const char **said);
#endif
static bool tnBrowse(uint8_t *work, uint8_t *to, uint32_t max, uint32_t *size, char *name, size_t nameLen)
{
    static int  sel;
    const char *said = NULL;
    bool        got = false;
#ifdef TN_LOBBY
    const int   first = 1;                              // Its row, before the servers.
#else
    const int   first = 0;
#endif
    tnEnt   = (t_TnEnt *)work;
    tnNames = (char *)work + TN_MAX * sizeof(t_TnEnt);
    tnUp    = false;
    tnLoadServers();
    con_clear();
    while (!got)
    {
        tnHead("Choose a server");
        for (int i = 0; i < TN_ROWS; i++)
#ifdef TN_LOBBY
            if (i == 0)
                tnRow(3, TN_LOBBY, "", sel == 0);
            else
#endif
            if (i <= tnCount + first)
                tnRow(3 + i, i < tnCount + first ? tnServers[i - first] : "Another server ...", "", i == sel);
            else
                con_text(0, 3 + i, con_cols(), "");
        tnFoot(said != NULL ? said : "", " Enter, button: open   Left, Esc: back");
        con_show();
        int k = key_wait();
        if (k == K_ESC || k == K_NO || k == K_LEFT)
            break;
        said = NULL;
        if (k == K_ENTER || k == K_YES)
        {
            char server[TN_SRVLEN];
            bool more = sel >= tnCount + first;
#ifdef TN_LOBBY
            if (sel == 0)
            {
#ifdef TN_LOBBY_DO
                got = TN_LOBBY_DO(to, max, size, name, nameLen, &said);
                con_clear();
#else
                con_clear();
                tnHead(TN_LOBBY);
                tnFoot("Connecting ...", " Left, Esc: stop");
                con_show();
                said  = tnConnect(TN_LOBBY_HOST);
                *size = 0xFFFFFFFFu;
                if (said == NULL)
                    said = tnHave(TN_LOBBY_PATH, to, max, size, tnShow);
                tnClose();
                con_clear();
                if (said == NULL)
                {
                    const char *n = strrchr(TN_LOBBY_PATH, '/') + 1;
                    napp_strlcpy(name, n, nameLen);
                    got = true;
                }
#endif
                continue;
            }
#endif
            if (more && !tnType(server, sizeof(server), "Another server's name or address", "As: fujinet.online/ATARI", "or: 192.168.1.20"))
            {
                con_clear();
                continue;
            }
            if (!more)
                napp_strlcpy(server, tnServers[sel - first], sizeof(server));
            con_clear();
            tnHead(server);
            tnFoot("Connecting ...", " Esc: stop");
            con_show();
            tnKey = 0;
            said  = tnConnect(server);
            if (said == NULL)
            {
                if (more && tnCount < TN_SRV)           // One that answered: kept.
                {
                    napp_strlcpy(tnServers[tnCount], server, TN_SRVLEN);
                    sel = first + tnCount++;
                    tnSaveServers();
                }
                got = tnFolders(to, max, size, name, nameLen);
            }
            else if (tnKey == K_ESC || tnKey == K_NO)
                said = "Stopped";
            tnClose();
            con_clear();
        }
        else
            tnMove(k, &sel, tnCount + 1 + first);
    }
    return got;
}
#pragma GCC pop_options
