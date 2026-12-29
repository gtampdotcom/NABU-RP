/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuMenuFav.inl
// Created:         Dec 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     NABU PC - what is on the boot menu's main screen (in NabuMenu.c)
//
//                  Favourites: files and folders with a line of their own, above the rest. Settings, Main menu
//                  adds them (chosen in the browser), moves them, takes them off, and hides the menu's own lines
//                  (Settings is always there). Kept beside menu.cfg, in mainmenu.cfg:
//                    fav=/nabu/coleco/Game.col        a file,
//                    fav=/nabu/coleco/                a folder (the / at its end says so),
//                    fav=/nabu/zx/GAME1.TAP|My game   the same with a name for the menu, put in by hand
//                    hide=sd | network | netfiles | rom | floppy | harddisk | romwbw | last
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#define NMENU_FAV_FILE  "mainmenu.cfg"
#define NMENU_FAVS      16
#define NMENU_ITEM_ROWS 13                              // Rows 5-17 of the main menu,
#define NMENU_MM_ROWS   16                              // 4-19 of the page.
enum { IT_SD = 0, IT_HCCA, IT_ROM, IT_FLOPPY = 4, IT_HARD, IT_ROMWBW, IT_SET, IT_LAST, IT_NET, IT_FAV, IT_FAVDIR,
       IT_ADD, IT_BACK };                               // (the last two: the page's)
typedef struct
{
    char path[NMENU_PATH_LEN];
    char title[40];                                     // "" = its name.
    bool dir;
} t_MenuFav;
static t_MenuFav     favs[NMENU_FAVS] MENU_BUF;
static char          favBuf[NMENU_FAVS * (NMENU_PATH_LEN + 48) + 160] MENU_BUF;
static uint8_t       favCount;
static uint16_t      favHide;                           // Bit IT_x.
static volatile bool favReady;                          // mainmenu.cfg has been read.
static uint8_t       items[NMENU_FAVS + 10], itemCount; // Low 4 bits IT_x, the rest which favourite.
static uint8_t       itemSel, itemTop, itemLast;        // itemLast: "Last choice" is there.
static bool          itemReady;                         // They were made with favReady.
static uint8_t       mmSel, mmTop;
static bool          mmSure;                            // GO once more removes it.

static const struct { uint8_t kind, icon; const char *text, *cfg; } menuItems[] = {
    {IT_SD, 19, "SD card", "sd"}, {IT_HCCA, 20, "Network", "network"}, {IT_NET, 20, "Network files", "netfiles"},
    {IT_ROM, 16, "ROM", "rom"}, {IT_FLOPPY, 17, "Floppy", "floppy"}, {IT_HARD, 17, "Hard Drive", "harddisk"},
    {IT_ROMWBW, 16, "RomWBW card", "romwbw"}, {IT_SET, 21, "Settings", ""}, {IT_LAST, 22, "Last choice:", "last"}};
#define MENU_ITEMS ((int)(sizeof(menuItems) / sizeof(menuItems[0])))

static int menuFavFind(const char *path)
{
    for (int i = 0; i < favCount; i++)
        if (strcasecmp(favs[i].path, path) == 0)
            return i;
    return -1;
}

// Core 0.
static void menuFavRead(void)
{
    uint8_t *p = (uint8_t *)favBuf;

    favReady = false;
    favCount = 0;
    favHide  = 0;
    menuJoin(jobName, menu->startDir, NMENU_FAV_FILE);
    int len = ESP_readFile(jobName, NULL, NULL, NULL, &p, sizeof(favBuf) - 1, false, 0);
    if (len > (int)sizeof(favBuf) - 1)
        len = sizeof(favBuf) - 1;
    favBuf[len > 0 ? len : 0] = '\0';
    for (char *line = strtok(favBuf, "\r\n"); line != NULL; line = strtok(NULL, "\r\n"))
    {
        if (strncasecmp(line, "hide=", 5) == 0)
        {
            for (int i = 0; i < MENU_ITEMS; i++)
                if (menuItems[i].cfg[0] != '\0' && strcasecmp(line + 5, menuItems[i].cfg) == 0)
                    favHide |= (uint16_t)(1u << menuItems[i].kind);
            continue;
        }
        if (strncasecmp(line, "fav=", 4) != 0 || favCount == NMENU_FAVS)
            continue;
        line += 4;
        while (*line == '/')
            line++;
        char *title = strchr(line, '|');
        if (title != NULL)
            *title++ = '\0';
        size_t n   = strlen(line);
        bool   dir = n > 0 && line[n - 1] == '/';
        if (dir)
            line[--n] = '\0';
        if (n == 0 || n >= (dir ? NMENU_DIR_LEN : NMENU_PATH_LEN) || menuFavFind(line) >= 0)
            continue;
        t_MenuFav *f = &favs[favCount];
        strcpy(f->path, line);
        snprintf(f->title, sizeof(f->title), "%s", title != NULL ? title : "");
        f->dir = dir;
        favCount++;
    }
    __dmb();
    favReady = true;
}

