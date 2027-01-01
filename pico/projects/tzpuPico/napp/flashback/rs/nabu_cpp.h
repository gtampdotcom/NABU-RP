// nabu_cpp.h - NABU: before everything in each of the engine's files (-include): its memory is the plugin's.
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <assert.h>
#include <stdint.h>
#include "../fb_port.h"
#define malloc(n)     fbMalloc(n)
#define calloc(a, b)  fbCalloc(a, b)
#define realloc(p, n) fbRealloc(p, n)
#define free          fbFree
#define time(x)       fbTime()
