// NabuWebNet.inl - the web browser's own way to the internet: HTTP and HTTPS on the picoZ80's WiFi (napp_net.inl,
// napp_tls.inl). Included by NabuWeb.c. A step a frame (webNetStep), as RetroNET's: only a connection being made holds
// it up, and ESC (or left) stops that. Redirects are followed, so the page's address is the real one; a server's
// connection is kept for what comes next from it. What WiFi cannot get is asked of the network adapter, if there is one
// (webNetFail) - but not a page whose certificate is wrong.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

enum { N_START, N_HEAD, N_BODY };
#define WN_QUIET_MS     15000                           // A server that says nothing for so long has gone.
#define WN_STEP_MS      40                              // What a step may take, reading.
#define WN_HOPS         10

static struct
{
    int      step, wait, hops, tries;
    char     host[128];                                 // Whose file it is.
    uint16_t port;
    bool     tls;
    bool     open, openTls;                             // The connection there is.
    char     openHost[128];
    uint16_t openPort;
    bool     reused;                                    // It was there already: the server may have closed it since.
    char     line[WEB_URL + 64];                        // A line of the headers, or a chunk's size.
    uint32_t lineN, came;                               // came: bytes of this answer.
    int      status;
    char     why[40];                                   // "404 Not Found"
    char     to[WEB_URL];                               // Location:
    bool     known, chunked, keep, gz, packed;
    int      chunk;                                     // 0 its size, 1 its bytes, 2 the line's end after them, 3 the last lines.
    uint32_t left, len, cap, last;
    char     err[112];
    struct { char host[128]; uint32_t ip; } names[8];   // Looked up already.
    int      namesN;
} wn;

static void webResolve(const char *base, const char *rel, char *out, size_t size);

// For napp_net.inl while it waits: ESC, or left, pressed.
static bool webNetEsc(void)
{
    bool stop = false;
    napp->idle();
    for (int b; (b = NabuConsole_Key()) >= 0;)
        if (b == 0x1B || b == 0xE1 || b == WEB_JOY_LEFT)
            stop = true;
    if (stop)
        webCancel = wf.cancel = true;
    return stop;
}

static void webNetClose(void)
{
    if (wn.open)
        nnClose(0);
    wn.open = false;
}

// wf.url taken apart: false if it cannot be had by HTTP.
static bool webNetUrl(void)
{
    wn.tls = strncasecmp(wf.url, "https://", 8) == 0;
    if (!wn.tls && strncasecmp(wf.url, "http://", 7) != 0)
        return false;
    const char *p = wf.url + (wn.tls ? 8 : 7);
    size_t      n = strcspn(p, "/?#"), h = 0;
    for (size_t i = 0; i < n; i++)                      // A name and password in it: not sent.
        if (p[i] == '@')
            h = i + 1;
    p += h;
    n -= h;
    h = 0;
    while (h < n && p[h] != ':')
        h++;
    if (h == 0 || h >= sizeof(wn.host))
        return false;
    memcpy(wn.host, p, h);
    wn.host[h] = 0;
    unsigned port = h < n ? (unsigned)strtoul(p + h + 1, NULL, 10) : wn.tls ? 443 : 80;
    wn.port = (uint16_t)port;
    return port > 0 && port < 65536;
}

static uint32_t webNetIp(const char *host)
{
    uint32_t ip = 0;
    int      n = 0;
    for (const char *p = host; n < 4; n++)              // Four numbers?
    {
        char         *end;
        unsigned long v = strtoul(p, &end, 10);
        if (end == p || v > 255 || *end != (n < 3 ? '.' : 0))
            break;
        ip |= (uint32_t)v << (8 * n);
        p = end + 1;
    }
    if (n == 4)
        return ip;
    for (int i = 0; i < wn.namesN && i < 8; i++)
        if (strcasecmp(wn.names[i].host, host) == 0)
            return wn.names[i].ip;
    if ((ip = nnLookup(host)) != 0 || (!wf.cancel && (ip = nnLookup(host)) != 0))      // A busy router's second chance.
    {
        snprintf(wn.names[wn.namesN & 7].host, sizeof(wn.names[0].host), "%s", host);
        wn.names[wn.namesN & 7].ip = ip;
        wn.namesN = wn.namesN < 15 ? wn.namesN + 1 : 8;
    }
    return ip;
}

