// agi.c - AGI games (Sierra's first adventures) for the NABU picoZ80 as a native program (.nap): the firmware's own
// driver, NabuAgi.c, built with napp_fw.h as the firmware, and napp_drv.inl. In the menu's plugins/ folder it opens
// what the menu takes to be an AGI game (manifest.txt: kind=agi): a game's LOGDIR (or a v3 game's <game>DIR) in its
// folder, or a zip the menu finds a game in. Saved games: NABUAGI.n in its folder, or the zip's name.n, as the
// firmware's.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define NAPP_PLUGIN
#define NFW_QUEUE                                       // The driver has PIC_OUT: what is seen changes in the blank.
#include "napp_fw.h"
#include "NabuAgi.c"

// The files of the game in path's folder, to NAGI_FILES (the menu's menuAgiFolder). NULL: done.
static const char *agiFolder(t_Z80CPU *cpu, const char *path)
{
    t_NabuAgiDir *dir = (t_NabuAgiDir *)NAGI_FILES(cpu);
    const char   *slash = strrchr(path, '/');
    int           base = slash != NULL ? (int)(slash - path) + 1 : 0;
    uint32_t      at = sizeof(*dir);
    char          file[NAPP_PATH_LEN + 12], name[12];
    const char   *nm = path + base;                     // AGI v3: <game>DIR, the directories in one, <game>VOL.n.
    int           pre = (int)strlen(nm) - 3;
    bool          v3 = strcasecmp(nm, "LOGDIR") != 0 && pre > 0;

    memset(dir, 0, sizeof(*dir));
    for (int i = 0; i < NAGI_COUNT; i++)
    {
        if (v3 && i >= 1 && i <= 3)
            continue;
        if (v3 && i == 0)
            snprintf(file, sizeof(file), "%s", path);
        else if (v3 && i >= 6)
            snprintf(file, sizeof(file), "%.*s%.*sVOL.%d", base, path, pre, nm, i - 6);
        else
            snprintf(file, sizeof(file), "%.*s%s", base, path, NabuAgi_Name(i, name));
        uint32_t size = 0;
        bool     isDir = false;
        if (!napp->sdSize(file, &size, &isDir) || isDir || size == 0)
            continue;
        if (size >= NAGI_FILES_MAX - at)
            return "Game too big for the plugin's memory:";
        if (napp->sdRead(file, 0, (uint8_t *)dir + at, size) != (int)size)
            continue;
        dir->at[i]   = at;
        dir->size[i] = size;
        at += (size + 3) & ~3u;
    }
    if (dir->size[6] == 0)
        return "VOL.0 is not there:";
    dir->magic = NAGI_MAGIC;
    snprintf(dir->save, sizeof(dir->save), "%.*s/NABUAGI", base > 0 ? base - 1 : 0, path);   // As the menu.
    NMSX_CART(cpu)[0] = 0;                              // Not a zip.
    NabuAgi_Start(cpu, NULL, 0);
    return NULL;
}

static const char *agiPlug(t_Z80CPU *cpu, const char *file)
{
    const char *base = strrchr(file, '/'), *dot = strrchr(file, '.');
    base = base != NULL ? base + 1 : file;
    if (dot == NULL || strcasecmp(dot, ".zip") != 0)
        return agiFolder(cpu, file);
    // A zip: where the firmware has it, the cartridge's banks; unpacked from there to NAGI_FILES by Start.
    int size = nfwRead(file, NMSX_CART(cpu), NABU_CON_CART_BANKS * MEMORY_PAGE_SIZE);
    if (size < 0)
        return "Cannot read it, or over 1M:";
    if (!NabuAgi_InZip(NMSX_CART(cpu), (uint32_t)size))
        return "Not a zip of an AGI game, or too big:";
    t_NabuAgiDir *dir = (t_NabuAgiDir *)NAGI_FILES(cpu);
    nfwSaveName(dir->save, sizeof(dir->save), file, "");
    NabuAgi_Start(cpu, NMSX_CART(cpu), (uint32_t)size);
    return NULL;
}

static const char *agipHelp[] = {
    " Arrows or the joystick: walk",
    " The button or YES: ENTER",
    " NO: ESC",
    " SYM then 1-9, 0: F1-F10",
    " >>> <<<: faster, slower",
    " TV/NABU: this menu (Quit: the NABU's)",
    NULL
};
static const t_NappSetting agipSet[] = { { NULL, NULL, NULL } };
#define NAPD_HELP           ((const char *const *)agipHelp)
#define NAPD_SET            agipSet
#define NAPD_NSET           0
#define NAPD_REDRAW         picRedraw
#define NAPD_TITLE          "AGI"
#define NAPD_HINT           "a game's LOGDIR, or its zip"
#define NAPD_F18A
#define NAPD_START(c, f)    agiPlug(c, f)
#define NAPD_LINE           NabuAgi_Line
#define NAPD_RUN            NabuAgi_Run
#define NAPP_SHOT_FOLDER
#include "../napp_drv.inl"
