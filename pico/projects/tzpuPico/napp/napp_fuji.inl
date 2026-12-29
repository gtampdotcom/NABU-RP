// napp_fuji.inl - a FujiNet inside an emulator, over the picoZ80's WiFi: its network devices N1: to N8: (HTTP, HTTPS, TCP
// and UDP, with JSON) and what programs use of its FUJI device (app keys, host and disk slots, a disk mounted, the clock).
// The emulator gives it a command as its computer sent it and asks until there is an answer: only names, a connection
// and TLS's start are waited for in here. Written from what fujinet-firmware does (lib/device/NDevice, lib/network-protocol,
// lib/device/fujiDevice), so that its programs see the same bytes and errors. And its "netstream" (command F0h): a server's
// connection as the bytes of the computer's serial port. Not here: the file systems of N: (TNFS, FTP,
// SMB ...), a TCP server, WebSockets, folders, and the FUJI commands that only FujiNet's CONFIG uses.
//
// Before including it: napp_net.inl (with NN_TLS), and
//   FN_EOL                      the computer's end of a line.
//   FN_MOUNT(server, path)      the file had from a TNFS server as drive 1: false if not. It is booted when the program
//                               starts the machine again. NULL, NULL: no disk then.
//   FN_LOBBY_HOST, _PATH        FujiNet's lobby for this computer (boot mode 2).
//   FN_JCRLF                    optional: JSON's lines end with CR LF (FN_EOL is LF).
//   FN_RAWKEY                   optional: an app key is written as its bytes alone, and read so too (1), or with its length
//                               first (2). Without it, as the Atari has it: always 66 bytes.
//   FN_PETSCII                  optional: a Commodore's letters, in the addresses, the JSON and the lines of text (fnAscii: not
//                               in what the lobby's list asks for).
// fnInit(work), FN_WORK bytes; fnStart(), then fnPoll() until it is not 0; fnAns, fnAnsN what it answers; fnProceed()
// about each frame: whether the PROCEED line is pulled. The stream: fnStreamOn, fnStreamPump() some times a frame, and its
// bytes, fnStreamIn() (-1: none) and fnStreamOut().
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC push_options
#pragma GCC optimize ("Os")

#define FN_UNITS    8
#ifndef FN_RX
#define FN_RX       0x18000                 // What a unit keeps of an answer, and as much for the JSON.
#endif
#define FN_OUT      0x4000                  // What is to be sent (a POST's body).
#define FN_HDR      0x0800                  // Each: the headers to send, those wanted, those that came.
#define FN_UNIT     (FN_RX * 2 + FN_OUT + FN_HDR * 4)
#define FN_IN       0x2000                  // The longest that a command brings.
#define FN_ALL      (FN_UNITS + 1)          // And the stream's.
#define FN_WORK     (FN_ALL * FN_UNIT + FN_IN)
#define FN_QUIET    15000                   // ms without a byte: the server is given up.

enum { FN_OK = 1, FN_PENDING = 0, FN_NODEV = 138, FN_NAK = 139, FN_ERR = 144 };          // What a command ends with (SIO's).
enum { FE_WRONLY = 131, FE_CMD = 132, FE_RDONLY = 135, FE_EOF = 136, FE_TIMEOUT = 138, FE_GENERAL = 144, FE_NOTIMP = 146,
       FE_SPEC = 165, FE_DENIED = 167, FE_NOFILE = 170, FE_REFUSED = 200, FE_SOCKTIME = 202, FE_NOCONN = 207, FE_USER = 212,
       FE_JSON = 213, FE_CLIENT = 214, FE_SERVER = 215 };
enum { FP_NONE, FP_HTTP, FP_TCP, FP_UDP };
enum { FC_BODY, FC_COLLECT, FC_GET, FC_SET, FC_POST };                                  // HTTP's channel modes.

typedef struct
{
    uint8_t  proto, mode, trans, err, chan, json, param, rate, sock, over;
    bool     tls, up, jsonBad;
    int      code;                          // HTTP's answer: 0 not asked yet.
    uint32_t ip;
    uint16_t port, fromPort;
    uint32_t fromIp;
    char     host[80], path[300], prefix[256];
    uint8_t *rx, *js, *out;
    char    *hset, *hwant, *hgot;           // hwant: names, each ended by 0. hgot: the answer's headers.
    uint32_t rxAt, rxN, jsN, outN, hsetN, hwantN, hgotN, hcur;
    uint32_t pumped, seen, edge;            // When: asked for data, its status read, PROCEED pulled.
    uint8_t  eol;
} t_FnUnit;

// In PSRAM: what is there on the board is not 0 at first (fnInit).
#ifdef NAPP_HOST
#define FN_FAR
#else
#define FN_FAR      __attribute__((section(".psram.fuji")))
#endif
static t_FnUnit  fnU[FN_ALL] FN_FAR;
static uint8_t  *fnInBuf;
static uint8_t   fnBuf[NN_CHUNK] NN_BIG __attribute__((aligned(4)));   // TCP's and UDP's: nnBuf is TLS's.
static uint8_t   fnSmall[2100] NN_BIG;
static const uint8_t *fnAns;
static uint32_t  fnAnsN;
static struct { uint8_t dev, cmd, a1, a2; uint32_t n, t0; bool tx; } fnC;

// ---------------------------------------------------------------------------
// Names and the connection that is kept (socket 0)
// ---------------------------------------------------------------------------
static struct { bool up, tls; char host[80]; uint16_t port; uint32_t used; } fnLink;
static struct { char name[80]; uint32_t ip; } fnNames[6] NN_BIG;
static int fnNameNext;

static void fnLog(const char *what, const char *more)
{
    char t[200];
    snprintf(t, sizeof(t), "FujiNet: %s %s", what, more);
    napp->log(t);
}

static void fnDrop(void)
{
    if (fnLink.up)
        nnClose(0);
    fnLink.up = false;
}

static uint32_t fnIp(const char *name)
{
    uint32_t v = 0;
    const char *s = name;
    int      i = 0;
    for (; i < 4; i++)                      // "192.168.1.20"
    {
        int n = 0, d = 0;
        for (; *s >= '0' && *s <= '9' && d < 3; d++)
            n = n * 10 + *s++ - '0';
        if (d == 0 || n > 255 || *s++ != (i < 3 ? '.' : 0))
            break;
        v |= (uint32_t)n << (8 * i);
    }
    if (i == 4)
        return v;
    for (i = 0; i < 6; i++)
        if (fnNames[i].ip != 0 && strcasecmp(fnNames[i].name, name) == 0)
            return fnNames[i].ip;
    if (tlsAt < tlsGot)                     // nnLookup uses the buffer that TLS has something in.
        fnDrop();
    v = nnLookup(name);
    if (v != 0)
    {
        napp_strlcpy(fnNames[fnNameNext].name, name, sizeof(fnNames[0].name));
        fnNames[fnNameNext].ip = v;
        fnNameNext = (fnNameNext + 1) % 6;
    }
    return v;
}

static int fnTake(const uint8_t **p)        // As nnTake and tlsRead: n, 0 nothing, -1 failed, -2 closed.
{
    *p = nnBuf;
    return fnLink.tls ? tlsRead(p) : nnTake();
}

// Connected to the unit's server: the connection that is up if it is that one. *old: it was.
static bool fnConnect(t_FnUnit *u, bool fresh, bool *old)
{
    const uint8_t *p;
    uint8_t        st = 0;
    *old = false;
    if (fnLink.up && (fresh || fnLink.tls != u->tls || fnLink.port != u->port || strcasecmp(fnLink.host, u->host) != 0 ||
                      napp->millis() - fnLink.used > 60000))
        fnDrop();
    if (fnLink.up && (!nnSocket(0, 0x20, 0, 0, 0, &st) || st != 0x17 || fnTake(&p) != 0))
        fnDrop();                           // It was closed meanwhile.
    if (fnLink.up)
    {
        *old = true;
        return true;
    }
    if (!nnReady())
    {
        fnLog("no WiFi", "");
        return false;
    }
    uint32_t ip = fnIp(u->host);
    if (ip == 0)
    {
        fnLog("no such name:", u->host);
        return false;
    }
    uint64_t now = u->tls ? nnTime() : 0;
    if (u->tls && now == 0)
    {
        fnLog("the date is not known", "");
        return false;
    }
    if (!nnOpen(0, ip, u->port))
    {
        fnLog("no connection:", u->host);
        return false;
    }
    if (u->tls)
    {
        const char *why = tlsOpen(u->host, now);
        if (why != NULL)
        {
            fnLog(why, u->host);
            nnClose(0);
            return false;
        }
        char t[40];
        snprintf(t, sizeof(t), "TLS in %u ms:", (unsigned)tlsMs);
        fnLog(t, u->host);
    }
    fnLink.up   = true;
    fnLink.tls  = u->tls;
    fnLink.port = u->port;
    fnLink.used = napp->millis();
    napp_strlcpy(fnLink.host, u->host, sizeof(fnLink.host));
    return true;
}