// Core 0.
static bool menuFavWrite(void)
{
    int n = 0;

    favBuf[0] = '\0';
    for (int i = 0; i < favCount; i++)
        n += snprintf(favBuf + n, sizeof(favBuf) - n, "fav=/%s%s%s%s\r\n", favs[i].path, favs[i].dir ? "/" : "",
                      favs[i].title[0] != '\0' ? "|" : "", favs[i].title);
    for (int i = 0; i < MENU_ITEMS; i++)
        if (favHide & (1u << menuItems[i].kind))
            n += snprintf(favBuf + n, sizeof(favBuf) - n, "hide=%s\r\n", menuItems[i].cfg);
    if (n == 0)
        n = snprintf(favBuf, sizeof(favBuf), "\r\n");
    menuJoin(jobName, menu->startDir, NMENU_FAV_FILE);
    if (ESP_writeFile(jobName, (uint8_t *)favBuf, n))
        return true;
    debugf("NabuMenu: cannot write '%s'\r\n", jobName);
    menu->err = "Cannot write " NMENU_FAV_FILE;
    return false;
}

// Its name for the menu: a file's without the ending.
static void menuFavName(int i, char *out, size_t size)
{
    const char *base = strrchr(favs[i].path, '/');
    base = base != NULL ? base + 1 : favs[i].path;
    if (favs[i].title[0] != '\0')
        base = favs[i].title;
    snprintf(out, size, "%s%s", base, favs[i].dir && favs[i].title[0] == '\0' ? "/" : "");
    char *dot = strrchr(out, '.');
    if (!favs[i].dir && favs[i].title[0] == '\0' && dot != NULL && dot != out)
        *dot = '\0';
}

static bool menuItemThere(uint8_t kind)                 // On this NABU.
{
    return kind < IT_FLOPPY || kind > IT_ROMWBW || (menu->phys & (1 << (kind - IT_FLOPPY))) != 0;
}

// NMENU_CMD_ITEMS: the main menu's lines, sel the one the cursor is on (FFh: on "Last choice"). last: it is known. It stays
// on its line if there are others now; at the first line before the card was read, it is on the first after.
static void menuItemsMake(uint8_t sel, bool last)
{
    uint8_t on    = sel < itemCount ? items[sel] : 0xFF;
    bool    first = sel == 0 && !itemReady;

    itemCount = 0;
    itemReady = favReady;
    if (favReady)
        for (int i = 0; i < favCount; i++)
            items[itemCount++] = (uint8_t)((favs[i].dir ? IT_FAVDIR : IT_FAV) | (i << 4));
    itemLast = 0;
    for (int i = 0; i < MENU_ITEMS; i++)
    {
        uint8_t kind = menuItems[i].kind;
        if (!menuItemThere(kind) || (kind == IT_LAST && !last) || (favReady && (favHide & (1u << kind)) != 0))
            continue;
        items[itemCount++] = kind;
        itemLast |= kind == IT_LAST;
    }
    itemSel = sel < itemCount ? sel : itemCount - 1;
    if (sel == 0xFF)
        itemSel = itemLast ? itemCount - 1 : 0;
    else if (first)
        itemSel = 0;
    else
        for (int i = 0; i < itemCount; i++)
            if (items[i] == on)
                itemSel = (uint8_t)i;
    if (itemCount <= NMENU_ITEM_ROWS)
        itemTop = 0;
    else if (itemSel < itemTop)
        itemTop = itemSel;
    else if (itemSel >= itemTop + NMENU_ITEM_ROWS)
        itemTop = itemSel - NMENU_ITEM_ROWS + 1;
    if (itemCount > NMENU_ITEM_ROWS && itemTop > itemCount - NMENU_ITEM_ROWS)
        itemTop = itemCount - NMENU_ITEM_ROWS;
}

static void menuLastName(char *out, size_t size)
{
    const char *base = strrchr(menu->lastPath, '/');
    snprintf(out, size, "%s", menu->lastType == NMENU_BOOT_HCCA ? "Network" :
             menuIsPhys(menu->lastType) ? menuPhysTitle[menu->lastType - NMENU_BOOT_FLOPPY] :
             menu->lastType >= NMENU_BOOT_ROM ? NMENU_ROM_TITLE : base != NULL ? base + 1 : menu->lastPath);
}