static const char *webNetConnect(void)
{
    wn.reused = wn.open && wn.openTls == wn.tls && wn.openPort == wn.port && strcasecmp(wn.openHost, wn.host) == 0;
    if (wn.reused)
        return NULL;
    webNetClose();
    uint32_t t0 = napp->millis(), ip = webNetIp(wn.host);
    if (ip == 0)
        return "its name was not found";
    uint64_t now = wn.tls ? nnTime() : 0;
    if (wn.tls && now == 0)
        return "the date is not known";
    if (!nnOpen(0, ip, wn.port))
        return "no connection";
    wn.open     = true;
    wn.openTls  = wn.tls;
    wn.openPort = wn.port;
    snprintf(wn.openHost, sizeof(wn.openHost), "%s", wn.host);
    const char *err = wn.tls ? tlsOpen(wn.host, now) : NULL;
    char        log[200];
    snprintf(log, sizeof(log), "WiFi: %s (%s)%s, %lu ms%s%s", wn.host, nnText(ip), wn.tls ? ", HTTPS" : "", (unsigned long)(napp->millis() - t0),
             err != NULL ? ": " : "", err != NULL ? err : "");
    webLog(log);
    return err;
}

static const char *webNetAsk(void)
{
    static char req[WEB_URL * 3 + 400];
    const char *p = wf.url + (wn.tls ? 8 : 7);
    p += strcspn(p, "/?#");
    int n = snprintf(req, sizeof(req), "GET %s", *p == '/' ? "" : "/");
    for (; *p != 0 && *p != '#'; p++)                   // What may not be in it as it is: %xx.
    {
        uint8_t c = (uint8_t)*p;
        if (c <= ' ' || c >= 0x7F || c == '"' || c == '<' || c == '>')
            n += snprintf(req + n, sizeof(req) - (size_t)n, "%%%02X", c);
        else
            req[n++] = (char)c;
    }
    n += snprintf(req + n, sizeof(req) - (size_t)n, " HTTP/1.1\r\nHost: %s", wn.host);
    if (wn.port != (wn.tls ? 443 : 80))
        n += snprintf(req + n, sizeof(req) - (size_t)n, ":%u", (unsigned)wn.port);
    n += snprintf(req + n, sizeof(req) - (size_t)n, "\r\nUser-Agent: NabuWeb/0.5\r\nAccept: */*\r\nAccept-Encoding: identity\r\nConnection: keep-alive\r\n\r\n");
    if (wn.tls)
        return tlsWrite((const uint8_t *)req, (uint32_t)n);
    return nnSend(0, (uint8_t *)req, (uint32_t)n, NULL) ? NULL : "the link failed";
}

static void webHccaOpen(void);

static void webNetBegin(int wait)
{
    if (wf.buf != NULL)
        webFree(wf.buf);
    wf.buf  = NULL;
    wf.got  = wf.size = wf.saved = 0;
    wf.step = F_OPEN;
    wf.type[0] = 0;
    wn.step = N_START;
    wn.wait = wait;
}

// It did not work. again: another try may; else (other) the network adapter may.
static void webNetFail(const char *err, bool again, bool other)
{
    char log[WEB_URL + 160];
    webNetClose();
    if (wf.cancel)
    {
        err   = "stopped";
        again = other = false;
    }
    if (err != wn.err)
        snprintf(wn.err, sizeof(wn.err), "%s", err);
    if (again && wn.tries++ == 0)
    {
        webNetBegin(0);
        return;
    }
    snprintf(log, sizeof(log), "WiFi: %s: %s", wf.url, wn.err);
    webLog(log);
    webFree(wf.buf);
    wf.buf = NULL;
    wf.err = wn.err;
    if (other && webNetMode == WN_BOTH)
    {
        wf.wifi = false;
        wf.got  = wf.size = wf.saved = 0;
        if (webAdapter)
        {
            wf.err = NULL;
            webHccaOpen();
        }
        else                                            // Is there one? The size of a file it will not have: it says so at once.
        {
            static const uint8_t ask[] = { 0xA8, 1, 'x' };
            rnStart(ask, sizeof(ask), 4, false, NULL, 0, 1500);
            wf.step = F_PROBE;
        }
        return;
    }
    wf.step = F_FAIL;
}