static bool fnPush(const void *d, uint32_t n)
{
    const uint8_t *p = d;
    if (fnLink.tls)
        return tlsWrite(p, n) == NULL;
    while (n > 0)
    {
        uint32_t part = n > 4096 ? 4096 : n;
        memcpy(fnBuf, p, part);
        if (!nnSend(0, fnBuf, part, NULL))
            return false;
        p += part;
        n -= part;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------
static bool fnStarts(const char *s, const char *with)
{
    return strncasecmp(s, with, strlen(with)) == 0;
}

#ifdef FN_PETSCII
// A Commodore's text: its letters the other way round, the capitals also at C1h.
static bool    fnAscii;                                 // Our own, not a program's: as it is.
static uint8_t fnPetOf(uint8_t c)   { return c >= 'a' && c <= 'z' ? c - 32 : c >= 'A' && c <= 'Z' ? c + 0x80 : c; }
static uint8_t fnPetTo(uint8_t c)
{
    return c >= 0x41 && c <= 0x5A ? c + 32 : c >= 0x61 && c <= 0x7A ? c - 32 : c >= 0xC1 && c <= 0xDA ? c - 0x80 : c;
}
#endif

// The computer's bytes and the network's lines (translation 1 CR, 2 LF, 3 CR LF; 0 none), in place: the new length.
static uint32_t fnToComputer(uint8_t *p, uint32_t n, const t_FnUnit *u)
{
    uint32_t to = 0;
#ifdef FN_PETSCII
    if (u->trans == 4)
        for (uint32_t i = 0; i < n; i++)
            p[i] = fnPetTo(p[i]);
#endif
    if (u->trans == 0 || u->trans > 3)
        return n;
    for (uint32_t i = 0; i < n; i++)
    {
        uint8_t c = p[i];
#if FN_EOL == 0x9B
        if (c == 7)
            c = 0xFD;
        else if (c == 8)
            c = 0x7E;
        else if (c == 9)
            c = 0x7F;
        else
#endif
        if (c == 13 && u->trans == 1)
            c = u->eol;
        else if (c == 10 && u->trans == 2)
            c = u->eol;
        else if (c == 13 && u->trans == 3 && i + 1 < n && p[i + 1] == 10)
        {
            c = u->eol;
            i++;
        }
        p[to++] = c;
    }
    return to;
}

// n of the computer's bytes added at out + at (max in all): where they end.
static uint32_t fnFromComputer(uint8_t *out, uint32_t at, uint32_t max, const uint8_t *p, uint32_t n, const t_FnUnit *u)
{
    for (uint32_t i = 0; i < n && at + 2 <= max; i++)
    {
        uint8_t c = p[i];
        if (u->trans >= 1 && u->trans <= 3)
        {
            if (c == u->eol)
            {
                if (u->trans != 2)
                    out[at++] = 13;
                if (u->trans != 1)
                    out[at++] = 10;
                continue;
            }
#if FN_EOL == 0x9B
            c = c == 0xFD ? 7 : c == 0x7E ? 8 : c == 0x7F ? 9 : c;
#endif
        }
#ifdef FN_PETSCII
        if (u->trans == 4)
            c = fnPetTo(c);
#endif
        out[at++] = c;
    }
    return at;
}

// What a command brought as text: up to its 0 or the end of a line.
static void fnText(char *to, size_t size, const uint8_t *p, uint32_t n)
{
    size_t i = 0;
    while (i < n && i + 1 < size && p[i] != 0 && p[i] != FN_EOL)
    {
#ifdef FN_PETSCII
        to[i] = (char)(fnAscii ? p[i] : fnPetTo(p[i]));
#else
        to[i] = (char)p[i];
#endif
        i++;
    }
    to[i] = 0;
}

// Past "N:" or "N1:".
static const char *fnPastN(const char *s)
{
    if ((s[0] == 'N' || s[0] == 'n') && s[1] == ':')
        return s + 2;
    if ((s[0] == 'N' || s[0] == 'n') && s[1] >= '0' && s[1] <= '9' && s[2] == ':')
        return s + 3;
    return s;
}

static bool fnHasScheme(const char *s)
{
    if (!isalpha((uint8_t)*s))
        return false;
    while (isalnum((uint8_t)*s) || *s == '+' || *s == '-' || *s == '.')
        s++;
    return *s == ':';
}

// "scheme://host:port/path?query" into the unit. 0, or the error.
static int fnUrl(t_FnUnit *u, const char *s, bool encode)
{
    static const char hex[] = "0123456789ABCDEF";
    uint32_t          port = 0;
    size_t            n = 0;
    if (fnStarts(s, "HTTPS://"))
        u->proto = FP_HTTP, u->tls = true, port = 443, s += 8;
    else if (fnStarts(s, "HTTP://"))
        u->proto = FP_HTTP, u->tls = false, port = 80, s += 7;
    else if (fnStarts(s, "TCP:"))
        u->proto = FP_TCP, port = 23, s += 4;
    else if (fnStarts(s, "UDP:"))
        u->proto = FP_UDP, s += 4;
    else
        return fnHasScheme(s) ? FE_NOTIMP : FE_SPEC;
    while (u->proto != FP_HTTP && *s == '/')
        s++;
    while (*s != 0 && *s != ':' && *s != '/' && *s != '?' && n + 1 < sizeof(u->host))
        u->host[n++] = *s++;
    u->host[n] = 0;
    if (*s == ':')
    {
        port = (uint32_t)atoi(++s);
        while (*s >= '0' && *s <= '9')
            s++;
    }
    if (port == 0 || port > 65535)
        return FE_SPEC;
    u->port = (uint16_t)port;
    n = 0;
    if (*s != '/')
        u->path[n++] = '/';
    for (; *s != 0 && *s != '#' && n + 4 < sizeof(u->path); s++)
    {
        if (*s == '?')
            encode = false;
        if (encode && !isalnum((uint8_t)*s) && strchr("-_.~/+%", *s) == NULL)
        {
            u->path[n++] = '%';
            u->path[n++] = hex[(uint8_t)*s >> 4];
            u->path[n++] = hex[*s & 15];
        }
        else
            u->path[n++] = *s;
    }
    u->path[n] = 0;
    return 0;
}

// ---------------------------------------------------------------------------
// HTTP: one question at a time, a step for each call
// ---------------------------------------------------------------------------
enum { TX_LINK, TX_HEAD, TX_BODY, TX_CHUNK, TX_CHUNKDATA, TX_CHUNKEND, TX_TRAILER, TX_CLOSE, TX_DONE };
static struct
{
    t_FnUnit *u;
    uint8_t   step, ends, hops;
    bool      old, fresh, any, keep, lineHas;
    uint32_t  left, last, t0, quiet;        // quiet: when nothing had come.
} fnTx;

static int fnHttpErr(int code)
{
    if (code >= 200 && code < 300)
        return FN_OK;
    switch (code)
    {
    case 901: return FE_NOCONN;
    case 401: case 402: case 403: case 407: return FE_USER;
    case 404: case 410: return FE_NOFILE;
    case 405: return FE_NOTIMP;
    case 408: return FE_TIMEOUT;
    case 423: case 451: return FE_DENIED;
    }
    return code >= 400 && code < 500 ? FE_CLIENT : code >= 500 && code < 600 ? FE_SERVER : FE_GENERAL;
}

static const char *fnMethod(const t_FnUnit *u)
{
    switch (u->mode)
    {
    case 4: case 12: return "GET";
    case 8:          return "PUT";
    case 13: case 14: return "POST";        // 14 as FujiNet does it.
    case 5: case 9:  return "DELETE";
    }
    return NULL;
}

static void fnTxStart(t_FnUnit *u)
{
    memset(&fnTx, 0, sizeof(fnTx));
    fnTx.u  = u;
    fnTx.t0 = napp->millis();
    fnC.tx  = true;
}

static bool fnTxEnd(int code)
{
    t_FnUnit *u = fnTx.u;
    char      t[120];
    u->code = code;
    u->err  = (uint8_t)fnHttpErr(code);
    if (code == 901 || !fnTx.keep)
        fnDrop();
    fnLink.used = napp->millis();
    snprintf(t, sizeof(t), "%s %d, %u bytes in %u ms%s:", fnMethod(u), code, (unsigned)u->rxN, (unsigned)(napp->millis() - fnTx.t0), fnTx.old ? "" : ", a new connection");
    fnLog(t, u->host);
    u->rxN  = fnToComputer(u->rx, u->rxN, u);
    u->rxAt = 0;
    u->hcur = 0;
    fnTx.step = TX_DONE;
    fnC.tx    = false;
    return true;
}

static bool fnAsk(void)                     // The request, sent.
{
    t_FnUnit   *u = fnTx.u;
    const char *m = fnMethod(u);
    char        head[800];
    bool        body = m[0] == 'P', type = false;
    char        host[96];
    if (u->port == (u->tls ? 443 : 80))
        napp_strlcpy(host, u->host, sizeof(host));
    else
        snprintf(host, sizeof(host), "%s:%u", u->host, (unsigned)u->port);
    int n = snprintf(head, sizeof(head), "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: picoZ80\r\nAccept: */*\r\n", m, u->path, host);
    for (uint32_t i = 0; i < u->hsetN; i++)
        if ((i == 0 || u->hset[i - 1] == '\n') && fnStarts(u->hset + i, "Content-Type:"))
            type = true;
    if (body)
        n += snprintf(head + n, sizeof(head) - (size_t)n, "Content-Length: %u\r\n%s", (unsigned)u->outN, type ? "" : "Content-Type: application/x-www-form-urlencoded\r\n");
    return fnPush(head, (uint32_t)n) && (u->hsetN == 0 || fnPush(u->hset, u->hsetN)) && fnPush("\r\n", 2) &&
           (!body || u->outN == 0 || fnPush(u->out, u->outN));
}

// A header of the answer: its value (up to the line's end) or NULL.
static const char *fnHeader(const t_FnUnit *u, const char *name)
{
    size_t n = strlen(name);
    for (const char *p = strchr(u->hgot, '\n'); p != NULL; p = strchr(p, '\n'))
        if (strncasecmp(++p, name, n) == 0 && p[n] == ':')
        {
            p += n + 1;
            while (*p == ' ')
                p++;
            return p;
        }
    return NULL;
}

static bool fnHeadDone(void)                // The headers are there. True: that was all.
{
    t_FnUnit   *u = fnTx.u;
    const char *v;
    int         code = strlen(u->hgot) > 12 ? atoi(u->hgot + 9) : 0;
    if (code >= 100 && code < 200)
    {
        u->hgotN  = 0;
        fnTx.ends = 0;
        return false;
    }
    if (code == 0)
        return fnTxEnd(901);
    v = fnHeader(u, "Connection");
    fnTx.keep = strncmp(u->hgot, "HTTP/1.0", 8) != 0 ? v == NULL || !fnStarts(v, "close") : v != NULL && fnStarts(v, "keep");
    v = fnHeader(u, "Location");
    if (v != NULL && code > 300 && code < 309 && code != 304 && fnTx.hops < 5 && fnMethod(u)[0] == 'G')
    {
        char to[300];
        size_t n = 0;
        while (v[n] != 0 && v[n] != '\r' && v[n] != '\n' && n + 1 < sizeof(to))
            n++;
        memcpy(to, v, n);
        to[n] = 0;
        if (to[0] == '/')
            napp_strlcpy(u->path, to, sizeof(u->path));
        else if (!fnHasScheme(to) || fnUrl(u, to, false) != 0 || u->proto != FP_HTTP)
        {
            u->proto = FP_HTTP;
            return fnTxEnd(code);
        }
        fnDrop();                           // Whatever its body is.
        fnTx.hops++;
        fnTx.fresh = false;
        fnTx.step  = TX_LINK;
        return false;
    }
    u->code = code;
    v = fnHeader(u, "Transfer-Encoding");
    if (code == 204 || code == 304)
        return fnTxEnd(code);
    if (v != NULL && fnStarts(v, "chunked"))
    {
        fnTx.step = TX_CHUNK;
        fnTx.left = 0;
        return false;
    }
    v = fnHeader(u, "Content-Length");
    if (v == NULL)
    {
        fnTx.keep = false;
        fnTx.step = TX_CLOSE;
        return false;
    }
    fnTx.left = strtoul(v, NULL, 10);
    fnTx.step = TX_BODY;
    return fnTx.left == 0 ? fnTxEnd(code) : false;
}

static bool fnFeed(const uint8_t *p, uint32_t n)    // Bytes of the answer. True: it is whole.
{
    t_FnUnit *u = fnTx.u;
    while (n > 0)
    {
        uint8_t c = *p;
        switch (fnTx.step)
        {
        case TX_HEAD:
            p++, n--;
            if (u->hgotN + 1 < FN_HDR * 2)
            {
                u->hgot[u->hgotN++] = (char)(c == 0 ? ' ' : c);
                u->hgot[u->hgotN]   = 0;
            }
            fnTx.ends = c == '\n' ? (uint8_t)(fnTx.ends + 1) : c == '\r' ? fnTx.ends : 0;
            if (fnTx.ends == 2)
            {
                if (fnHeadDone())
                    return true;
                if (fnTx.step == TX_LINK)   // Somewhere else: what is left of this is not wanted.
                    return false;
            }
            break;
        case TX_BODY: case TX_CHUNKDATA: case TX_CLOSE:
        {
            uint32_t take = fnTx.step == TX_CLOSE || n < fnTx.left ? n : fnTx.left, room = FN_RX - u->rxN;
            memcpy(u->rx + u->rxN, p, take < room ? take : room);   // More than there is room for is lost.
            u->rxN += take < room ? take : room;
            p += take;
            n -= take;
            if (fnTx.step == TX_CLOSE || (fnTx.left -= take) > 0)
                break;
            if (fnTx.step == TX_BODY)
                return fnTxEnd(u->code);
            fnTx.step = TX_CHUNKEND;
            break;
        }
        case TX_CHUNKEND:
            p++, n--;
            if (c == '\n')
            {
                fnTx.step = TX_CHUNK;
                fnTx.left = 0;
                fnTx.lineHas = false;
            }
            break;
        case TX_CHUNK:                      // Its size, in hex, perhaps "; more".
            p++, n--;
            if (isxdigit(c) && !fnTx.lineHas)
                fnTx.left = fnTx.left << 4 | (uint32_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
            else if (c == '\n')
            {
                fnTx.step    = fnTx.left == 0 ? TX_TRAILER : TX_CHUNKDATA;
                fnTx.lineHas = false;
            }
            else
                fnTx.lineHas = true;
            break;
        case TX_TRAILER:                    // Lines, up to an empty one.
            p++, n--;
            if (c == '\n' && !fnTx.lineHas)
                return fnTxEnd(u->code);
            fnTx.lineHas = c == '\n' ? false : c == '\r' ? fnTx.lineHas : true;
            break;
        default:
            return true;
        }
    }
    return false;
}

static bool fnTxStep(void)                  // True: it is done.
{
    t_FnUnit      *u = fnTx.u;
    const uint8_t *p;
    int            got;
    if (fnTx.step == TX_DONE)
        return true;
    if (fnTx.step == TX_LINK)
    {
        u->rxN = u->rxAt = u->hgotN = 0;
        u->hgot[0] = 0;
        fnTx.any   = false;
        fnTx.keep  = true;
        fnTx.ends  = 0;
        if (!fnConnect(u, fnTx.fresh, &fnTx.old))
            return fnTxEnd(901);
        if (!fnAsk())
        {
            if (!fnTx.old)
                return fnTxEnd(901);
            fnTx.fresh = true;
            return false;
        }
        fnTx.step = TX_HEAD;
        fnTx.last = napp->millis();
        return false;
    }
    if (napp->millis() - fnTx.quiet < 5)    // On the board each asking costs the machine some of its time.
        return false;
    got = 0;
    for (int i = 0; i < 4 && (got = fnTake(&p)) > 0; i++)
    {
        fnTx.any  = true;
        fnTx.last = napp->millis();
        if (fnFeed(p, (uint32_t)got))
            return true;
        if (fnTx.step == TX_LINK)
            return false;
    }
    if (got == 0)
        fnTx.quiet = napp->millis();
    if (got == 0 && napp->millis() - fnTx.last < FN_QUIET)
        return false;
    if (got > 0)
        return false;
    if (got == -2 && fnTx.step == TX_CLOSE)
        return fnTxEnd(u->code);
    if (got != 0 && fnTx.old && !fnTx.any && !fnTx.fresh)  // The server had closed what was kept: on a new one.
    {
        fnTx.fresh = true;
        fnTx.step  = TX_LINK;
        return false;
    }
    fnLog(got == 0 ? "no answer:" : "cut short:", u->host);
    return fnTxEnd(901);
}

// ---------------------------------------------------------------------------
// JSON: found in the text each time, nothing is built of it
// ---------------------------------------------------------------------------
static const uint8_t *fnJWs(const uint8_t *p, const uint8_t *e)
{
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    return p;
}

static const uint8_t *fnJStr(const uint8_t *p, const uint8_t *e)    // Past the string at p, NULL if it has no end.
{
    if (p >= e || *p != '"')
        return NULL;
    for (p++; p < e && *p != '"'; p++)
        if (*p == '\\')
            p++;
    return p < e ? p + 1 : NULL;
}

static const uint8_t *fnJPast(const uint8_t *p, const uint8_t *e, int deep)     // Past the value at p, NULL: not JSON.
{
    p = fnJWs(p, e);
    if (p >= e || deep > 40)
        return NULL;
    if (*p == '"')
        return fnJStr(p, e);
    if (*p == '{' || *p == '[')
    {
        uint8_t end = *p == '{' ? '}' : ']';
        p = fnJWs(p + 1, e);
        if (p < e && *p == end)
            return p + 1;
        for (;;)
        {
            if (end == '}')
            {
                p = fnJStr(fnJWs(p, e), e);
                if (p == NULL || (p = fnJWs(p, e)) >= e || *p++ != ':')
                    return NULL;
            }
            p = fnJPast(p, e, deep + 1);
            if (p == NULL || (p = fnJWs(p, e)) >= e)
                return NULL;
            if (*p == end)
                return p + 1;
            if (*p++ != ',')
                return NULL;
        }
    }
    static const char *const word[] = { "true", "false", "null" };
    for (int i = 0; i < 3; i++)
        if ((size_t)(e - p) >= strlen(word[i]) && memcmp(p, word[i], strlen(word[i])) == 0)
            return p + strlen(word[i]);
    const uint8_t *from = p;
    while (p < e && ((*p >= '0' && *p <= '9') || *p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E'))
        p++;
    return p > from && ((*from >= '0' && *from <= '9') || *from == '-') ? p : NULL;
}

static uint32_t fnJHex(const uint8_t *p)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++)
        v = v << 4 | (uint32_t)(p[i] <= '9' ? p[i] & 15 : (p[i] & 15) + 9);
    return v;
}

// A character of the string at *p (UTF-8 as it is), as a code; *p past it.
static uint32_t fnJChar(const uint8_t **p, const uint8_t *e)
{
    uint8_t c = *(*p)++;
    if (c == '\\' && *p < e)
    {
        c = *(*p)++;
        switch (c)
        {
        case 'n': return 10;
        case 'r': return 13;
        case 't': return 9;
        case 'b': return 8;
        case 'f': return 12;
        case 'u':
            if (e - *p >= 4)
            {
                uint32_t v = fnJHex(*p);
                *p += 4;
                if (v >= 0xD800 && v < 0xDC00 && e - *p >= 6 && (*p)[0] == '\\' && (*p)[1] == 'u')
                {
                    v = 0x10000 + ((v - 0xD800) << 10) + ((fnJHex(*p + 2) - 0xDC00) & 0x3FF);
                    *p += 6;
                }
                return v;
            }
        }
        return c;
    }
    if (c < 0xC0)
        return c;
    int      more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
    uint32_t v = c & (0x3Fu >> more);
    while (more-- > 0 && *p < e && (**p & 0xC0) == 0x80)
        v = v << 6 | (*(*p)++ & 0x3F);
    return v;
}

// The value that a query ("/players/0/name") means: NULL, none.
static const uint8_t *fnJFind(const uint8_t *p, const uint8_t *e, const char *q)
{
    p = fnJWs(p, e);
    while (*q != 0)
    {
        if (*q++ != '/' || p >= e || (*p != '{' && *p != '['))
            return NULL;
        size_t n = strcspn(q, "/");
        bool   list = *p == '[', found = false;
        int    want = list ? atoi(q) : 0;
        if (list && (n == 0 || !isdigit((uint8_t)*q)))
            return NULL;
        p = fnJWs(p + 1, e);
        for (int i = 0; p < e && *p != '}' && *p != ']' && !found; i++)
        {
            if (list)
                found = i == want;
            else
            {
                const uint8_t *k = p + 1;
                size_t         at = 0;
                p = fnJStr(p, e);
                if (p == NULL)
                    return NULL;
                bool same = true;
                while (k < p - 1 && same)
                {
                    uint32_t c = fnJChar(&k, p - 1);
                    char     w = at < n ? q[at++] : 0;
                    if (w == '~' && at < n)
                        w = q[at++] == '1' ? '/' : '~';
                    same = c < 128 ? tolower((int)c) == tolower((uint8_t)w) : false;
                }
                found = same && at == n;
                p = fnJWs(p, e) + 1;                // The colon.
            }
            p = fnJWs(p, e);
            if (found)
                break;
            p = fnJPast(p, e, 0);
            if (p == NULL)
                return NULL;
            p = fnJWs(p, e);
            if (p < e && *p == ',')
                p = fnJWs(p + 1, e);
        }
        if (!found)
            return NULL;
        q += n;
    }
    return p < e ? p : NULL;
}

static void fnJOut(t_FnUnit *u, uint8_t c)
{
    if (u->rxN < FN_RX)
        u->rx[u->rxN++] = c;
}

#define FN_Q_TAGS   0x04                    // The query's flags: tags left out, letters made ASCII.
#define FN_Q_REMAP  0x01
#define FN_Q_MASK   0x30
#define FN_Q_ASCII  0x10

static void fnJPut(t_FnUnit *u, uint32_t c)         // A character, as the query's flags want it.
{
    static const char plain[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    bool ascii = (u->param & FN_Q_MASK) == FN_Q_ASCII, remap = (u->param & FN_Q_REMAP) != 0;
    if (c >= 128 && (ascii || remap))
    {
        const char *two = c == 0xC4 ? "Ae" : c == 0xD6 ? "Oe" : c == 0xDC ? "Ue" : c == 0xE4 ? "ae" : c == 0xF6 ? "oe" : c == 0xFC ? "ue" : c == 0xDF ? "ss" :
                          c == 0x2026 ? "..." : NULL;
        if (two != NULL && (c == 0xDF || c == 0x2026 || !ascii))
            while (*two != 0)
                fnJOut(u, (uint8_t)*two++);
        else if (c >= 0xC0 && c < 0x100)
            fnJOut(u, (uint8_t)plain[c - 0xC0]);
        else
            fnJOut(u, c == 0xA0 ? ' ' : c == 0x2018 || c == 0x2019 ? '\'' : c == 0x201C || c == 0x201D ? '"' : c == 0x2013 || c == 0x2014 ? '-' : '?');
        return;
    }
    if (c < 0x80)
        fnJOut(u, (uint8_t)c);
    else if (c < 0x800)
        fnJOut(u, (uint8_t)(0xC0 | c >> 6)), fnJOut(u, (uint8_t)(0x80 | (c & 63)));
    else if (c < 0x10000)
        fnJOut(u, (uint8_t)(0xE0 | c >> 12)), fnJOut(u, (uint8_t)(0x80 | ((c >> 6) & 63))), fnJOut(u, (uint8_t)(0x80 | (c & 63)));
    else
    {
        fnJOut(u, (uint8_t)(0xF0 | c >> 18)), fnJOut(u, (uint8_t)(0x80 | ((c >> 12) & 63)));
        fnJOut(u, (uint8_t)(0x80 | ((c >> 6) & 63))), fnJOut(u, (uint8_t)(0x80 | (c & 63)));
    }
}

static void fnJEnd(t_FnUnit *u)             // A value's end.
{
#ifdef FN_JCRLF
    if (u->json == FN_EOL)
        fnJOut(u, 13);
#endif
    fnJOut(u, u->json);
}

static void fnJNumber(t_FnUnit *u, const uint8_t *p, const uint8_t *e)  // An integer whole, another with ten digits.
{
    char d[24];
    int  n = 0, point = 0;
    bool minus = *p == '-', dot = false;
    if (minus)
        p++;
    for (; p < e && ((*p >= '0' && *p <= '9') || *p == '.'); p++)
    {
        if (*p == '.')
        {
            dot = true;
            continue;
        }
        if (n == 0 && *p == '0')            // Before the first digit that counts.
        {
            point -= dot;
            continue;
        }
        if (n < 20)
            d[n++] = (char)(*p - '0');
        point += !dot;
    }
    if (p < e && (*p == 'e' || *p == 'E'))
        point += (int)strtol((const char *)p + 1 + (p[1] == '+'), NULL, 10);
    while (n > 0 && d[n - 1] == 0)
        n--;
    if (n > point && n > 10)                // A fraction: rounded.
    {
        bool up = d[10] >= 5;
        n = 10;
        while (up && n > 0)
        {
            up = ++d[n - 1] == 10;
            if (up)
                n--;
        }
        if (up)
            d[0] = 1, n = 1, point++;
        while (n > 0 && d[n - 1] == 0)
            n--;
    }
    if (n == 0)
    {
        fnJOut(u, '0');
        return;
    }
    if (minus)
        fnJOut(u, '-');
    if (point <= 0)
        fnJOut(u, '0');
    for (int i = 0; i < point && i < 20; i++)
        fnJOut(u, (uint8_t)('0' + (i < n ? d[i] : 0)));
    if (n > point)
    {
        fnJOut(u, '.');
        for (int i = point; i < 0 && i > -20; i++)
            fnJOut(u, '0');
        for (int i = point > 0 ? point : 0; i < n; i++)
            fnJOut(u, (uint8_t)('0' + d[i]));
    }
}

static void fnJValue(t_FnUnit *u, const uint8_t *p, const uint8_t *e, int deep)
{
    p = fnJWs(p, e);
    const uint8_t *end = fnJPast(p, e, deep);
    if (end == NULL)
        return;
    if (*p == '"')
    {
        for (p++; p < end - 1;)
        {
            const uint8_t *was = p;
            uint32_t       c = fnJChar(&p, end - 1);
            if (c == '<' && (u->param & FN_Q_TAGS))
            {
                const uint8_t *to = memchr(was, '>', (size_t)(end - 1 - was));
                if (to != NULL)
                {
                    p = to + 1;
                    continue;
                }
            }
            fnJPut(u, c);
        }
    }
    else if (*p == '{' || *p == '[')
    {
        bool list = *p == '[';
        p = fnJWs(p + 1, e);
        if (*p == '}')
            fnJEnd(u);
        while (p < end - 1)
        {
            if (!list)
            {
                const uint8_t *k = p + 1;
                p = fnJStr(p, e);
                while (k < p - 1)
                    fnJPut(u, fnJChar(&k, p - 1));
                fnJEnd(u);
                p = fnJWs(p, e) + 1;
            }
            fnJValue(u, p, e, deep + 1);
            p = fnJWs(fnJPast(p, e, deep + 1), e);
            if (*p == ',')
                p = fnJWs(p + 1, e);
        }
        return;
    }
    else if (*p == 't' || *p == 'f' || *p == 'n')
        for (const char *w = *p == 't' ? "TRUE" : *p == 'f' ? "FALSE" : "NULL"; *w != 0; w++)
            fnJOut(u, (uint8_t)*w);
    else
        fnJNumber(u, p, end);
    fnJEnd(u);
}

// ---------------------------------------------------------------------------
// TCP and UDP
// ---------------------------------------------------------------------------
#define FN_SOCK     2                       // Theirs: this one and the next (napp_tnfs.inl's, which has them when nothing runs).

static int fnSocket(void)
{
    for (int s = FN_SOCK; s < FN_SOCK + 2; s++)
    {
        bool used = false;
        for (int i = 0; i < FN_ALL; i++)
            used = used || ((fnU[i].proto == FP_TCP || fnU[i].proto == FP_UDP) && fnU[i].up && fnU[i].sock == s);
        if (!used)
            return s;
    }
    return -1;
}

static void fnPump(t_FnUnit *u)             // What came for it, into rx.
{
    uint32_t now = napp->millis(), got = 0;
    if (!u->up || now - u->pumped < 3)
        return;
    u->pumped = now;
    if (u->proto == FP_UDP)
    {
        if (u->rxAt < u->rxN)               // One datagram at a time.
            return;
        uint32_t from = 0;
        uint16_t port = 0;
        if (nnRecvFrom(u->sock, fnBuf, 1500, &from, &port, &got) && got > 0)
        {
            memcpy(u->rx, fnBuf, got);
            u->rxAt   = 0;
            u->rxN    = fnToComputer(u->rx, got, u);
            u->fromIp = u->ip = from;       // Answers go back to who sent it.
            u->fromPort = u->port = port;
        }
        return;
    }
    if (u->rxAt > 0)
    {
        memmove(u->rx, u->rx + u->rxAt, u->rxN - u->rxAt);
        u->rxN -= u->rxAt;
        u->rxAt = 0;
    }
    if (u->rxN + NN_CHUNK > FN_RX)          // The computer is slow: the network waits.
        return;
    if (!nnRecv(u->sock, fnBuf, NN_CHUNK, &got))
        got = 0;
    if (got > 0)
    {
        memcpy(u->rx + u->rxN, fnBuf, got);
        u->rxN += fnToComputer(u->rx + u->rxN, got, u);
        return;
    }
    uint8_t st = 0;
    if (nnSocket(u->sock, 0x20, 0, 0, 0, &st) && st != 0x17)
    {
        nnClose(u->sock);                   // The other side has gone, and all it said is had.
        u->up = false;
    }
}

static int fnOpenRaw(t_FnUnit *u)           // 0, or the error.
{
    int     s = fnSocket();
    uint8_t st = 0;
    if (s < 0 || !nnReady())
        return s < 0 ? FE_GENERAL : FE_NOCONN;
    if (u->proto == FP_TCP && u->host[0] == 0)
        return FE_NOTIMP;                   // A server.
    u->ip = u->host[0] != 0 ? fnIp(u->host) : 0;
    if (u->host[0] != 0 && u->ip == 0)
        return FE_REFUSED;
    if (u->proto == FP_TCP ? !nnOpen((uint8_t)s, u->ip, u->port) :
        !nnSocket((uint8_t)s, 0x01, 2, 0, 0, &st) || st != 0x22 ||
        (u->host[0] == 0 && (!nnSocket((uint8_t)s, 0x02, 2, 0, u->port, &st) || st != 0x22)))      // No host: the port is ours.
        return FE_REFUSED;
    u->sock = (uint8_t)s;
    u->up   = true;
    return 0;
}

// ---------------------------------------------------------------------------
// The stream
// ---------------------------------------------------------------------------
#define FN_STREAM   (&fnU[FN_UNITS])
static bool     fnStreamOn;
static uint8_t  fnStreamRate;               // AUDF3: its speed.
static uint8_t  fnStreamTx[256] NN_BIG;
static uint32_t fnStreamTxN;

static void fnShut(t_FnUnit *u);

static void fnStreamPump(void)
{
    t_FnUnit *u = FN_STREAM;
    if (!fnStreamOn)
        return;
    if (fnStreamTxN > 0 && u->up)
    {
        memcpy(fnBuf, fnStreamTx, fnStreamTxN);
        if (u->proto == FP_TCP)
            nnSend(u->sock, fnBuf, fnStreamTxN, NULL);
        else
            nnSendTo(u->sock, u->ip, u->port, fnBuf, fnStreamTxN, NULL);
    }
    fnStreamTxN = 0;
    if (u->rxAt == u->rxN || (u->proto == FP_TCP && napp->millis() - u->pumped >= 8))
        fnPump(u);
}

static void fnStreamOut(uint8_t c)
{
    if (fnStreamTxN == sizeof(fnStreamTx))
        fnStreamPump();
    fnStreamTx[fnStreamTxN++] = c;
}

static int fnStreamIn(void)
{
    t_FnUnit *u = FN_STREAM;
    return u->rxAt < u->rxN ? u->rx[u->rxAt++] : -1;
}

// "host", 0, flags (1 TCP, 2 say REGISTER), AUDF3. The port has its high byte first. "STOP" and port 0: off.
static int fnStream(const uint8_t *in, uint32_t n)
{
    t_FnUnit *u = FN_STREAM;
    size_t    l;
    fnShut(u);
    fnStreamOn  = false;
    fnStreamTxN = 0;
    if (n < 64)
        return FN_ERR;
    fnText(u->host, 64, in, 64);
    u->port = (uint16_t)(fnC.a1 << 8 | fnC.a2);
    if (u->port == 0)
        return FN_OK;
    l = strlen(u->host);
    uint8_t flags = l < 63 ? in[l + 1] : 0;
    fnStreamRate = l < 62 ? in[l + 2] : 39;
    u->proto = flags & 1 ? FP_TCP : FP_UDP;
    u->trans = 0;
    fnLog("stream:", u->host);
    fnStreamOn = fnOpenRaw(u) == 0;
    if (!fnStreamOn)
    {
        fnLog("no stream from", u->host);
        u->proto = FP_NONE;
        return FN_OK;                       // As FujiNet: the program sees that nothing comes.
    }
    if (flags & 2)
    {
        memcpy(fnStreamTx, "REGISTER", 8);
        fnStreamTxN = 8;
    }
    return FN_OK;
}

// ---------------------------------------------------------------------------
// The network devices' commands
// ---------------------------------------------------------------------------
static void fnShut(t_FnUnit *u)
{
    if (u->up && (u->proto == FP_TCP || u->proto == FP_UDP))
        nnClose(u->sock);
    u->up    = false;
    u->proto = FP_NONE;
    u->rxN = u->rxAt = u->jsN = u->outN = u->hsetN = u->hwantN = u->hgotN = u->hcur = 0;
    u->code = 0;
    u->chan = FC_BODY;
    u->json = u->param = 0;
    u->jsonBad = false;
    u->err  = FE_NOCONN;
}

static int fnReply(const void *d, uint32_t n)
{
    fnAns  = d;
    fnAnsN = n;
    return FN_OK;
}

static int fnOpen(t_FnUnit *u, const uint8_t *in, uint32_t n)
{
    char     spec[300], got[260];
    size_t   to = 0;
    fnShut(u);
    fnText(got, sizeof(got), in, n);
    const char *s = fnPastN(got);
    if (!fnHasScheme(s))
    {
        napp_strlcpy(spec, u->prefix, sizeof(spec));
        to = strlen(spec);
    }
    for (; *s != 0 && *s != '*' && to + 1 < sizeof(spec); s++)
        if (*s > ' ' && *s < 127)
            spec[to++] = *s;
    if (to > 0 && spec[to - 1] == '.')      // Some of the Atari's DOSes add one.
        to--;
    spec[to] = 0;
    u->mode  = fnC.a1;
    u->trans = u->over == 0xFF ? 0 : (fnC.a2 | u->over) & 0x7F;
    u->eol   = FN_EOL;
    if (u->rate == 0)
        u->rate = 100;
    int e = fnUrl(u, spec, u->mode == 4 || u->mode == 8);
    if (e == 0 && u->proto == FP_HTTP)
        e = u->host[0] == 0 ? FE_SPEC : fnMethod(u) == NULL ? FE_NOTIMP : 0;
    else if (e == 0)
        e = fnOpenRaw(u);
    fnLog(e != 0 ? "cannot open" : "open", spec);
    if (e != 0)
    {
        u->proto = FP_NONE;
        u->err   = (uint8_t)e;
        return FN_ERR;
    }
    u->err  = FN_OK;
    u->seen = napp->millis();
    return FN_OK;
}

static int fnStatus(t_FnUnit *u)
{
    uint32_t have;
    uint8_t  conn = 0, err = u->err;
    if (u->proto == FP_TCP || u->proto == FP_UDP)
        fnPump(u);
    have = u->rxN - u->rxAt;
    if (u->proto == FP_TCP)
    {
        conn = u->up;
        if (!u->up)
            err = FE_EOF;
    }
    else if (u->proto == FP_UDP)
        conn = 1;
    else if (u->proto == FP_HTTP)
    {
        if (u->chan == FC_GET)
            err = u->hcur >= u->hwantN && err == FN_OK ? FE_EOF : err;
        else if (u->chan != FC_BODY)
            err = FN_OK;
        else if (have == 0 && err == FN_OK)
            err = FE_EOF;
    }
    if (u->jsonBad)
        err = FE_JSON;
    if (have > 65535)
        have = 65535;
    fnSmall[0] = (uint8_t)have;
    fnSmall[1] = (uint8_t)(have >> 8);
    fnSmall[2] = conn;
    fnSmall[3] = err;
    u->seen = napp->millis();
    return fnReply(fnSmall, 4);
}

static int fnRead(t_FnUnit *u, uint32_t n)
{
    if (u->proto == FP_NONE || n == 0)
        return FN_ERR;
    if (u->proto == FP_HTTP && u->chan == FC_GET)           // The next of the headers wanted, as a line.
    {
        if (u->hcur >= u->hwantN)
            return FN_ERR;
        const char *v = fnHeader(u, u->hwant + u->hcur);
        uint32_t    i = 0;
        u->hcur += (uint32_t)strlen(u->hwant + u->hcur) + 1;
        for (; v != NULL && v[i] != 0 && v[i] != '\r' && v[i] != '\n' && i + 2 < sizeof(fnSmall); i++)
            fnSmall[i] = (uint8_t)v[i];
        fnSmall[i++] = FN_EOL;
        return fnReply(fnSmall, i < n ? i : n);
    }
    if (u->proto == FP_HTTP && u->chan != FC_BODY)
    {
        u->err = FE_WRONLY;
        return FN_ERR;
    }
    if (u->rxAt >= u->rxN && u->proto != FP_HTTP)
    {
        fnPump(u);
        if (u->rxAt >= u->rxN && u->up && napp->millis() - fnC.t0 < 1000)
            return FN_PENDING;
    }
    uint32_t have = u->rxN - u->rxAt;
    if (have == 0)
    {
        if (u->proto != FP_HTTP)
            u->err = FE_SOCKTIME;
        return FN_ERR;
    }
    if (n > have)
        n = have;
    fnReply(u->rx + u->rxAt, n);
    u->rxAt += n;                           // The bytes stay where they are until the next command.
    if (u->proto != FP_HTTP)
        u->err = FN_OK;
    return FN_OK;
}

static int fnWrite(t_FnUnit *u, const uint8_t *in, uint32_t n)
{
    if (u->proto == FP_NONE || n == 0)
        return FN_ERR;
    if (u->proto == FP_HTTP)
    {
        uint32_t len = n;
        switch (u->chan)
        {
        case FC_BODY: case FC_POST:
            if (u->chan == FC_BODY ? u->mode != 8 : fnMethod(u)[0] != 'P')
            {
                u->err = FE_CMD;
                return FN_ERR;
            }
            if (u->outN + n + (u->trans == 3 ? n : 0) + 2 > FN_OUT)
                return FN_ERR;
            u->outN = fnFromComputer(u->out, u->outN, FN_OUT, in, n, u);
            return FN_OK;
        case FC_COLLECT:
            while (len > 0 && (in[len - 1] == FN_EOL || in[len - 1] == 13 || in[len - 1] == 10 || in[len - 1] == 0))
                len--;
            if (u->hwantN + len + 1 > FN_HDR || len == 0)
                return FN_ERR;
            memcpy(u->hwant + u->hwantN, in, len);
            u->hwant[u->hwantN + len] = 0;
            u->hwantN += len + 1;
            return FN_OK;
        case FC_SET:
        {
            uint32_t i = 0;
            while (i < len && in[i] != FN_EOL && in[i] != 13 && in[i] != 10 && in[i] != 0)
                i++;
            if (memchr(in, ':', i) == NULL || u->hsetN + i + 2 > FN_HDR)
                return FN_ERR;
            memcpy(u->hset + u->hsetN, in, i);
            memcpy(u->hset + u->hsetN + i, "\r\n", 2);
            u->hsetN += i + 2;
            return FN_OK;
        }
        }
        u->err = FE_RDONLY;
        return FN_ERR;
    }
    if (!u->up || (u->proto == FP_UDP && u->ip == 0))
    {
        u->err = FE_NOCONN;
        return FN_ERR;
    }
    n = fnFromComputer(fnBuf, 0, sizeof(fnBuf), in, n, u);
    for (uint32_t at = 0; at < n;)
    {
        uint32_t part = u->proto == FP_TCP && n - at > 4096 ? 4096 : n - at;
        if (u->proto == FP_TCP ? !nnSend(u->sock, fnBuf + at, part, NULL) : !nnSendTo(u->sock, u->ip, u->port, fnBuf + at, part, NULL))
        {
            u->err = FE_SOCKTIME;
            return FN_ERR;
        }
        at += part;
    }
    u->err = FN_OK;
    return FN_OK;
}

static int fnChdir(t_FnUnit *u, const uint8_t *in, uint32_t n)
{
    char        got[260];
    char       *pre = u->prefix;
    fnText(got, sizeof(got), in, n);
    const char *s = fnPastN(got);
    char       *path = strstr(pre, "://");
    path = path != NULL ? strchr(path + 3, '/') : NULL;
    if (*s == 0)
        pre[0] = 0;
    else if (strcmp(s, "..") == 0 || strcmp(s, "<") == 0)
    {
        size_t i = strlen(pre);
        if (path != NULL && i > (size_t)(path - pre) + 1)
        {
            for (i--; pre[i - 1] != '/'; i--)
                ;
            pre[i] = 0;
        }
    }
    else
    {
        if (fnHasScheme(s))
            pre[0] = 0;
        else if ((*s == '/' || *s == '>') && path != NULL)
            path[0] = 0;
        if (*s == '>')
            s = "/";
        if (strlen(pre) + strlen(s) + 2 > sizeof(u->prefix))
            return FN_ERR;
        strcat(pre, s);
        if (pre[strlen(pre) - 1] != '/')
            strcat(pre, "/");
    }
    return FN_OK;
}

static uint8_t fnDirection(uint8_t cmd)     // DSTATS for a command.
{
    if (memchr("\x43\x50\x41\x63\xFC\x54\x5A\xFB\x4D\x72", cmd, 10) != NULL)
        return 0x00;
    if (memchr("\x3F\x52\x53\x30\x26", cmd, 5) != NULL)
        return 0x40;
    if (memchr("\x4F\x57\x2C\x51\xFD\xFE\x20\x21\x23\x24\x2A\x2B\x44\x25\x4C", cmd, 15) != NULL)
        return 0x80;
    return 0xFF;
}

static int fnNet(t_FnUnit *u)
{
    const uint8_t *in = fnInBuf;
    uint32_t       n = fnC.n, aux = fnC.a1 | (uint32_t)fnC.a2 << 8;
    char           text[260];

    // What asks for the server's answer has it first.
    if (u->proto == FP_HTTP && u->code == 0 &&
        (((fnC.cmd == 'S' || fnC.cmd == 'R') && (u->chan == FC_BODY || u->chan == FC_GET)) || fnC.cmd == 'P' || (fnC.cmd == 'C' && u->mode == 8)))
    {
        fnTxStart(u);
        return FN_PENDING;
    }
    switch (fnC.cmd)
    {
    case 'O': return fnOpen(u, in, n);
    case 'C':
    {
        bool bad = u->proto == FP_HTTP && u->code != 0 && u->err != FN_OK;
        uint8_t err = u->err;
        fnShut(u);
        if (bad)
            u->err = err;
        return bad ? FN_ERR : FN_OK;
    }
    case 'S': return fnStatus(u);
    case 'R': return fnRead(u, aux);
    case 'W': return fnWrite(u, in, aux < n ? aux : n);
    case 'M':                               // HTTP: what reads and writes are for.
        if (u->proto != FP_HTTP)
            return FN_NAK;
        if (fnC.a2 > FC_POST)
        {
            u->err = FE_CMD;
            return FN_ERR;
        }
        u->chan = fnC.a2;
        if (u->chan == FC_GET)
            u->hcur = 0;
        return FN_OK;
    case 0xFC:                              // The parser: none, or JSON.
        if (u->proto == FP_NONE || fnC.a2 > 1)
            return FN_ERR;
        u->json    = fnC.a2 ? FN_EOL : 0;       // The programs look for the computer's own end of a line.
        u->jsonBad = false;
        return FN_OK;
    case 0xFB:
        if (u->proto == FP_NONE || u->json == 0 || fnC.a1 > 1)
            return FN_ERR;
        if (fnC.a1 == 0)
            u->param = fnC.a2;
        else
            u->json = fnC.a2;
        return FN_OK;
    case 'P':
        if (u->proto == FP_NONE || u->json == 0)
            return FN_ERR;
        if (u->proto != FP_HTTP)
            fnPump(u);
        u->jsN = u->rxN - u->rxAt;
        memcpy(u->js, u->rx + u->rxAt, u->jsN);
        u->rxAt = u->rxN = 0;
        u->jsonBad = fnJPast(u->js, u->js + u->jsN, 0) == NULL;
        if (u->jsonBad)
            u->jsN = 0;
        return u->jsonBad ? FN_ERR : FN_OK;
    case 'Q':
    {
        if (u->proto == FP_NONE || u->json == 0)
            return FN_ERR;
        const uint8_t *v;
        fnText(text, sizeof(text), in, n);
        if (fnC.a2 != 0)
            u->param = fnC.a2;
        if (u->rxAt == u->rxN)
            u->rxAt = u->rxN = 0;
        v = u->jsN > 0 ? fnJFind(u->js, u->js + u->jsN, fnPastN(text)) : NULL;
#ifdef FN_PETSCII
        uint32_t was = u->rxN;
#endif
        if (v != NULL)
            fnJValue(u, v, u->js + u->jsN, 0);
#ifdef FN_PETSCII
        for (; was < u->rxN; was++)
            u->rx[was] = fnPetOf(u->rx[was]);
#endif
        return FN_OK;
    }
    case 'T':
        u->over = fnC.a2;
        return FN_OK;
    case 'Z':
        u->rate = fnC.a1 != 0 ? fnC.a1 : 1;
        return FN_OK;
    case 'L':
        u->eol = n > 0 && in[0] != 0 ? in[0] : FN_EOL;
        return FN_OK;
    case ',': return fnChdir(u, in, n);
    case '0':
        memset(fnSmall, 0, 256);
        snprintf((char *)fnSmall, 255, "%s%c", u->prefix, FN_EOL);
        return fnReply(fnSmall, 256);
    case 0xFD: case 0xFE: return FN_OK;     // A name and password: nothing here has them.
    case 0xFF:
        fnSmall[0] = fnDirection(fnC.a1);
        return fnReply(fnSmall, 1);
    case 'D':                               // UDP: "N:host:port".
    {
        if (u->proto != FP_UDP)
            return FN_NAK;
        fnText(text, sizeof(text), in, n);
        char *h = strchr(text, ':'), *p = strrchr(text, ':');
        if (h == NULL || h == p)
            return FN_ERR;
        *p++ = 0;
        uint32_t ip = fnIp(h + 1);
        if (ip == 0 || atoi(p) == 0)
            return FN_ERR;
        u->ip   = ip;
        u->port = (uint16_t)atoi(p);
        return FN_OK;
    }
    case 'r':
        if (u->proto != FP_UDP)
            return FN_NAK;
        memset(fnSmall, 0, 256);
        snprintf((char *)fnSmall, 256, "%s:%u%c", nnText(u->fromIp), (unsigned)u->fromPort, FN_EOL);
        return fnReply(fnSmall, 256);
    case '&':
        fnSmall[0] = (uint8_t)u->rxAt, fnSmall[1] = (uint8_t)(u->rxAt >> 8), fnSmall[2] = (uint8_t)(u->rxAt >> 16);
        return fnReply(fnSmall, 3);
    case '%':                               // In what was had.
    {
        uint32_t at = n >= 3 ? in[0] | (uint32_t)in[1] << 8 | (uint32_t)in[2] << 16 : 0;
        if (u->proto != FP_HTTP || u->json != 0 || u->code == 0 || at > u->rxN)
            return FN_ERR;
        u->rxAt = at;
        return FN_OK;
    }
    }
    return FN_NAK;
}

// ---------------------------------------------------------------------------
// The FUJI device
// ---------------------------------------------------------------------------
#define FN_HOSTS    8
#define FN_DISKS    8
static char    fnHost[FN_HOSTS][32] NN_BIG;
static struct { uint8_t host, mode; char file[36]; } fnDisk[FN_DISKS] NN_BIG;
static char    fnFull[FN_DISKS][256] FN_FAR;
static uint8_t fnKey[6];                    // The app key that is open: creator (2), app, key, mode.
static bool    fnKeyOpen;

static void fnKeyPath(char *t, size_t size) // Where a FujiNet has them on its card.
{
    snprintf(t, size, "FujiNet/%04x%02x%02x.key", (unsigned)(fnKey[0] | fnKey[1] << 8), fnKey[2], fnKey[3]);
}

static int fnFuji(void)
{
    const uint8_t *in = fnInBuf;
    uint32_t       n = fnC.n;
    char           path[60];
    uint8_t       *o = fnSmall;
    memset(o, 0, 640);
    switch (fnC.cmd)
    {
    case 0xFF: case 0xDB: case 0xE6: case 0xE9: case 0xD5: case 0xD9:
        if (fnC.cmd == 0xDB)
            fnKeyOpen = false;
        return FN_OK;
    case 0xF0:
        return fnStream(in, n);
    case 0x53:                              // Status
        return fnReply(o, 4);
    case 0xEA:
        o[0] = 1;
        return fnReply(o, 1);
    case 0xFA:                              // Joined to the WiFi: 3, or not: 6.
        o[0] = nnReady() ? 3 : 6;
        return fnReply(o, 1);
    case 0xFE:                              // The WiFi's name, and no password.
        strcpy((char *)o, "picoZ80");
        return fnReply(o, 97);
    case 0xE8: case 0xC4:                   // How it is set up. Its version last (15), then all of it as text.
    {
        bool    up = nnReady();
        uint8_t mac[6] = { 0 };
        if (up)
            nnCfg((uint8_t *)&nnIp, (uint8_t *)&nnRouter, (uint8_t *)&nnMask, mac);
        strcpy((char *)o, up ? "picoZ80" : "NOT CONNECTED");
        strcpy((char *)o + 33, "picoZ80");
        memcpy(o + 97, &nnIp, 4);
        memcpy(o + 101, &nnRouter, 4);
        memcpy(o + 105, &nnMask, 4);
        memcpy(o + 109, &nnRouter, 4);
        memcpy(o + 113, mac, 6);
        strcpy((char *)o + 125, "1.5-picoZ80");
        if (fnC.cmd == 0xE8)
            return fnReply(o, 140);
        strcpy((char *)o + 140, nnText(nnIp));
        strcpy((char *)o + 156, nnText(nnRouter));
        strcpy((char *)o + 172, nnText(nnMask));
        strcpy((char *)o + 188, nnText(nnRouter));
        snprintf((char *)o + 204, 18, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        return fnReply(o, 240);
    }
    case 0xF4:
        return fnReply(fnHost, sizeof(fnHost));
    case 0xF3:
        memcpy(fnHost, in, n < sizeof(fnHost) ? n : sizeof(fnHost));
        for (int i = 0; i < FN_HOSTS; i++)
            fnHost[i][31] = 0;
        return FN_OK;
    case 0xF2:
        return fnReply(fnDisk, sizeof(fnDisk));
    case 0xF1:
        memcpy(fnDisk, in, n < sizeof(fnDisk) ? n : sizeof(fnDisk));
        for (int i = 0; i < FN_DISKS; i++)
        {
            fnDisk[i].file[35] = 0;
            if (fnDisk[i].file[0] == 0)
                fnFull[i][0] = 0;
        }
        return FN_OK;
    case 0xE2:                              // A disk slot's whole path: which slot, its host and mode.
        if (fnC.a1 >= FN_DISKS)
            return FN_ERR;
        fnText(fnFull[fnC.a1], sizeof(fnFull[0]), in, n);
        fnDisk[fnC.a1].host = fnC.a2 >> 4;
        fnDisk[fnC.a1].mode = fnC.a2 & 15;
        napp_strlcpy(fnDisk[fnC.a1].file, fnFull[fnC.a1], sizeof(fnDisk[0].file));
        return FN_OK;
    case 0xDA:
        if (fnC.a1 >= FN_DISKS)
            return FN_ERR;
        return fnReply(fnFull[fnC.a1], 256);
    case 0xF9:
        return fnC.a1 < FN_HOSTS && fnHost[fnC.a1][0] != 0 ? FN_OK : FN_ERR;
    case 0xD7: case 0xF8:                   // A disk mounted: drive 1 only.
    {
        int d = fnC.cmd == 0xD7 ? 0 : fnC.a1;
        if (fnC.cmd == 0xD7 && fnDisk[0].file[0] == 0)
            return FN_OK;
        if (d != 0 || fnDisk[0].host >= FN_HOSTS || fnHost[fnDisk[0].host][0] == 0)
            return FN_ERR;
        for (int i = 0; i < FN_ALL; i++)    // The sockets are the server's now.
            if (fnU[i].up)
                fnShut(&fnU[i]);
        fnDrop();
        return FN_MOUNT(fnHost[fnDisk[0].host], fnFull[0][0] != 0 ? fnFull[0] : fnDisk[0].file) ? FN_OK : FN_ERR;
    }
    case 0xD6:                              // What is booted next: 2 the lobby. CONFIG (0) is not here: no disk.
        if (fnC.a1 == 0)
            return FN_MOUNT(NULL, NULL) ? FN_OK : FN_ERR;
        if (fnC.a1 != 2)
            return FN_OK;
        for (int i = 0; i < FN_ALL; i++)
            if (fnU[i].up)
                fnShut(&fnU[i]);
        fnDrop();
        return FN_MOUNT(FN_LOBBY_HOST, FN_LOBBY_PATH) ? FN_OK : FN_ERR;
    case 0xDC:                              // An app key: 64 bytes a program keeps.
        if (n < 6 || (in[0] | in[1]) == 0)
            return FN_ERR;
        memcpy(fnKey, in, 6);
        fnKeyOpen = true;
        return FN_OK;
    case 0xDD:
        if (fnKeyOpen && fnKey[4] != 1)
        {
            fnKeyPath(path, sizeof(path));
            int got = napp->sdRead(path, 0, o + 2, fnKey[4] == 2 ? 256 : 64);
#if defined(FN_RAWKEY) && FN_RAWKEY == 1
            return fnReply(o + 2, got > 0 ? (uint32_t)got : 0);
#endif
            if (got > 0)
                o[0] = (uint8_t)got, o[1] = (uint8_t)(got >> 8);
        }
#if defined(FN_RAWKEY) && FN_RAWKEY == 1
        return fnReply(o, 0);
#elif defined(FN_RAWKEY)
        return fnReply(o, 2u + o[0]);
#endif
        return fnReply(o, fnKey[4] == 2 ? 258 : 66);
    case 0xDE:
    {
#ifdef FN_RAWKEY
        uint32_t len = n;
#else
        uint32_t len = fnC.a1 | (uint32_t)fnC.a2 << 8;
#endif
        if (!fnKeyOpen || fnKey[4] != 1)
            return FN_ERR;
        fnKeyOpen = false;
        if (len > 64)
            len = 64;
        fnKeyPath(path, sizeof(path));
        return napp->sdWrite(path, in, len < n ? len : n) ? FN_OK : FN_ERR;
    }
    case 0xD3:
        for (int i = 0; i < 4; i++)
            o[i] = (uint8_t)(napp->micros() * 0x9E3779B1u >> (8 + i * 5));
        return fnReply(o, 4);
    case 0xBB:                              // A GUID
    {
        uint8_t r[16];
        tlsSeed(r, 16);
        for (int i = 0, at = 0; i < 16; i++)
        {
            if (i == 4 || i == 6 || i == 8 || i == 10)
                o[at++] = '-';
            at += snprintf((char *)o + at, 4, "%02x", i == 6 ? (r[i] & 15) | 0x40 : i == 8 ? (r[i] & 63) | 0x80 : r[i]);
        }
        return fnReply(o, 37);
    }
    }
    return FN_NAK;
}

static int fnClock(void)                    // The time, UTC, in the ways that it can be had. The zone cannot be set.
{
    uint8_t how = fnC.cmd == 0x93 || fnC.cmd == 0x9A ? 'A' : fnC.cmd != 't' && fnC.cmd >= 'a' && fnC.cmd <= 'z' ? fnC.cmd - 32 : fnC.cmd;
    if (how == 'G')
        return fnReply((const uint8_t *)"UTC", 4);
    if (how == 'L')
        return fnReply((const uint8_t *)"\4", 1);
    if (how == 0 || strchr("ATMPSIZ", how) == NULL)
        return FN_NAK;
    uint64_t t = nnReady() ? nnTime() : 0;
    if (t == 0)
        return FN_ERR;
    uint32_t s = (uint32_t)(t % 86400), z = (uint32_t)(t / 86400) + 719468;
    uint32_t era = z / 146097, doe = z % 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153, m = mp < 10 ? mp + 3 : mp - 9;
    uint32_t y = yoe + era * 400 + (m <= 2);
    uint32_t d = doy - (153 * mp + 2) / 5 + 1;
    if (how == 'S' || how == 'I' || how == 'Z')
    {
        snprintf((char *)fnSmall, 64, how == 'S' ? "%04u%02u%02u0%02u%02u%02u000" : "%04u-%02u-%02uT%02u:%02u:%02u+0000", (unsigned)y,
                 (unsigned)m, (unsigned)d, (unsigned)(s / 3600), (unsigned)(s / 60 % 60), (unsigned)(s % 60));
        uint32_t len = strlen((char *)fnSmall);
#ifdef FN_PETSCII
        for (uint32_t i = 0; i < len; i++)
            fnSmall[i] = fnPetOf(fnSmall[i]);
#endif
        return fnReply(fnSmall, len + 1);
    }
    if (how == 'P')                         // ProDOS's.
    {
        fnSmall[0] = (uint8_t)(d + (m << 5));
        fnSmall[1] = (uint8_t)((y % 100 << 1) + (m >> 3));
        fnSmall[2] = (uint8_t)(s / 60 % 60);
        fnSmall[3] = (uint8_t)(s / 3600);
        return fnReply(fnSmall, 4);
    }
    if (how != 'A')
    {
        fnSmall[0] = (uint8_t)(y / 100);
        fnSmall[1] = (uint8_t)(y % 100);
        fnSmall[2] = (uint8_t)m;
        fnSmall[3] = (uint8_t)d;
        fnSmall[4] = (uint8_t)(s / 3600);
        fnSmall[5] = (uint8_t)(s / 60 % 60);
        fnSmall[6] = (uint8_t)(s % 60);
        fnSmall[7] = 0;
        return fnReply(fnSmall, how == 'M' ? 8 : 7);
    }
    fnSmall[0] = (uint8_t)d;                // APE's.
    fnSmall[1] = (uint8_t)m;
    fnSmall[2] = (uint8_t)(y % 100);
    fnSmall[3] = (uint8_t)(s / 3600);
    fnSmall[4] = (uint8_t)(s / 60 % 60);
    fnSmall[5] = (uint8_t)(s % 60);
    return fnReply(fnSmall, 6);
}

// ---------------------------------------------------------------------------
// The emulator's side
// ---------------------------------------------------------------------------
static void fnReset(void)                   // The machine is turned on: nothing is open. The slots stay.
{
    if (fnInBuf == NULL)
        return;
    fnC.tx = false;
    fnStreamOn = false;
    for (int i = 0; i < FN_ALL; i++)
    {
        fnShut(&fnU[i]);
        fnU[i].prefix[0] = 0;
        fnU[i].rate = fnU[i].over = 0;
    }
    fnDrop();
}

static void fnInit(uint8_t *work)
{
    memset(fnU, 0, sizeof(fnU));
    memset(fnFull, 0, sizeof(fnFull));
    memset(fnNames, 0, sizeof(fnNames));
    memset(fnHost, 0, sizeof(fnHost));
    memset(fnDisk, 0, sizeof(fnDisk));
    for (int i = 0; i < FN_ALL; i++, work += FN_UNIT)
    {
        fnU[i].rx    = work;
        fnU[i].js    = work + FN_RX;
        fnU[i].out   = work + FN_RX * 2;
        fnU[i].hset  = (char *)work + FN_RX * 2 + FN_OUT;
        fnU[i].hwant = fnU[i].hset + FN_HDR;
        fnU[i].hgot  = fnU[i].hwant + FN_HDR;
        fnU[i].hgot[0] = 0;
        fnU[i].err   = FE_NOCONN;
    }
    for (int i = 0; i < FN_DISKS; i++)
        fnDisk[i].host = 0xFF;
    fnInBuf = work;
}

// A command for device dev (70h FUJI, 71h-78h the network's, 45h the clock) with what it brings at fnInBuf (n bytes):
// how it ended, or FN_PENDING.
static int fnPoll(void)
{
    if (fnC.tx && !fnTxStep())
        return FN_PENDING;
    fnAnsN = 0;
    if (fnC.dev == 0x70)
        return fnFuji();
    if (fnC.dev == 0x45)
        return fnClock();
    return fnNet(&fnU[fnC.dev - 0x71]);
}

static int fnStart(uint8_t dev, uint8_t cmd, uint8_t a1, uint8_t a2, uint32_t n)
{
    fnC.dev = dev;
    fnC.cmd = cmd;
    fnC.a1  = a1;
    fnC.a2  = a2;
    fnC.n   = n;
    fnC.t0  = napp->millis();
    if (fnC.tx)                             // RESET as it waited: that answer is not this one's.
        fnDrop();
    fnC.tx  = false;
    if (dev != 0x70 && dev != 0x45 && (dev < 0x71 || dev >= 0x71 + FN_UNITS))
        return FN_NODEV;
    if (nnSocket == NULL)
        nnReady();
    if (nnSocket == NULL)                   // Firmware without them.
        return FN_NODEV;
    return fnPoll();
}

// Whether PROCEED is pulled now: a unit has something to tell, and its program has not just been told.
static bool fnProceed(void)
{
    uint32_t now = napp->millis();
    bool     any = false;
    for (int i = 0; i < FN_UNITS; i++)
    {
        t_FnUnit *u = &fnU[i];
        if (u->proto == FP_NONE || now - u->seen < 5)
            continue;
        if (u->proto != FP_HTTP && now - u->pumped > 15)
            fnPump(u);
        bool tell = u->proto == FP_HTTP || u->rxAt < u->rxN || (u->proto == FP_TCP && !u->up);
        if (tell && ((int32_t)(u->seen - u->edge) > 0 || now - u->edge >= 2u * u->rate))
        {
            u->edge = now;
            any = true;
        }
    }
    return any;
}
#pragma GCC pop_options

// On buses where a command's data comes with its parameters before it, all as one (ComLynx, the Apple's SmartPort): how
// many of its n bytes are parameters.
__attribute__((unused)) static uint8_t fnParams(uint8_t dev, uint8_t cmd, uint32_t n)
{
    if (dev == 0x70)
        return cmd == 0xF0 ? 2 : cmd == 0xE2 ? 3 : cmd == 0xF7 ? 1 : n <= 2 ? (uint8_t)n : 0;
    if (cmd == 'W' || cmd == 'Q' || cmd == 'D' || cmd == 0xFF || (cmd >= ' ' && cmd <= ','))
        return 0;
    return n < 2 ? (uint8_t)n : 2;
}

