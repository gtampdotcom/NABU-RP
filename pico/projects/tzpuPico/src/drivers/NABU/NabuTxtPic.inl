// NabuTxtPic.inl - a coloured row of 40 characters for the TV/NABU menus: on a TMS9918A, whose text mode has one pair of
// colours, as Graphics II, as the boot menu's bitmap; and the colours of a line of help. For napp/napp_lib.c (the plugins'
// menu) and NabuMsx2.c (the MSX's). Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define TXP_NORMAL  0xF1                                // white on black
#define TXP_SELECT  0x71                                // cyan: the bar (with inverted characters), and the keys of the help
#define TXP_TITLE   0xB1                                // light yellow
#define TXP_VALUE   0x31                                // light green
#define TXP_GREY    0xE1

// A row, 6 dots a character from dot 8: ch 40 characters (80h up inverted), at their colours. pat gets 32 cells of 8 bytes,
// col a colour for each: of the character with more of it, or of the other if that is a space.
static void txpRow(const uint8_t *font, const uint8_t *ch, const uint8_t *at, uint8_t *pat, uint8_t *col)
{
    memset(pat, 0, 256);
    memset(col, TXP_NORMAL, 32);
    for (int i = 0; i < 40; i++)
    {
        int x = 8 + i * 6, c = x >> 3, s = x & 7;
        for (int y = 0; y < 8; y++)
        {
            unsigned b = (unsigned)(font[ch[i] * 8 + y] & 0xFC) << 8 >> s;
            pat[c * 8 + y]     |= (uint8_t)(b >> 8);
            pat[c * 8 + 8 + y] |= (uint8_t)b;
        }
    }
    for (int c = 1; c < 31; c++)
    {
        int p = (c - 1) * 8, a = p / 6, b = a + 1;
        if (p % 6 == 4)
            a = b, b = a - 1;
        col[c] = at[ch[a] == ' ' && b < 40 ? b : a];
    }
}

// The colours of a line of help, n characters: what is before a ':' is a key. Items are apart by two spaces or more; a line
// that begins with two goes on with the one before.
static void txpKeys(const char *s, uint8_t *at, int n)
{
    int len = 0, i = 0;
    while (len < n && s[len] != 0)
        len++;
    memset(at, TXP_NORMAL, (size_t)n);
    if (len > 1 && s[0] == ' ' && s[1] == ' ')
        return;
    while (i < len)
    {
        while (i < len && s[i] == ' ')
            i++;
        int from = i, key = -1;
        for (; i < len && !(s[i] == ' ' && i + 1 < len && s[i + 1] == ' '); i++)
            if (key < 0 && s[i] == ':' && i + 2 < len && s[i + 1] == ' ')
                key = i;
        for (int k = from; k < key; k++)
            at[k] = TXP_SELECT;
    }
}
