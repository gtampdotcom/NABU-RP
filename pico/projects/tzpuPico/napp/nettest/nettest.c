// nettest.c - the WiFi calls a program has (ESP_net*: sockets of the ESP32's), tried one after another: this board's
// address, the router's ping, a PC's server (server.py) found by a broadcast, a download and an upload with every byte
// checked, a name looked up, a web page asked for and a file had from GitHub by HTTPS. What it finds goes to the debug port too.
//   RETURN again   A the PC's address (kept)   ESC back to the menu
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp.h"
#define NN_TLS
#include "../napp_net.inl"

#define PORT        5817                    // server.py's, TCP and UDP.
#define CHUNK       8192                    // What ESP_netRecv always asks the ESP32 for: never a smaller buffer.
#define PAT         8209                    // The pattern's length (a prime: no chunk's size divides it).
#define DOWN_MAX    (4 * 1024 * 1024)
#define UP_LEN      (512 * 1024)
#define RUN_MS      10000                   // The longest a download takes.

enum { OP_OPEN = 0x01, OP_CONNECT = 0x04, OP_CLOSE = 0x10, OP_STATUS = 0x20 };
enum { P_TCP = 1, P_UDP = 2 };
enum { ST_UP = 0x17, ST_UDP = 0x22, ST_INIT = 0x13 };

static bool (*netCfg)(uint8_t *ip, uint8_t *gw, uint8_t *mask, uint8_t *mac);
static bool (*netSocket)(uint8_t sock, uint8_t op, uint8_t proto, uint32_t ip, uint16_t port, uint8_t *status);
static bool (*netSend)(uint8_t sock, uint8_t *data, uint32_t len, uint32_t *sent);
static bool (*netRecv)(uint8_t sock, uint8_t *buf, uint32_t size, uint32_t *got);
static bool (*netSendTo)(uint8_t sock, uint32_t ip, uint16_t port, const uint8_t *data, uint32_t len, uint32_t *sent);
static bool (*netRecvFrom)(uint8_t sock, uint8_t *buf, uint32_t size, uint32_t *ip, uint16_t *port, uint32_t *got);
static bool (*netPing)(uint32_t ip, uint32_t *ms);

static uint8_t  buf[CHUNK + 16] __attribute__((aligned(4)));
static uint8_t  pat[PAT + CHUNK];           // The pattern, and its start again: any chunk of it in one piece.
static int      row;
static bool     stop;

// ---------------------------------------------------------------------------
// The screen.
// ---------------------------------------------------------------------------
static void say(const char *name, const char *fmt, ...)
{
    char    v[80], line[120];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(v, sizeof(v), fmt, ap);
    va_end(ap);
    con_text(0, row, 13, name);
    con_text(13, row, con_cols() - 13, v);
    con_show();
    if (strcmp(v, "...") != 0)
    {
        snprintf(line, sizeof(line), "nettest: %s: %s", name, v);
        napp->log(line);
        row++;
    }
}

static const char *ipText(uint32_t ip)      // Its first byte is the lowest: network order.
{
    static char t[16];
    snprintf(t, sizeof(t), "%u.%u.%u.%u", (unsigned)(ip & 255), (unsigned)((ip >> 8) & 255), (unsigned)((ip >> 16) & 255), (unsigned)(ip >> 24));
    return t;
}

static bool ipParse(const char *s, uint32_t *ip)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++)
    {
        int n = 0, d = 0;
        while (*s >= '0' && *s <= '9' && d < 3)
        {
            n = n * 10 + *s++ - '0';
            d++;
        }
        if (d == 0 || n > 255 || *s++ != (i < 3 ? '.' : 0))
            return false;
        v |= (uint32_t)n << (8 * i);
    }
    *ip = v;
    return v != 0;
}

static bool stopped(void)
{
    int k = key_get();
    if (k == K_ESC || k == K_NO)
        stop = true;
    return stop;
}

// ---------------------------------------------------------------------------
// Sockets.
// ---------------------------------------------------------------------------
static void sockClose(uint8_t s)
{
    uint8_t st = 0;
    netSocket(s, OP_CLOSE, 0, 0, 0, &st);
}

static bool tcpOpen(uint8_t s, uint32_t ip, uint16_t port)
{
    uint8_t st = 0;
    if (!netSocket(s, OP_OPEN, P_TCP, 0, 0, &st) || st != ST_INIT)
        return false;
    st = 0;
    return netSocket(s, OP_CONNECT, P_TCP, ip, port, &st) && st == ST_UP;   // Up to 5 seconds. It closes one that fails.
}

