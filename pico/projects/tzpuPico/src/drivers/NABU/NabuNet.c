/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuNet.c
// Description:     NABU PC - files from the network adapter's store in PSRAM, at paths "hcca/..." (NabuNet.h). They
//                  are stacked down from the top of the emulated RAM, over what the menu and the consoles use; a
//                  program started meanwhile gets the memory below them (NabuNative.c).
//
// Copyright:       (c) 2026 NABU persona contributors
// License:         GNU General Public License v3.0
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
#include "Z80CPU.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuNet.h"
#include "drivers/NABU/NabuNetNap.h"                    // napp/mknet.py: nabuNetNap[], the program.

#ifndef NABU_HOST
#define NNET_PSRAM      __attribute__((section(".psram.net")))
#else
#define NNET_PSRAM
#endif
#define NNET_FILES      192                             // A folder's game has many.
#define NNET_PATH       112                             // As MAX_IC_FILENAME_LEN.
#define NNET_SCRATCH    (16 * 1024)                     // NabuNative.c's NAT_SCRATCH, at the very end.

typedef struct
{
    char     path[NNET_PATH];
    uint8_t *data;
    uint32_t size;
} t_NetFile;

static struct
{
    t_NetFile f[NNET_FILES];                            // Each below the one before.
    char      pos[NNET_POS];
} net NNET_PSRAM;
static uint8_t *netRam;
static uint8_t *netTop, *netFloor;
static int      netCount;

#define NNET_BANK(n)    (netRam + (size_t)(n) * MEMORY_PAGE_SIZE)

static uint32_t netSpan(uint32_t size)
{
    return (size + 63u) & ~63u;
}

void NabuNet_Init(uint8_t *psram)
{
    netRam = psram;
    memset(&net, 0, sizeof(net));                       // .psram: as it was at power on.
    NabuNet_Clear(NNET_ANY);
}

void NabuNet_Clear(int use)
{
    netCount = 0;
    if (netRam == NULL)
        return;
    netTop   = use == NNET_ANY ? NNET_BANK(MEMORY_PAGE_BANKS) - NNET_SCRATCH : NNET_BANK(NABU_MSX2_SUB_BANK);
    // Above the place of the .nap's path, and of the MSX2's disk and folder.
    netFloor = use == NNET_MSX2_DISK ? NNET_BANK(NABU_MSX2_FOLDER_BANK + 16) : NNET_BANK(NABU_MSX_CART_BANK + 1);
}

uint8_t *NabuNet_Base(void)
{
    return netCount > 0 ? net.f[netCount - 1].data : NULL;
}

uint32_t NabuNet_Room(void)
{
    uint8_t *low = netCount > 0 ? NabuNet_Base() : netTop;
    return netRam == NULL || netCount >= NNET_FILES ? 0 : (uint32_t)(low - netFloor);
}

static int netIndex(const char *path)
{
    for (int i = 0; i < netCount; i++)
    {
        if (strcasecmp(net.f[i].path, path) == 0)
            return i;
    }
    return -1;
}

uint8_t *NabuNet_Add(const char *path, uint32_t size)
{
    if (strlen(path) >= NNET_PATH || netIndex(path) >= 0 || size > NabuNet_Room() || netSpan(size) > NabuNet_Room())
        return NULL;
    uint8_t   *at = (netCount > 0 ? NabuNet_Base() : netTop) - netSpan(size);
    t_NetFile *f  = &net.f[netCount++];
    strcpy(f->path, path);
    f->data = at;
    f->size = size;
    return at;
}

static void netReverse(uint8_t *p, uint32_t n)
{
    for (uint8_t *q = p + n; p < q; )
    {
        uint8_t t = *p;
        *p++ = *--q;
        *q   = t;
    }
}

void NabuNet_Last(const char *path)
{
    int i = netIndex(path);
    if (i < 0 || i == netCount - 1)
        return;
    t_NetFile f    = net.f[i];
    uint8_t  *base = NabuNet_Base();
    uint32_t  own  = netSpan(f.size), below = (uint32_t)(f.data - base);
    netReverse(base, below);                            // [below][own] becomes [own][below].
    netReverse(f.data, own);
    netReverse(base, below + own);
    for (int k = i; k < netCount - 1; k++)
    {
        net.f[k] = net.f[k + 1];
        net.f[k].data += own;
    }
    f.data = base;
    net.f[netCount - 1] = f;
}