// Cannot it be shown? By what the server says it is.
static bool webNetBinary(void)
{
    if (wf.type[0] == 0 || strncmp(wf.type, "text/", 5) == 0 || strncmp(wf.type, "image/", 6) == 0)
        return false;
    return strstr(wf.type, "html") == NULL && strstr(wf.type, "xml") == NULL && strstr(wf.type, "json") == NULL && strstr(wf.type, "script") == NULL;
}

static void webNetLine(char *s)
{
    if (wn.status == 0)                                 // "HTTP/1.1 404 Not Found"
    {
        if (strncmp(s, "HTTP/1.", 7) != 0)
        {
            wn.status = -1;
            return;
        }
        wn.keep   = s[7] != '0';
        wn.status = (int)strtoul(s + 8, NULL, 10);
        snprintf(wn.why, sizeof(wn.why), "%s", s + 9);
        return;
    }
    char *v = strchr(s, ':');
    if (v == NULL)
        return;
    *v++ = 0;
    while (*v == ' ' || *v == '\t')
        v++;
    if (strcasecmp(s, "Location") == 0)
        snprintf(wn.to, sizeof(wn.to), "%s", v);
    for (char *c = v; *c; c++)
        *c = (char)tolower((unsigned char)*c);
    if (strcasecmp(s, "Content-Length") == 0)
    {
        wn.len   = (uint32_t)strtoul(v, NULL, 10);
        wn.known = true;
    }
    else if (strcasecmp(s, "Transfer-Encoding") == 0)
        wn.chunked = strstr(v, "chunked") != NULL;
    else if (strcasecmp(s, "Connection") == 0)
        wn.keep = strstr(v, "close") == NULL && (wn.keep || strstr(v, "keep-alive") != NULL);
    else if (strcasecmp(s, "Content-Encoding") == 0)
    {
        wn.gz     = strstr(v, "gzip") != NULL;
        wn.packed = !wn.gz && strcmp(v, "identity") != 0;
    }
    else if (strcasecmp(s, "Content-Type") == 0)
    {
        snprintf(wf.type, sizeof(wf.type), "%s", v);
        wf.type[strcspn(wf.type, "; ")] = 0;
    }
}

// The headers are all here: false if there is nothing more to read of this answer.
static bool webNetHeaders(void)
{
    char url[WEB_URL];
    if (wn.status >= 100 && wn.status < 200)            // The real ones come yet.
    {
        wn.status = 0;
        return true;
    }
    if (wn.status >= 301 && wn.status <= 308 && wn.to[0] != 0)
    {
        webResolve(wf.url, wn.to, url, sizeof(url));
        url[strcspn(url, "#")] = 0;
        webNetClose();
        if (++wn.hops > WN_HOPS)
            webNetFail("it only leads to another page", false, false);
        else
        {
            snprintf(wf.url, sizeof(wf.url), "%s", url);
            if (!webNetUrl())
                webNetFail("it leads to what is not a web page", false, false);
            else
                webNetBegin(0);
        }
        return false;
    }
    if (wn.status < 200 || wn.status > 299)
    {
        snprintf(wn.err, sizeof(wn.err), wn.status < 0 ? "not a web server" : "the server says: %s", wn.why);
        webNetFail(wn.err, false, false);
        return false;
    }
    if (wn.chunked)
        wn.known = false;
    if (!wn.known && !wn.chunked)
        wn.keep = false;
    if (wn.known && wn.len > wf.max && webLoad == L_PAGE && strncmp(wf.type, "image/", 6) != 0)
    {                                                   // A page: its first part is better than none.
        wn.len  = wf.max;
        wn.keep = false;
    }
    if (wn.known && wn.len > wf.max)
    {
        webNetFail("it is too big", false, false);
        return false;
    }
    if (wn.packed && !wf.save)
    {
        webNetFail("it is packed in a way not known here", false, false);
        return false;
    }
    if (webLoad == L_PAGE && webNetBinary())            // Not to be shown: it will be saved.
    {
        wf.binary = true;
        webNetFail("not a page", false, false);
        return false;
    }
    wf.size = wn.known ? wn.len : 0;
    wn.cap  = wf.save ? WEB_DL_BUF : wn.known ? wn.len : 65536;
    wf.buf  = webMalloc(wn.cap + 1);
    if (wf.buf == NULL)
    {
        webNetFail("no memory for it", false, false);
        return false;
    }
    wn.chunk = 0;
    wn.lineN = 0;
    wn.step  = N_BODY;
    wf.step  = F_READ;
    return true;
}