// NMENU_CMD_ITEM: row 0-12 of them: 0 and a text, or 1 (2: the cursor is on it), its icon and a text. Every other row if they
// fit so and there is no physical device; the last choice's name is below it, or behind it if there is no room.
static void menuItemRow(uint8_t row)
{
    static char text[NMENU_PATH_LEN + 16] MENU_BUF;     // Core 1's.
    char       *name = text + 13;
    int         step = menu->phys == 0 && itemCount * 2 - 1 + itemLast <= NMENU_ITEM_ROWS ? 2 : 1;
    bool        two  = itemLast && itemCount + 1 <= NMENU_ITEM_ROWS;
    int         i    = row % step != 0 ? itemCount : itemTop + row / step;
    int         w    = menuCols() - 8;

    menu->streamLen = menu->streamPos = 0;
    if (i >= itemCount || i >= itemTop + NMENU_ITEM_ROWS)
    {
        menu->stream[menu->streamLen++] = 0;
        text[0] = '\0';
        if (two && row == (itemCount - 1) * step + 1)
        {
            strcpy(text, "    ");
            menuLastName(text + 4, sizeof(text) - 4);
        }
        menuPut(text, menuCols() - 6, false);
        return;
    }
    uint8_t kind = items[i] & 15;
    menu->stream[menu->streamLen++] = i == itemSel ? 2 : 1;
    if (kind == IT_FAV || kind == IT_FAVDIR)
    {
        menu->stream[menu->streamLen++] = kind == IT_FAVDIR ? 1 : menuIconOf(favs[items[i] >> 4].path);
        menuFavName(items[i] >> 4, text, sizeof(text));
    }
    else
        for (int k = 0; k < MENU_ITEMS; k++)
            if (menuItems[k].kind == kind)
            {
                menu->stream[menu->streamLen++] = menuItems[k].icon;
                strcpy(text, menuItems[k].text);
                if (kind == IT_LAST && !two)
                {
                    text[12] = ' ';
                    menuLastName(name, sizeof(text) - 13);
                }
            }
    bool more = (row == 0 && itemTop > 0) || (row == NMENU_ITEM_ROWS - 1 && itemTop + NMENU_ITEM_ROWS < itemCount);
    menuPut(text, more ? w - 8 : w, false);
    if (more)                                           // There are others above, below: said at the right.
    {
        int from = menu->streamLen - 1;
        int at   = 2 + w - 7;
        while (from < at)
            menu->stream[from++] = ' ';
        menu->streamLen = (uint8_t)from;
        menuPut(row == 0 ? "(more ^" : "(more v", 7, false);
        menu->stream[menu->streamLen - 2] = row == 0 ? '^' : 'v';
    }
}

// NMENU_CMD_STAR: entry idx of the browser on the main menu, for the page.
static bool menuFavStar(uint16_t idx)
{
    static char path[NMENU_PATH_LEN + NMENU_NAME_LEN] MENU_BUF;

    if (idx >= menu->count || menuType(idx) == NMENU_ENT_PARENT)
    {
        menuFail("Not a file or a folder");
        return false;
    }
    bool dir = menuType(idx) == NMENU_ENT_DIR;
    menuJoin(path, menu->dir, menuName(idx));
    if (menuFavFind(path) >= 0)
    {
        menuFail("It is on the main menu already");
        return false;
    }
    if (favCount == NMENU_FAVS)
    {
        menuFail("16 favourites is the most");
        return false;
    }
    if (strlen(path) >= (dir ? NMENU_DIR_LEN : NMENU_PATH_LEN))
    {
        menuFail("Its path is too long");
        return false;
    }
    strcpy(favs[favCount].path, path);
    favs[favCount].title[0] = '\0';
    favs[favCount].dir      = dir;
    favCount++;
    return true;
}

// The page (Settings, Main menu): Add, the favourites, the menu's own lines, Back.
static uint8_t mmEntry(int n, int *count)               // As items[].
{
    int at = 1 + favCount, found = IT_BACK;

    if (n < at)
        found = n == 0 ? IT_ADD : (favs[n - 1].dir ? IT_FAVDIR : IT_FAV) | ((n - 1) << 4);
    for (int i = 0; i < MENU_ITEMS; i++)
        if (menuItems[i].cfg[0] != '\0' && menuItemThere(menuItems[i].kind) && at++ == n)
            found = menuItems[i].kind;
    if (count != NULL)
        *count = at + 1;
    return (uint8_t)found;
}

