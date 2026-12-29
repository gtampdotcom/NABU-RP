// napp_net.inl - WiFi for a program: the ESP32's sockets (ESP_net*, src/include/ESP.h) found, a server on the own
// network found by a broadcast, names and the time asked for, and a file had by HTTP. HTTPS too with NN_TLS defined before
// it is included (napp_tls.inl). NN_ESC: the program's own nnEsc, for one that has the keys in another way.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC diagnostic ignored "-Wunused-function"     // A program takes what it wants of it.
#ifndef NN_BIG                              // Where the big buffers are: a program with little SRAM left puts them in PSRAM.
#define NN_BIG
#endif
#define NN_CHUNK    8192                    // What ESP_netRecv takes from a socket whatever was asked for: never less.

static bool (*nnCfg)(uint8_t *ip, uint8_t *gw, uint8_t *mask, uint8_t *mac);
static bool (*nnSocket)(uint8_t sock, uint8_t op, uint8_t proto, uint32_t ip, uint16_t port, uint8_t *status);
static bool (*nnSend)(uint8_t sock, uint8_t *data, uint32_t len, uint32_t *sent);
static bool (*nnRecv)(uint8_t sock, uint8_t *buf, uint32_t size, uint32_t *got);
static bool (*nnSendTo)(uint8_t sock, uint32_t ip, uint16_t port, const uint8_t *data, uint32_t len, uint32_t *sent);
static bool (*nnRecvFrom)(uint8_t sock, uint8_t *buf, uint32_t size, uint32_t *ip, uint16_t *port, uint32_t *got);
static uint8_t  nnBuf[NN_CHUNK] NN_BIG __attribute__((aligned(4)));
static uint32_t nnIp, nnMask, nnRouter;

// Addresses are in network order: the first byte is the lowest.
static const char *nnText(uint32_t ip)
{
    static char t[16];
    snprintf(t, sizeof(t), "%u.%u.%u.%u", (unsigned)(ip & 255), (unsigned)((ip >> 8) & 255), (unsigned)((ip >> 16) & 255), (unsigned)(ip >> 24));
    return t;
}

// Whether there is a network to use: the firmware has the calls, and the picoZ80 is joined to one.
static bool nnReady(void)
{
    nnCfg      = napp_sym("ESP_netCfg");
    nnSocket   = napp_sym("ESP_netSocket");
    nnSend     = napp_sym("ESP_netSend");
    nnRecv     = napp_sym("ESP_netRecv");
    nnSendTo   = napp_sym("ESP_netSendTo");
    nnRecvFrom = napp_sym("ESP_netRecvFrom");
    nnIp       = 0;
    return nnCfg != NULL && nnSocket != NULL && nnSend != NULL && nnRecv != NULL && nnSendTo != NULL && nnRecvFrom != NULL &&
           nnCfg((uint8_t *)&nnIp, (uint8_t *)&nnRouter, (uint8_t *)&nnMask, NULL) && nnIp != 0;
}

static void nnClose(uint8_t s)
{
    uint8_t st = 0;
    nnSocket(s, 0x10, 0, 0, 0, &st);
}

static bool nnOpen(uint8_t s, uint32_t ip, uint16_t port)
{
    uint8_t st = 0;
    if (!nnSocket(s, 0x01, 1, 0, 0, &st) || st != 0x13)
        return false;
    st = 0;
    if (nnSocket(s, 0x04, 1, ip, port, &st) && st == 0x17)  // Up to 5 seconds.
        return true;
    nnClose(s);
    return false;
}

// ESC, or a joystick's Left, since the last call.
#ifdef NN_ESC
static bool NN_ESC(void);
#define nnEsc() NN_ESC()
#else
static bool nnEsc(void)
{
    int k = key_get();
    return k == K_ESC || k == K_NO || k == K_LEFT;
}
#endif

// "ask" sent to the whole network; what answers with "reply" and a port number is the server. Two seconds at most.
static bool nnFind(uint16_t port, const char *ask, const char *reply, uint32_t *ip, uint16_t *itsPort)
{
    uint8_t  st   = 0;
    uint32_t rlen = (uint32_t)strlen(reply);
    bool     found = false, stop = false;
    if (!nnSocket(1, 0x01, 2, 0, 0, &st) || st != 0x22)
        return false;
    for (int i = 0; i < 4 && !found && !stop; i++)
    {
        uint32_t t0 = napp->millis();
        nnSendTo(1, nnIp | ~nnMask, port, (const uint8_t *)ask, (uint32_t)strlen(ask), NULL);
        while (!found && napp->millis() - t0 < 500 && !(stop = nnEsc()))
        {
            uint32_t from = 0, got = 0;
            uint16_t fp = 0;
            if (!nnRecvFrom(1, nnBuf, 512, &from, &fp, &got) || got <= rlen || got > 100 || memcmp(nnBuf, reply, rlen) != 0)
                continue;
            nnBuf[got] = 0;
            long p = strtol((const char *)nnBuf + rlen, NULL, 10);
            if (p > 0 && p < 65536)
            {
                *ip      = from;
                *itsPort = (uint16_t)p;
                found    = true;
            }
        }
    }
    nnClose(1);
    return found;
}

