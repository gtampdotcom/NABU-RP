// NabuMenuList.inl - a folder's list for the boot menu (NabuMenu.c, Core 0's jobs).
//   The ESP32's listing is kept as it comes, one line an entry, in PSRAM that the programs take back (NABU_MENU_DIR_BANK),
//   and menu->at, sorted, says where the names of those shown are: a name takes its own length and 14 bytes.
//   For each page the ESP32 reads the folder from its start, and looks each file up for its size: many files take it long,
//   so the list of a big folder is kept on the card (.menu/ in the start directory) and only compared: the first page, and
//   what is at the last one's place. The same: nothing was added or taken away. More after it: only that is read.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#define ML_SIZE         (NABU_MENU_DIR_BANKS * MEMORY_PAGE_SIZE)
#define ML_TEXT         256                             // The listing after the index file's head.
#define ML_PARENT       252                             // "..", in the head.
#define ML_PAGES        3                               // From so many pages on it is kept on the card.
#define ML_LINES        65000                           // The menu's numbers have 16 bits.
#define ML_AT           0x0FFFFFFFu                     // menu->at: the name's place, its NMENU_ENT_x above.

typedef struct
{
    char     magic[8];
    uint32_t len, lines, sum;
    char     dir[NMENU_PATH_LEN];
} t_MenuIndex;
_Static_assert(sizeof(t_MenuIndex) <= ML_PARENT, "the index's head");

#define ML_MAGIC        "NABUDIR1"

static inline uint8_t menuType(uint32_t i)
{
    return (uint8_t)(menu->at[i] >> 28);
}

static inline const char *menuName(uint32_t i)
{
    return (const char *)menu->list + (menu->at[i] & ML_AT);
}

static int menuCompare(const void *a, const void *b)
{
    static const uint8_t order[] = { [NMENU_ENT_FILE] = 2, [NMENU_ENT_DIR] = 1, [NMENU_ENT_PARENT] = 0, [NMENU_ENT_TOOBIG] = 2 };
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    int      d = order[x >> 28] - order[y >> 28];
    return d != 0 ? d : strcasecmp((const char *)menu->list + (x & ML_AT), (const char *)menu->list + (y & ML_AT));
}

static uint32_t menuSum(const uint8_t *p, uint32_t len)
{
    uint32_t sum = 2166136261u;
    while (len-- > 0)
        sum = (sum ^ *p++) * 16777619u;
    return sum;
}

static void menuIndexPath(char *path, size_t size, const char *dir)
{
    snprintf(path, size, "%s%s.menu/%08lx.lst", menu->startDir, menu->startDir[0] != '\0' ? "/" : "",
             (unsigned long)menuSum((const uint8_t *)dir, strlen(dir)));
}

// The folder's list as it was, from the card. Its length, 0 = none.
static uint32_t menuIndexLoad(const char *dir, uint32_t *lines)
{
    char         path[NMENU_PATH_LEN + 24];
    uint32_t     size;
    bool         isDir;
    t_MenuIndex *h = (t_MenuIndex *)menu->list;

    menuIndexPath(path, sizeof(path), dir);
    if (strlen(path) >= NMENU_PATH_LEN || !ESP_fileSize(path, &size, &isDir) || isDir || size <= ML_TEXT || size > ML_SIZE)
        return 0;
    if (ESP_readFileAt(path, 0, menu->list, ML_TEXT) != ML_TEXT || memcmp(h->magic, ML_MAGIC, 8) != 0 || h->len != size - ML_TEXT ||
        strncmp(h->dir, dir, sizeof(h->dir)) != 0 || h->lines == 0 || h->lines > ML_LINES || h->len + 4 * (h->lines + 1) > ML_SIZE - ML_TEXT)
        return 0;
    uint32_t len = h->len, sum = h->sum;
    *lines = h->lines;
    for (uint32_t at = 0; at < len;)
    {
        uint32_t n = len - at < 32768 ? len - at : 32768;
        watchdog_update();
        if (menu->stopList || ESP_readFileAt(path, ML_TEXT + at, menu->list + ML_TEXT + at, n) != (int)n)
            return 0;
        at += n;
    }
    if (menuSum(menu->list + ML_TEXT, len) != sum || menu->list[ML_TEXT + len - 1] != '\n')
        return 0;
    return len;
}

