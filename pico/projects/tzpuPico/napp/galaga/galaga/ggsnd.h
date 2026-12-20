// ggsnd.h: what gg.c tells of its sound chips. Not the plugin's: the NABU's AY makes it (NabuGal.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define GGSND_DISC_HZ 48000u
#define WSG_TIME_ZERO UINT64_MAX

typedef struct { uint8_t regs[32]; uint32_t rate; } wsg_t;
extern wsg_t ggsnd_wsg;

static inline void wsg_write(wsg_t *w, uint64_t now, unsigned reg, uint8_t d) { (void)now; w->regs[reg] = d & 0x0f; }
static inline void wsg_update(wsg_t *w, uint64_t now) { (void)w; (void)now; }

void ggsnd_init(const uint8_t *prom);
void ggsnd_54xx(int ch, uint8_t v, uint64_t now);
extern uint8_t ggsnd_last_in[3];
static inline bool ggsnd_54xx_same(int ch, uint8_t v) { return ggsnd_last_in[ch] == v; }
