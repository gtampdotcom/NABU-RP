// NabuWebBar.inl - the web browser's address bar, and the typing of an address. Included by NabuWeb.c.
// The bar is WEB_BAR lines above the page: back, again, home, the address, save, leave. Up at the top of the page goes to
// it, down or ESC back to the page, left and right choose, GO or the joystick's button does it. The address is typed on
// the keyboard, or with a joystick from letters drawn over the page (webPad): five rows, the last one of words.
// All of it in cells of 8 dots across, so a TMS9918A, with two colours in 8, has it as it is.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

enum { B_BACK, B_AGAIN, B_HOME, B_URL, B_SAVE, B_LEAVE, B_N };
#define B_URL_X     48                                  // The address: from here, 176 dots; the buttons are 16 each.
#define B_URL_W     176

static const uint8_t webIcon[B_N + 1][8] = {
    { 0x10, 0x30, 0x7E, 0xFE, 0x7E, 0x30, 0x10, 0x00 }, // Back
    { 0x3A, 0x46, 0x8E, 0x80, 0x80, 0x42, 0x3C, 0x00 }, // Again
    { 0x10, 0x38, 0x7C, 0xFE, 0x7C, 0x6C, 0x6C, 0x00 }, // Home
    { 0x38, 0x44, 0x44, 0xFE, 0xEE, 0xEE, 0xFE, 0x00 }, // HTTPS: a padlock
    { 0x10, 0x10, 0x10, 0x7C, 0x38, 0x10, 0xFE, 0x00 }, // Save
    { 0x82, 0x44, 0x28, 0x10, 0x28, 0x44, 0x82, 0x00 }, // Leave
};

static bool webPrompt;                                  // An address is being typed:
static char webTyped[WEB_URL];
static int  webTypedN;
static bool webAll;                                     // what is there goes with the first letter typed,
static bool webPad, webCaps;                            // the letters are on the screen,
static int  webPadY, webPadX;                           // and this is the one chosen.
static int  webPadHeld;                                 // An arrow held (its code): it goes on.

#define PAD_X       32
#define PAD_W       192
#define PAD_ROW     12
static const char *const webPadRow[2][4] = { { "1234567890-_", "qwertyuiop/?", "asdfghjkl:=&", "zxcvbnm.,~%#" },
                                             { "!@$*()[]'\"+;", "QWERTYUIOP/?", "ASDFGHJKL:=&", "ZXCVBNM.,~%#" } };
enum { P_WWW, P_COM, P_CAPS, P_DEL, P_CLEAR, P_ESC, P_GO, P_N };
static const struct { const char *name; uint8_t x, w; } webPadWord[P_N] = { { "www.", 0, 32 }, { ".com", 32, 32 }, { "Aa", 64, 24 },
    { "Del", 88, 24 }, { "Clr", 112, 24 }, { "Esc", 136, 24 }, { "Go", 160, 32 } };

static int webTextW(const char *s)
{
    t_WebStyle st = { 0 };
    int        w = 0;
    while (*s)
        w += webCharW((uint8_t)*s++, &st);
    return w;
}

static void webBox(int x, int y, int w, int h, uint8_t c)
{
    for (int i = 0; i < h; i++)
        memset(&picBuf[y + i][x], c, (size_t)w);
}

static void webBarIcon(int which, int x, uint8_t fg)
{
    for (int r = 0; r < 8; r++)
        for (int k = 0; k < 8; k++)
            if (webIcon[which][r] & (0x80 >> k))
                picBuf[2 + r][x + k] = fg;
}

static void webBar(void)
{
    const char *url  = webPrompt ? webTyped : webLoad == L_PAGE ? webNext : webUrl;
    bool        lock = strncasecmp(url, "https://", 8) == 0 && !webPrompt;
    webBox(0, 0, WEB_W, WEB_BAR, C_BAR);
    for (int i = 0; i < B_N; i++)
    {
        int  x   = i < B_URL ? i * 16 : i == B_URL ? B_URL_X : B_URL_X + B_URL_W + (i - B_URL - 1) * 16;
        bool sel = i == webBarSel && !webPrompt;
        if (i == B_URL)
            webBox(x, 1, B_URL_W, WEB_BAR - 2, sel ? C_HILITE : C_WHITE);
        else
        {
            if (sel)
                webBox(x, 0, 16, WEB_BAR, C_HILITE);
            webBarIcon(i, x + 4, sel ? C_BLACK : C_BARTEXT);
        }
    }
    int x = B_URL_X + 2, end = B_URL_X + B_URL_W - 2;
    if (lock)
    {
        webBarIcon(B_URL, B_URL_X, C_BLACK);
        x += 8;
    }
    if (!webPrompt && strncasecmp(url, "http://", 7) == 0)
        url += 7;
    else if (lock)
        url += 8;
    if (!webPrompt && strncasecmp(url, "about:", 6) == 0)
        url = "Type an address: press G";
    if (webPrompt)                                      // Its end, with where the next letter goes.
    {
        while (webTextW(url) > end - x - 6)
            url++;
        int w = webTextW(url);
        if (webAll && w > 0)
            webBox(x - 1, 1, w + 1, WEB_BAR - 2, C_LINK);
        else
            webBox(x + w, 2, 1, WEB_BAR - 4, C_BLACK);
    }
    webText(x, 2, url, webPrompt && webAll ? C_WHITE : C_BLACK, end);
}

