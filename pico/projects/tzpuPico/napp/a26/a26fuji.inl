// a26fuji.inl - a FujiNet's cartridge in the Atari 2600: its mailbox (napp_fujimb.inl has the commands), and what it draws for
// the programs, which is fujinet-firmware's own code (fujinet/README). NabuA26.c has it as one more way of banking.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC push_options
#pragma GCC optimize ("Os")
#define VCS_CART_HOST_MAPPER                            // Games' banks are NabuA26.c's.
#include "fujinet/vcs_cart.h"
#include "fujinet/vcs_render.c"
#define glyph               k36Glyph
#include "fujinet/vcs_k36.c"
#undef glyph

static vcs_mem_t    fm;                                 // The 4K that the console sees, the paths, the row that is written.
static k36_t        fmK36;
static uint8_t      fmCode[2 * FN_K36_NBANK][FN_BANK_SIZE] __attribute__((aligned(4)));
static uint8_t      fmNone[256];                        // The pages that are only written to.
static bool         fmRow, fmBlit;                      // There is a row, a blit to do.
static uint8_t      fmHow;

#define MB_MEM              fm.win
#define MB_DATA             (FN_R_DATA - FN_WINDOW_BASE)
#define MB_SLICE            FN_R_SLICE_LEN
#define MB_SLICES           FN_R_NSLICES
#define MB_STATUS           (FN_R_BASE - FN_WINDOW_BASE)
#define MB_STATUS_END       (FN_R_PAINT_END - FN_WINDOW_BASE)
#define MB_PROTO            FN_PROTO_VER
#include "../napp_fujimb.inl"

// What runs: 0 a game, 1 a FujiNet program, 2 a game whose last bank is one.
static int fmKind(const uint8_t *r, uint32_t size)
{
    return !vcs_claims(r, size) || size % FN_BANK_SIZE != 0 || size < 2 * FN_BANK_SIZE ? 0 : vcs_hybrid_banks(r, size) ? 2 : 1;
}

static void fmStart(const uint8_t *r, uint32_t size)
{
    memset(&fm, 0, sizeof(fm));
    memset(fmNone, 0xFF, sizeof(fmNone));
    fmRow = fmBlit = false;
    vcs_set_image(&fm, r, size);
    mbStart();
}

static void fmDraw(void)                                // What the cartridge has to do yet; a line has at most one of them.
{
    if (fmRow)
    {
        fmRow = false;
        if (fm.k36 != NULL)
            k36_row(&fmK36, fm.trow, fm.tbuf, fm.tlen, fm.tattr);
        else
            vcs_render_row(fm.win, fm.trow, fm.tbuf, fm.tlen);
        uint8_t *gen = &fm.win[FN_B_TEXTGEN - FN_WINDOW_BASE];
        *gen = (uint8_t)((*gen ^ 0x80) | (fm.trow & 0x1F));
        return;
    }
    if (fmBlit)
    {
        const uint8_t *path = fm.path[fm.path_sel];
        uint16_t       len  = fm.path_len[fm.path_sel];
        fmBlit = false;
        if (fmHow == FN_BLIT_K36)
        {
            if (ct == CT_FN && (fm.blit_src & 0xFF) != 0 && fm.k36 == NULL)
            {
                k36_init(&fmK36, fmCode);
                fm.k36 = &fmCode[0][0];
            }
            else if ((fm.blit_src & 0xFF) == 0)
                fm.k36 = NULL;
            if (fm.k36 != NULL)
                k36_band(&fmK36, (uint8_t)(fm.blit_src >> 8), (uint8_t)fm.blit_dst, fm.blit_cnt);
        }
        else if (fm.k36 != NULL && fmHow >= FN_BLIT_TGRID && fmHow <= FN_BLIT_TVIEW)
            k36_grid_blit(&fmK36, fmHow, fm.blit_src, fm.blit_dst, fm.blit_cnt, path, len);
        else if (fm.k36 != NULL && fmHow == FN_BLIT_TCELL)
            k36_cell(&fmK36, (uint8_t)(fm.blit_dst / FN_K36_COLS), (uint8_t)(fm.blit_dst % FN_K36_COLS), (uint8_t)fm.blit_src);
        else if (fm.k36 != NULL && fmHow == FN_BLIT_PATH)
            k36_path_row(&fmK36, path, len, fm.blit_src, (uint8_t)fm.blit_dst, fm.blit_cnt);
        else if (fm.k36 != NULL && fmHow == FN_BLIT_K36BG)
            k36_bg(&fmK36, (uint8_t)fm.blit_dst, fm.blit_cnt);
        else if (fm.k36 != NULL && fmHow == FN_BLIT_K36GLYPH)
            k36_glyphs(&fmK36, (uint8_t)fm.blit_dst, vcs_image_at(&fm, (uint8_t)(fm.blit_dst >> 8), fm.blit_src,
                       (uint16_t)(fm.blit_cnt * FN_K36_GLYPHLEN)), fm.blit_cnt);
        else if (fmHow == FN_BLIT_TCELL)
            vcs_render_cell(fm.win, (uint8_t)(fm.blit_dst / FN_T_COLS), (uint8_t)(fm.blit_dst % FN_T_COLS), (uint8_t)fm.blit_src);
        else if (fmHow == FN_BLIT_PATH)
            vcs_render_path_row(fm.win, path, len, fm.blit_src, (uint8_t)fm.blit_dst, fm.blit_cnt);
        else if (fmHow == FN_BLIT_PATHPOKE)
            vcs_render_path_poke(fm.win, path, len, fm.blit_src, fm.blit_dst, fm.blit_cnt);
        else if (fmHow == FN_BLIT_PATHTILE)
            vcs_render_path_tile(fm.win, path, len, fm.blit_src, (uint8_t)fm.blit_dst, fm.blit_cnt);
        else
            vcs_blit(fm.win, fm.board, fm.blit_src, fm.blit_dst, fm.blit_cnt, fmHow);
        fm.win[FN_B_BLITGEN - FN_WINDOW_BASE]++;
        return;
    }
    if (fm.k36 != NULL && (fmK36.dirty || fmK36.stale))
        k36_build_step(&fmK36, fmCode);
}

// A store at a, 1000-1FFF. True: the low 2K are others now (fm.lowbank).
static bool fmWr(uint16_t a, uint8_t v)
{
    uint8_t p, q;
    switch (vcs_mailbox_write(&fm, a, v, &p, &q))
    {
    case VCS_EV_REG: mbReg(p, q); break;
    case VCS_EV_TX: mbTx(q); break;
    case VCS_EV_PATHTX:
        for (unsigned i = 0; i < FN_PATH_MAX; i++)
            mbTx(vcs_path_byte(&fm, i));
        break;
    case VCS_EV_PATHRAW:
        for (unsigned i = 0; i < fm.path_len[fm.path_sel]; i++)
            mbTx(fm.path[fm.path_sel][i]);
        break;
    case VCS_EV_BANK:
        if (ct != CT_FN)
            break;
        vcs_set_bank(&fm, q);
        return true;
    case VCS_EV_TEND: fmRow = true; break;
    case VCS_EV_BLIT:
        fmBlit = true;
        fmHow  = q;
        break;
    default: break;
    }
    return false;
}
#pragma GCC pop_options