static void menuIndexSave(const char *dir, uint32_t len, uint32_t lines)
{
    char         path[NMENU_PATH_LEN + 24];
    t_MenuIndex *h = (t_MenuIndex *)menu->list;

    menuIndexPath(path, sizeof(path), dir);
    if (strlen(path) >= NMENU_PATH_LEN || strlen(dir) >= sizeof(h->dir))
        return;
    memset(h, 0, ML_TEXT);
    memcpy(h->magic, ML_MAGIC, 8);
    h->len   = len;
    h->lines = lines;
    h->sum   = menuSum(menu->list + ML_TEXT, len);
    strcpy(h->dir, dir);
    if (!ESP_writeFile(path, menu->list, (int)(ML_TEXT + len)))  // Cut short, its length does not fit: not used.
        debugf("NabuMenu: %s not written\r\n", path);
}

// Not used again: a file in it is not there.
static void menuIndexDrop(const char *dir)
{
    char    path[NMENU_PATH_LEN + 24];
    uint8_t none = 0;
    menuIndexPath(path, sizeof(path), dir);
    if (strlen(path) < NMENU_PATH_LEN)
        (void)ESP_writeFile(path, &none, 1);
}

// The next line of both, past which they then are: the same, but for a file's size (a game was saved)?
static bool menuSameLine(const char **a, const char *aEnd, const char **b, const char *bEnd)
{
    const char *p[2] = { *a, *b }, *nl[2] = { memchr(*a, '\n', (size_t)(aEnd - *a)), memchr(*b, '\n', (size_t)(bEnd - *b)) };

    if (nl[0] == NULL || nl[1] == NULL)
        return false;
    *a = nl[0] + 1;
    *b = nl[1] + 1;
    for (int i = 0; i < 2; i++)
    {
        while (*p[i] == ' ')
            p[i]++;
        if (*p[i] < '0' || *p[i] > '9')                 // A folder.
            continue;
        while (*p[i] >= '0' && *p[i] <= '9')
            p[i]++;
        p[i]++;                                         // One space: more are the name's.
    }
    return nl[0] - p[0] == nl[1] - p[1] && memcmp(p[0], p[1], (size_t)(nl[0] - p[0])) == 0;
}

// Whole lines of the page in dirBuf (n bytes) after the len that are there. How many: *lines more. False: no room.
static bool menuListAdd(const char *page, int n, uint32_t *len, uint32_t *lines)
{
    uint32_t more = 0;
    while (n > 0 && page[n - 1] != '\n')
        n--;
    for (int i = 0; i < n; i++)
        more += page[i] == '\n';
    if (*lines + more > ML_LINES || *len + (uint32_t)n + 4 * (*lines + more + 1) > ML_SIZE - ML_TEXT)
        return false;
    memcpy(menu->list + ML_TEXT + *len, page, (size_t)n);
    *len   += (uint32_t)n;
    *lines += more;
    menu->listRead = *lines;
    return true;
}

// What a file is, as far as a listing needs it. In one folder that is the same for all of an ending, but for a few names:
// finding it out compares a hundred words, so it is kept for the endings of the folder that is read.
typedef struct
{
    char     ext[8];
    bool     image, bin;                                // Shown; a .bin that is, whatever its size.
    uint32_t max;
} t_MenuKind;
static t_MenuKind menuKinds[16] MENU_BUF;
static int        menuKindCount;

static void menuKindOf(t_MenuKind *k, const char *dir, const char *name)
{
    static char path[NMENU_PATH_LEN + NMENU_NAME_LEN] MENU_BUF;
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    k->image = menuIsImage(path);
    k->bin   = k->image && (!menuIsBin(name) || menuFolder(path) >= 0 || menuPlugin(path) != NULL);  // Else a NABU IPL (not a plugin's).
    k->max   = k->image ? menuMaxSize(path) : 0;
}