// What an UDP server answers to q: its length in nnBuf, 0 if nothing that good() takes. Two tries of two seconds.
static int nnAskUdp(uint32_t server, uint16_t port, const uint8_t *q, uint32_t len, bool (*good)(const uint8_t *q, uint32_t len, uint32_t got))
{
    uint8_t st = 0;
    int     n = 0;
    if (!nnSocket(1, 0x01, 2, 0, 0, &st) || st != 0x22)
        return 0;
    for (int i = 0; i < 2 && n == 0; i++)
    {
        uint32_t t0 = napp->millis();
        nnSendTo(1, server, port, q, len, NULL);
        while (n == 0 && napp->millis() - t0 < 2000 && !nnEsc())
        {
            uint32_t from = 0, got = 0;
            uint16_t fp = 0;
            if (nnRecvFrom(1, nnBuf, 1024, &from, &fp, &got) && got > 0 && from == server && good(q, len, got))
                n = (int)got;
        }
    }
    nnClose(1);
    return n;
}

static bool nnDnsGood(const uint8_t *q, uint32_t len, uint32_t got)
{
    return got >= len && memcmp(q, nnBuf, 2) == 0 && memcmp(q + 12, nnBuf + 12, len - 12) == 0;     // Its id and question.
}

// A name's address, from the router: 0 if none.
static uint32_t nnLookup(const char *name)
{
    static uint16_t id;
    uint8_t  q[120];
    uint32_t ip = 0;
    int      n = 12;
    if (strlen(name) > sizeof(q) - 20)
        return 0;
    id = (uint16_t)(id * 31 + napp->micros());
    memset(q, 0, sizeof(q));
    q[0] = (uint8_t)(id >> 8);
    q[1] = (uint8_t)id;
    q[2] = 1;                                               // Recursion wanted.
    q[5] = 1;                                               // One question.
    while (*name != 0)
    {
        int l = 0;
        while (name[l] != 0 && name[l] != '.')
            l++;
        q[n++] = (uint8_t)l;
        memcpy(q + n, name, (size_t)l);
        n    += l;
        name += l + (name[l] == '.');
    }
    n++;
    q[n + 1] = 1;                                           // A,
    q[n + 3] = 1;                                           // IN.
    n += 4;
    int size = nnAskUdp(nnRouter, 53, q, (uint32_t)n, nnDnsGood), at = n, count = size > 0 ? nnBuf[6] << 8 | nnBuf[7] : 0;
    for (int a = 0; a < count && ip == 0; a++)
    {
        while (at < size && nnBuf[at] != 0 && nnBuf[at] < 0xC0)
            at += nnBuf[at] + 1;
        at += at < size && nnBuf[at] >= 0xC0 ? 2 : 1;
        if (at + 10 > size)
            break;
        int type = nnBuf[at] << 8 | nnBuf[at + 1], l = nnBuf[at + 8] << 8 | nnBuf[at + 9];
        at += 10;
        if (type == 1 && l == 4 && at + 4 <= size)
            memcpy(&ip, nnBuf + at, 4);
        at += l;
    }
    return ip;
}

static bool nnNtpGood(const uint8_t *q, uint32_t len, uint32_t got)
{
    return got >= 48 && (nnBuf[0] & 7) == 4 && nnBuf[1] != 0 && nnBuf[1] < 16 && memcmp(nnBuf + 24, q + 40, 8) == 0;   // Our stamp is back.
}

// Seconds since 1970 (UTC): the ESP32's clock if it has been set, else a time server's. 0: not known.
static uint64_t nnAskTime(void)
{
    bool (*get)(uint64_t *epoch, bool *synced) = napp_sym("ESP_getTime");
    uint64_t t = 0;
    bool     set = false;
    if (get != NULL && get(&t, &set) && set && t > 1790000000u)     // Local time: some hours off, which is near enough.
        return t;
    uint8_t  q[48];
    uint32_t ip = nnLookup("pool.ntp.org");
    memset(q, 0, sizeof(q));
    q[0] = 0x23;                                            // Version 4, a client.
    uint64_t stamp = napp->micros() * 0x9E3779B97F4A7C15u;
    memcpy(q + 40, &stamp, 8);
    if (ip == 0 || nnAskUdp(ip, 123, q, sizeof(q), nnNtpGood) == 0)
        return 0;
    uint32_t s = (uint32_t)nnBuf[40] << 24 | (uint32_t)nnBuf[41] << 16 | (uint32_t)nnBuf[42] << 8 | nnBuf[43];
    return (uint64_t)(s - 2208988800u);                     // From 1900; right until 2106.
}

