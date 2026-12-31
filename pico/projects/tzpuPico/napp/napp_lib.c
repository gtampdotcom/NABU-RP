// napp_lib.c - what a native program has besides t_NappApi (napp.h).
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp.h"

const t_NappApi *napp;

// ---------------------------------------------------------------------------
// Of a C library. The compiler calls some of these by itself.
// ---------------------------------------------------------------------------
#ifndef NAPP_HOST
void *memcpy(void *d, const void *s, size_t n)
{
    uint8_t *dp = d;
    const uint8_t *sp = s;
    if ((((uintptr_t)dp | (uintptr_t)sp) & 3) == 0)
    {
        for (; n >= 4; n -= 4, dp += 4, sp += 4)
            *(uint32_t *)dp = *(const uint32_t *)sp;
    }
    while (n-- > 0)
        *dp++ = *sp++;
    return d;
}

void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *dp = d;
    const uint8_t *sp = s;
    if (dp <= sp || dp >= sp + n)
        return memcpy(d, s, n);
    while (n-- > 0)
        dp[n] = sp[n];
    return d;
}

void *memset(void *d, int c, size_t n)
{
    uint8_t *dp = d;
    while (n-- > 0)
        *dp++ = (uint8_t)c;
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    for (; n > 0; n--, x++, y++)
    {
        if (*x != *y)
            return *x - *y;
    }
    return 0;
}

size_t strlen(const char *s)
{
    const char *p = s;
    while (*p)
        p++;
    return (size_t)(p - s);
}

char *strcpy(char *d, const char *s)
{
    char *r = d;
    while ((*d++ = *s++) != 0)
        ;
    return r;
}

char *strcat(char *d, const char *s)
{
    strcpy(d + strlen(d), s);
    return d;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (uint8_t)*a - (uint8_t)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (; n > 0; n--, a++, b++)
    {
        if (*a != *b || *a == 0)
            return (uint8_t)*a - (uint8_t)*b;
    }
    return 0;
}

int toupper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
int tolower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

int isdigit(int c)  { return c >= '0' && c <= '9'; }
int isxdigit(int c) { return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
int isupper(int c)  { return c >= 'A' && c <= 'Z'; }
int islower(int c)  { return c >= 'a' && c <= 'z'; }
int isalpha(int c)  { return isupper(c) || islower(c); }
int isalnum(int c)  { return isalpha(c) || isdigit(c); }
int isspace(int c)  { return c == ' ' || (c >= '\t' && c <= '\r'); }
int isprint(int c)  { return c >= 0x20 && c < 0x7F; }
int iscntrl(int c)  { return (c >= 0 && c < 0x20) || c == 0x7F; }
int ispunct(int c)  { return isprint(c) && !isalnum(c) && c != ' '; }
int abs(int v)      { return v < 0 ? -v : v; }
long labs(long v)   { return v < 0 ? -v : v; }

size_t strspn(const char *s, const char *accept)
{
    size_t n = 0;
    while (s[n] && strchr(accept, s[n]) != NULL)
        n++;
    return n;
}

size_t strcspn(const char *s, const char *reject)
{
    size_t n = 0;
    while (s[n] && strchr(reject, s[n]) == NULL)
        n++;
    return n;
}

char *strpbrk(const char *s, const char *accept)
{
    s += strcspn(s, accept);
    return *s ? (char *)s : NULL;
}

char *strstr(const char *s, const char *find)
{
    size_t n = strlen(find);
    for (; *s; s++)
        if (strncmp(s, find, n) == 0)
            return (char *)s;
    return n == 0 ? (char *)s : NULL;
}

char *strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++)
        d[i] = s[i];
    for (; i < n; i++)
        d[i] = 0;
    return d;
}

char *strncat(char *d, const char *s, size_t n)
{
    char *e = d + strlen(d);
    while (n-- > 0 && *s)
        *e++ = *s++;
    *e = 0;
    return d;
}

int strncasecmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
    {
        int x = tolower((uint8_t)a[i]), y = tolower((uint8_t)b[i]);
        if (x != y || x == 0)
            return x - y;
    }
    return 0;
}

void *memchr(const void *s, int c, size_t n)
{
    const uint8_t *p = s;
    for (size_t i = 0; i < n; i++)
        if (p[i] == (uint8_t)c)
            return (void *)(p + i);
    return NULL;
}

unsigned long strtoul(const char *s, char **end, int base)
{
    const char   *p = s;
    unsigned long v = 0;
    bool          any = false;
    while (isspace((uint8_t)*p))
        p++;
    if (*p == '+')
        p++;
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && isxdigit((uint8_t)p[2]))
        p += 2, base = 16;
    else if (base == 0)
        base = p[0] == '0' ? 8 : 10;
    for (;; p++, any = true)
    {
        int c = (uint8_t)*p, d = isdigit(c) ? c - '0' : isalpha(c) ? tolower(c) - 'a' + 10 : 99;
        if (d >= base)
            break;
        v = v * (unsigned long)base + (unsigned long)d;
    }
    if (end != NULL)
        *end = (char *)(any ? p : s);
    return v;
}

long strtol(const char *s, char **end, int base)
{
    const char *p = s;
    while (isspace((uint8_t)*p))
        p++;
    bool neg = *p == '-';
    if (*p == '-' || *p == '+')
        p++;
    char *e;
    unsigned long v = strtoul(p, &e, base);
    if (end != NULL)
        *end = e == p ? (char *)s : e;
    return neg ? -(long)v : (long)v;
}

int atoi(const char *s)  { return (int)strtol(s, NULL, 10); }
long atol(const char *s) { return strtol(s, NULL, 10); }

static void qswap(uint8_t *a, uint8_t *b, size_t n)
{
    while (n-- > 0)
    {
        uint8_t t = *a;
        *a++ = *b;
        *b++ = t;
    }
}

// Shell sort: small, no recursion, not stable (neither is qsort).
void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *))
{
    uint8_t *b = base;
    size_t   gap = 1;
    while (gap < n / 3)
        gap = gap * 3 + 1;
    for (; gap > 0; gap /= 3)
        for (size_t i = gap; i < n; i++)
            for (size_t j = i; j >= gap && cmp(b + (j - gap) * size, b + j * size) > 0; j -= gap)
                qswap(b + (j - gap) * size, b + j * size, size);
}

void *bsearch(const void *key, const void *base, size_t n, size_t size, int (*cmp)(const void *, const void *))
{
    const uint8_t *b = base;
    size_t         lo = 0, hi = n;
    while (lo < hi)
    {
        size_t mid = (lo + hi) / 2;
        int    c = cmp(key, b + mid * size);
        if (c == 0)
            return (void *)(b + mid * size);
        if (c < 0)
            hi = mid;
        else
            lo = mid + 1;
    }
    return NULL;
}

int strcasecmp(const char *a, const char *b)
{
    while (*a && tolower((uint8_t)*a) == tolower((uint8_t)*b))
        a++, b++;
    return tolower((uint8_t)*a) - tolower((uint8_t)*b);
}

