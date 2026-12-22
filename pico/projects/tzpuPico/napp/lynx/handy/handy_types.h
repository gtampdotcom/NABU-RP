// handy_types.h -- Suzy's and Mikey's register types and constants, from
// Handy's susie.h and mikie.h (K. Wilkins, zlib; see VENDORED.md). Altered:
// the C++ class declarations are gone, and the types are plain C.
//
//
// Copyright (c) 2004 K. Wilkins
//
// This software is provided 'as-is', without any express or implied warranty.
// In no event will the authors be held liable for any damages arising from
// the use of this software.
//
// Permission is granted to anyone to use this software for any purpose,
// including commercial applications, and to alter it and redistribute it
// freely, subject to the following restrictions:
//
// 1. The origin of this software must not be misrepresented; you must not
//    claim that you wrote the original software. If you use this software
//    in a product, an acknowledgment in the product documentation would be
//    appreciated but is not required.
//
// 2. Altered source versions must be plainly marked as such, and must not
//    be misrepresented as being the original software.
//
// 3. This notice may not be removed or altered from any source distribution.
//
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
#define CPU_RDWR_CYC 5
#define DMA_RDWR_CYC 4
#define SPR_RDWR_CYC 3
#ifndef TRUE
#define TRUE true
#endif
#ifndef FALSE
#define FALSE false
#endif

#define SUSIE_START		0xfc00
#define SUSIE_SIZE		0x100

#define SCREEN_WIDTH	160
#define SCREEN_HEIGHT	102

#define LINE_END		0x80

//
// Define button values
//

#define BUTTON_A		0x0001
#define BUTTON_B		0x0002
#define BUTTON_OPT2		0x0004
#define BUTTON_OPT1		0x0008
#define BUTTON_LEFT		0x0010
#define BUTTON_RIGHT	0x0020
#define BUTTON_UP		0x0040
#define BUTTON_DOWN		0x0080
#define BUTTON_PAUSE	0x0100


enum {line_error=0,line_abs_literal,line_literal,line_packed};
enum {math_finished=0,math_divide,math_multiply,math_init_divide,math_init_multiply};

enum {sprite_background_shadow=0,
   sprite_background_noncollide,
   sprite_boundary_shadow,
   sprite_boundary,
   sprite_normal,
   sprite_noncollide,
   sprite_xor_shadow,
   sprite_shadow};

// Define register typdefs

typedef struct 
{
   union
   {
      struct
      {
#ifdef MSB_FIRST
         UBYTE	High;
         UBYTE	Low;
#else
         UBYTE	Low;
         UBYTE	High;
#endif
      }Byte;
      UWORD	Word;
   };
}UUWORD;


typedef struct
{
   union
   {
      struct
      {
#ifdef MSB_FIRST
         UBYTE	Fc1:1;
         UBYTE	Fc2:1;
         UBYTE	Fc3:1;
         UBYTE	reserved:1;
         UBYTE	Ac1:1;
         UBYTE	Ac2:1;
         UBYTE	Ac3:1;
         UBYTE	Ac4:1;
#else
         UBYTE	Ac4:1;
         UBYTE	Ac3:1;
         UBYTE	Ac2:1;
         UBYTE	Ac1:1;
         UBYTE	reserved:1;
         UBYTE	Fc3:1;
         UBYTE	Fc2:1;
         UBYTE	Fc1:1;
#endif
      }Bits;
      UBYTE	Byte;
   };
}TSPRINIT;

typedef struct
{
   union
   {
      struct
      {
#ifdef MSB_FIRST
         UBYTE	Up:1;
         UBYTE	Down:1;
         UBYTE	Left:1;
         UBYTE	Right:1;
         UBYTE	Option1:1;
         UBYTE	Option2:1;
         UBYTE	Inside:1;
         UBYTE	Outside:1;
#else
         UBYTE	Outside:1;
         UBYTE	Inside:1;
         UBYTE	Option2:1;
         UBYTE	Option1:1;
         UBYTE	Right:1;
         UBYTE	Left:1;
         UBYTE	Down:1;
         UBYTE	Up:1;
#endif
      }Bits;
      UBYTE	Byte;
   };
}TJOYSTICK;

typedef struct
{
   union
   {
      struct
      {
#ifdef MSB_FIRST
         UBYTE	spare:5;
         UBYTE	Cart1IO:1;
         UBYTE	Cart0IO:1;
         UBYTE	Pause:1;
#else
         UBYTE	Pause:1;
         UBYTE	Cart0IO:1;
         UBYTE	Cart1IO:1;
         UBYTE	spare:5;
#endif
      }Bits;
      UBYTE	Byte;
   };
}TSWITCHES;

typedef struct
{
   union
   {
      struct
      {
#ifdef MSB_FIRST
         UBYTE	A;
         UBYTE	B;
         UBYTE	C;
         UBYTE	D;
#else
         UBYTE	D;
         UBYTE	C;
         UBYTE	B;
         UBYTE	A;
#endif
      }Bytes;
      struct
      {
#ifdef MSB_FIRST
         UWORD	AB;
         UWORD	CD;
#else
         UWORD	CD;
         UWORD	AB;
#endif
      }Words;
      ULONG	Long;
   };
}TMATHABCD;