static uint64_t nnTime(void)
{
    static uint64_t t;
    static uint32_t at;
    if (t == 0)
    {
        t  = nnAskTime();
        at = napp->millis();
    }
    return t != 0 ? t + (napp->millis() - at) / 1000 : 0;
}

// Socket 0's, into nnBuf: how much, 0 nothing yet, -1 the link failed (what it held is lost), -2 closed.
static int nnTake(void)
{
    static uint32_t empty;
    uint32_t got = 0;
    uint8_t  st = 0;
    if (!nnRecv(0, nnBuf, NN_CHUNK, &got))
        return -1;
    if (got > 0)
        return (int)got;
    return (++empty & 15) == 0 && (!nnSocket(0, 0x20, 0, 0, 0, &st) || st != 0x17) ? -2 : 0;
}

#ifdef NN_TLS
#include "napp_tls.inl"
#endif

// A file of a web server, whole, into out: NULL, or what went wrong. tls: by HTTPS. step is called now and then with how
// much came. host: the name asked for (and the certificate's).
static const char *nnGet(bool tls, const char *host, uint32_t ip, uint16_t port, const char *path, uint8_t *out, uint32_t max, uint32_t *size,
                         void (*step)(uint32_t at, uint32_t size))
{
    static char head[2048];
    uint32_t    hlen = 0, at = 0, len = 0, last, shown;
    bool        body = false;
    const char *err = NULL;
    *size = 0;
#ifdef NN_TLS
    uint64_t now64 = tls ? nnTime() : 0;
    if (tls && now64 == 0)
        return "the date is not known";
#else
    if (tls)
        return "no HTTPS";
#endif
    if (!nnOpen(0, ip, port))
        return "no connection";
    int n = snprintf(head, sizeof(head), "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: picoZ80\r\nConnection: close\r\n\r\n", path, host);
#ifdef NN_TLS
    if (tls)
    {
        err = tlsOpen(host, now64);
        if (err == NULL)
            err = tlsWrite((const uint8_t *)head, (uint32_t)n);
    }
    else
#endif
    if (!nnSend(0, (uint8_t *)head, (uint32_t)n, NULL))
        err = "no answer";
    last = shown = napp->millis();
    while (err == NULL && (!body || at < len))
    {
        const uint8_t *p = nnBuf;
        uint32_t       now = napp->millis();
        int            got;
        if (now - shown > 200)
        {
            shown = now;
            if (nnEsc())
            {
                err = "stopped";
                break;
            }
            if (step != NULL && body)
                step(at, len);
        }
#ifdef NN_TLS
        got = tls ? tlsRead(&p) : nnTake();
#else
        got = nnTake();
#endif
        if (got <= 0)
        {
            if (got == -1)
                err = "the link failed";                    // From the start again.
            else if (got == -2)
                err = "cut short";
            else if (now - last > 8000)
                err = "no answer";
#ifdef NN_TLS
            if (got == -2 && tls && br_ssl_engine_last_error(&tlsC.eng) != BR_ERR_OK)
                err = tlsError();
#endif
            continue;
        }
        last = now;
        while (!body && got > 0)                            // The headers, to their empty line.
        {
            if (hlen >= sizeof(head) - 1)
            {
                err = "bad answer";
                break;
            }
            head[hlen++] = (char)*p++;
            got--;
            if (hlen < 4 || memcmp(head + hlen - 4, "\r\n\r\n", 4) != 0)
                continue;
            head[hlen] = 0;
            const char *c = head;
            bool        known = false;
            if (strncmp(head, "HTTP/1.", 7) != 0 || strncmp(head + 8, " 200", 4) != 0)
                err = "not there";
            while ((c = strchr(c, '\n')) != NULL)
                if (strncasecmp(++c, "Content-Length:", 15) == 0)
                {
                    len   = (uint32_t)strtoul(c + 15, NULL, 10);
                    known = true;
                }
            if (err == NULL && !known)
                err = "no size";
            if (err == NULL && len > max)
                err = "too big";
            if (err != NULL)
                break;
            body = true;
        }
        if (!body)
            continue;
        if ((uint32_t)got > len - at)
            got = (int)(len - at);
        memcpy(out + at, p, (size_t)got);
        at += (uint32_t)got;
    }
    nnClose(0);
    *size = at;
    return err;
}