static const t_MenuKind *menuKindFor(const char *dir, const char *name)
{
    static t_MenuKind own;
    const char       *dot = strrchr(name, '.');

    if (dot == NULL || strlen(dot) >= sizeof(own.ext) || NabuAgi_File(name) >= 0 || NabuSci_IsMap(name) || NabuAwe_IsGame(name) || NabuNative_Named(name))
    {
        menuKindOf(&own, dir, name);
        return &own;
    }
    int i = 0;
    while (i < menuKindCount && strcasecmp(menuKinds[i].ext, dot) != 0)
        i++;
    if (i == menuKindCount)
    {
        if (i == (int)(sizeof(menuKinds) / sizeof(menuKinds[0])))
            i = menuKindCount = 0;                      // Many: from the start again.
        menuKindOf(&menuKinds[i], dir, name);
        strcpy(menuKinds[i].ext, dot);
        menuKindCount++;
    }
#ifdef NABU_HOST
    if (getenv("NABU_LISTCHECK") != NULL)
    {
        menuKindOf(&own, dir, name);
        if (own.image != menuKinds[i].image || own.bin != menuKinds[i].bin || own.max != menuKinds[i].max)
            debugf("BUG: NabuMenu: %s is not as others of its ending\r\n", name);
    }
#endif
    return &menuKinds[i];
}

// One line of the ESP32's listing: "  <DIR>  name" or "  %7ld name". Its place and type, 0 = not shown.
static uint32_t menuLine(const char *dir, char *line)
{
    uint8_t type;
    char   *name;

    while (*line == ' ')
        line++;
    if (strncmp(line, "<DIR>  ", 7) == 0)
    {
        type = NMENU_ENT_DIR;
        name = line + 7;
    }
    else
    {
        unsigned long size = strtoul(line, &name, 10);
        if (name == line || *name != ' ')
            return 0;
        name++;
        char *cr = strchr(name, '\r');
        if (cr != NULL)
            *cr = '\0';
        if (name[0] == '.')
            return 0;
        const t_MenuKind *k = menuKindFor(dir, name);
        if (!k->image || (!k->bin && !menuIsRomSize(size)))
            return 0;
        type = size > k->max ? NMENU_ENT_TOOBIG : NMENU_ENT_FILE;
    }

    size_t len = strlen(name);
    if (len > 0 && name[len - 1] == '\r')
        name[--len] = '\0';
    if (len == 0 || name[0] == '.')
        return 0;
    if (len >= NMENU_NAME_LEN || strlen(dir) + 1 + len >= (type == NMENU_ENT_DIR ? NMENU_DIR_LEN : NMENU_PATH_LEN))
    {
        menu->listLong++;
        return 0;
    }
    return (uint32_t)type << 28 | (uint32_t)((uint8_t *)name - menu->list);
}