static bool isUp(uint8_t s)
{
    uint8_t st = 0;
    return netSocket(s, OP_STATUS, 0, 0, 0, &st) && st == ST_UP;
}

// What comes until the other end closes, it is full or the time is over: its length.
static int readAll(uint8_t s, uint8_t *out, int max, uint32_t ms)
{
    int      n = 0;
    uint32_t t0 = napp->millis();
    while (napp->millis() - t0 < ms && n < max && !stopped())
    {
        uint32_t got = 0;
        if (!netRecv(s, buf, CHUNK, &got))
            continue;
        if (got == 0 && !isUp(s))
            break;
        int take = (int)got < max - n ? (int)got : max - n;
        memcpy(out + n, buf, (size_t)take);
        n += take;
    }
    return n;
}

// ---------------------------------------------------------------------------
// The tests.
// ---------------------------------------------------------------------------
// The PC's server answers "NABU?" to the whole network with "NABU!".
static bool findPc(uint32_t ip, uint32_t mask, uint32_t *pc)
{
    uint8_t st    = 0;
    bool    found = false;
    if (!netSocket(1, OP_OPEN, P_UDP, 0, 0, &st) || st != ST_UDP)
        return false;
    for (int i = 0; i < 4 && !found && !stop; i++)
    {
        uint32_t t0 = napp->millis();
        netSendTo(1, ip | ~mask, PORT, (const uint8_t *)"NABU?", 5, NULL);
        while (!found && napp->millis() - t0 < 500 && !stopped())
        {
            uint32_t from = 0, got = 0;
            uint16_t port = 0;
            if (netRecvFrom(1, buf, 512, &from, &port, &got) && got >= 5 && memcmp(buf, "NABU!", 5) == 0)
            {
                *pc   = from;
                found = true;
            }
        }
    }
    sockClose(1);
    return found;
}

static unsigned rate(uint32_t n, uint32_t ms)
{
    return (unsigned)((uint64_t)n * 1000 / 1024 / (ms != 0 ? ms : 1));
}

static void download(uint32_t pc)
{
    char     req[24];
    uint32_t n = 0, calls = 0, empty = 0, errs = 0, biggest = 0, shown = 0;
    bool     good = true, up = true;
    say("Download", "...");
    if (!tcpOpen(0, pc, PORT))
    {
        say("Download", "no connection");
        return;
    }
    int len = snprintf(req, sizeof(req), "D%08X\n", (unsigned)DOWN_MAX);
    netSend(0, (uint8_t *)req, (uint32_t)len, NULL);
    uint32_t t0 = napp->millis(), t = 0, last = t0;
    while (n < DOWN_MAX && (t = napp->millis() - t0) < RUN_MS && errs < 20)
    {
        uint32_t got = 0;
        calls++;
        if (!netRecv(0, buf, CHUNK, &got))
        {
            errs++;                                         // What it held is lost: the comparison then sees that.
            continue;
        }
        if (got > biggest)
            biggest = got;
        if (got == 0)
        {
            empty++;
            if ((empty & 63) == 0 && !(up = isUp(0)))
                break;
        }
        else if (good && memcmp(buf, pat + n % PAT, got) != 0)
            good = false;
        n += got;
        if (napp->millis() - last > 100)                    // The keyboard and the screen now and then.
        {
            last = napp->millis();
            if (stopped())
                break;
            if (t / 1000 != shown)
            {
                char v[24];
                shown = t / 1000;
                snprintf(v, sizeof(v), "%uK ...", (unsigned)(n / 1024));
                con_text(13, row, con_cols() - 13, v);
                con_show();
            }
        }
    }
    t = napp->millis() - t0;
    sockClose(0);
    say("Download", "%u KB/s, %uK %s", rate(n, t), (unsigned)(n / 1024), !good ? "WRONG DATA" : n == 0 ? "nothing came" : !up ? "cut off" : "right");
    say("  in calls", "%u, %u empty, %u bad", (unsigned)calls, (unsigned)empty, (unsigned)errs);
    say("  most", "%u bytes in one", (unsigned)biggest);
}