void NabuNet_Drop(const char *path)
{
    int i = netIndex(path);
    if (i >= 0 && i == netCount - 1)
        netCount--;
}

char *NabuNet_Pos(void)
{
    return net.pos;
}

const char *NabuNet_Name(int i)
{
    return i >= 0 && i < netCount ? net.f[i].path : NULL;
}

// ---------------------------------------------------------------------------
// Reading them.
// ---------------------------------------------------------------------------
static bool netIs(const char *path)
{
    size_t n = strlen(NNET_DIR);
    return strncasecmp(path, NNET_DIR, n) == 0 && (path[n] == '/' || path[n] == '\0');
}

static const char *netPath(const char *path)
{
    while (path != NULL && *path == '/')
        path++;
    return path;
}

const uint8_t *NabuNet_Find(const char *path, uint32_t *size)
{
    path = netPath(path);
    if (path == NULL)
        return NULL;
    if (strcasecmp(path, NNET_PROGRAM) == 0)
    {
        *size = sizeof(nabuNetNap);
        return nabuNetNap;
    }
    if (netCount == 0)
        return NULL;
    int i = netIs(path) ? netIndex(path) : -1;
    if (i < 0)                                          // A system ROM, whatever folder it is looked for in.
    {
        const char *base = strrchr(path, '/');
        char        sys[NNET_PATH];
        if (snprintf(sys, sizeof(sys), "%s%s", NNET_SYS, base != NULL ? base + 1 : path) < (int)sizeof(sys))
            i = netIndex(sys);
    }
    if (i < 0)
        return NULL;
    *size = net.f[i].size;
    return net.f[i].data;
}

bool NabuNet_Has(const char *path)
{
    uint32_t size;
    return NabuNet_Find(path, &size) != NULL;
}

int NabuNet_Read(const char *path, uint32_t at, void *to, uint32_t len)
{
    uint32_t       size;
    const uint8_t *d = NabuNet_Find(path, &size);
    if (d == NULL || at >= size)
        return 0;
    if (len > size - at)
        len = size - at;
    memmove(to, d + at, len);                           // To below it, maybe over its start.
    return (int)len;
}

bool NabuNet_Write(const char *path, uint32_t at, const void *from, uint32_t len)
{
    path = netPath(path);
    int i = path != NULL ? netIndex(path) : -1;
    if (i < 0 || at > net.f[i].size || len > net.f[i].size - at)
        return false;
    memmove(net.f[i].data + at, from, len);
    return true;
}

bool NabuNet_Stat(const char *path, uint32_t *size, bool *isDir)
{
    uint32_t n = 0;
    bool     dir = false;
    path = netPath(path);
    if (path == NULL)
        return false;
    if (NabuNet_Find(path, &n) == NULL)
    {
        size_t len = strlen(path);
        while (len > 0 && path[len - 1] == '/')
            len--;
        for (int i = 0; i < netCount && !dir; i++)
            dir = strncasecmp(net.f[i].path, path, len) == 0 && net.f[i].path[len] == '/';
        if (!dir)
            return false;
    }
    if (size != NULL)
        *size = n;
    if (isDir != NULL)
        *isDir = dir;
    return true;
}

int NabuNet_Dir(const char *path, uint32_t start, char *buf, int len)
{
    bool   dir = false;
    int    at  = 0;
    path = netPath(path);
    if (path == NULL || !NabuNet_Stat(path, NULL, &dir) || !dir)
        return -1;
    size_t n = strlen(path);
    while (n > 0 && path[n - 1] == '/')
        n--;
    buf[0] = '\0';
    for (int i = 0; i < netCount; i++)                  // Its files, not its folders.
    {
        const char *f = net.f[i].path;
        if (strncasecmp(f, path, n) != 0 || f[n] != '/' || strchr(f + n + 1, '/') != NULL)
            continue;
        if (start > 0)
        {
            start--;
            continue;
        }
        char line[NNET_PATH + 16];
        int  l = snprintf(line, sizeof(line), "  %7lu %s\n", (unsigned long)net.f[i].size, f + n + 1);
        if (at + l >= len - 1)
            break;
        memcpy(buf + at, line, (size_t)l + 1);
        at += l;
    }
    return at;
}