static bool menuList(const char *dir)
{
    static char first[64];
    uint64_t    t0 = time_us_64();
    uint32_t    len, lines = 0, pages = 0;
    bool        save = false;

    menu->count    = 0;                                 // What is there now goes.
    menu->listCut  = false;
    menu->listLong = 0;
    menu->listRead = 0;
    menu->listing  = true;

    // As it was, if the first page and the last entry are the same.
    len = menuIndexLoad(dir, &lines);
    menu->listKept = len > 0;
    if (len > 0)
    {
        uint32_t last = len - 1;
        while (last > 0 && menu->list[ML_TEXT + last - 1] != '\n')
            last--;
        int  n    = ESP_readDirAt(dir, 0, menu->dirBuf, NMENU_DIRBUF_SIZE);
        bool same = n > 0;
        const char *p = menu->dirBuf, *q = (const char *)menu->list + ML_TEXT, *qEnd = q + len;
        while (same && p < menu->dirBuf + n)
            same = menuSameLine(&p, menu->dirBuf + n, &q, qEnd);
        if (n < 0)
        {
            menu->listing = false;
            return false;
        }
        if (same)
        {
            n    = ESP_readDirAt(dir, lines - 1, menu->dirBuf, NMENU_DIRBUF_SIZE);
            p    = menu->dirBuf;
            q    = (const char *)menu->list + ML_TEXT + last;
            same = n > 0 && menuSameLine(&p, menu->dirBuf + n, &q, qEnd);
            if (same && p < menu->dirBuf + n)           // Files after it: they are new.
            {
                save          = true;
                menu->listCut = !menuListAdd(p, (int)(menu->dirBuf + n - p), &len, &lines);
            }
        }
        if (!same)
        {
            debugf("NabuMenu: %s has changed\r\n", dir);
            menu->listKept = false;
            len = lines = 0;
        }
    }

    first[0] = '\0';
    while ((!menu->listKept || save) && !menu->listCut)
    {
        watchdog_update();
        if (menu->stopList)
        {
            menu->listCut = true;
            break;
        }
        int n = ESP_readDirAt(dir, lines, menu->dirBuf, NMENU_DIRBUF_SIZE);
        if (n < 0 && lines == 0)
        {
            menu->listing = false;
            return false;
        }
        if (n < 0)
            debugf("NabuMenu: %s: no answer at %lu\r\n", dir, (unsigned long)lines);
        if (n <= 0)
        {
            menu->listCut = n < 0;
            break;
        }

        // An ESP32 without paging sends the first page again.
        if (lines != 0 && first[0] != '\0' && strncmp(first, menu->dirBuf, sizeof(first) - 1) == 0)
        {
            menu->listCut = true;
            save          = false;
            break;
        }
        if (pages++ == 0)
            snprintf(first, sizeof(first), "%s", menu->dirBuf);
        uint32_t was = lines;
        if (!menuListAdd(menu->dirBuf, n, &len, &lines))
            menu->listCut = true;
        else if (lines == was)
            break;
    }
    if (!menu->listCut && (save || pages >= ML_PAGES))
        menuIndexSave(dir, len, lines);
    uint32_t readMs = (uint32_t)((time_us_64() - t0) / 1000);

    // Those that are shown, from the end of the memory down, then the other way round: most cards are in order nearly.
    uint32_t *end = (uint32_t *)(menu->list + ML_SIZE), count = 0;
    strcpy((char *)menu->list + ML_PARENT, "..");       // In the card's root too: there it goes to the main menu (NMENU_CMD_UP fails), for a joystick.
    end[-1 - (int)count++] = (uint32_t)NMENU_ENT_PARENT << 28 | ML_PARENT;
    char *p = (char *)menu->list + ML_TEXT, *stop = p + len;
    menuKindCount = 0;
    while (p < stop)
    {
        char *nl = memchr(p, '\n', (size_t)(stop - p));
        if (nl == NULL)
            break;
        *nl = '\0';
        uint32_t e = menuLine(dir, p);
        if (e != 0)
            end[-1 - (int)count++] = e;
        if ((count & 255) == 0)
            watchdog_update();
        p = nl + 1;
    }
    menu->at = end - count;
    for (uint32_t i = 0; i < count / 2; i++)
    {
        uint32_t t = menu->at[i];
        menu->at[i] = menu->at[count - 1 - i];
        menu->at[count - 1 - i] = t;
    }
    watchdog_update();
    qsort(menu->at, count, sizeof(uint32_t), menuCompare);
    menu->count   = (uint16_t)count;
    menu->listing = false;
    if (lines > 100)
        debugf("NabuMenu: %s: %lu files%s, %lu shown, %u too long, read in %lu ms, %lu with sorting\r\n", dir, (unsigned long)lines,
               menu->listCut ? " (not all)" : menu->listKept ? " (kept list)" : "", (unsigned long)count - 1, menu->listLong, (unsigned long)readMs,
               (unsigned long)((time_us_64() - t0) / 1000));
    return true;
}