// NMENU_CMD_MMKEY: a key (nabumenu.asm's; 0: the page is new, FFh: back from choosing). True: to be saved. Stream: 1 it is
// done, 2 the browser.
static bool menuMmKey(uint8_t key)
{
    enum { UP = 1, DOWN, LEFT, RIGHT, GO = 13, ESC = 27 };
    int     count, n = mmSel;
    bool    sure = mmSure, save = false;
    uint8_t does = 0;

    mmSure  = false;
    if (key == 0)
        n = mmTop = 0;
    if (key == 0xFF && favCount > 0)                    // On the new one.
        n = favCount;
    uint8_t e    = mmEntry(n, &count);
    uint8_t kind = e & 15;
    int     f    = e >> 4;
    if (key == UP && n > 0)
        n--;
    else if (key == DOWN && n < count - 1)
        n++;
    else if (key == ESC || (kind == IT_BACK && (key == GO || key == RIGHT)))
        does = 1;
    else if (kind == IT_ADD && (key == GO || key == RIGHT))
        does = 2;
    else if ((kind == IT_FAV || kind == IT_FAVDIR) && (key == LEFT || key == RIGHT))
    {
        int to = key == LEFT ? f - 1 : f + 1;
        if (to >= 0 && to < favCount)
        {
            static t_MenuFav t MENU_BUF;
            t        = favs[f];
            favs[f]  = favs[to];
            favs[to] = t;
            n        = to + 1;
            save     = true;
        }
    }
    else if ((kind == IT_FAV || kind == IT_FAVDIR) && key == GO)
    {
        mmSure = !sure;
        if (sure)
        {
            favCount--;
            for (int i = f; i < favCount; i++)
                favs[i] = favs[i + 1];
            save = true;
        }
    }
    else if (kind < IT_FAV && (key == GO || key == LEFT || key == RIGHT))
    {
        favHide ^= (uint16_t)(1u << kind);
        save = true;
    }
    mmSel = (uint8_t)n;
    if (mmSel < mmTop)
        mmTop = mmSel;
    if (mmSel >= mmTop + NMENU_MM_ROWS)
        mmTop = mmSel - NMENU_MM_ROWS + 1;
    menu->stream[menu->streamLen++] = does;
    return save;
}

// NMENU_CMD_MMROW: row 1-22 of the page: 0 white, 1 the cursor, 2 yellow, 3 grey, and its text.
static void menuMmRow(uint8_t row)
{
    static char name[NMENU_PATH_LEN + 16] MENU_BUF;     // Core 1's.
    int         count, w = menuCols() - 4;
    uint8_t     sel  = mmEntry(mmSel, &count) & 15, type = 0;
    const char *text = "";

    menu->streamLen = 1;
    menu->streamPos = 0;
    if (row == 2)
    {
        type = 2;
        text = "Main menu";
    }
    else if (row >= 4 && row < 4 + NMENU_MM_ROWS && mmTop + row - 4 < count)
    {
        uint8_t     e = mmEntry(mmTop + row - 4, NULL), kind = e & 15;
        const char *state = "";
        type = mmTop + row - 4 == mmSel;
        if (kind == IT_ADD)
            text = " Add a file or a folder";
        else if (kind == IT_BACK)
            text = " Back";
        else
        {
            name[0] = ' ';
            if (kind == IT_FAV || kind == IT_FAVDIR)
            {
                menuFavName(e >> 4, name + 1, sizeof(name) - 1);
                state = "favourite";
            }
            else
                for (int i = 0; i < MENU_ITEMS; i++)
                    if (menuItems[i].kind == kind)
                    {
                        strcpy(name + 1, menuItems[i].text);
                        if (kind == IT_LAST)
                            name[12] = '\0';            // No ":".
                        state = favHide & (1u << kind) ? "hidden" : "shown";
                    }
            menuPut(name, w - 11, false);
            int from = menu->streamLen - 1;
            while (from < 1 + w - 10)
                menu->stream[from++] = ' ';
            menu->streamLen = (uint8_t)from;
            text = state;
        }
    }
    else if (row == 21)
    {
        type = 3;
        text = sel == IT_ADD ? "GO or fire: choose it in the browser" : sel == IT_BACK ? "GO or fire: back to the Settings" :
               sel != IT_FAV && sel != IT_FAVDIR ? "GO or fire: show it or hide it" :
               mmSure ? "GO or fire again: take it off" : "GO or fire: take it off the menu";
    }
    else if (row == 22)
    {
        type = 3;
        if ((sel == IT_FAV || sel == IT_FAVDIR) && favCount > 1)
            text = "Left, right: move it up or down";
    }
    menu->stream[0] = type;
    menuPut(text, w, false);
}