char *strchr(const char *s, int c)
{
    for (;; s++)
    {
        if (*s == (char)c)
            return (char *)s;
        if (*s == 0)
            return NULL;
    }
}

char *strrchr(const char *s, int c)
{
    const char *r = NULL;
    for (;; s++)
    {
        if (*s == (char)c)
            r = s;
        if (*s == 0)
            return (char *)r;
    }
}

#endif

void napp_strlcpy(char *d, const char *s, size_t size)
{
    size_t n = strlen(s);
    if (size == 0)
        return;
    if (n >= size)
        n = size - 1;
    memcpy(d, s, n);
    d[n] = 0;
}

#ifndef NAPP_HOST
typedef struct { char *p; size_t left; int n; } t_Out;

static void outc(t_Out *o, char c)
{
    if (o->left > 1)
    {
        *o->p++ = c;
        o->left--;
    }
    o->n++;
}

// %s %c %d %i %u %x %X %p %%, with - 0 + and space, a width, a precision (* for both too), h and l: what the drivers
// use, and the PC's library has (mame/test.py napp-format compares them). Not: ll, floating point.
int vsnprintf(char *out, size_t size, const char *fmt, va_list ap)
{
    t_Out o = { out, size, 0 };
    for (; *fmt; fmt++)
    {
        if (*fmt != '%')
        {
            outc(&o, *fmt);
            continue;
        }
        fmt++;
        bool left = false, zero = false;
        char sign = 0;                                  // Before the number: '-', or what + or a space asked for.
        char plus = 0;
        int  width = 0, prec = -1;
        for (;; fmt++)
        {
            if (*fmt == '-')
                left = true;
            else if (*fmt == '0')
                zero = true;
            else if (*fmt == '+' || (*fmt == ' ' && plus == 0))
                plus = *fmt;
            else if (*fmt != ' ')
                break;
        }
        if (*fmt == '*')
        {
            width = va_arg(ap, int);
            if (width < 0)
                left = true, width = -width;
            fmt++;
        }
        else
            while (*fmt >= '0' && *fmt <= '9')
                width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.')
        {
            fmt++;
            prec = 0;
            if (*fmt == '*')
            {
                prec = va_arg(ap, int);                 // Less than 0: as if it was not there.
                fmt++;
            }
            else
                while (*fmt >= '0' && *fmt <= '9')
                    prec = prec * 10 + (*fmt++ - '0');
        }
        while (*fmt == 'l' || *fmt == 'h')
            fmt++;
        char        num[12];
        const char *s = num;
        int         len = -1, digits = 0;               // digits: zeros before the number, for its precision.
        switch (*fmt)
        {
            case 's':
                s = va_arg(ap, const char *);
                if (s == NULL)
                    s = "(null)";
                for (len = 0; (prec < 0 || len < prec) && s[len] != 0; len++)       // It may have no end (%.8s).
                    ;
                zero = false;
                break;
            case 'c':
                num[0] = (char)va_arg(ap, int);
                len  = 1;
                zero = false;
                break;
            case 'p':
                prec = 8;
                // fall through
            case 'd':
            case 'i':
            case 'u':
            case 'x':
            case 'X':
            {
                uint32_t v = va_arg(ap, uint32_t);
                if (*fmt == 'd' || *fmt == 'i')
                {
                    sign = plus;
                    if ((int32_t)v < 0)
                        sign = '-', v = 0u - v;
                }
                unsigned base = (*fmt == 'x' || *fmt == 'X' || *fmt == 'p') ? 16 : 10;
                const char *dig = *fmt == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
                char *p = num + sizeof(num) - 1;
                *p = 0;
                while (v != 0 || (prec != 0 && *p == 0))
                {
                    *--p = dig[v % base];
                    v /= base;
                }
                s   = p;
                len = (int)(num + sizeof(num) - 1 - p);
                if (prec >= 0)
                    zero = false;
                digits = prec > len ? prec - len : 0;
                break;
            }
            case 0:
                fmt--;
                continue;
            default:
                num[0] = *fmt;
                len    = 1;
                break;
        }
        width -= len + digits + (sign != 0 ? 1 : 0);
        if (left)
            zero = false;
        if (!left && !zero)
            for (; width > 0; width--)
                outc(&o, ' ');
        if (sign != 0)
            outc(&o, sign);
        for (; zero && width > 0; width--)
            outc(&o, '0');
        while (digits-- > 0)
            outc(&o, '0');
        while (len-- > 0)
            outc(&o, *s++);
        for (; width > 0; width--)
            outc(&o, ' ');
    }
    if (size > 0)
        *o.p = 0;
    return o.n;
}

int snprintf(char *out, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out, size, fmt, ap);
    va_end(ap);
    return n;
}

int sprintf(char *out, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out, 0x7FFFFFFF, fmt, ap);
    va_end(ap);
    return n;
}

#endif

// ---------------------------------------------------------------------------
// The heap.
// ---------------------------------------------------------------------------
static uint8_t *heapAt, *heapEnd, *heapStart;
static uint8_t *conCol, *conColSent;                    // The console's colours (con_init), in the heap.

void *napp_alloc(size_t n)
{
    n = (n + 7) & ~(size_t)7;
    if (heapAt == NULL || (size_t)(heapEnd - heapAt) < n)
        return NULL;
    void *p = heapAt;
    heapAt += n;
    memset(p, 0, n);
    return p;
}

size_t napp_left(void)
{
    return heapAt == NULL ? 0 : (size_t)(heapEnd - heapAt) & ~(size_t)7;
}

void napp_free_all(void)
{
    heapAt = heapStart;
    conCol = conColSent = NULL;                         // con_init's again.
}

void napp_init(const t_NappApi *api)
{
    napp      = api;
    heapStart = heapAt = (uint8_t *)(((uintptr_t)api->mem + 7) & ~(uintptr_t)7);
    heapEnd   = api->mem + api->memLen;
    conCol    = conColSent = NULL;
}

// ---------------------------------------------------------------------------
// The screen.
// ---------------------------------------------------------------------------
#define VDP_DATA    0xA0
#define VDP_CTRL    0xA1
#define NAMES40     0x1800                  // As the boot menu (mame/test.py reads them there).
#define NAMES80     0x1000
#define PATS        0x0800
#define MARK        0x3FFE
#define COLT        0x2000                  // The colours of the positions (con_colour), as the boot menu's.

static uint8_t conBuf[80 * CON_ROWS], conSent[80 * CON_ROWS];
static uint8_t conAttr = CON_NORMAL;
static bool    conColOn, conPic;               // conPic: a TMS9918A, as Graphics II for its colours (con_init_menu).
static int     conW = 40, conX, conY, conInv;
static uint16_t conNames = NAMES40;

static void vdpReg(int r, uint8_t v)
{
    napp->out(VDP_CTRL, v);
    napp->out(VDP_CTRL, (uint8_t)(0x80 | r));
}

static void vdpAt(uint16_t a)
{
    napp->out(VDP_CTRL, (uint8_t)a);
    napp->out(VDP_CTRL, (uint8_t)(0x40 | (a >> 8)));
}