static void webBarSays(char *line, size_t size)
{
    static const char *const says[B_N] = { "Back", "Load it again", "Home", "Type an address", "Save to the SD card: ", "Leave the browser" };
    bool link = webSel >= 0 && webSel < webLinkN && webLinkUrl[webSel] != NULL;
    snprintf(line, size, "%s%s", says[webBarSel], webBarSel != B_SAVE ? "" : link ? webLinkUrl[webSel] : "this page");
}

static void webPadDraw(void)
{
    int top = WEB_BAR + WEB_VIEW - 5 * PAD_ROW - 2;
    webBox(PAD_X - 8, top - 2, PAD_W + 16, 5 * PAD_ROW + 4, C_BAR);
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 12; c++)
        {
            char s[2] = { webPadRow[webCaps][r][c], 0 };
            bool sel = webPadY == r && webPadX == c;
            if (sel)
                webBox(PAD_X + c * 16, top + r * PAD_ROW, 16, PAD_ROW, C_HILITE);
            webText(PAD_X + c * 16 + (16 - webTextW(s)) / 2, top + r * PAD_ROW + 2, s, sel ? C_BLACK : C_BARTEXT, WEB_W);
        }
    for (int i = 0; i < P_N; i++)
    {
        int  x = PAD_X + webPadWord[i].x, w = webPadWord[i].w, y = top + 4 * PAD_ROW;
        bool sel = webPadY == 4 && webPadX == i;
        if (sel)
            webBox(x, y, w, PAD_ROW, C_HILITE);
        webText(x + (w - webTextW(webPadWord[i].name)) / 2, y + 2, webPadWord[i].name, sel ? C_BLACK : C_BARTEXT, WEB_W);
    }
}

// An address is to be typed, from the page's. pad: with the letters on the screen.
static void webEdit(bool pad)
{
    snprintf(webTyped, sizeof(webTyped), "%s", strncasecmp(webUrl, "about:", 6) == 0 ? "" : webUrl);
    webTypedN = (int)strlen(webTyped);
    webAll    = true;
    webPrompt = true;
    webPad    = pad;
    webCaps   = false;
    webPadY   = 1;
    webPadX   = 4;
    webHeld   = webPadHeld = 0;
    webNote   = false;
}

static void webType(const char *s)
{
    if (webAll)
        webTypedN = 0;
    webAll = false;
    while (*s && webTypedN < WEB_URL - 1)
        webTyped[webTypedN++] = *s++;
    webTyped[webTypedN] = 0;
}

static void webPadMove(int dx, int dy)
{
    int y = webPadY + dy;
    y = y < 0 ? 4 : y > 4 ? 0 : y;
    if (y == 4 && webPadY != 4)                         // Into the row of words, and out of it: the nearest one.
    {
        int at = webPadX * 16 + 8, i = 0;
        while (i < P_N - 1 && at >= webPadWord[i].x + webPadWord[i].w)
            i++;
        webPadX = i;
    }
    else if (y != 4 && webPadY == 4)
        webPadX = (webPadWord[webPadX].x + webPadWord[webPadX].w / 2) / 16;
    webPadY = y;
    int n = y == 4 ? P_N : 12;
    webPadX = (webPadX + dx + n) % n;
}

// A key while an address is typed. true: go to it.
static bool webEditKey(int b, bool joy)
{
    bool del = b == 0x7F || b == 8 || (b == 0xE1 && !webPad), go = false;
    if ((joy || b == 0xE2 || b == 0xE3) && !webPad)     // A joystick, or up or down: the letters.
    {
        if (b < 0xF0)
            webPad = true;
        return false;
    }
    if (webPad && b >= 0xE0 && b <= 0xE3)
    {
        webPadMove(b == 0xE0 ? 1 : b == 0xE1 ? -1 : 0, b == 0xE3 ? 1 : b == 0xE2 ? -1 : 0);
        webPadHeld = b;
        webHeldAt  = webNowMs() + 400;
        return false;
    }
    if (b >= 0xF0 && b <= 0xF3)
    {
        webPadHeld = 0;
        return false;
    }
    if (joy && b == '\r')
    {
        char s[2] = { webPadRow[webCaps][webPadY & 3][webPadX < 12 ? webPadX : 11], 0 };
        if (webPadY < 4)
            webType(s);
        else
            switch (webPadX)
            {
            case P_WWW:   webType("www."); break;
            case P_COM:   webType(".com"); break;
            case P_CAPS:  webCaps = !webCaps; break;
            case P_DEL:   del = true; break;
            case P_CLEAR: webAll = false; webTyped[webTypedN = 0] = 0; break;
            case P_ESC:   webPrompt = false; break;
            default:      go = true; break;
            }
    }
    else if (b == '\r' || b == '\n')
        go = true;
    else if (b == 0x1B || b == 0xEA)
        webPrompt = false;
    else if (b == 0xE0)                                 // Right: what is there stays.
        webAll = false;
    else if (b >= ' ' && b < 0x7F)
    {
        char s[2] = { (char)b, 0 };
        webType(s);
    }
    if (del)
    {
        webAll = false;
        if (webTypedN > 0)
            webTyped[--webTypedN] = 0;
    }
    if (!go)
        return false;
    webPrompt = false;
    return webTypedN > 0;
}