static void webNetDone(void);

static bool webNetPut(const uint8_t *p, uint32_t n)
{
    if (n > wf.max - wf.got && webLoad == L_PAGE && !wn.gz)
    {                                                   // As above, its length not known.
        if (!webNetPut(p, wf.max - wf.got))
            return false;
        wn.keep = false;
        webNetDone();
        return false;
    }
    if (n > wf.max - wf.got)
    {
        webNetFail("it is too big", false, false);
        return false;
    }
    while (n > 0)
    {
        uint32_t at = wf.got - wf.saved, room = wn.cap - at;
        if (room == 0)
        {
            if (wf.save)
            {
                if (!webSaveSome())
                {
                    webNetFail("it could not be written to the SD card", false, false);
                    return false;
                }
                continue;
            }
            uint8_t *more = webRealloc(wf.buf, wn.cap * 2 + 1);
            if (more == NULL)
            {
                webNetFail("no memory for it", false, false);
                return false;
            }
            wf.buf  = more;
            wn.cap *= 2;
            continue;
        }
        uint32_t k = n < room ? n : room;
        memcpy(wf.buf + at, p, k);
        wf.got += k;
        p      += k;
        n      -= k;
    }
    return true;
}

// The file is here.
static void webNetDone(void)
{
    if (!wn.keep)
        webNetClose();
    if (wf.got == 0)
    {
        webNetFail("it is empty", false, false);
        return;
    }
    wf.size = wf.got;
    if (wf.save)
    {
        if (!webSaveSome())
        {
            webNetFail("it could not be written to the SD card", false, false);
            return;
        }
        webFree(wf.buf);
        wf.buf = NULL;
    }
    else if (wn.gz)                                     // Asked not to, some servers still do.
    {
        const uint8_t *b = wf.buf;
        uint32_t       at = 10, n = wf.got;
        int            len = 0;
        char          *out = NULL;
        if (n > 18 && b[0] == 0x1F && b[1] == 0x8B)
        {
            if (b[3] & 4)
                at += 2u + b[10] + b[11] * 256u;
            for (int bit = 8; bit <= 16; bit *= 2)      // A name, a comment.
                if (b[3] & bit)
                {
                    while (at < n && b[at] != 0)
                        at++;
                    at++;
                }
            if (b[3] & 2)
                at += 2;
            if (at < n)
                out = stbi_zlib_decode_noheader_malloc((const char *)b + at, (int)(n - at), &len);
        }
        if (out == NULL || (wf.buf = webRealloc(out, (size_t)len + 1)) == NULL)
        {
            webFree((void *)b);
            wf.buf = NULL;
            webNetFail("it could not be unpacked", false, false);
            return;
        }
        webFree((void *)b);
        wf.size = wf.got = (uint32_t)len;
    }
    if (!wf.save)
        wf.buf[wf.size] = 0;
    wf.step = F_OK;
}