void con_init(int cols)
{
    if (cols == 0)
        cols = napp->cols;
    if (napp->vdp == NAPP_VDP_TMS)
        cols = 40;
    conW     = cols == 80 ? 80 : 40;
    conNames = conW == 80 ? NAMES80 : NAMES40;
    (void)napp->in(VDP_CTRL);
    if (napp->vdp != NAPP_VDP_TMS)
    {
        vdpReg(57, 0x1C);                   // Unlocked: 80 columns. A TMS9918A has no such registers.
        vdpReg(57, 0x1C);
        vdpReg(50, 0x00);                   // One pair of colours, R7's.
    }
    static const uint8_t regs[8] = { 0x00, 0x90, 0x06, 0x80, PATS / 0x800, 0x76, 0x00, 0xF1 };
    for (int r = 0; r < 8; r++)
        vdpReg(r, regs[r]);
    vdpReg(0, conW == 80 ? 0x04 : 0x00);
    vdpReg(2, (uint8_t)(conNames / 0x400));
    vdpAt(PATS);
    for (int i = 0; i < 2048; i++)
        napp->out(VDP_DATA, napp->font[i]);
    vdpAt(MARK);
    napp->out(VDP_DATA, 'M');
    napp->out(VDP_DATA, (uint8_t)conW);
    vdpAt(conNames);
    for (int i = 0; i < conW * CON_ROWS; i++)
        napp->out(VDP_DATA, ' ');
    memset(conBuf, ' ', sizeof(conBuf));
    memset(conSent, ' ', sizeof(conSent));
    conX = conY = conInv = 0;
    conColOn = conPic = false;
    conAttr  = CON_NORMAL;
    if (conCol == NULL)                     // For con_colour(): in the program's memory (PSRAM), not its SRAM.
    {
        conCol = napp_alloc(2 * 80 * CON_ROWS);
        if (conCol != NULL)
            conColSent = conCol + 80 * CON_ROWS;
    }
    vdpReg(1, 0xD0);                        // The display on.
}

int con_cols(void)
{
    return conW;
}

#pragma GCC push_options
#pragma GCC optimize ("Os")
#include "NabuTxtPic.inl"

// A byte for a TMS9918A that shows Graphics II: it takes one each 8 us.
static void conPicOut(uint8_t v)
{
#ifndef NAPP_HOST
    uint32_t t = (uint32_t)napp->micros();
    napp->out(VDP_DATA, v);
    while ((uint32_t)napp->micros() - t < 9)
        ;
#else
    napp->out(VDP_DATA, v);
#endif
}

void con_init_menu(int cols)
{
    con_init(cols);
    if (napp->vdp != NAPP_VDP_TMS || conCol == NULL)
    {
        vdpAt(0x3B00);                      // No sprites (con_init's table).
        napp->out(VDP_DATA, 0xD0);
        return;
    }
    static const uint8_t regs[8] = { 0x02, 0x80, 0x06, 0xFF, 0x03, 0x36, 0x00, 0xF1 };
    for (int r = 1; r <= 8; r++)            // R1 first: off until con_show().
        vdpReg(r & 7, regs[r & 7]);
    vdpAt(0);                               // Black: patterns, and the colours at 2000h.
    for (int i = 0; i < 0x1800; i++)
        conPicOut(0);
    for (int i = 0; i < 768; i++)           // The names at 1800h.
        conPicOut((uint8_t)i);
    conPicOut(0xD0);                           // The sprites, 1B00h: none.
    vdpAt(COLT);
    for (int i = 0; i < 0x1800; i++)
        conPicOut(CON_NORMAL);
    memset(conCol, CON_NORMAL, 80 * CON_ROWS);
    memset(conColSent, CON_NORMAL, 80 * CON_ROWS);
    vdpAt(MARK);
    conPicOut('G');
    conPic = true;
}

// con_show() as Graphics II: the rows that changed.
static void conPicShow(void)
{
    uint8_t pat[256], col[32];
    for (int y = 0; y < CON_ROWS; y++)
    {
        int o = y * 80;
        if (memcmp(&conBuf[o], &conSent[o], 40) == 0 && memcmp(&conCol[o], &conColSent[o], 40) == 0)
            continue;
        memcpy(&conSent[o], &conBuf[o], 40);
        memcpy(&conColSent[o], &conCol[o], 40);
        txpRow(napp->font, &conBuf[o], &conCol[o], pat, col);
        vdpAt((uint16_t)(y * 256));
        for (int i = 0; i < 256; i++)
            conPicOut(pat[i]);
        vdpAt((uint16_t)(COLT + y * 256));
        for (int i = 0; i < 256; i++)
            conPicOut(col[i >> 3]);
#ifdef NAPP_HOST
        vdpAt((uint16_t)(0x1C00 + y * 40));  // The text, for the tests (mame/test.py).
        for (int i = 0; i < 40; i++)
            napp->out(VDP_DATA, conBuf[o + i]);
#endif
    }
    vdpReg(1, 0xC0);
}

// The screen as con_init() had it, off: the program's own is next, and may not know of these registers.
static void menuLeave(void)
{
    vdpReg(1, 0x80);
    if (napp->vdp != NAPP_VDP_TMS)
        vdpReg(50, 0);
    vdpReg(0, 0);
    conColOn = conPic = false;
}

void con_menu_end(void)
{
    menuLeave();
}

void con_help(int y, const char *s)
{
    uint8_t at[80];
    con_text(0, y, conW, s);
    if (conCol == NULL || (!conColOn && !conPic))
        return;
    txpKeys(s, at, conW);
    memcpy(&conCol[y * 80], at, (size_t)conW);
}
#pragma GCC pop_options

int con_colour(int c)
{
    if (conPic)
    {
        conAttr = (uint8_t)(c != 0 ? c : CON_NORMAL);
        return 1;
    }
    if (napp->vdp == NAPP_VDP_TMS)
        return 0;
    if (!conColOn)                          // From now on: each position its colours, all as they were.
    {
        if (conCol == NULL)
            return 0;
        conColOn = true;
        memset(conCol, CON_NORMAL, 80 * CON_ROWS);
        memset(conColSent, CON_NORMAL, 80 * CON_ROWS);
        vdpAt(COLT);
        for (int i = 0; i < conW * CON_ROWS; i++)
            napp->out(VDP_DATA, CON_NORMAL);
        vdpReg(3, COLT / 0x40);
        vdpReg(50, 0x02);
    }
    conAttr = (uint8_t)(c != 0 ? c : CON_NORMAL);
    return 1;
}

void con_clear(void)
{
    memset(conBuf, ' ', sizeof(conBuf));
    if (conCol != NULL)
        memset(conCol, CON_NORMAL, 80 * CON_ROWS);
    conX = conY = 0;
}

void con_at(int x, int y)
{
    conX = x;
    conY = y;
}

void con_inverse(int on)
{
    conInv = on ? 0x80 : 0;
}