// An address asked for on two rows of the screen, from *ip (or the own network's start): false if not changed, *ip 0 for
// "found by itself". A joystick with one button does: Left/Right to a digit or a word, Up/Down change the digit, the
// button goes on, or takes the word. Or it is typed, with its dots, and RETURN.
static bool nnAsk(int y, uint32_t *ip)
{
    static const char *const word[] = { "OK", "AUTO", "CANCEL" };
    char     d[12];                                         // Four numbers of three digits.
    uint32_t a = *ip != 0 ? *ip : nnIp & nnMask;
    int      pos = a != 0 ? 9 : 0, keyed = 0;               // Digits typed in this number.
    bool     typing = false;
    for (int i = 0; i < 4; i++)
    {
        int v = (int)(a >> (8 * i)) & 255;
        d[i * 3] = (char)(v / 100), d[i * 3 + 1] = (char)(v / 10 % 10), d[i * 3 + 2] = (char)(v % 10);
    }
    for (;;)
    {
        con_text(0, y, con_cols(), "PC:");
        con_at(4, y);
        for (int i = 0; i < 12; i++)
        {
            con_inverse(pos == i);
            con_putc('0' + d[i]);
            con_inverse(0);
            if (i % 3 == 2 && i < 11)
                con_putc('.');
        }
        for (int i = 0; i < 3; i++)
        {
            con_puts(i == 0 ? "  " : " ");
            con_inverse(pos == 12 + i);
            con_puts(word[i]);
            con_inverse(0);
        }
        con_text(0, y + 1, con_cols(), pos < 12 ? "Up/Down: digit  Left/Right: move" : pos == 12 ? "Use this address" : pos == 13 ? "Find the PC by itself" : "Leave it as it was");
        con_show();
        int  k = key_wait(), f = pos / 3;
        bool end = typing && (k == K_ENTER || k == K_YES);
        if (k == K_ESC || k == K_NO)
            return false;
        if ((k == '.' || end) && pos < 12 + (keyed == 3) && keyed > 0)
        {
            if (keyed == 3)                                 // The place is past the number already.
                f = (pos - 1) / 3;
            int v = 0;
            for (int i = 0; i < keyed; i++)
                v = v * 10 + d[f * 3 + i];
            if (f == 3 && k == '.')                         // It began at the last number: the whole address is coming.
            {
                f = 0;
                d[9] = d[10] = d[11] = 0;
            }
            d[f * 3] = (char)(v / 100), d[f * 3 + 1] = (char)(v / 10 % 10), d[f * 3 + 2] = (char)(v % 10);
            pos = f * 3 + 3;
        }
        if (end)
            pos = 12;
        if (k != '.' && !(k >= '0' && k <= '9'))
            keyed = 0;
        if (k == '.')
            keyed = 0;
        else if (k >= '0' && k <= '9' && pos < 12)
        {
            if (keyed == 3 || (keyed == 0 && pos % 3 != 0))
            {
                keyed = 0;
                pos  -= pos % 3;
            }
            d[pos++] = (char)(k - '0');
            keyed++;
            typing = true;
        }
        else if ((k == K_DEL || k == K_BS || k == K_LEFT))
            pos = pos > 0 ? pos - 1 : 14;
        else if (k == K_RIGHT)
            pos = pos < 14 ? pos + 1 : 0;
        else if ((k == K_UP || k == K_DOWN) && pos < 12)
        {
            int top = pos % 3 == 0 ? 2 : 9;
            d[pos] = (char)(k == K_UP ? (d[pos] >= top ? 0 : d[pos] + 1) : (d[pos] == 0 ? top : d[pos] - 1));
        }
        else if (k == K_ENTER || k == K_YES)
        {
            if (pos < 12)
                pos++;
            else if (pos == 14)
                return false;
            else if (pos == 13)
            {
                *ip = 0;
                return true;
            }
            else
            {
                int bad = -1;
                a = 0;
                for (int i = 0; i < 4; i++)
                {
                    int v = d[i * 3] * 100 + d[i * 3 + 1] * 10 + d[i * 3 + 2];
                    if (v > 255 || (v == 0 && (i == 0 || i == 3)))
                        bad = i;
                    a |= (uint32_t)(v & 255) << (8 * i);
                }
                if (bad < 0)
                {
                    *ip = a;
                    return true;
                }
                pos    = bad * 3;                           // To the number that cannot be.
                typing = false;
            }
        }
    }
}
