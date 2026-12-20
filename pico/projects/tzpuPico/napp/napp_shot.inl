// napp_shot.inl - a plugin's picture for its menu's "Save a screenshot" (napp_shot in napp.h). Included by napp_cart.inl,
// napp_drv.inl and napp/a26/a26.c after the driver and napp_fw.h. With NabuPic.inl it is picBuf; a driver without, or with
// another picture as well, has its own (NAPP_SHOT, a function as nfwPicShot, defined before).
//   A macro's function is looked up where nfwShot() is: NAPP_SHOT may use nfwG2Shot() and nfwPicShot() if it is declared
//   before (static bool nfwG2Shot(...);).
//   NAPP_SHOT_READY  optional: the driver is at the end of a picture (nfwShotWait runs it until then).
//   NAPP_SHOT_FOLDER optional: the file is one of a game's (RESOURCE.MAP): the picture is named after its folder.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

// Graphics II as a driver sends it to a TMS9918A: 6144 bytes of patterns, and their colours.
static const uint8_t *nfwG2Pat, *nfwG2Col;
static void nfwG2Line(int y, uint16_t *rgb)
{
    for (int x = 0; x < 256; x++)
    {
        int at = ((y >> 3) * 32 + (x >> 3)) * 8 + (y & 7);
        rgb[x] = tmsColours[(nfwG2Pat[at] >> (7 - (x & 7))) & 1 ? nfwG2Col[at] >> 4 : nfwG2Col[at] & 15];
    }
}

static __attribute__((unused)) bool nfwG2Shot(t_NappShot *s, const uint8_t *pat, const uint8_t *col)
{
    nfwG2Pat = pat;
    nfwG2Col = col;
    s->w     = 256;
    s->h     = 192;
    s->line  = nfwG2Line;
    return true;
}

#ifdef PIC_LINES
static void nfwPicLine(int y, uint16_t *rgb)
{
    for (int x = 0; x < 256; x++)
        rgb[x] = picRgb[picBuf[y][x]];
}

static __attribute__((unused)) bool nfwPicShot(t_NappShot *s)
{
    s->w    = 256;
    s->h    = PIC_LINES;
    s->line = nfwPicLine;
    return true;
}
#endif
#ifndef NAPP_SHOT
#define NAPP_SHOT           nfwPicShot
#endif
#if !defined(NAPP_SHOT_READY) && defined(PIC_LINES)
#define NAPP_SHOT_READY     (picY == PIC_LINES)
#endif

static bool nfwShot(t_NappShot *s)
{
    s->work = phys;                                     // The VRAM's copy: made again after the menu.
#ifdef NAPP_SHOT_FOLDER
    s->folder = true;
#endif
    return NAPP_SHOT(s);
}

// TV/NABU came in the middle of a picture: the rest of it first, else the top is of one and the bottom of another.
// step: a line of the driver's.
static __attribute__((unused)) void nfwShotWait(void (*step)(t_Z80CPU *cpu))
{
#ifdef NAPP_SHOT_READY
    uint32_t t0 = napp->millis();
    for (int i = 0; i < 2000 && !(NAPP_SHOT_READY) && napp->millis() - t0 < 60; i++)
    {
        step(&nfwCpu);
#ifdef NABU_HOST
        napp->idle();                                   // The next line.
#endif
    }
#else
    (void)step;
#endif
}