// n bytes of the answer.
static void webNetTake(const uint8_t *p, uint32_t n)
{
    while (n > 0 && wf.wifi && (wn.step == N_HEAD || wn.step == N_BODY) && wf.step != F_OK && wf.step != F_FAIL)
    {
        bool line = wn.step == N_HEAD || (wn.chunked && wn.chunk != 1);
        if (line)
        {
            char c = (char)*p++;
            n--;
            if (c != '\n')
            {
                if (c != '\r' && wn.lineN < sizeof(wn.line) - 1)
                    wn.line[wn.lineN++] = c;
                continue;
            }
            wn.line[wn.lineN] = 0;
            bool empty = wn.lineN == 0;
            wn.lineN = 0;
            if (wn.step == N_HEAD)
            {
                if (!empty || wn.status == 0)
                    webNetLine(wn.line);
                else if (!webNetHeaders())
                    return;
                else if (wn.step == N_BODY && wn.known && wn.len == 0)
                {
                    webNetDone();
                    return;
                }
            }
            else if (wn.chunk == 0)
            {
                wn.left  = (uint32_t)strtoul(wn.line, NULL, 16);
                wn.chunk = wn.left > 0 ? 1 : 3;
            }
            else if (wn.chunk == 2)
                wn.chunk = 0;
            else if (empty)                             // The last line.
            {
                webNetDone();
                return;
            }
            continue;
        }
        uint32_t k = n;
        if (wn.chunked && k > wn.left)
            k = wn.left;
        else if (wn.known && k > wn.len - wf.got)
            k = wn.len - wf.got;
        if (!webNetPut(p, k))
            return;
        p += k;
        n -= k;
        if (wn.chunked && (wn.left -= k) == 0)
            wn.chunk = 2;
        if (wn.known && wf.got >= wn.len)
        {
            webNetDone();
            return;
        }
    }
}

static void webNetStep(void)
{
    const char *err;
    if (wf.cancel)
    {
        webNetFail("stopped", false, false);
        return;
    }
    if (wn.step == N_START)
    {
        if (wn.wait > 0)                                // The address is on the screen first.
        {
            wn.wait--;
            return;
        }
        err = webNetConnect();
        if (err == NULL)
            err = webNetAsk();
        if (err != NULL && wn.reused)
        {
            webNetClose();                              // A new one, in the next step.
            return;
        }
        if (err != NULL)
        {
            int e = wn.tls && wn.open ? br_ssl_engine_last_error(&tlsC.eng) : 0;
            webNetFail(err, false, !(e >= BR_ERR_X509_OK && e <= BR_ERR_X509_NOT_TRUSTED));
            return;
        }
        wn.step    = N_HEAD;
        wn.status  = 0;
        wn.lineN   = wn.came = 0;
        wn.to[0]   = wn.why[0] = 0;
        wn.len     = 0;
        wn.known   = wn.chunked = wn.keep = wn.gz = wn.packed = false;
        wn.last    = napp->millis();
        return;
    }
    uint32_t t0 = napp->millis();
    for (int i = 0; i < 32 && napp->millis() - t0 < WN_STEP_MS; i++)
    {
        const uint8_t *p = nnBuf;
        int            got = wn.tls ? tlsRead(&p) : nnTake();
        if (got > 0)
        {
            wn.last  = napp->millis();
            wn.came += (uint32_t)got;
            webNetTake(p, (uint32_t)got);
            if (!wf.wifi || wn.step == N_START || wf.step == F_OK || wf.step == F_FAIL)
                return;
            continue;
        }
        if (got == 0)
        {
            if (napp->millis() - wn.last > WN_QUIET_MS)
                webNetFail("no answer", false, wn.came == 0);
            return;
        }
        if (wn.reused && wn.came == 0)                  // It had closed it: a new one.
        {
            webNetClose();
            webNetBegin(0);
            return;
        }
        int e = wn.tls ? br_ssl_engine_last_error(&tlsC.eng) : 0;
        if (got == -2 && e == BR_ERR_OK && wn.step == N_BODY && !wn.known && !wn.chunked)
        {
            wn.keep = false;
            webNetDone();
            return;
        }
        webNetFail(e != 0 ? tlsError() : got == -1 ? "the link failed" : "cut short", true, wn.came == 0);
        return;
    }
}

// Is wf.url to be had here? Then it is begun.
static bool webNetStart(void)
{
    wn.hops = wn.tries = 0;
    wn.err[0] = 0;
    if (webNetMode == WN_HCCA || !nnReady() || !webNetUrl())
        return false;
    wf.wifi = true;
    webNetBegin(webLoad == L_PAGE ? 3 : 0);
    return true;
}