typedef struct
{
   union
   {
      struct
      {
#ifdef MSB_FIRST
         UBYTE	E;
         UBYTE	F;
         UBYTE	G;
         UBYTE	H;
#else
         UBYTE	H;
         UBYTE	G;
         UBYTE	F;
         UBYTE	E;
#endif
      }Bytes;
      struct
      {
#ifdef MSB_FIRST
         UWORD	EF;
         UWORD	GH;
#else
         UWORD	GH;
         UWORD	EF;
#endif
      }Words;
      ULONG	Long;
   };
}TMATHEFGH;

typedef struct
{
   union
   {
      struct
      {
#ifdef MSB_FIRST
         UBYTE	J;
         UBYTE	K;
         UBYTE	L;
         UBYTE	M;
#else
         UBYTE	M;
         UBYTE	L;
         UBYTE	K;
         UBYTE	J;
#endif
      }Bytes;
      struct
      {
#ifdef MSB_FIRST
         UWORD	JK;
         UWORD	LM;
#else
         UWORD	LM;
         UWORD	JK;
#endif
      }Words;
      ULONG	Long;
   };
}TMATHJKLM;

typedef struct
{
   union
   {
      struct
      {
#ifdef MSB_FIRST
         UBYTE	xx2;
         UBYTE	xx1;
         UBYTE	N;
         UBYTE	P;
#else
         UBYTE	P;
         UBYTE	N;
         UBYTE	xx1;
         UBYTE	xx2;
#endif
      }Bytes;
      struct
      {
#ifdef MSB_FIRST
         UWORD	xx1;
         UWORD	NP;
#else
         UWORD	NP;
         UWORD	xx1;
#endif
      }Words;
      ULONG	Long;
   };
}TMATHNP;



#define MIKIE_START	0xfd00
#define MIKIE_SIZE	0x100

//
// Define counter types and defines
//

#define CTRL_A_IRQEN	0x80
#define CTRL_A_RTD		0x40
#define CTRL_A_RELOAD	0x10
#define CTRL_A_COUNT	0x08
#define CTRL_A_DIVIDE	0x07

#define CTRL_B_TDONE	0x08
#define CTRL_B_LASTCK	0x04
#define CTRL_B_CIN		0x02
#define CTRL_B_COUT		0x01

#define LINE_TIMER		0x00
#define SCREEN_TIMER	0x02

#define LINE_WIDTH		160
#define	LINE_SIZE		80

#define UART_TX_INACTIVE	0x80000000
#define UART_RX_INACTIVE	0x80000000
#define UART_BREAK_CODE		0x00008000
#define	UART_MAX_RX_QUEUE	32
#define UART_TX_TIME_PERIOD	(11)
#define UART_RX_TIME_PERIOD	(11)
#define UART_RX_NEXT_DELAY	(44)

typedef struct
{
   UBYTE	backup;
   UBYTE	count;
   UBYTE	controlA;
   UBYTE	controlB;
   bool	linkedlastcarry;
}MTIMER;

typedef struct
{
   union
   {
      struct
      {
#ifdef MSB_FIRST
         UBYTE unused:4;
         UBYTE Colour:1;
         UBYTE FourColour:1;
         UBYTE Flip:1;
         UBYTE DMAEnable:1;
#else

         UBYTE DMAEnable:1;
         UBYTE Flip:1;
         UBYTE FourColour:1;
         UBYTE Colour:1;
         UBYTE unused:4;
#endif
      }Bits;
      UBYTE Byte;
   };
}TDISPCTL;

typedef struct
{
   union
   {
      struct
      {
#ifdef MSB_FIRST
         UBYTE unused:8;
         UBYTE unused2:8;
         UBYTE unused3:4;
         UBYTE Blue:4;
         UBYTE Red:4;
         UBYTE Green:4;
#else
         UBYTE Green:4;
         UBYTE Red:4;
         UBYTE Blue:4;
#endif
      }Colours;
      ULONG     Index;
   };
}TPALETTE;


//
// Emumerated types for possible mikie windows independant modes
//
enum
{
   MIKIE_BAD_MODE=0,
   MIKIE_NO_ROTATE,
   MIKIE_ROTATE_L,
   MIKIE_ROTATE_B,
   MIKIE_ROTATE_R
};

enum
{
   MIKIE_PIXEL_FORMAT_8BPP=0,
   MIKIE_PIXEL_FORMAT_16BPP_BGR555,
   MIKIE_PIXEL_FORMAT_16BPP_555,
   MIKIE_PIXEL_FORMAT_16BPP_565,
   MIKIE_PIXEL_FORMAT_24BPP,
   MIKIE_PIXEL_FORMAT_32BPP,
};