static void upload(uint32_t pc)
{
    char     req[24];
    uint32_t n = 0;
    say("Upload", "...");
    if (!tcpOpen(0, pc, PORT))
    {
        say("Upload", "no connection");
        return;
    }
    int      len = snprintf(req, sizeof(req), "U%08X\n", (unsigned)UP_LEN);
    bool     ok  = netSend(0, (uint8_t *)req, (uint32_t)len, NULL);
    uint32_t t0  = napp->millis();
    while (ok && n < UP_LEN && !stopped())
    {
        ok = netSend(0, pat + n % PAT, 4096, NULL);
        n += 4096;
    }
    int      got = ok && !stop ? readAll(0, (uint8_t *)req, 2, 5000) : 0;   // It counts and compares.
    uint32_t t   = napp->millis() - t0;
    sockClose(0);
    say("Upload", "%u KB/s, %uK %s", rate(n, t), (unsigned)(n / 1024), !ok ? "send failed" : got < 2 ? "no answer" : memcmp(req, "OK", 2) == 0 ? "right" : "WRONG DATA");
}

// An A record of a name, asked of a DNS server: 0 if none.
static uint32_t lookup(uint32_t server, const char *name)
{
    uint8_t  q[80], st = 0;
    uint32_t ip = 0;
    uint16_t id = (uint16_t)(napp->millis() | 1);
    int      n = 12;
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
    if (!netSocket(1, OP_OPEN, P_UDP, 0, 0, &st) || st != ST_UDP)
        return 0;
    for (int i = 0; i < 2 && ip == 0 && !stop; i++)
    {
        uint32_t t0 = napp->millis();
        netSendTo(1, server, 53, q, (uint32_t)n, NULL);
        while (ip == 0 && napp->millis() - t0 < 2000 && !stopped())
        {
            uint32_t from = 0, got = 0;
            uint16_t port = 0;
            if (!netRecvFrom(1, buf, 1024, &from, &port, &got) || got < (uint32_t)n || from != server || buf[0] != q[0] || buf[1] != q[1])
                continue;
            int at = n, size = (int)got, count = buf[6] << 8 | buf[7];
            for (int a = 0; a < count && ip == 0; a++)
            {
                while (at < size && buf[at] != 0 && buf[at] < 0xC0)
                    at += buf[at] + 1;
                at += at < size && buf[at] >= 0xC0 ? 2 : 1;
                if (at + 10 > size)
                    break;
                int type = buf[at] << 8 | buf[at + 1], l = buf[at + 8] << 8 | buf[at + 9];
                at += 10;
                if (type == 1 && l == 4 && at + 4 <= size)
                    memcpy(&ip, buf + at, 4);
                at += l;
            }
            break;
        }
    }
    sockClose(1);
    return ip;
}

static void internet(uint32_t router)
{
    static const char req[] = "GET / HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    static char       page[2048];
    say("Name lookup", "...");
    uint32_t ip = lookup(router, "example.com");
    if (stop)
        return;
    if (ip == 0)
    {
        say("Name lookup", "no answer from the router");
        return;
    }
    say("Name lookup", "%s", ipText(ip));
    say("Web page", "...");
    uint32_t t0 = napp->millis();
    if (!tcpOpen(0, ip, 80))
    {
        say("Web page", "no connection");
        return;
    }
    netSend(0, (uint8_t *)req, sizeof(req) - 1, NULL);
    int n = readAll(0, (uint8_t *)page, sizeof(page) - 1, 5000);
    sockClose(0);
    page[n] = 0;
    for (int i = 0; i < n; i++)
        if (page[i] < ' ')
            page[i] = 0;                                    // Its first line.
    page[16] = 0;
    if (n == 0)
        say("Web page", "nothing came");
    else
        say("Web page", "%s, %u ms", page, (unsigned)(napp->millis() - t0));
}

// A public file of the project's, by HTTPS: its certificate checked, its length compared with what was said.
#define WEB_HOST    "raw.githubusercontent.com"
#define WEB_FILE    "/gtampdotcom/NABU-PC-PROJECTS/main/coleco2nabu/coleco2nabu-v0.6.zip"
static void secure(void)
{
    static uint8_t *file;
    const uint32_t  max = 512 * 1024;
    uint32_t        size = 0;
    if (file == NULL)
        file = napp_alloc(max);
    say("HTTPS", "...");
    uint32_t ip = file != NULL && nnReady() ? nnLookup(WEB_HOST) : 0;
    uint32_t t0 = napp->millis();
    uint64_t now = ip != 0 ? nnTime() : 0;
    if (ip == 0 || now == 0)
    {
        say("HTTPS", ip == 0 ? "no address" : "the date is not known");
        return;
    }
    tlsMs = 0;
    const char *err = nnGet(true, WEB_HOST, ip, 443, WEB_FILE, file, max, &size, NULL);
    uint32_t    t   = napp->millis() - t0;
    if (err != NULL)
        say("HTTPS", "%s", err);
    else
        say("HTTPS", "right, hello %u ms", (unsigned)tlsMs);
    if (size > 0 && t >= tlsMs)
        say("  GitHub", "%uK in %u ms, %u KB/s", (unsigned)(size / 1024), (unsigned)(t - tlsMs), rate(size, t - tlsMs));
}

