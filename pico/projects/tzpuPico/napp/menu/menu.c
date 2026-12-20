// menu.c - a menu on the card: menu.nap in the menu's folder (nabu/) is started by the firmware in place of its own
// menu, and again after each program. A first one: the folder's entries that something opens (napp_opens), what
// opens each, Enter boots it (napp_boot), and the firmware's error if it could not be booted (napp_boot_err).
// Its end (Esc, TV/NABU) gives the firmware's own menu until power off.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "napp.h"

#define MENU_MAX    400
#define MENU_TOP    2                       // The first row of the list,
#define MENU_ROWS   19                      // and how many.

static t_NappDirEnt ent[MENU_MAX];
static const char  *kind[MENU_MAX];
static char         dir[200], path[320], err[80];
static int          n, sel, top;

static void menuJoin(char *out, int size, const char *d, const char *name)
{
    snprintf(out, (size_t)size, "%s%s%s", d, d[0] != '\0' ? "/" : "", name);
}

// The folder's entries: "..", the folders, then the files that something opens.
static void menuList(void)
{
    int got = napp_dir(dir, ent + 1, MENU_MAX - 1), k = 0;
    if (dir[0] != '\0')
    {
        memset(&ent[0], 0, sizeof(ent[0]));
        strcpy(ent[0].name, "..");
        ent[0].isDir = 1;
        kind[0]      = "";
        k = 1;
    }
    for (int i = 1; i <= got; i++)
    {
        const char *o = "";
        if (!ent[i].isDir)
        {
            menuJoin(path, sizeof(path), dir, ent[i].name);
            o = napp_opens(path);
            if (o == NULL)
                continue;
        }
        if (k != i)
            ent[k] = ent[i];
        kind[k++] = o;
    }
    n   = k;
    sel = top = 0;
}

// What opens it, short: a plugin's name ("nes*"), or the kind.
static void menuKind(char *out, const char *o)
{
    const char *slash = strrchr(o, '/'), *dot = strrchr(o, '.');
    if (dot != NULL && strcasecmp(dot, ".nap") == 0 && slash != NULL)
        snprintf(out, 12, "%.*s*", (int)(dot - slash - 1) < 9 ? (int)(dot - slash - 1) : 9, slash + 1);
    else
        snprintf(out, 12, "%s", o);
}

static void menuDraw(void)
{
    int  cols = con_cols();
    char line[96], k[12];

    con_clear();
    snprintf(line, sizeof(line), " menu.nap  /%s", dir);
    con_inverse(1);
    con_text(0, 0, cols, line);
    con_inverse(0);
    if (sel < top)
        top = sel;
    if (sel >= top + MENU_ROWS)
        top = sel - MENU_ROWS + 1;
    for (int r = 0; r < MENU_ROWS && top + r < n; r++)
    {
        int i = top + r;
        menuKind(k, kind[i]);
        snprintf(line, sizeof(line), " %s%s", ent[i].name, ent[i].isDir ? "/" : "");
        con_inverse(i == sel);
        con_text(0, MENU_TOP + r, cols - 11, line);
        con_text(cols - 11, MENU_TOP + r, 11, k);
        con_inverse(0);
    }
    if (n == 0)
        con_text(1, MENU_TOP, cols - 1, "(nothing here)");
    if (err[0] != '\0')
        con_text(0, 22, cols, err);
    con_text(0, 23, cols, cols >= 80 ? " Enter: boot   N: network adapter   B: the firmware's menu   Esc: quit" :
                                       " Enter boot N net B menu Esc quit");
    con_show();
}

NAPP_MAIN
{
    napp_init(api);
    if (napp_menu_flags() & NAPP_MENU_SAVER_NEXT)       // "All": the next screensaver now.
        napp_boot("*saver");
    con_init(0);
    key_joy(true);
    snprintf(dir, sizeof(dir), "%s", api->startDir);
    if (napp_boot_err()[0] != '\0')
        snprintf(err, sizeof(err), " Could not boot it: %s", napp_boot_err());
    napp->log(err[0] != '\0' ? err : "menu.nap: started");
    menuList();
    for (;;)
    {
        menuDraw();
        int key = key_wait();
        if (key == K_UP && sel > 0)
            sel--;
        else if (key == K_DOWN && sel + 1 < n)
            sel++;
        else if (key == K_LEFT)
            sel = sel > MENU_ROWS ? sel - MENU_ROWS : 0;
        else if (key == K_RIGHT)
            sel = sel + MENU_ROWS < n ? sel + MENU_ROWS : (n > 0 ? n - 1 : 0);
        else if (key == 'n' || key == 'N')
            napp_boot("*hcca");
        else if (key == 'b' || key == 'B')
            napp_boot("*builtin");
        else if (key == K_ESC)
            return 0;
        else if (key == K_ENTER && n > 0)
        {
            err[0] = '\0';
            if (strcmp(ent[sel].name, "..") == 0)
            {
                char *slash = strrchr(dir, '/');
                if (slash != NULL)
                    *slash = '\0';
                else
                    dir[0] = '\0';
                menuList();
            }
            else if (ent[sel].isDir)
            {
                menuJoin(path, sizeof(path), dir, ent[sel].name);
                snprintf(dir, sizeof(dir), "%s", path);
                menuList();
            }
            else
            {
                menuJoin(path, sizeof(path), dir, ent[sel].name);
                if (!napp_boot(path))
                    snprintf(err, sizeof(err), " Name too long");
            }
        }
    }
}
