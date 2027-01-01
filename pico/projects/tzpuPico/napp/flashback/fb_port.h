// fb_port.h - between REminiscence (rs/, C++) and the NABU's driver (NabuFlash.c). The engine runs on a stack of its own
// (fbMain) and gives the processor back in fbYield(). Copyright (c) 2026 NABU persona contributors. GPL v3.0.
#ifndef FB_PORT_H
#define FB_PORT_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

// What the button does now (rs/nabu_ctx.h).
enum { NCTX_MENU, NCTX_GAME, NCTX_CUTSCENE, NCTX_INVENTORY, NCTX_TEXT };
// The keys, as events: key | FB_DOWN when pressed.
enum { FK_NONE, FK_UP, FK_DOWN, FK_LEFT, FK_RIGHT, FK_BUTTON, FK_ACT, FK_GUN, FK_USE, FK_INV, FK_ESC, FK_COUNT, FK_CHAR = 0x80 };
#define FB_DOWN 0x100

// The engine's (nabu_sys.cpp).
void fbMain(void);                                      // The game, until it is quit.
bool fbMix(int16_t *out, int n);                        // From the sound's interrupt: n samples; false: none, out is as it was.

// The driver's.
extern volatile uint8_t fbContext;                      // NCTX_x.
void     fbYield(void);                                 // Until the next frame.
uint32_t fbMs(void);
uint32_t fbTime(void);
void     fbPoll(void);                                  // A look at the keyboard.
int      fbEvent(void);                                 // 0: none.
void    *fbMalloc(size_t n);
void    *fbCalloc(size_t a, size_t b);
void    *fbRealloc(void *p, size_t n);
void     fbFree(void *p);
uint8_t *fbFrontLayer(int size);
bool     fbFind(const char *name, char *out, size_t outSize, uint32_t *size);      // In the game's folder, any case.
int      fbRead(const char *name, uint32_t at, void *buf, uint32_t len);
bool     fbWrite(const char *name, const void *buf, uint32_t len);
bool     fbSaveSize(const char *name, uint32_t *size);
void     fbLog(const char *text);
void     fbFail(const char *text) __attribute__((noreturn));
void     fbColour(int i, uint8_t r, uint8_t g, uint8_t b);
void     fbCopy(int x, int y, int w, int h, const uint8_t *buf, int pitch);
void     fbText(int y);                                 // Letters are drawn on the 8 lines from y.
void     fbShow(int shake);
uint32_t fbLock(void);
void     fbUnlock(uint32_t was);
uint32_t fbRate(void);                                  // Samples a second.
// Music: notes on the PSG (key: which one, for its end; note: its pitch, 60 is middle C). It falls steps times 3 dB at the
// rate decay, then goes on at release: an OPL2's rates (0: it does not). drum: 6-10, an OPL2's (0: a tone).
void     fbNoteOn(int ch, int key, int note, int vel, int decay, int steps, int release, int drum);
void     fbNoteOff(int ch, int key);
void     fbBend(int ch, int cents);
void     fbNotesOff(void);
#ifdef __cplusplus
}
#endif
#endif