void con_putc(int c)
{
    if (c == '\n')
    {
        conX = 0;
        conY++;
        return;
    }
    if (conX >= 0 && conX < conW && conY >= 0 && conY < CON_ROWS)
    {
        conBuf[conY * 80 + conX] = (uint8_t)((c & 0x7F) | conInv);
        if (conCol != NULL)
            conCol[conY * 80 + conX] = conAttr;
    }
    conX++;
}

void con_puts(const char *s)
{
    while (*s)
        con_putc((uint8_t)*s++);
}

void con_printf(const char *fmt, ...)
{
    char    line[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    con_puts(line);
}

void con_fill(int x, int y, int w, int c)
{
    con_at(x, y);
    while (w-- > 0)
        con_putc(c);
}

void con_text(int x, int y, int w, const char *s)
{
    con_at(x, y);
    for (; w > 0 && *s; w--)
        con_putc((uint8_t)*s++);
    while (w-- > 0)
        con_putc(' ');
}

void con_show(void)
{
    if (conPic)
    {
        conPicShow();
        return;
    }
    for (int y = 0; y < CON_ROWS; y++)
    {
        uint8_t *b = &conBuf[y * 80], *s = &conSent[y * 80];
        int      x = 0;
        while (x < conW)
        {
            if (b[x] == s[x])
            {
                x++;
                continue;
            }
            vdpAt((uint16_t)(conNames + y * conW + x));
            while (x < conW && b[x] != s[x])
            {
                napp->out(VDP_DATA, b[x]);
                s[x] = b[x];
                x++;
            }
        }
        if (!conColOn || conCol == NULL)
            continue;
        b = &conCol[y * 80], s = &conColSent[y * 80];
        for (x = 0; x < conW;)
        {
            if (b[x] == s[x])
            {
                x++;
                continue;
            }
            vdpAt((uint16_t)(COLT + y * conW + x));
            while (x < conW && b[x] != s[x])
            {
                napp->out(VDP_DATA, b[x]);
                s[x] = b[x];
                x++;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Keys.
// ---------------------------------------------------------------------------
// key_joy(): joystick 1 as keys, from its bytes in key(): so on older firmware too.
static bool     joyKeys;
static int      joySel, joyNow, joyHeld;
static uint32_t joyAgain;
static bool     joyBack, joyBefore;

int joy_get(int n)
{
    if (napp->size < offsetof(t_NappApi, joy) + sizeof(napp->joy) || napp->joy == NULL)
        return 0;
    return napp->joy(n);
}

// ---------------------------------------------------------------------------
// Interrupts and the firmware itself.
// ---------------------------------------------------------------------------
int napp_timer(uint32_t hz, void (*fn)(void *ctx), void *ctx)
{
    return NAPP_HAS(napp, timerStart) ? napp->timerStart(hz, fn, ctx) : -1;
}

void napp_timer_stop(int timer)
{
    if (NAPP_HAS(napp, timerStop))
        napp->timerStop(timer);
}

uint32_t napp_lock(void)
{
    return NAPP_HAS(napp, lock) ? napp->lock() : 0;
}

void napp_unlock(uint32_t saved)
{
    if (NAPP_HAS(napp, unlock))
        napp->unlock(saved);
}

bool napp_irq(int irq, void (*handler)(void))
{
    return NAPP_HAS(napp, irq) ? napp->irq(irq, handler) : false;
}

void *napp_sym(const char *name)
{
    return NAPP_HAS(napp, sym) ? napp->sym(name) : NULL;
}

bool napp_core0(void (*fn)(void *ctx), void *ctx)
{
    return NAPP_HAS(napp, core0) ? napp->core0(fn, ctx) : false;
}

// napp_cfg: the file read once, kept here as text.
static char cfgText[512], cfgPath[NAPP_PATH_LEN];
static bool cfgRead;
static void cfgLoad(void)
{
    if (cfgRead)
        return;
    cfgRead = true;
    napp_strlcpy(cfgPath, napp->path != NULL ? napp->path : "", sizeof(cfgPath) - 4);
    char *dot = strrchr(cfgPath, '.');
    if (dot == NULL || strchr(dot, '/') != NULL)
        dot = cfgPath + strlen(cfgPath);
    strcpy(dot, ".cfg");
    int n = napp->sdRead(cfgPath, 0, cfgText, sizeof(cfgText) - 1);
    cfgText[n > 0 ? n : 0] = 0;
}

// Where name= starts a line, else NULL.
static char *cfgFind(const char *name)
{
    size_t len = strlen(name);
    for (char *p = cfgText; *p != 0; )
    {
        if (strncmp(p, name, len) == 0 && p[len] == '=')
            return p;
        p = strchr(p, '\n');
        if (p == NULL)
            break;
        p++;
    }
    return NULL;
}

int napp_cfg_get(const char *name, int def)
{
    cfgLoad();
    char *p = cfgFind(name);
    return p != NULL ? atoi(p + strlen(name) + 1) : def;
}

bool napp_cfg_set(const char *name, int value)
{
    cfgLoad();
    char *p = cfgFind(name);
    if (p != NULL)                                      // The old line out.
    {
        char *e = strchr(p, '\n');
        memmove(p, e != NULL ? e + 1 : p + strlen(p), strlen(e != NULL ? e + 1 : p + strlen(p)) + 1);
    }
    size_t len = strlen(cfgText);
    if (len > 0 && cfgText[len - 1] != '\n' && len + 1 < sizeof(cfgText))
        cfgText[len++] = '\n', cfgText[len] = 0;
    snprintf(cfgText + len, sizeof(cfgText) - len, "%s=%d\n", name, value);
    return napp->sdWrite(cfgPath, cfgText, (uint32_t)strlen(cfgText));
}

bool napp_help_asked(void)
{
    return NAPP_HAS(napp, helpAsked) ? napp->helpAsked() : false;
}

// The menu and its screenshot: small, not fast. Some plugins have only a few KB of SRAM left, and one that outgrows it
// has its slower part in PSRAM (build.sh).
#pragma GCC push_options
#pragma GCC optimize ("Os")
// The TMS9918A's colours, as the F18A has them at power on.
static const uint16_t helpTms[16] = { 0x000, 0x000, 0x2C3, 0x5D6, 0x21E, 0x54F, 0xD42, 0x4EF,
                                      0xF43, 0xF76, 0xDC3, 0xED6, 0x2B2, 0xC5C, 0xCCC, 0xFFF };

// ---------------------------------------------------------------------------
// Screenshots: a BMP, of 256 colours if it has no more, else of 24 bits. Written a piece at a time: the programs' memory
// is their own, there is none for a whole one.
// ---------------------------------------------------------------------------
static bool   (*shotGet)(t_NappShot *shot);
static char     shotSaid[48];
static const char *shotPath;                            // While it is written.
static uint8_t *shotBuf;
static uint32_t shotLen, shotAt;
static bool     shotOk;

void napp_shot(bool (*get)(t_NappShot *shot))
{
    shotGet = get;
}

static void shotFlush(void)
{
    if (shotOk && shotLen > 0)
        shotOk = shotAt == 0 ? napp->sdWrite(shotPath, shotBuf, shotLen) : napp->sdWriteAt(shotPath, shotAt, shotBuf, shotLen);
    shotAt += shotLen;
    shotLen = 0;
}

static void shotByte(uint32_t v)
{
    shotBuf[shotLen++] = (uint8_t)v;
    if (shotLen == NAPP_SHOT_WORK - 4096)
        shotFlush();
}

static void shotLe(uint32_t v, int n)
{
    for (; n > 0; n--, v >>= 8)
        shotByte(v);
}

const char *napp_shot_save(void)
{
    t_NappShot s;
    memset(&s, 0, sizeof(s));
    napp_strlcpy(shotSaid, "No picture yet", sizeof(shotSaid));
    if (shotGet == NULL || !shotGet(&s) || s.work == NULL || s.w > NAPP_SHOT_W)
        return shotSaid;

    // Its name: the file's (a zip's too), or of one of a game's files the folder's.
    const char *file = napp->size >= offsetof(t_NappApi, file) + sizeof(napp->file) && napp->file != NULL ? napp->file : "";
    if (s.file != NULL)
        file = s.file;
    const char *end = file + strlen(file), *from = strrchr(file, '/'), *dot = strrchr(file, '.');
    if (s.folder && from != NULL && from > file && !(dot != NULL && strcasecmp(dot, ".zip") == 0))
    {
        end = from;
        for (from--; from > file && *from != '/'; from--)
            ;
        if (*from == '/')
            from++;
    }
    else
    {
        from = from != NULL ? from + 1 : file;
        if (dot != NULL && dot > from)
            end = dot;
    }
    char name[25];
    int  n = 0;
    for (; from < end && n < (int)sizeof(name) - 1; from++)
        name[n++] = (uint8_t)*from < ' ' || strchr("\\/:*?\"<>|#%", *from) != NULL ? '_' : *from;
    while (n > 0 && name[n - 1] == ' ')
        n--;
    name[n] = 0;
    if (n == 0)
        napp_strlcpy(name, "shot", sizeof(name));
    char     path[NAPP_PATH_LEN];
    uint32_t size;
    bool     dir;
    int      no = 0;
    do
        snprintf(path, sizeof(path), "%s%sshots/%s %d.bmp", napp->startDir, napp->startDir[0] != 0 ? "/" : "", name, ++no);
    while (no < 999 && napp->sdSize(path, &size, &dir));
    shotPath = path;

    // Its colours: work has each one's number first, then what is to be written.
    uint16_t rgb[NAPP_SHOT_W], pal[256];
    uint8_t *map = s.work;
    int      colours = 0;
    memset(map, 0, 4096);
    for (int y = 0; y < s.h && colours <= 256; y++)
    {
        s.line(y, rgb);
        for (int x = 0; x < s.w; x++)
        {
            uint16_t c = rgb[x] & 0xFFF;
            if (map[c] != 0 || (colours > 0 && c == pal[0]))    // 0: none yet, but the first one's is that.
                continue;
            if (colours < 256)
            {
                map[c]         = (uint8_t)colours;
                pal[colours++] = c;
            }
            else
            {
                colours = 257;
                break;
            }
        }
    }
    bool     deep = colours > 256;
    uint32_t row = (uint32_t)(deep ? s.w * 3 + 3 : s.w + 3) & ~3u, head = deep ? 54 : 1078;
    shotBuf = s.work + 4096;
    shotLen = shotAt = 0;
    shotOk  = true;
    shotByte('B');
    shotByte('M');
    shotLe(head + row * (uint32_t)s.h, 4);
    shotLe(0, 4);
    shotLe(head, 4);
    shotLe(40, 4);
    shotLe((uint32_t)s.w, 4);
    shotLe((uint32_t)s.h, 4);
    shotLe(1 | ((deep ? 24u : 8u) << 16), 4);
    shotLe(0, 4);
    shotLe(row * (uint32_t)s.h, 4);
    shotLe(2835, 4);
    shotLe(2835, 4);
    shotLe(deep ? 0 : 256, 4);
    shotLe(0, 4);
    for (int i = 0; !deep && i < 256; i++)
    {
        uint32_t c = i < colours ? pal[i] : 0;
        shotLe((c & 15) * 0x11 | ((c >> 4) & 15) * 0x1100 | ((c >> 8) & 15) * 0x110000, 4);
    }
    for (int y = s.h - 1; y >= 0 && shotOk; y--)        // From the bottom.
    {
        s.line(y, rgb);
        uint32_t at = 0;
        for (int x = 0; x < s.w; x++)
        {
            uint32_t c = rgb[x] & 0xFFF;
            if (deep)
                shotLe((c & 15) * 0x11 | ((c >> 4) & 15) * 0x1100 | ((c >> 8) & 15) * 0x110000, 3);
            else
                shotByte(map[c]);
            at += deep ? 3 : 1;
        }
        for (; at < row; at++)
            shotByte(0);
    }
    shotFlush();
    char t[NAPP_PATH_LEN + 48];
    snprintf(t, sizeof(t), "napp_shot: %s: %s", shotPath, shotOk ? "saved" : "not written");
    napp->log(t);
    if (shotOk)
        snprintf(shotSaid, sizeof(shotSaid), "Saved: %s %d.bmp", name, no);
    else
        napp_strlcpy(shotSaid, "Not saved (no SD card?)", sizeof(shotSaid));
    return shotSaid;
}

static bool helpClose;
void napp_help_close(void)
{
    helpClose = true;
}

int napp_help(const char *title, const char *const *help, const t_NappSetting *set, int nset)
{
    helpClose = false;
    uint8_t vol[3];
    for (int i = 0; i < 3; i++)                         // Quiet: the volumes, put back after.
    {
        napp->out(0x41, (uint8_t)(8 + i));
        vol[i] = (uint8_t)napp->in(0x40);
        napp->out(0x41, (uint8_t)(8 + i));
        napp->out(0x40, 0);
    }
    if (napp->vdp != NAPP_VDP_TMS)                      // An F18A's or PICO9918's own: as at power on.
    {
        (void)napp->in(VDP_CTRL);
        vdpReg(57, 0x1C);
        vdpReg(57, 0x1C);
        vdpReg(50, 0);
        vdpReg(56, 0);                                  // A PICO9918's GPU stopped (its high resolution runs one).
        vdpReg(49, 0);
        vdpReg(31, 0);
        for (int r = 24; r <= 29; r++)
            vdpReg(r, 0);
        vdpReg(51, 32);
        vdpReg(15, 0);
        vdpReg(47, 0xC0);                               // The palette's first 16, from 0.
        for (int i = 0; i < 16; i++)
        {
            napp->out(VDP_DATA, (uint8_t)(helpTms[i] >> 8));
            napp->out(VDP_DATA, (uint8_t)helpTms[i]);
        }
        vdpReg(47, 0);
    }
    napp->log("napp_help: shown");
    con_init_menu(0);

    key_menu(true);
    int  shot = shotGet != NULL ? nset + 1 : -1, quit = shotGet != NULL ? nset + 2 : nset + 1;
    int  items = quit + 1, sel = 0, cols = con_cols(), result = NAPP_HELP_BACK;
    const char *said = "Save a screenshot (S)";
    bool draw = true;
    for (;;)
    {
        if (draw)
        {
            char line[100];
            con_clear();
            snprintf(line, sizeof(line), " %s: help and settings", title);
            con_inverse(!con_colour(CON_TITLE));        // As the boot menu: the title yellow, the bar cyan.
            con_text(0, 0, cols, line);
            for (int i = 0; i < items; i++)
            {
                if (i < nset)
                    snprintf(line, sizeof(line), "  %-19s %s", set[i].name, set[i].value != NULL ? set[i].value() : "");
                else
                    snprintf(line, sizeof(line), "  %s", i == nset ? "Back to the game" : i == shot ? said : "Quit to the menu");
                con_colour(i == sel ? CON_SELECT : CON_NORMAL);
                con_inverse(i == sel);
                con_text(0, 2 + i, cols, line);
                if (i < nset && i != sel && set[i].value != NULL)   // What it is now: green.
                {
                    int x = 3 + (int)strlen(set[i].name);
                    con_colour(CON_GREEN);
                    con_text(x < 22 ? 22 : x, 2 + i, cols - (x < 22 ? 22 : x), set[i].value());
                }
                con_inverse(0);
            }
            int y = 3 + items;
            if (help != NULL)
            {
                con_colour(CON_TITLE);
                con_text(0, y++, cols, " Controls");
                con_colour(CON_NORMAL);
                for (int i = 0; help[i] != NULL && y < 23; i++)
                    con_help(y++, help[i]);
            }
            con_colour(CON_GREY);
            con_text(0, 23, cols, cols >= 80 ? " Arrows or joystick 1: choose, change   Enter or button: take   Esc: back" :
                                               " Arrows, joystick 1: choose  Esc: back");
            con_show();
            draw = false;
        }
        int k = key_get();
        if (napp_help_asked() || k == K_ESC)
            break;
        if (shot >= 0 && (k == 's' || k == 'S' || (k == K_ENTER && sel == shot)))
        {
            sel = shot;
            con_colour(CON_SELECT);
            con_inverse(1);
            con_text(0, 2 + shot, cols, "  Saving ...");
            con_inverse(0);
            con_show();
            said = napp_shot_save();
        }
        else if (k == K_UP && sel > 0)
            sel--;
        else if (k == K_DOWN && sel + 1 < items)
            sel++;
        else if ((k == K_LEFT || k == K_RIGHT || k == K_ENTER) && sel < nset && set[sel].change != NULL)
        {
            set[sel].change(k == K_LEFT ? -1 : 1);
            joyHeld = 0;                                // Once for each push.
            if (helpClose)
                break;
            if (set[sel].value != NULL)
            {
                char t[80];
                snprintf(t, sizeof(t), "napp_help: %s: %s", set[sel].name, set[sel].value());
                napp->log(t);
            }
        }
        else if (k == K_ENTER && sel >= nset)
        {
            result = sel == quit ? NAPP_HELP_QUIT : NAPP_HELP_BACK;
            break;
        }
        else
            continue;
        draw = true;
    }
    key_menu(false);
    menuLeave();
    for (int i = 0; i < 3; i++)
    {
        napp->out(0x41, (uint8_t)(8 + i));
        napp->out(0x40, vol[i]);
    }
    napp->log(result == NAPP_HELP_QUIT ? "napp_help: quit" : "napp_help: back");
    return result;
}

#pragma GCC pop_options

bool napp_boot(const char *path)
{
    return NAPP_HAS(napp, boot) ? napp->boot(path) : false;
}

const char *napp_opens(const char *path)
{
    return NAPP_HAS(napp, opens) ? napp->opens(path) : NULL;
}

const char *napp_boot_err(void)
{
    return NAPP_HAS(napp, opens) && napp->bootErr != NULL ? napp->bootErr : "";
}

uint8_t napp_menu_flags(void)
{
    return NAPP_HAS(napp, opens) ? napp->menuFlags : 0;
}

bool hcca_open(void)
{
    return NAPP_HAS(napp, hccaOpen) ? napp->hccaOpen() : false;
}

void hcca_close(void)
{
    if (NAPP_HAS(napp, hccaClose))
        napp->hccaClose();
}

int hcca_read(void *buf, int max)
{
    return NAPP_HAS(napp, hccaRead) ? napp->hccaRead(buf, max) : 0;
}

int hcca_write(const void *buf, int len)
{
    return NAPP_HAS(napp, hccaWrite) ? napp->hccaWrite(buf, len) : 0;
}

int hcca_avail(void)
{
    return NAPP_HAS(napp, hccaAvail) ? napp->hccaAvail() : 0;
}

int hcca_room(void)
{
    return NAPP_HAS(napp, hccaRoom) ? napp->hccaRoom() : 0;
}


void key_joy(bool on)
{
    joyKeys = on;
    joyNow  = joyHeld = 0;
}

void key_menu(bool on)
{
    if (on)
    {
        joyBefore = joyKeys;
        key_joy(true);
        joyNow = joy_get(0) & 0x1F;
    }
    else
    {
        uint32_t t0 = napp->millis();
        while ((joy_get(0) & 0x10) && napp->millis() - t0 < 1000)
            napp->idle();
        key_joy(joyBefore);
    }
    joyBack = on;
}

int key_get(void)
{
    static const int dirs[4] = { K_LEFT, K_DOWN, K_RIGHT, K_UP };
    napp->idle();
    for (;;)
    {
        int k = napp->key();
        if (k < 0)
        {
            if (joyKeys && joyHeld != 0 && napp->millis() >= joyAgain)     // Held: again.
            {
                joyAgain = napp->millis() + 70;
                return joyHeld;
            }
            return 0;
        }
        if (joyBack && k == 0x84)
            return K_ESC;
        if (joyKeys && k >= 0x80 && k < 0x84)
            joySel = k & 3;
        if (joyKeys && k >= 0xA0 && k < 0xC0 && joySel == 0)
        {
            int s = k & 0x1F, on = s & ~joyNow;
            joyNow = s;
            if (joyHeld != 0 && !(s & (1 << (joyHeld == K_LEFT ? 0 : joyHeld == K_DOWN ? 1 : joyHeld == K_RIGHT ? 2 : 3))))
                joyHeld = 0;
            if (on & 0x10)
                return K_ENTER;
            for (int i = 0; i < 4; i++)
                if (on & (1 << i))
                {
                    joyHeld  = dirs[i];
                    joyAgain = napp->millis() + 400;
                    return dirs[i];
                }
            continue;
        }
        if (k >= 0xE0 && k <= 0xE7)
        {
            static const int map[8] = { K_RIGHT, K_LEFT, K_UP, K_DOWN, K_FWD, K_BACK, K_NO, K_YES };
            return map[k - 0xE0];
        }
        if (k < 0x80)
            return k;
        // Released keys, the joysticks: not keys.
    }
}

int key_wait(void)
{
    for (;;)
    {
        int k = key_get();
        if (k != 0)
            return k;
    }
}

void key_any(void)
{
    key_menu(true);
    key_wait();
    key_menu(false);
}

void napp_say(const char *title, const char *line1, const char *line2)
{
    const char *const part[] = { "\n ", title, "\n\n ", line1, "\n ", line2, "\n\n Press a key or the fire button\n for the menu." };
    con_init(0);
    for (unsigned i = 0; i < sizeof(part) / sizeof(part[0]); i++)      // (Not con_printf(): a file's name can be long.)
        con_puts(part[i]);
    con_show();
    key_any();
}

// ---------------------------------------------------------------------------
// The SD card.
// ---------------------------------------------------------------------------
static int entCompare(const t_NappDirEnt *a, const t_NappDirEnt *b)
{
    if (a->isDir != b->isDir)
        return a->isDir ? -1 : 1;
    return strcasecmp(a->name, b->name);
}

void napp_sort(t_NappDirEnt *e, int n)
{
    static const int gaps[] = { 701, 301, 132, 57, 23, 10, 4, 1 };
    t_NappDirEnt t;
    for (unsigned g = 0; g < sizeof(gaps) / sizeof(gaps[0]); g++)
    {
        int gap = gaps[g];
        for (int i = gap; i < n; i++)
        {
            t = e[i];
            int j = i;
            for (; j >= gap && entCompare(&e[j - gap], &t) > 0; j -= gap)
                e[j] = e[j - gap];
            e[j] = t;
        }
    }
}

int napp_dir(const char *dir, t_NappDirEnt *out, int max)
{
    int  n = 0;
    char first[NAPP_ENT_NAME];
    first[0] = 0;
    while (n < max)
    {
        int got = napp->sdList(dir, (uint32_t)n, &out[n], max - n);
        if (got < 0)
            return n == 0 ? -1 : n;
        if (got == 0)
            break;
        if (n > 0 && strcmp(out[n].name, first) == 0)   // No paging: the first page again.
            break;
        if (n == 0)
            napp_strlcpy(first, out[0].name, sizeof(first));
        n += got;
    }
    napp_sort(out, n);
    return n;
}

// ---------------------------------------------------------------------------
// RetroNET on the HCCA. The interrupt encoder tells when the UART can send, or has a byte: the PSG's port A has
// the one interrupt it is to tell of (as NabuWeb.c's rn*).
// ---------------------------------------------------------------------------
#define HCCA        0x80
#define PSG_DATA    0x40
#define PSG_ADDR    0x41
static int  rnMaskNow = -1;
static bool rnBuf;                          // The firmware's HCCA (hcca_*), else the encoder polled here.

static void psg(uint8_t r, uint8_t v)
{
    napp->out(PSG_ADDR, r);
    napp->out(PSG_DATA, v);
}

static void rnMask(int m)
{
    if (rnMaskNow != m)
    {
        rnMaskNow = m;
        psg(14, (uint8_t)m);
    }
}

static int rnStatus(void)
{
    napp->out(PSG_ADDR, 15);
    return napp->in(PSG_DATA);
}

void rn_init(void)
{
    rnBuf = hcca_open();
    if (rnBuf)
        return;
    psg(7, 0x7F);                           // No tones; port A out, B in.
    rnMaskNow = -1;
    rnMask(0);
}

static bool rnPut(uint8_t b)
{
    if (rnBuf)
    {
        uint32_t t0 = napp->millis();
        while (hcca_write(&b, 1) != 1)
        {
            if (napp->millis() - t0 > 3000)
                return false;
            napp->idle();
        }
        return true;
    }
    rnMask(0x40);
    uint32_t t0 = napp->millis();
    for (;;)
    {
        int s = rnStatus();
        if ((s & 1) && (s & 0x0E) == 0x02)
        {
            napp->out(HCCA, b);
            return true;
        }
        if (napp->millis() - t0 > 3000)
            return false;
        napp->idle();
    }
}

static bool rnPutN(const void *p, uint32_t n)
{
    const uint8_t *b = p;
    while (n-- > 0)
    {
        if (!rnPut(*b++))
            return false;
    }
    return true;
}

static bool rnPut16(uint16_t v) { return rnPut((uint8_t)v) && rnPut((uint8_t)(v >> 8)); }
static bool rnPut32(uint32_t v) { return rnPut16((uint16_t)v) && rnPut16((uint16_t)(v >> 16)); }

static bool rnName(const char *s)
{
    size_t n = strlen(s);
    if (n > 255)
        return false;
    return rnPut((uint8_t)n) && rnPutN(s, n);
}

static bool rnGet(uint8_t *b, uint32_t ms)
{
    if (rnBuf)
    {
        uint32_t t0 = napp->millis();
        while (hcca_read(b, 1) != 1)
        {
            if (napp->millis() - t0 > ms)
                return false;
            napp->idle();
        }
        return true;
    }
    rnMask(0x80);
    uint32_t t0 = napp->millis();
    for (;;)
    {
        int s = rnStatus();
        if ((s & 1) && (s & 0x0E) == 0x00)
        {
            *b = napp->in(HCCA);
            return true;
        }
        if (napp->millis() - t0 > ms)
            return false;
        napp->idle();
    }
}

static bool rnGetN(void *p, uint32_t n)
{
    uint8_t *b = p;
    for (uint32_t i = 0; i < n; i++)
    {
        if (!rnGet(&b[i], i == 0 ? 10000 : 2000))
            return false;
    }
    return true;
}

static bool rnEnd(bool ok)
{
    if (!rnBuf)
        rnMask(0);                          // No interrupt waits between commands.
    else if (!ok)
    {
        uint8_t junk[64];                   // What a command that failed left: not the next one's.
        while (hcca_read(junk, sizeof(junk)) > 0)
            ;
    }
    return ok;
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

bool rn_list(const char *path, const char *wild, uint8_t flags, uint16_t *count)
{
    uint8_t r[2];
    // The store's top is ".": DJ's adapter cannot read a name of 0 bytes, and then takes the rest for commands.
    bool ok = rnPut(0xB1) && rnName(path[0] ? path : ".") && rnName(wild) && rnPut(flags) && rnGetN(r, 2);
    *count = ok ? le16(r) : 0;
    return rnEnd(ok);
}

// 83 bytes: size (int32, -1 a folder, -2 not there), created and modified (year 16 bits, month, day, hour, minute,
// second), the name's length, the name (64).
bool rn_item(uint16_t index, t_NappDirEnt *e)
{
    uint8_t r[83];
    bool ok = rnPut(0xB2) && rnPut16(index) && rnGetN(r, sizeof(r));
    if (ok)
    {
        int32_t size = (int32_t)le32(r);
        int     n    = r[18] > 64 ? 64 : r[18];
        e->isDir = size == -1;
        e->size  = size < 0 ? 0 : (uint32_t)size;
        memcpy(e->name, &r[19], (size_t)n);
        e->name[n] = 0;
    }
    return rnEnd(ok);
}

bool rn_size(const char *name, int32_t *size)
{
    uint8_t r[4];
    bool ok = rnPut(0xA8) && rnName(name) && rnGetN(r, 4);
    *size = ok ? (int32_t)le32(r) : -1;
    return rnEnd(ok);
}

bool rn_open(const char *name, bool write, uint8_t *handle)
{
    bool ok = rnPut(0xA3) && rnName(name) && rnPut16(write ? 1 : 0) && rnPut(RN_NONE) && rnGetN(handle, 1);
    return rnEnd(ok && *handle != RN_NONE);
}

bool rn_read(uint8_t handle, uint32_t at, void *buf, uint16_t len, uint16_t *got)
{
    uint8_t r[2];
    *got = 0;
    bool ok = rnPut(0xA5) && rnPut(handle) && rnPut32(at) && rnPut16(len) && rnGetN(r, 2);
    if (ok)
    {
        uint16_t n = le16(r);
        if (n > len)
            return rnEnd(false);
        ok   = rnGetN(buf, n);
        *got = n;
    }
    return rnEnd(ok);
}

bool rn_append(uint8_t handle, const void *buf, uint16_t len)
{
    return rnEnd(rnPut(0xA9) && rnPut(handle) && rnPut16(len) && rnPutN(buf, len));
}

bool rn_close(uint8_t handle)
{
    return rnEnd(rnPut(0xA7) && rnPut(handle));
}

bool rn_handle_size(uint8_t handle, int32_t *size)
{
    uint8_t r[4];
    bool ok = rnPut(0xA4) && rnPut(handle) && rnGetN(r, 4);
    *size = ok ? (int32_t)le32(r) : -1;
    return rnEnd(ok);
}

bool rn_delete(const char *name)
{
    return rnEnd(rnPut(0xAD) && rnName(name));
}

static bool rnDirCmd(uint8_t cmd, const char *name, uint8_t *r)
{
    return rnEnd(rnPut(cmd) && rnName(name) && rnGetN(r, 1));
}

bool rn_mkdir(const char *name)
{
    uint8_t r = 0;
    return rnDirCmd(0xEA, name, &r);
}

bool rn_rmdir(const char *name)
{
    uint8_t r = 0;
    return rnDirCmd(0xEB, name, &r);
}

bool rn_dir_exists(const char *name, bool *yes)
{
    uint8_t r = 0;
    bool ok = rnDirCmd(0xEC, name, &r);
    *yes = ok && r != 0;
    return ok;
}

bool rn_move(const char *from, const char *to)
{
    return rnEnd(rnPut(0xAF) && rnName(from) && rnName(to) && rnPut(1));
}

#ifndef NAPP_HOST                                       // The host's own there.
char *strtok(char *s, const char *delim)
{
    static char *next;
    if (s == NULL)
        s = next;
    if (s == NULL)
        return NULL;
    s += strspn(s, delim);
    if (*s == 0)
    {
        next = NULL;
        return NULL;
    }
    char *e = s + strcspn(s, delim);
    next = *e != 0 ? e + 1 : NULL;
    *e = 0;
    return s;
}

// ---------------------------------------------------------------------------
// sscanf: the integers, characters, strings and sets; no floating point.
// ---------------------------------------------------------------------------
int sscanf(const char *in, const char *fmt, ...)
{
    va_list     ap;
    const char *p = in;
    int         got = 0;
    va_start(ap, fmt);
    for (; *fmt; fmt++)
    {
        if (isspace((uint8_t)*fmt))
        {
            while (isspace((uint8_t)*p))
                p++;
            continue;
        }
        if (*fmt != '%' || fmt[1] == '%')
        {
            if (*fmt == '%')
                fmt++;
            if (*p != *fmt)
                break;
            p++;
            continue;
        }
        fmt++;
        bool skip = *fmt == '*';
        if (skip)
            fmt++;
        int width = 0;
        while (isdigit((uint8_t)*fmt))
            width = width * 10 + (*fmt++ - '0');
        int size = 0;                                   // -2 hh, -1 h, 1 l, 2 ll
        while (*fmt == 'h' || *fmt == 'l' || *fmt == 'j' || *fmt == 'z' || *fmt == 't')
            size += *fmt == 'h' ? -1 : *fmt == 'l' ? 1 : 0, fmt++;
        char c = *fmt;
        if (c == 0)
            break;
        if (c == 'n')
        {
            if (!skip)
                *va_arg(ap, int *) = (int)(p - in);
            continue;
        }
        if (c != 'c' && c != '[')
            while (isspace((uint8_t)*p))
                p++;
        if (*p == 0)
        {
            if (got == 0)
                got = -1;
            break;
        }
        if (c == 'c' || c == 's' || c == '[')
        {
            bool        set[256] = { false }, in2 = true;
            const char *q = p;
            if (c == '[')
            {
                fmt++;
                if (*fmt == '^')
                    in2 = false, fmt++;
                if (*fmt == ']')
                    set[(uint8_t)']'] = true, fmt++;
                for (; *fmt && *fmt != ']'; fmt++)
                    if (fmt[1] == '-' && fmt[2] && fmt[2] != ']')
                    {
                        for (int k = (uint8_t)fmt[0]; k <= (uint8_t)fmt[2]; k++)
                            set[k] = true;
                        fmt += 2;
                    }
                    else
                        set[(uint8_t)*fmt] = true;
                if (*fmt == 0)
                    break;
            }
            int max = width ? width : c == 'c' ? 1 : 0x7FFFFFFF;
            while (*q && (q - p) < max && (c == 'c' || (c == 's' ? !isspace((uint8_t)*q) : set[(uint8_t)*q] == in2)))
                q++;
            if (q == p || (c == 'c' && q - p < max))
                break;
            if (!skip)
            {
                char *out = va_arg(ap, char *);
                memcpy(out, p, (size_t)(q - p));
                if (c != 'c')
                    out[q - p] = 0;
                got++;
            }
            p = q;
            continue;
        }
        int base = c == 'd' || c == 'u' ? 10 : c == 'x' || c == 'X' || c == 'p' ? 16 : c == 'o' ? 8 : c == 'i' ? 0 : -1;
        if (base < 0)
            break;
        char        buf[40];
        int         max = width && width < (int)sizeof(buf) ? width : (int)sizeof(buf) - 1;
        int         n = 0;
        for (; p[n] && n < max && (isxdigit((uint8_t)p[n]) || p[n] == '-' || p[n] == '+' || p[n] == 'x' || p[n] == 'X'); n++)
            buf[n] = p[n];
        buf[n] = 0;
        char *e;
        long long v = buf[0] == '-' ? (long long)strtol(buf, &e, base) : (long long)strtoul(buf[0] == '+' ? buf + 1 : buf, &e, base);
        if (buf[0] == '+')
            e = e == buf + 1 ? buf : e;
        if (e == buf)
            break;
        p += e - buf;
        if (!skip)
        {
            void *out = va_arg(ap, void *);
            if (size <= -2)      *(char *)out = (char)v;
            else if (size == -1) *(short *)out = (short)v;
            else if (size >= 2)  *(long long *)out = v;
            else if (size == 1)  *(long *)out = (long)v;
            else                 *(int *)out = (int)v;
            got++;
        }
    }
    va_end(ap);
    return got;
}

int *__errno(void)
{
    static int e;
    return &e;
}
#endif