static void askPc(void)
{
    char     t[16] = "";
    int      n  = 0;
    uint32_t ip = 0;
    for (;;)
    {
        con_text(0, 22, con_cols(), "");
        con_at(0, 22);
        con_printf("The PC's address: %s_", t);
        con_show();
        int k = key_wait();
        if (k == K_ESC || k == K_NO)
            break;
        if (k == K_ENTER || k == K_YES)
        {
            if (n == 0 || ipParse(t, &ip))
            {
                napp_cfg_set("pc", (int)ip);                // Empty: found by itself again.
                break;
            }
        }
        else if ((k == K_DEL || k == K_BS || k == K_LEFT) && n > 0)
            t[--n] = 0;
        else if (((k >= '0' && k <= '9') || k == '.') && n < 15)
        {
            t[n++] = (char)k;
            t[n]   = 0;
        }
    }
}

static void run(void)
{
    uint32_t ip = 0, gw = 0, mask = 0, ms = 0, pc;
    con_clear();
    con_inverse(1);
    con_text(0, 0, con_cols(), " WiFi test");
    con_inverse(0);
    con_show();
    row  = 2;
    stop = false;
    if (netCfg == NULL || netSocket == NULL || netSend == NULL || netRecv == NULL || netSendTo == NULL || netRecvFrom == NULL || netPing == NULL)
    {
        say("WiFi", "not in this firmware");
        return;
    }
    if (!netCfg((uint8_t *)&ip, (uint8_t *)&gw, (uint8_t *)&mask, NULL) || ip == 0)
    {
        say("WiFi", "not joined to a network");
        con_text(0, 5, con_cols(), "In a browser, on the picoZ80's pages:");
        con_text(0, 6, con_cols(), "WiFi Manager, Client mode, your");
        con_text(0, 7, con_cols(), "network's name and password.");
        return;
    }
    say("This board", "%s", ipText(ip));
    say("Router", "%s", ipText(gw));
    uint64_t t0 = napp->micros();
    for (int i = 0; i < 50; i++)
        netCfg((uint8_t *)&ip, NULL, NULL, NULL);
    say("ESP32 link", "%u us a call", (unsigned)((napp->micros() - t0) / 50));
    say("Router ping", "...");
    if (netPing(gw, &ms) && ms != 0xFFFF)
        say("Router ping", "%u ms", (unsigned)ms);
    else
        say("Router ping", "no answer");                    // Some do not: not a failure by itself.
    if (stopped())
        return;

    pc = (uint32_t)napp_cfg_get("pc", 0);
    say("PC server", "...");
    if (pc != 0)
        say("PC server", "%s (set)", ipText(pc));
    else if (findPc(ip, mask, &pc))
        say("PC server", "%s", ipText(pc));
    else if (!stop)
        say("PC server", "not found");
    if (pc != 0 && !stop)
        download(pc);
    if (pc != 0 && !stop)
        upload(pc);
    if (!stop)
        internet(gw);
    if (!stop)
        secure();
}

NAPP_MAIN
{
    napp_init(api);
    con_init(0);
    key_joy(true);
    netCfg      = napp_sym("ESP_netCfg");
    netSocket   = napp_sym("ESP_netSocket");
    netSend     = napp_sym("ESP_netSend");
    netRecv     = napp_sym("ESP_netRecv");
    netSendTo   = napp_sym("ESP_netSendTo");
    netRecvFrom = napp_sym("ESP_netRecvFrom");
    netPing     = napp_sym("ESP_netPing");
    uint32_t x = 0x4E414255;                                // server.py makes the same.
    for (int i = 0; i < PAT + CHUNK; i++)
    {
        x      = x * 1664525 + 1013904223;
        pat[i] = i < PAT ? (uint8_t)(x >> 24) : pat[i - PAT];
    }
    for (;;)
    {
        run();
        say(stop ? "Stopped" : "Done", " ");
        for (int again = 0; !again;)
        {
            con_text(0, 22, con_cols(), "");
            con_text(0, 23, con_cols(), "RETURN again  A PC's address  ESC menu");
            con_show();
            int k = key_wait();
            if (k == K_ESC || k == K_NO || k == 'q' || k == 'Q')
                return 0;
            if (k == 'a' || k == 'A')
                askPc();
            again = k == K_ENTER || k == K_YES;
        }
    }
}
