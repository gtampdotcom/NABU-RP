// susie.inc -- Suzy, from Handy's susie.cpp (libretro-handy bc55d46).
// Altered for Parrot Cart: the class is file-scope state and susie_*
// functions; a sprite's source line is decoded once and drawn from there
// (susie_DecodeLine, susie_DrawLine); no debugger, no save states.
// VENDORED.md lists every change.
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


static UUWORD		mTMPADR;
static UUWORD		mTILTACUM;
static UUWORD		mHOFF;
static UUWORD		mVOFF;
static UUWORD		mVIDBAS;
static UUWORD		mCOLLBAS;
static UUWORD		mVIDADR;
static UUWORD		mCOLLADR;
static UUWORD		mSCBNEXT;
static UUWORD		mSPRDLINE;
static UUWORD		mHPOSSTRT;
static UUWORD		mVPOSSTRT;
static UUWORD		mSPRHSIZ;
static UUWORD		mSPRVSIZ;
static UUWORD		mSTRETCH;
static UUWORD		mTILT;
static UUWORD		mSPRDOFF;
static UUWORD		mSPRVPOS;
static UUWORD		mCOLLOFF;
static UUWORD		mVSIZACUM;
static UUWORD		mHSIZACUM;
static UUWORD		mHSIZOFF;
static UUWORD		mVSIZOFF;
static UUWORD		mSCBADR;
static UUWORD		mPROCADR;
static TMATHABCD	mMATHABCD;
static TMATHEFGH	mMATHEFGH;
static TMATHJKLM	mMATHJKLM;
static TMATHNP		mMATHNP;
static int			mMATHAB_sign;
static int			mMATHCD_sign;
static int			mMATHEFGH_sign;
static int			mSPRCTL0_Type;
static int			mSPRCTL0_Vflip;
static int			mSPRCTL0_Hflip;
static int			mSPRCTL0_PixelBits;
static int			mSPRCTL1_StartLeft;
static int			mSPRCTL1_StartUp;
static int			mSPRCTL1_SkipSprite;
static int			mSPRCTL1_ReloadPalette;
static int			mSPRCTL1_ReloadDepth;
static int			mSPRCTL1_Sizing;
static int			mSPRCTL1_Literal;
static int			mSPRCOLL_Number;
static int			mSPRCOLL_Collide;
static int			mSPRSYS_StopOnCurrent;
static int			mSPRSYS_LeftHand;
static int			mSPRSYS_VStretch;
static int			mSPRSYS_NoCollide;
static int			mSPRSYS_Accumulate;
static int			mSPRSYS_SignedMath;
static int			mSPRSYS_Status;
static int			mSPRSYS_UnsafeAccess;
static int			mSPRSYS_LastCarry;
static int			mSPRSYS_Mathbit;
static int			mSPRSYS_MathInProgress;
static ULONG		mSUZYBUSEN;
static TSPRINIT	mSPRINIT;
static ULONG		mSPRGO;
static int			mEVERON;
static UBYTE		mPenIndex[16];
static ULONG		mLineType;
static ULONG		mLineShiftRegCount;
static ULONG		mLineShiftReg;
static ULONG		mLineRepeatCount;
static ULONG		mLinePixel;
static ULONG		mLinePacketBitsLeft;
static int			mCollision;
static ULONG		mLineBaseAddress;
static ULONG		mLineCollisionAddress;
static TJOYSTICK	mJOYSTICK;
static TSWITCHES	mSWITCHES;

static ULONG cycles_used=0;
static ULONG susie_LineInit(ULONG voff);
static ULONG susie_LineGetBits(ULONG bits);
static void susie_WritePixel(ULONG hoff,ULONG pixel);
static ULONG susie_ReadPixel(ULONG hoff);
static void susie_WriteCollision(ULONG hoff,ULONG pixel);
static ULONG susie_ReadCollision(ULONG hoff);
static void susie_DoMathDivide(void);
static inline __attribute__((always_inline)) void susie_ProcessPixelT(int type,ULONG hoff,ULONG pixel);
static void susie_DoMathMultiply(void);

static void susie_Reset(void)
{
   // Fetch pointer to system RAM, faster than object access
   // and seeing as Susie only ever sees RAM.

   

   // Reset ALL variables

   mTMPADR.Word=0;
   mTILTACUM.Word=0;
   mHOFF.Word=0;
   mVOFF.Word=0;
   mVIDBAS.Word=0;
   mCOLLBAS.Word=0;
   mVIDADR.Word=0;
   mCOLLADR.Word=0;
   mSCBNEXT.Word=0;
   mSPRDLINE.Word=0;
   mHPOSSTRT.Word=0;
   mVPOSSTRT.Word=0;
   mSPRHSIZ.Word=0;
   mSPRVSIZ.Word=0;
   mSTRETCH.Word=0;
   mTILT.Word=0;
   mSPRDOFF.Word=0;
   mSPRVPOS.Word=0;
   mCOLLOFF.Word=0;
   mVSIZACUM.Word=0;
   mHSIZACUM.Word=0;
   mHSIZOFF.Word=0x007f;
   mVSIZOFF.Word=0x007f;
   mSCBADR.Word=0;
   mPROCADR.Word=0;

   // Must be initialised to this due to
   // stun runner math initialisation bug
   // see whatsnew for 0.7
   mMATHABCD.Long=0xffffffff;
   mMATHEFGH.Long=0xffffffff;
   mMATHJKLM.Long=0xffffffff;
   mMATHNP.Long=0xffff;

   mMATHAB_sign=1;
   mMATHCD_sign=1;
   mMATHEFGH_sign=1;

   mSPRCTL0_Type=0;
   mSPRCTL0_Vflip=0;
   mSPRCTL0_Hflip=0;
   mSPRCTL0_PixelBits=0;

   mSPRCTL1_StartLeft=0;
   mSPRCTL1_StartUp=0;
   mSPRCTL1_SkipSprite=0;
   mSPRCTL1_ReloadPalette=0;
   mSPRCTL1_ReloadDepth=0;
   mSPRCTL1_Sizing=0;
   mSPRCTL1_Literal=0;

   mSPRCOLL_Number=0;
   mSPRCOLL_Collide=0;

   mSPRSYS_StopOnCurrent=0;
   mSPRSYS_LeftHand=0;
   mSPRSYS_VStretch=0;
   mSPRSYS_NoCollide=0;
   mSPRSYS_Accumulate=0;
   mSPRSYS_SignedMath=0;
   mSPRSYS_Status=0;
   mSPRSYS_UnsafeAccess=0;
   mSPRSYS_LastCarry=0;
   mSPRSYS_Mathbit=0;
   mSPRSYS_MathInProgress=0;

   mSUZYBUSEN=FALSE;

   mSPRINIT.Byte=0;

   mSPRGO=FALSE;
   mEVERON=FALSE;

   for(int loop=0;loop<16;loop++) mPenIndex[loop]=loop;

   mJOYSTICK.Byte=0;
   mSWITCHES.Byte=0;
}






static void susie_DoMathMultiply(void)
{
   mSPRSYS_Mathbit=FALSE;

   // Multiplies with out sign or accumulate take 44 ticks to complete.
   // Multiplies with sign and accumulate take 54 ticks to complete.
   //
   //    AB                                    EFGH
   //  * CD                                  /   NP
   // -------                            -----------
   //  EFGH                                    ABCD
   // Accumulate in JKLM         Remainder in (JK)LM
   //


   ULONG result;

   // Basic multiply is ALWAYS unsigned, sign conversion is done later
   result=(ULONG)mMATHABCD.Words.AB*(ULONG)mMATHABCD.Words.CD;
   mMATHEFGH.Long=result;

   if(mSPRSYS_SignedMath)
   {
      // Add the sign bits, only >0 is +ve result
      mMATHEFGH_sign=mMATHAB_sign+mMATHCD_sign;
      if(!mMATHEFGH_sign) {
         mMATHEFGH.Long^=0xffffffff;
         mMATHEFGH.Long++;
      }
   }

   // Check overflow, if B31 has changed from 1->0 then its overflow time
   if(mSPRSYS_Accumulate) {
      ULONG tmp=mMATHJKLM.Long+mMATHEFGH.Long;

      // Save accumulated result
      mMATHJKLM.Long=tmp;
   }
}

static void susie_DoMathDivide(void)
{
   mSPRSYS_Mathbit=FALSE;

   //
   // Divides take 176 + 14*N ticks
   // (N is the number of most significant zeros in the divisor.)
   //
   //    AB                                    EFGH
   //  * CD                                  /   NP
   // -------                            -----------
   //  EFGH                                    ABCD
   // Accumulate in JKLM         Remainder in (JK)LM
   //

   // Divide is ALWAYS unsigned arithmetic...
   if(mMATHNP.Long) {
      mMATHABCD.Long=mMATHEFGH.Long/mMATHNP.Long;
      mMATHJKLM.Long=mMATHEFGH.Long%mMATHNP.Long;
   } else {
      mMATHABCD.Long=0xffffffff;
      mMATHJKLM.Long=0;
      mSPRSYS_Mathbit=TRUE;
   }
}


// ---- Parrot Cart: a source line decoded once, then drawn ---------------------------
// The most pixels a line can decode to: its packet is at most 254 bytes, and
// a packed run of 16 pixels takes at least 6 bits
#define DEC_MAX 5632
static UBYTE dec_pix[DEC_MAX];
static int dec_n;
static ULONG dec_cycles;
// the decoder as the decoding left it
static ULONG dec_end_shiftreg, dec_end_shiftcount, dec_end_repeat, dec_end_pixel, dec_end_type, dec_end_bitsleft;
static UWORD dec_end_tmpadr;

// Handy's susie_LineGetPixel() to the line's end, with the decoder's state
// in locals: the same bits read, the same pixels, the same cycles, and the
// same state left at the end. A packed run's pixels go out at once.
static HANDY_HOT void susie_DecodeLine(void)
{
   ULONG sreg=mLineShiftReg, scount=mLineShiftRegCount, rep=mLineRepeatCount;
   ULONG pix=mLinePixel, type=mLineType, left=mLinePacketBitsLeft;
   UWORD adr=mTMPADR.Word;
   ULONG cyc=0;
   const ULONG pb=(ULONG)mSPRCTL0_PixelBits;
   const UBYTE *pen=mPenIndex;
   UBYTE *out=dec_pix;
   int n=0;
   // susie_LineGetBits(bits) into v
#define DEC_BITS(bits,v) do { \
      const ULONG b_=(bits); \
      if(left<=b_) { (v)=0; break; } \
      if(scount<b_) { \
         sreg<<=24; \
         sreg|=(ULONG)RAM_PEEK(adr)<<16; adr++; \
         sreg|=(ULONG)RAM_PEEK(adr)<<8; adr++; \
         sreg|=(ULONG)RAM_PEEK(adr); adr++; \
         scount+=24; \
         cyc+=3*SPR_RDWR_CYC; \
      } \
      (v)=(sreg>>(scount-b_))&((1u<<b_)-1); \
      scount-=b_; \
      left-=b_; \
   } while(0)
   for(;;) {
      ULONG v;
      if(!rep) {
         if(type!=line_abs_literal) {
            DEC_BITS(1,v);
            type=v?line_literal:line_packed;
         }
         if(type==line_abs_literal) { pix=LINE_END; break; }
         DEC_BITS(4,v);
         rep=v;
         if(type==line_packed) {
            if(!rep) { pix=LINE_END; rep=1; break; }
            DEC_BITS(pb,v);
            pix=pen[v];
            // the run: rep+1 pixels of it, rep left at 0
            const int k=(int)rep+1;
            for(int j=0;j<k;j++) if(n<DEC_MAX) out[n++]=(UBYTE)pix;
            rep=0;
            continue;
         }
         rep++;
      }
      rep--;
      if(type==line_abs_literal) {
         DEC_BITS(pb,v);
         if(!rep && !v) { pix=LINE_END; break; }
         pix=pen[v];
      } else {
         DEC_BITS(pb,v);
         pix=pen[v];
      }
      if(n<DEC_MAX) out[n++]=(UBYTE)pix;
   }
#undef DEC_BITS
   cycles_used+=cyc;
   dec_n=n;
   mLineShiftReg=sreg; mLineShiftRegCount=scount; mLineRepeatCount=rep;
   mLinePixel=pix; mLineType=type; mLinePacketBitsLeft=left; mTMPADR.Word=adr;
   dec_end_shiftreg=sreg;
   dec_end_shiftcount=scount;
   dec_end_repeat=rep;
   dec_end_pixel=pix;
   dec_end_type=type;
   dec_end_bitsleft=left;
   dec_end_tmpadr=adr;
}

// what susie_LineInit(voff) and decoding to the end would leave
static void susie_LineReplay(ULONG voff)
{
   if(voff>101) voff=0;
   mLineBaseAddress=mVIDBAS.Word+(voff*(SCREEN_WIDTH/2));
   mLineCollisionAddress=mCOLLBAS.Word+(voff*(SCREEN_WIDTH/2));
   mLineShiftReg=dec_end_shiftreg;
   mLineShiftRegCount=dec_end_shiftcount;
   mLineRepeatCount=dec_end_repeat;
   mLinePixel=dec_end_pixel;
   mLineType=dec_end_type;
   mLinePacketBitsLeft=dec_end_bitsleft;
   mTMPADR.Word=dec_end_tmpadr;
}

// Handy's loop over a line's pixels, with the sprite's type a constant
// (collision on: each pixel through susie_ProcessPixelT, as Handy has it)
static inline __attribute__((always_inline)) int susie_DrawLineT(int type,int hoff,int hsign)
{
   int onscreen=0;
   UWORD acc=mHSIZACUM.Word;
   const UWORD hsiz=mSPRHSIZ.Word;
   const UBYTE *p=dec_pix;
   for(int i=0;i<dec_n;i++) {
      const ULONG pixel=p[i];
      // This is allowed to update every pixel
      acc=(UWORD)(acc+hsiz);
      const int pixel_width=acc>>8;
      acc&=0xff;
      for(int hloop=0;hloop<pixel_width;hloop++) {
         // Draw if onscreen but break loop on transition to offscreen
         if(hoff>=0 && hoff<SCREEN_WIDTH) {
            susie_ProcessPixelT(type,hoff,pixel);
            onscreen=1;
         } else {
            if(onscreen) {
               // nothing more of this line can be drawn: only the
               // accumulator moves on (by hsiz a pixel, low byte kept)
               acc=(UWORD)((acc+(ULONG)hsiz*(ULONG)(dec_n-i-1))&0xff);
               mHSIZACUM.Word=acc;
               return 1;
            }
         }
         hoff+=hsign;
      }
   }
   mHSIZACUM.Word=acc;
   return onscreen;
}

// With collision off (the sprite's or the system's), as almost every game
// draws: what susie_ProcessPixelT does to the screen, with the cycles, the
// line's address and the pixel count in locals. A pixel the type doesn't
// draw costs nothing, as in Handy.
static inline __attribute__((always_inline)) int susie_Draws(int type,ULONG pixel)
{
   switch(type) {
      case sprite_background_shadow:
      case sprite_background_noncollide: return 1;
      case sprite_boundary: return pixel!=0x00 && pixel!=0x0f;
      case sprite_boundary_shadow: return pixel!=0x00 && pixel!=0x0e && pixel!=0x0f;
      case sprite_noncollide:
      case sprite_normal:
      case sprite_shadow:
      case sprite_xor_shadow: return pixel!=0x00;
      default: return 0;
   }
}

#ifdef HANDY_COUNTS
#define DRAW_COUNT() (lynx_counts.pixels++)
#else
#define DRAW_COUNT() ((void)0)
#endif

// one pixel at x of the line at vid (susie_WritePixel, susie_ReadPixel)
#define DRAW_PIXEL(type,x,pixel) do { \
      if(susie_Draws(type,pixel)) { \
         UBYTE *d_=&lynx_ram[vbase+((ULONG)(x)/2)]; \
         ULONG v_=(pixel); \
         if((type)==sprite_xor_shadow) { \
            v_^=((x)&1)?(*d_&0x0f):(*d_>>4); \
            cyc+=SPR_RDWR_CYC; \
         } \
         *d_=((x)&1)?(UBYTE)((*d_&0xf0)|v_):(UBYTE)((*d_&0x0f)|(v_<<4)); \
         cyc+=2*SPR_RDWR_CYC; \
         DRAW_COUNT(); \
      } \
   } while(0)

// a line not 1:1: source pixel i gives w destination pixels (the accumulator's
// carry), the dth to the line's dth from hoff. Destination pixels d0 to
// d1 - 1 are on screen, and Handy stops at d1 when it has drawn one.
static inline __attribute__((always_inline)) int susie_DrawScaledT(int type,int hoff,int hsign)
{
   const UWORD hsiz=mSPRHSIZ.Word;
   UWORD acc=mHSIZACUM.Word;
   const UBYTE *p=dec_pix;
   const int n=dec_n;
   const ULONG vbase=mLineBaseAddress;
   ULONG cyc=0;
   int onscreen=0;
   int d0,d1;
   if(hsign>0) { d0=hoff<0?-hoff:0; d1=SCREEN_WIDTH-hoff; }
   else { d0=hoff>=SCREEN_WIDTH?hoff-(SCREEN_WIDTH-1):0; d1=hoff+1; }
   if(d1<=d0) d0=d1=INT32_MAX;     // never on screen
   if(hsiz<=0x100 && acc<0x100 && d0==0) {
      // shrunk (or 1:1 with the accumulator part way): a source pixel
      // gives one destination pixel or none, D of them in all; when they
      // are all on screen, nothing to clip and no stop
      const ULONG D=((ULONG)acc+(ULONG)hsiz*(ULONG)n)>>8;
      if(D<=(ULONG)d1) {
         int x=hoff;
         for(int i=0;i<n;i++) {
            acc=(UWORD)(acc+hsiz);
            if(acc>=0x100) {
               acc-=0x100;
               const ULONG pixel=p[i];
               DRAW_PIXEL(type,x,pixel);
               x+=hsign;
            }
         }
         mHSIZACUM.Word=acc;
         cycles_used+=cyc;
         return D>0;
      }
   }
   int d=0;
   for(int i=0;i<n;i++) {
      acc=(UWORD)(acc+hsiz);
      const int w=acc>>8;
      acc&=0xff;
      if(w==0) continue;
      const int dn=d+w;
      if(dn>d0) {
         // destination pixels d to dn - 1 reach the screen
         const ULONG pixel=p[i];
         const int a=d>d0?d:d0, b=dn<d1?dn:d1;
         onscreen=1;
         if(susie_Draws(type,pixel)) {
            int x=hoff+hsign*a;
            for(int k=a;k<b;k++,x+=hsign) DRAW_PIXEL(type,x,pixel);
         }
         if(dn>d1) {
            acc=(UWORD)((acc+(ULONG)hsiz*(ULONG)(n-i-1))&0xff);
            mHSIZACUM.Word=acc;
            cycles_used+=cyc;
            return 1;
         }
      }
      d=dn;
   }
   mHSIZACUM.Word=acc;
   cycles_used+=cyc;
   return onscreen;
}
// each type's line not 1:1 in a function of its own (its loops keep their
// values in registers, which they don't inlined into susie_PaintSprites)
#define DRAW_SCALED(name,type) \
   static HANDY_HOT __attribute__((noinline)) int name(int hoff,int hsign) { return susie_DrawScaledT(type,hoff,hsign); }
DRAW_SCALED(susie_DrawScaled_bg,sprite_background_noncollide)
DRAW_SCALED(susie_DrawScaled_normal,sprite_normal)
DRAW_SCALED(susie_DrawScaled_boundary,sprite_boundary)
DRAW_SCALED(susie_DrawScaled_bshadow,sprite_boundary_shadow)
DRAW_SCALED(susie_DrawScaled_xor,sprite_xor_shadow)
DRAW_SCALED(susie_DrawScaled_none,-1)
#undef DRAW_SCALED

static inline __attribute__((always_inline)) int susie_DrawScaled(int type,int hoff,int hsign)
{
   switch(type) {
      case sprite_background_noncollide: return susie_DrawScaled_bg(hoff,hsign);
      case sprite_normal: return susie_DrawScaled_normal(hoff,hsign);
      case sprite_boundary: return susie_DrawScaled_boundary(hoff,hsign);
      case sprite_boundary_shadow: return susie_DrawScaled_bshadow(hoff,hsign);
      case sprite_xor_shadow: return susie_DrawScaled_xor(hoff,hsign);
      default: return susie_DrawScaled_none(hoff,hsign);
   }
}


static inline __attribute__((always_inline)) int susie_DrawLineQ(int type,int hoff,int hsign)
{
   const UWORD hsiz=mSPRHSIZ.Word;
   UWORD acc=mHSIZACUM.Word;
   const UBYTE *p=dec_pix;
   const int n=dec_n;
   const ULONG vbase=mLineBaseAddress;
   ULONG cyc=0;
   int onscreen=0;
   if(hsiz==0x100 && acc<0x100) {
      // a source pixel to a destination pixel, and the accumulator as it
      // was: the pixels on screen are one run, found first
      int i0,i1;
      if(hsign>0) { i0=hoff<0?-hoff:0; i1=SCREEN_WIDTH-hoff; }
      else { i0=hoff>=SCREEN_WIDTH?hoff-(SCREEN_WIDTH-1):0; i1=hoff+1; }
      if(i1>n) i1=n;
      if(i0<i1) {
         onscreen=1;
         int x=hoff+hsign*i0;
         if(hsign>0) for(int i=i0;i<i1;i++,x++) { const ULONG pixel=p[i]; DRAW_PIXEL(type,x,pixel); }
         else for(int i=i0;i<i1;i++,x--) { const ULONG pixel=p[i]; DRAW_PIXEL(type,x,pixel); }
      }
      cycles_used+=cyc;
      return onscreen;
   }
   return susie_DrawScaled(type,hoff,hsign);
}

#undef DRAW_PIXEL

static int susie_DrawLine(int hoff,int hsign)
{
   if(!mSPRCOLL_Collide && !mSPRSYS_NoCollide) {
      switch(mSPRCTL0_Type) {
         case sprite_background_shadow: return susie_DrawLineT(sprite_background_shadow,hoff,hsign);
         case sprite_background_noncollide: return susie_DrawLineT(sprite_background_noncollide,hoff,hsign);
         case sprite_noncollide: return susie_DrawLineT(sprite_noncollide,hoff,hsign);
         case sprite_boundary: return susie_DrawLineT(sprite_boundary,hoff,hsign);
         case sprite_normal: return susie_DrawLineT(sprite_normal,hoff,hsign);
         case sprite_boundary_shadow: return susie_DrawLineT(sprite_boundary_shadow,hoff,hsign);
         case sprite_shadow: return susie_DrawLineT(sprite_shadow,hoff,hsign);
         case sprite_xor_shadow: return susie_DrawLineT(sprite_xor_shadow,hoff,hsign);
         default: return susie_DrawLineT(-1,hoff,hsign);
      }
   }
   switch(mSPRCTL0_Type) {
      case sprite_background_shadow:
      case sprite_background_noncollide: return susie_DrawLineQ(sprite_background_noncollide,hoff,hsign);
      case sprite_noncollide:
      case sprite_normal:
      case sprite_shadow: return susie_DrawLineQ(sprite_normal,hoff,hsign);
      case sprite_boundary: return susie_DrawLineQ(sprite_boundary,hoff,hsign);
      case sprite_boundary_shadow: return susie_DrawLineQ(sprite_boundary_shadow,hoff,hsign);
      case sprite_xor_shadow: return susie_DrawLineQ(sprite_xor_shadow,hoff,hsign);
      default: return susie_DrawLineQ(-1,hoff,hsign);
   }
}

static HANDY_HOT ULONG susie_PaintSprites(void)
{
   int	sprcount=0;
   int data=0;
   int everonscreen=0;

   if(!mSUZYBUSEN || !mSPRGO) {
      return 0;
   }

   cycles_used=0;

   do {
      everonscreen=0;// everon has to be reset for every sprite, thus line was moved inside this loop

      // Step 1 load up the SCB params into Susie

      // And thus it is documented that only the top byte of SCBNEXT is used.
      // Its mentioned under the bits that are broke section in the bluebook
      if(!(mSCBNEXT.Word&0xff00)) {
         mSPRSYS_Status=0;	// Engine has finished
         mSPRGO=FALSE;
         break;
      } else {
         mSPRSYS_Status=1;
      }

      mTMPADR.Word=mSCBNEXT.Word;	// Copy SCB pointer
      mSCBADR.Word=mSCBNEXT.Word;	// Copy SCB pointer

      data=RAM_PEEK(mTMPADR.Word);			// Fetch control 0
      mSPRCTL0_Type=data&0x0007;
      mSPRCTL0_Vflip=data&0x0010;
      mSPRCTL0_Hflip=data&0x0020;
      mSPRCTL0_PixelBits=((data&0x00c0)>>6)+1;
      mTMPADR.Word+=1;

      data=RAM_PEEK(mTMPADR.Word);			// Fetch control 1
      mSPRCTL1_StartLeft=data&0x0001;
      mSPRCTL1_StartUp=data&0x0002;
      mSPRCTL1_SkipSprite=data&0x0004;
      mSPRCTL1_ReloadPalette=data&0x0008;
      mSPRCTL1_ReloadDepth=(data&0x0030)>>4;
      mSPRCTL1_Sizing=data&0x0040;
      mSPRCTL1_Literal=data&0x0080;
      mTMPADR.Word+=1;

      data=RAM_PEEK(mTMPADR.Word);			// Collision num
      mSPRCOLL_Number=data&0x000f;
      mSPRCOLL_Collide=data&0x0020;
      mTMPADR.Word+=1;

      mSCBNEXT.Word=RAM_PEEKW(mTMPADR.Word);	// Next SCB
      mTMPADR.Word+=2;

      cycles_used+=5*SPR_RDWR_CYC;

      // Initialise the collision depositary

      // Although Tom Schenck says this is correct, it doesnt appear to be
      //		if(!mSPRCOLL_Collide && !mSPRSYS_NoCollide)
      //		{
      //			mCollision=RAM_PEEK((mSCBADR.Word+mCOLLOFF.Word)&0xffff);
      //			mCollision&=0x0f;
      //		}
      mCollision=0;

      // Check if this is a skip sprite

      if(!mSPRCTL1_SkipSprite)
      {
         mSPRDLINE.Word=RAM_PEEKW(mTMPADR.Word);	// Sprite pack data
         mTMPADR.Word+=2;

         mHPOSSTRT.Word=RAM_PEEKW(mTMPADR.Word);	// Sprite horizontal start position
         mTMPADR.Word+=2;

         mVPOSSTRT.Word=RAM_PEEKW(mTMPADR.Word);	// Sprite vertical start position
         mTMPADR.Word+=2;

         cycles_used+=6*SPR_RDWR_CYC;

         bool enable_sizing  = FALSE;
         bool enable_stretch = FALSE;
         bool enable_tilt    = FALSE;

         // Optional section defined by reload type in Control 1

         switch(mSPRCTL1_ReloadDepth) {
            case 1:
               enable_sizing=TRUE;

               mSPRHSIZ.Word=RAM_PEEKW(mTMPADR.Word);	// Sprite Horizontal size
               mTMPADR.Word+=2;

               mSPRVSIZ.Word=RAM_PEEKW(mTMPADR.Word);	// Sprite Verticalal size
               mTMPADR.Word+=2;

               cycles_used+=4*SPR_RDWR_CYC;
               break;

            case 2:
               enable_sizing=TRUE;
               enable_stretch=TRUE;

               mSPRHSIZ.Word=RAM_PEEKW(mTMPADR.Word);	// Sprite Horizontal size
               mTMPADR.Word+=2;

               mSPRVSIZ.Word=RAM_PEEKW(mTMPADR.Word);	// Sprite Verticalal size
               mTMPADR.Word+=2;

               mSTRETCH.Word=RAM_PEEKW(mTMPADR.Word);	// Sprite stretch
               mTMPADR.Word+=2;

               cycles_used+=6*SPR_RDWR_CYC;
               break;

            case 3:
               enable_sizing=TRUE;
               enable_stretch=TRUE;
               enable_tilt=TRUE;

               mSPRHSIZ.Word=RAM_PEEKW(mTMPADR.Word);	// Sprite Horizontal size
               mTMPADR.Word+=2;

               mSPRVSIZ.Word=RAM_PEEKW(mTMPADR.Word);	// Sprite Verticalal size
               mTMPADR.Word+=2;

               mSTRETCH.Word=RAM_PEEKW(mTMPADR.Word);	// Sprite stretch
               mTMPADR.Word+=2;

               mTILT.Word=RAM_PEEKW(mTMPADR.Word);		// Sprite tilt
               mTMPADR.Word+=2;

               cycles_used+=8*SPR_RDWR_CYC;
               break;

            default:
               break;
         }

         // Optional Palette reload

         if(!mSPRCTL1_ReloadPalette) {
            for(int loop=0;loop<8;loop++) {
               UBYTE data_tmp=RAM_PEEK(mTMPADR.Word++);
               mPenIndex[loop*2]=(data_tmp>>4)&0x0f;
               mPenIndex[(loop*2)+1]=data_tmp&0x0f;
            }
            // Increment cycle count for the reads
            cycles_used+=8*SPR_RDWR_CYC;
         }

         // Now we can start painting

         // Quadrant drawing order is: SE,NE,NW,SW
         // start quadrant is given by sprite_control1:0 & 1

         // Setup screen start end variables

         int screen_h_start=(int16_t)mHOFF.Word;
         int screen_h_end=(int16_t)mHOFF.Word+SCREEN_WIDTH;
         int screen_v_start=(int16_t)mVOFF.Word;
         int screen_v_end=(int16_t)mVOFF.Word+SCREEN_HEIGHT;

         int world_h_mid=screen_h_start+(SCREEN_WIDTH/2);
         int world_v_mid=screen_v_start+(SCREEN_HEIGHT/2);

         bool superclip=FALSE;
         int quadrant=0;
         int hsign,vsign;

         if(mSPRCTL1_StartLeft) {
            if(mSPRCTL1_StartUp) quadrant=2;
			else quadrant=3;
         } else {
            if(mSPRCTL1_StartUp) quadrant=1;
			else quadrant=0;
         }

         // Check ref is inside screen area

         if((int16_t)mHPOSSTRT.Word<screen_h_start || (int16_t)mHPOSSTRT.Word>=screen_h_end ||
            (int16_t)mVPOSSTRT.Word<screen_v_start || (int16_t)mVPOSSTRT.Word>=screen_v_end) superclip=TRUE;

         // Quadrant mapping is:	SE	NE	NW	SW
         //						0	1	2	3
         // hsign				+1	+1	-1	-1
         // vsign				+1	-1	-1	+1
         //
         //
         //		2 | 1
         //     -------
         //      3 | 0
         //

         // Loop for 4 quadrants

         for(int loop=0;loop<4;loop++) {
            int sprite_v=mVPOSSTRT.Word;
            int sprite_h=mHPOSSTRT.Word;

            bool render=FALSE;

            // Set quadrand multipliers
            hsign=(quadrant==0 || quadrant==1)?1:-1;
            vsign=(quadrant==0 || quadrant==3)?1:-1;

            // Preflip		

            //Use h/v flip to invert v/hsign

            if(mSPRCTL0_Vflip) vsign=-vsign;
            if(mSPRCTL0_Hflip) hsign=-hsign;

            // Two different rendering algorithms used, on-screen & superclip
            // when on screen we draw in x until off screen then skip to next
            // line, BUT on superclip we draw all the way to the end of any
            // given line checking each pixel is on screen.

            if(superclip) {
               // Check on the basis of each quad, we only render the quad
               // IF the screen is in the quad, relative to the centre of
               // the screen which is calculated below.

               // Quadrant mapping is:	SE	NE	NW	SW
               //						0	1	2	3
               // hsign				+1	+1	-1	-1
               // vsign				+1	-1	-1	+1
               //
               //
               //		2 | 1
               //     -------
               //      3 | 0
               //
               // Quadrant mapping for superclipping must also take into account
               // the hflip, vflip bits & negative tilt to be able to work correctly
               //
               int	modquad=quadrant;
               static const int vquadflip[4]={1,0,3,2};
               static const int hquadflip[4]={3,2,1,0};

               if(mSPRCTL0_Vflip) modquad=vquadflip[modquad];
               if(mSPRCTL0_Hflip) modquad=hquadflip[modquad];

               // This is causing Eurosoccer to fail!!
               //					if(enable_tilt && mTILT.Word&0x8000) modquad=hquadflip[modquad];

               switch(modquad) {
                  case 3:
                     if((sprite_h>=screen_h_start || sprite_h<=world_h_mid) && (sprite_v<screen_v_end    || sprite_v>=world_v_mid)) render=TRUE;
                     break;
                  case 2:
                     if((sprite_h>=screen_h_start || sprite_h<=world_h_mid) && (sprite_v>=screen_v_start || sprite_v<=world_v_mid)) render=TRUE;
                     break;
                  case 1:
                     if((sprite_h<screen_h_end    || sprite_h>=world_h_mid) && (sprite_v>=screen_v_start || sprite_v<=world_v_mid)) render=TRUE;
                     break;
                  default:
                     if((sprite_h<screen_h_end    || sprite_h>=world_h_mid) && (sprite_v<screen_v_end    || sprite_v>=world_v_mid)) render=TRUE;
                     break;
               }
            } else {
               render=TRUE;
            }

            // Is this quad to be rendered ??

            // Parrot Cart: locals, not statics (each is set before it's read)
            int pixel_height=0;
            int hoff=0,voff=0;
            int vloop=0;
            static int vquadoff=0;
            static int hquadoff=0;

            if(render)
            {
               // Set the vertical position & offset
               voff=(int16_t)mVPOSSTRT.Word-screen_v_start;

               // Zero the stretch,tilt & acum values
               mTILTACUM.Word=0;

               // Perform the SIZOFF
               if(vsign==1) mVSIZACUM.Word=mVSIZOFF.Word;
               else mVSIZACUM.Word=0;

               // Take the sign of the first quad (0) as the basic
               // sign, all other quads drawing in the other direction
               // get offset by 1 pixel in the other direction, this
               // fixes the squashed look on the multi-quad sprites.
               //					if(vsign==-1 && loop>0) voff+=vsign;
               if(loop==0)	vquadoff=vsign;
               if(vsign!=vquadoff) voff+=vsign;

               for(;;) {
                  // Vertical scaling is done here
                  mVSIZACUM.Word+=mSPRVSIZ.Word;
                  pixel_height=mVSIZACUM.Byte.High;
                  mVSIZACUM.Byte.High=0;

                  // Update the next data line pointer and initialise our line
                  mSPRDOFF.Word=(UWORD)susie_LineInit(0);

                  // If 1 == next quad, ==0 end of sprite, anyways its END OF LINE
                  if(mSPRDOFF.Word==1) {		// End of quad
                     mSPRDLINE.Word+=mSPRDOFF.Word;
                     break;
                  }

                  if(mSPRDOFF.Word==0) {		// End of sprite
                     loop=4;		// Halt the quad loop
                     break;
                  }

                  // Parrot Cart: the source line is decoded once (the first time
                  // it's drawn) and drawn from dec_pix after; the cycles its
                  // decoding took are counted again each time, as Handy's
                  // decoding it again would
                  int dec_valid=0;

                  // Draw one horizontal line of the sprite
                  for(vloop=0;vloop<pixel_height;vloop++) {
                     // Early bailout if the sprite has moved off screen, terminate quad
                     if(vsign==1 && voff>=SCREEN_HEIGHT)	break;
                     if(vsign==-1 && voff<0)	break;

                     // Only allow the draw to take place if the line is visible
                     if(voff>=0 && voff<SCREEN_HEIGHT) {
                        // Work out the horizontal pixel start position, start + tilt
                        mHPOSSTRT.Word+=((int16_t)mTILTACUM.Word>>8);
                        mTILTACUM.Byte.High=0;
                        hoff=(int)((int16_t)mHPOSSTRT.Word)-screen_h_start;

                        // Force the horizontal scaling accumulator (Alpine Games protection)
                        mHSIZACUM.Word=mHSIZOFF.Word;

                        // Take the sign of the first quad (0) as the basic
                        // sign, all other quads drawing in the other direction
                        // get offset by 1 pixel in the other direction, this
                        // fixes the squashed look on the multi-quad sprites.
                        //								if(hsign==-1 && loop>0) hoff+=hsign;
                        if(loop==0)	hquadoff=hsign;
                        if(hsign!=hquadoff) hoff+=hsign;

                        // Initialise our line
                        if(!dec_valid) {
                           ULONG c0=cycles_used;
                           susie_LineInit(voff);
                           susie_DecodeLine();
                           dec_cycles=cycles_used-c0;
                           dec_valid=1;
                        } else {
                           cycles_used+=dec_cycles;
                           susie_LineReplay(voff);
                        }

                        // Now render an individual destination line
                        if(susie_DrawLine(hoff,hsign)) everonscreen=TRUE;
                     }
                     voff+=vsign;

                     // For every destination line we can modify SPRHSIZ & SPRVSIZ & TILTACUM
                     if(enable_stretch) {
                        mSPRHSIZ.Word+=mSTRETCH.Word;
                        //								if(mSPRSYS_VStretch) mSPRVSIZ.Word+=mSTRETCH.Word;
                     }
                     if(enable_tilt) {
                        // Manipulate the tilt stuff
                        mTILTACUM.Word+=mTILT.Word;
                     }
                  }
                  // According to the docs this increments per dest line
                  // but only gets set when the source line is read
                  if(mSPRSYS_VStretch) mSPRVSIZ.Word+=mSTRETCH.Word*pixel_height;

                  // Update the line start for our next run thru the loop
                  mSPRDLINE.Word+=mSPRDOFF.Word;
               }
            }
            else
            {
               // Skip thru data to next quad
               for(;;)
               {
                  // Read the start of line offset

                  mSPRDOFF.Word=(UWORD)susie_LineInit(0);

                  // We dont want to process data so mSPRDLINE is useless to us
                  mSPRDLINE.Word+=mSPRDOFF.Word;

                  // If 1 == next quad, ==0 end of sprite, anyways its END OF LINE

                  if(mSPRDOFF.Word==1) break;	// End of quad
                  if(mSPRDOFF.Word==0) {		// End of sprite
                     loop=4;		// Halt the quad loop
                     break;
                  }

               }
            }

            // Increment quadrant and mask to 2 bit value (0-3)
            quadrant++;
            quadrant&=0x03;
         }

         // Write the collision depositary if required

         if(!mSPRCOLL_Collide && !mSPRSYS_NoCollide) {
            switch(mSPRCTL0_Type) {
               case sprite_xor_shadow:
               case sprite_boundary:
               case sprite_normal:
               case sprite_boundary_shadow:
               case sprite_shadow: {
                     UWORD coldep=mSCBADR.Word+mCOLLOFF.Word;
                     RAM_POKE(coldep,(UBYTE)mCollision);
                  }
                  break;
               default:
                  break;
            }
         }

         if(mEVERON) {
            UWORD coldep=mSCBADR.Word+mCOLLOFF.Word;
            UBYTE coldat=RAM_PEEK(coldep);
            if(!everonscreen) coldat|=0x80;
			else coldat&=0x7f;
            RAM_POKE(coldep,coldat);
         }
      }

      // Increase sprite number
      sprcount++;
#ifdef HANDY_COUNTS
      lynx_counts.sprites++;
#endif

      // Check if we abort after 1st sprite is complete

      //		if(mSPRSYS.Read.StopOnCurrent)
      //		{
      //			mSPRSYS.Read.Status=0;	// Engine has finished
      //			mSPRGO=FALSE;
      //			break;
      //		}

      // Check sprcount for looping SCB, random large number chosen
      if(sprcount>4096) {
         // Stop the system, otherwise we may just come straight back in.....
         gSystemHalt=TRUE;
         // Display warning message
         // Signal error to the caller
         return 0;
      }
   } while(1);

   // Fudge factor to fix many flickering issues, also the keypress
   // problem with Hard Drivin and the strange pause in Dirty Larry.
   //	cycles_used>>=2;

   return cycles_used;
}

//
// Collision code modified by KW 22/11/98
// Collision buffer cler added if there is no
// apparent collision, I have a gut feeling this
// is the wrong solution to the inv07.com bug but
// it seems to work OK.
//
// Shadow-------------------------------|
// Boundary-Shadow--------------------| |
// Normal---------------------------| | |
// Boundary-----------------------| | | |
// Background-Shadow------------| | | | |
// Background-No Collision----| | | | | |
// Non-Collideable----------| | | | | | |
// Exclusive-or-Shadow----| | | | | | | |
//                        | | | | | | | |
//                        1 1 1 1 0 1 0 1   F is opaque
//                        0 0 0 0 1 1 0 0   E is collideable
//                        0 0 1 1 0 0 0 0   0 is opaque and collideable
//                        1 0 0 0 1 1 1 1   allow collision detect
//                        1 0 0 1 1 1 1 1   allow coll. buffer access
//                        1 0 0 0 0 0 0 0   exclusive-or the data
//

static inline __attribute__((always_inline)) void susie_ProcessPixelT(int type,ULONG hoff,ULONG pixel)
{
   switch(type) {
      // BACKGROUND SHADOW
      // 1   F is opaque
      // 0   E is collideable
      // 1   0 is opaque and collideable
      // 0   allow collision detect
      // 1   allow coll. buffer access
      // 0   exclusive-or the data
      case sprite_background_shadow:
         susie_WritePixel(hoff,pixel);
         if(!mSPRCOLL_Collide && !mSPRSYS_NoCollide && pixel!=0x0e) {
            susie_WriteCollision(hoff,mSPRCOLL_Number);
         }
         break;

         // BACKGROUND NOCOLLIDE
         // 1   F is opaque
         // 0   E is collideable
         // 1   0 is opaque and collideable
         // 0   allow collision detect
         // 0   allow coll. buffer access
         // 0   exclusive-or the data
      case sprite_background_noncollide:
         susie_WritePixel(hoff,pixel);
         break;

         // NOCOLLIDE
         // 1   F is opaque
         // 0   E is collideable
         // 0   0 is opaque and collideable
         // 0   allow collision detect
         // 0   allow coll. buffer access
         // 0   exclusive-or the data
      case sprite_noncollide:
         if(pixel!=0x00) susie_WritePixel(hoff,pixel);
         break;

         // BOUNDARY
         // 0   F is opaque
         // 1   E is collideable
         // 0   0 is opaque and collideable
         // 1   allow collision detect
         // 1   allow coll. buffer access
         // 0   exclusive-or the data
      case sprite_boundary:
         if(pixel!=0x00 && pixel!=0x0f) {
            susie_WritePixel(hoff,pixel);
         }
         if(pixel!=0x00) {
            if(!mSPRCOLL_Collide && !mSPRSYS_NoCollide) {
               int collision=susie_ReadCollision(hoff);
               if(collision>mCollision) {
                  mCollision=collision;
               }
               // 01/05/00 V0.7	if(mSPRCOLL_Number>collision)
               {
                  susie_WriteCollision(hoff,mSPRCOLL_Number);
               }
            }
         }
         break;

         // NORMAL
         // 1   F is opaque
         // 1   E is collideable
         // 0   0 is opaque and collideable
         // 1   allow collision detect
         // 1   allow coll. buffer access
         // 0   exclusive-or the data
      case sprite_normal:
         if(pixel!=0x00) {
            susie_WritePixel(hoff,pixel);
            if(!mSPRCOLL_Collide && !mSPRSYS_NoCollide) {
               int collision=susie_ReadCollision(hoff);
               if(collision>mCollision) {
                  mCollision=collision;
               }
               // 01/05/00 V0.7	if(mSPRCOLL_Number>collision)
               {
                  susie_WriteCollision(hoff,mSPRCOLL_Number);
               }
            }
         }
         break;

         // BOUNDARY_SHADOW
         // 0   F is opaque
         // 0   E is collideable
         // 0   0 is opaque and collideable
         // 1   allow collision detect
         // 1   allow coll. buffer access
         // 0   exclusive-or the data
      case sprite_boundary_shadow:
         if(pixel!=0x00 && pixel!=0x0e && pixel!=0x0f) {
            susie_WritePixel(hoff,pixel);
         }
         if(pixel!=0x00 && pixel!=0x0e) {
            if(!mSPRCOLL_Collide && !mSPRSYS_NoCollide) {
               int collision=susie_ReadCollision(hoff);
               if(collision>mCollision) {
                  mCollision=collision;
               }
               // 01/05/00 V0.7	if(mSPRCOLL_Number>collision)
               {
                  susie_WriteCollision(hoff,mSPRCOLL_Number);
               }
            }
         }
         break;

         // SHADOW
         // 1   F is opaque
         // 0   E is collideable
         // 0   0 is opaque and collideable
         // 1   allow collision detect
         // 1   allow coll. buffer access
         // 0   exclusive-or the data
      case sprite_shadow:
         if(pixel!=0x00) {
            susie_WritePixel(hoff,pixel);
         }
         if(pixel!=0x00 && pixel!=0x0e) {
            if(!mSPRCOLL_Collide && !mSPRSYS_NoCollide) {
               int collision=susie_ReadCollision(hoff);
               if(collision>mCollision) {
                  mCollision=collision;
               }
               // 01/05/00 V0.7	if(mSPRCOLL_Number>collision)
               {
                  susie_WriteCollision(hoff,mSPRCOLL_Number);
               }
            }
         }
         break;

         // XOR SHADOW
         // 1   F is opaque
         // 0   E is collideable
         // 0   0 is opaque and collideable
         // 1   allow collision detect
         // 1   allow coll. buffer access
         // 1   exclusive-or the data
      case sprite_xor_shadow:
         if(pixel!=0x00) {
            susie_WritePixel(hoff,susie_ReadPixel(hoff)^pixel);
         }
         if(pixel!=0x00 && pixel!=0x0e) {
            if(!mSPRCOLL_Collide && !mSPRSYS_NoCollide && pixel!=0x0e) {
               int collision=susie_ReadCollision(hoff);
               if(collision>mCollision) {
                  mCollision=collision;
               }
               // 01/05/00 V0.7	if(mSPRCOLL_Number>collision)
               {
                  susie_WriteCollision(hoff,mSPRCOLL_Number);
               }
            }
         }
         break;
      default:
         //			_asm int 3;
         break;
   }
}

static void susie_WritePixel(ULONG hoff,ULONG pixel)
{
#ifdef HANDY_COUNTS
   lynx_counts.pixels++;
#endif
   ULONG scr_addr=mLineBaseAddress+(hoff/2);

   UBYTE dest=RAM_PEEK(scr_addr);
   if(!(hoff&0x01)) {
      // Upper nibble screen write
      dest&=0x0f;
      dest|=pixel<<4;
   } else {
      // Lower nibble screen write
      dest&=0xf0;
      dest|=pixel;
   }
   RAM_POKE(scr_addr,dest);

   // Increment cycle count for the read/modify/write
   cycles_used+=2*SPR_RDWR_CYC;
}

static ULONG susie_ReadPixel(ULONG hoff)
{
   ULONG scr_addr=mLineBaseAddress+(hoff/2);

   ULONG data=RAM_PEEK(scr_addr);
   if(!(hoff&0x01)) {
      // Upper nibble read
      data>>=4;
   } else {
      // Lower nibble read
      data&=0x0f;
   }

   // Increment cycle count for the read/modify/write
   cycles_used+=SPR_RDWR_CYC;

   return data;
}

static void susie_WriteCollision(ULONG hoff,ULONG pixel)
{
   ULONG col_addr=mLineCollisionAddress+(hoff/2);

   UBYTE dest=RAM_PEEK(col_addr);
   if(!(hoff&0x01)) {
      // Upper nibble screen write
      dest&=0x0f;
      dest|=pixel<<4;
   } else {
      // Lower nibble screen write
      dest&=0xf0;
      dest|=pixel;
   }
   RAM_POKE(col_addr,dest);

   // Increment cycle count for the read/modify/write
   cycles_used+=2*SPR_RDWR_CYC;
}

static ULONG susie_ReadCollision(ULONG hoff)
{
   ULONG col_addr=mLineCollisionAddress+(hoff/2);

   ULONG data=RAM_PEEK(col_addr);
   if(!(hoff&0x01)) {
      // Upper nibble read
      data>>=4;
   } else {
      // Lower nibble read
      data&=0x0f;
   }

   // Increment cycle count for the read/modify/write
   cycles_used+=SPR_RDWR_CYC;

   return data;
}


static ULONG susie_LineInit(ULONG voff)
{
   mLineShiftReg=0;
   mLineShiftRegCount=0;
   mLineRepeatCount=0;
   mLinePixel=0;
   mLineType=line_error;
   mLinePacketBitsLeft=0xffff;

   // Initialise the temporary pointer

   mTMPADR=mSPRDLINE;

   // First read the Offset to the next line

   ULONG offset=susie_LineGetBits(8);

   // Specify the MAXIMUM number of bits in this packet, it
   // can terminate early but can never use more than this
   // without ending the current packet, we count down in susie_LineGetBits()

   mLinePacketBitsLeft=(offset-1)*8;

   // Literals are a special case and get their count set on a line basis

   if(mSPRCTL1_Literal) {
      mLineType=line_abs_literal;
      mLineRepeatCount=((offset-1)*8)/mSPRCTL0_PixelBits;
      // Why is this necessary, is this compensating for the 1,1 offset bug
      //		mLineRepeatCount--;
   }

   // Set the line base address for use in the calls to pixel painting

   if(voff>101) {
      voff=0;
   }

   mLineBaseAddress=mVIDBAS.Word+(voff*(SCREEN_WIDTH/2));
   mLineCollisionAddress=mCOLLBAS.Word+(voff*(SCREEN_WIDTH/2));

   // Return the offset to the next line

   return offset;
}

static HANDY_HOT ULONG susie_LineGetBits(ULONG bits)
{
   ULONG retval;

   // Sanity, not really needed
   // if(bits>32) return 0;

   // Only return data IF there is enought bits left in the packet

   if(mLinePacketBitsLeft<=bits) return 0;// <= fixes issues with polygones "demo006"

   // Make sure shift reg has enough bits to fulfil the request

   if(mLineShiftRegCount<bits) {
      // This assumes data comes into LSB and out of MSB
      //		mLineShiftReg&=0x000000ff;	// Has no effect
      mLineShiftReg<<=24;
      mLineShiftReg|=RAM_PEEK(mTMPADR.Word++)<<16;
      mLineShiftReg|=RAM_PEEK(mTMPADR.Word++)<<8;
      mLineShiftReg|=RAM_PEEK(mTMPADR.Word++);

      mLineShiftRegCount+=24;

      // Increment cycle count for the read
      cycles_used+=3*SPR_RDWR_CYC;
   }

   // Extract the return value
   retval=mLineShiftReg>>(mLineShiftRegCount-bits);
   retval&=(1<<bits)-1;

   // Update internal vars;
   mLineShiftRegCount-=bits;
   mLinePacketBitsLeft-=bits;

   return retval;
}


static void susie_Poke(ULONG addr,UBYTE data)
{
   switch(addr&0xff) {
      case (TMPADRL&0xff):
         mTMPADR.Byte.Low=data;
         mTMPADR.Byte.High=0;
         break;
      case (TMPADRH&0xff):
         mTMPADR.Byte.High=data;
         break;
      case (TILTACUML&0xff):
         mTILTACUM.Byte.Low=data;
         mTILTACUM.Byte.High=0;
         break;
      case (TILTACUMH&0xff):
         mTILTACUM.Byte.High=data;
         break;
      case (HOFFL&0xff):
         mHOFF.Byte.Low=data;
         mHOFF.Byte.High=0;
         break;
      case (HOFFH&0xff):
         mHOFF.Byte.High=data;
         break;
      case (VOFFL&0xff):
         mVOFF.Byte.Low=data;
         mVOFF.Byte.High=0;
         break;
      case (VOFFH&0xff):
         mVOFF.Byte.High=data;
         break;
      case (VIDBASL&0xff):
         mVIDBAS.Byte.Low=data;
         mVIDBAS.Byte.High=0;
         break;
      case (VIDBASH&0xff):
         mVIDBAS.Byte.High=data;
         break;
      case (COLLBASL&0xff):
         mCOLLBAS.Byte.Low=data;
         mCOLLBAS.Byte.High=0;
         break;
      case (COLLBASH&0xff):
         mCOLLBAS.Byte.High=data;
         break;
      case (VIDADRL&0xff):
         mVIDADR.Byte.Low=data;
         mVIDADR.Byte.High=0;
         break;
      case (VIDADRH&0xff):
         mVIDADR.Byte.High=data;
         break;
      case (COLLADRL&0xff):
         mCOLLADR.Byte.Low=data;
         mCOLLADR.Byte.High=0;
         break;
      case (COLLADRH&0xff):
         mCOLLADR.Byte.High=data;
         break;
      case (SCBNEXTL&0xff):
         mSCBNEXT.Byte.Low=data;
         mSCBNEXT.Byte.High=0;
         break;
      case (SCBNEXTH&0xff):
         mSCBNEXT.Byte.High=data;
         break;
      case (SPRDLINEL&0xff):
         mSPRDLINE.Byte.Low=data;
         mSPRDLINE.Byte.High=0;
         break;
      case (SPRDLINEH&0xff):
         mSPRDLINE.Byte.High=data;
         break;
      case (HPOSSTRTL&0xff):
         mHPOSSTRT.Byte.Low=data;
         mHPOSSTRT.Byte.High=0;
         break;
      case (HPOSSTRTH&0xff):
         mHPOSSTRT.Byte.High=data;
         break;
      case (VPOSSTRTL&0xff):
         mVPOSSTRT.Byte.Low=data;
         mVPOSSTRT.Byte.High=0;
         break;
      case (VPOSSTRTH&0xff):
         mVPOSSTRT.Byte.High=data;
         break;
      case (SPRHSIZL&0xff):
         mSPRHSIZ.Byte.Low=data;
         mSPRHSIZ.Byte.High=0;
         break;
      case (SPRHSIZH&0xff):
         mSPRHSIZ.Byte.High=data;
         break;
      case (SPRVSIZL&0xff):
         mSPRVSIZ.Byte.Low=data;
         mSPRVSIZ.Byte.High=0;
         break;
      case (SPRVSIZH&0xff):
         mSPRVSIZ.Byte.High=data;
         break;
      case (STRETCHL&0xff):
         mSTRETCH.Byte.Low=data;
         mSTRETCH.Byte.High=0;
         break;
      case (STRETCHH&0xff):
         mSTRETCH.Byte.High=data;
         break;
      case (TILTL&0xff):
         mTILT.Byte.Low=data;
         mTILT.Byte.High=0;
         break;
      case (TILTH&0xff):
         mTILT.Byte.High=data;
         break;
      case (SPRDOFFL&0xff):
         mSPRDOFF.Byte.Low=data;
         mSPRDOFF.Byte.High=0;
         break;
      case (SPRDOFFH&0xff):
         mSPRDOFF.Byte.High=data;
         break;
      case (SPRVPOSL&0xff):
         mSPRVPOS.Byte.Low=data;
         mSPRVPOS.Byte.High=0;
         break;
      case (SPRVPOSH&0xff):
         mSPRVPOS.Byte.High=data;
         break;
      case (COLLOFFL&0xff):
         mCOLLOFF.Byte.Low=data;
         mCOLLOFF.Byte.High=0;
         break;
      case (COLLOFFH&0xff):
         mCOLLOFF.Byte.High=data;
         break;
      case (VSIZACUML&0xff):
         mVSIZACUM.Byte.Low=data;
         mVSIZACUM.Byte.High=0;
         break;
      case (VSIZACUMH&0xff):
         mVSIZACUM.Byte.High=data;
         break;
      case (HSIZOFFL&0xff):
         mHSIZOFF.Byte.Low=data;
         mHSIZOFF.Byte.High=0;
         break;
      case (HSIZOFFH&0xff):
         mHSIZOFF.Byte.High=data;
         break;
      case (VSIZOFFL&0xff):
         mVSIZOFF.Byte.Low=data;
         mVSIZOFF.Byte.High=0;
         break;
      case (VSIZOFFH&0xff):
         mVSIZOFF.Byte.High=data;
         break;
      case (SCBADRL&0xff):
         mSCBADR.Byte.Low=data;
         mSCBADR.Byte.High=0;
         break;
      case (SCBADRH&0xff):
         mSCBADR.Byte.High=data;
         break;
      case (PROCADRL&0xff):
         mPROCADR.Byte.Low=data;
         mPROCADR.Byte.High=0;
         break;
      case (PROCADRH&0xff):
         mPROCADR.Byte.High=data;
         break;

      case (MATHD&0xff):
         mMATHABCD.Bytes.D=data;
         //			mMATHABCD.Bytes.C=0;
         // The hardware manual says that the sign shouldnt change
         // but if I dont do this then stun runner will hang as it
         // does the init in the wrong order and if the previous
         // calc left a zero there then we'll get a sign error
         susie_Poke(MATHC,0);
         break;
      case (MATHC&0xff):
         mMATHABCD.Bytes.C=data;
         // Perform sign conversion if required
         if(mSPRSYS_SignedMath) {
            // Account for the math bug that 0x8000 is +ve & 0x0000 is -ve by subracting 1
            if((mMATHABCD.Words.CD-1)&0x8000) {
               UWORD conv;
               conv=mMATHABCD.Words.CD^0xffff;
               conv++;
               mMATHCD_sign=-1;
               mMATHABCD.Words.CD=conv;
            } else {
               mMATHCD_sign=1;
            }
         }
         break;
      case (MATHB&0xff):
         mMATHABCD.Bytes.B=data;
         mMATHABCD.Bytes.A=0;
         break;
      case (MATHA&0xff):
         mMATHABCD.Bytes.A=data;
         // Perform sign conversion if required
         if(mSPRSYS_SignedMath) {
            // Account for the math bug that 0x8000 is +ve & 0x0000 is -ve by subracting 1
            if((mMATHABCD.Words.AB-1)&0x8000) {
               UWORD conv;
               conv=mMATHABCD.Words.AB^0xffff;
               conv++;
               mMATHAB_sign=-1;
               mMATHABCD.Words.AB=conv;
            } else {
               mMATHAB_sign=1;
            }
         }
         susie_DoMathMultiply();
         break;

      case (MATHP&0xff):
         mMATHNP.Bytes.P=data;
         mMATHNP.Bytes.N=0;
         break;
      case (MATHN&0xff):
         mMATHNP.Bytes.N=data;
         break;

      case (MATHH&0xff):
         mMATHEFGH.Bytes.H=data;
         mMATHEFGH.Bytes.G=0;
         break;
      case (MATHG&0xff):
         mMATHEFGH.Bytes.G=data;
         break;
      case (MATHF&0xff):
         mMATHEFGH.Bytes.F=data;
         mMATHEFGH.Bytes.E=0;
         break;
      case (MATHE&0xff):
         mMATHEFGH.Bytes.E=data;
         susie_DoMathDivide();
         break;

      case (MATHM&0xff):
         mMATHJKLM.Bytes.M=data;
         mMATHJKLM.Bytes.L=0;
         mSPRSYS_Mathbit=FALSE;
         break;
      case (MATHL&0xff):
         mMATHJKLM.Bytes.L=data;
         break;
      case (MATHK&0xff):
         mMATHJKLM.Bytes.K=data;
         mMATHJKLM.Bytes.J=0;
         break;
      case (MATHJ&0xff):
         mMATHJKLM.Bytes.J=data;
         break;

      case (SPRCTL0&0xff):
         mSPRCTL0_Type=data&0x0007;
         mSPRCTL0_Vflip=data&0x0010;
         mSPRCTL0_Hflip=data&0x0020;
         mSPRCTL0_PixelBits=((data&0x00c0)>>6)+1;
         break;
      case (SPRCTL1&0xff):
         mSPRCTL1_StartLeft=data&0x0001;
         mSPRCTL1_StartUp=data&0x0002;
         mSPRCTL1_SkipSprite=data&0x0004;
         mSPRCTL1_ReloadPalette=data&0x0008;
         mSPRCTL1_ReloadDepth=(data&0x0030)>>4;
         mSPRCTL1_Sizing=data&0x0040;
         mSPRCTL1_Literal=data&0x0080;
         break;
      case (SPRCOLL&0xff):
         mSPRCOLL_Number=data&0x000f;
         mSPRCOLL_Collide=data&0x0020;
         break;
      case (SPRINIT&0xff):
         mSPRINIT.Byte=data;
         break;
      case (SUZYBUSEN&0xff):
         mSUZYBUSEN=data&0x01;
         break;
      case (SPRGO&0xff):
         mSPRGO=data&0x01;
         mEVERON=data&0x04;
         break;
      case (SPRSYS&0xff):
         mSPRSYS_StopOnCurrent=data&0x0002;
         if(data&0x0004) mSPRSYS_UnsafeAccess=0;
         mSPRSYS_LeftHand=data&0x0008;
         mSPRSYS_VStretch=data&0x0010;
         mSPRSYS_NoCollide=data&0x0020;
         mSPRSYS_Accumulate=data&0x0040;
         mSPRSYS_SignedMath=data&0x0080;
         break;

         // Cartridge writing ports

      case (RCART0&0xff):
         if(cart_GetAudin() && mikie_SwitchAudInValue()){
           cart_Poke0A(data);
         }else{
           cart_Poke0(data);
         }
         eeprom_ProcessEepromCounter(cart_GetCounterValue());
         break;
      case (RCART1&0xff):
        if(cart_GetAudin() && mikie_SwitchAudInValue()){
           cart_Poke1A(data);
        }else{
            cart_Poke1(data);
         }
         eeprom_ProcessEepromCounter(cart_GetCounterValue());
         break;

         // These are not so important, so lets ignore them for the moment

      case (LEDS&0xff):
      case (PPORTSTAT&0xff):
      case (PPORTDATA&0xff):
      case (HOWIE&0xff):
         break;

         // Errors on read only register accesses

      case (SUZYHREV&0xff):
      case (JOYSTICK&0xff):
      case (SWITCHES&0xff):
         break;

         // Errors on illegal location accesses

      default:
         break;
   }
}

static UBYTE susie_Peek(ULONG addr)
{
   UBYTE	retval=0;
   switch(addr&0xff) {
      case (TMPADRL&0xff):
         retval=mTMPADR.Byte.Low;
         return retval;
      case (TMPADRH&0xff):
         retval=mTMPADR.Byte.High;
         return retval;
      case (TILTACUML&0xff):
         retval=mTILTACUM.Byte.Low;
         return retval;
      case (TILTACUMH&0xff):
         retval=mTILTACUM.Byte.High;
         return retval;
      case (HOFFL&0xff):
         retval=mHOFF.Byte.Low;
         return retval;
      case (HOFFH&0xff):
         retval=mHOFF.Byte.High;
         return retval;
      case (VOFFL&0xff):
         retval=mVOFF.Byte.Low;
         return retval;
      case (VOFFH&0xff):
         retval=mVOFF.Byte.High;
         return retval;
      case (VIDBASL&0xff):
         retval=mVIDBAS.Byte.Low;
         return retval;
      case (VIDBASH&0xff):
         retval=mVIDBAS.Byte.High;
         return retval;
      case (COLLBASL&0xff):
         retval=mCOLLBAS.Byte.Low;
         return retval;
      case (COLLBASH&0xff):
         retval=mCOLLBAS.Byte.High;
         return retval;
      case (VIDADRL&0xff):
         retval=mVIDADR.Byte.Low;
         return retval;
      case (VIDADRH&0xff):
         retval=mVIDADR.Byte.High;
         return retval;
      case (COLLADRL&0xff):
         retval=mCOLLADR.Byte.Low;
         return retval;
      case (COLLADRH&0xff):
         retval=mCOLLADR.Byte.High;
         return retval;
      case (SCBNEXTL&0xff):
         retval=mSCBNEXT.Byte.Low;
         return retval;
      case (SCBNEXTH&0xff):
         retval=mSCBNEXT.Byte.High;
         return retval;
      case (SPRDLINEL&0xff):
         retval=mSPRDLINE.Byte.Low;
         return retval;
      case (SPRDLINEH&0xff):
         retval=mSPRDLINE.Byte.High;
         return retval;
      case (HPOSSTRTL&0xff):
         retval=mHPOSSTRT.Byte.Low;
         return retval;
      case (HPOSSTRTH&0xff):
         retval=mHPOSSTRT.Byte.High;
         return retval;
      case (VPOSSTRTL&0xff):
         retval=mVPOSSTRT.Byte.Low;
         return retval;
      case (VPOSSTRTH&0xff):
         retval=mVPOSSTRT.Byte.High;
         return retval;
      case (SPRHSIZL&0xff):
         retval=mSPRHSIZ.Byte.Low;
         return retval;
      case (SPRHSIZH&0xff):
         retval=mSPRHSIZ.Byte.High;
         return retval;
      case (SPRVSIZL&0xff):
         retval=mSPRVSIZ.Byte.Low;
         return retval;
      case (SPRVSIZH&0xff):
         retval=mSPRVSIZ.Byte.High;
         return retval;
      case (STRETCHL&0xff):
         retval=mSTRETCH.Byte.Low;
         return retval;
      case (STRETCHH&0xff):
         retval=mSTRETCH.Byte.High;
         return retval;
      case (TILTL&0xff):
         retval=mTILT.Byte.Low;
         return retval;
      case (TILTH&0xff):
         retval=mTILT.Byte.High;
         return retval;
      case (SPRDOFFL&0xff):
         retval=mSPRDOFF.Byte.Low;
         return retval;
      case (SPRDOFFH&0xff):
         retval=mSPRDOFF.Byte.High;
         return retval;
      case (SPRVPOSL&0xff):
         retval=mSPRVPOS.Byte.Low;
         return retval;
      case (SPRVPOSH&0xff):
         retval=mSPRVPOS.Byte.High;
         return retval;
      case (COLLOFFL&0xff):
         retval=mCOLLOFF.Byte.Low;
         return retval;
      case (COLLOFFH&0xff):
         retval=mCOLLOFF.Byte.High;
         return retval;
      case (VSIZACUML&0xff):
         retval=mVSIZACUM.Byte.Low;
         return retval;
      case (VSIZACUMH&0xff):
         retval=mVSIZACUM.Byte.High;
         return retval;
      case (HSIZOFFL&0xff):
         retval=mHSIZOFF.Byte.Low;
         return retval;
      case (HSIZOFFH&0xff):
         retval=mHSIZOFF.Byte.High;
         return retval;
      case (VSIZOFFL&0xff):
         retval=mVSIZOFF.Byte.Low;
         return retval;
      case (VSIZOFFH&0xff):
         retval=mVSIZOFF.Byte.High;
         return retval;
      case (SCBADRL&0xff):
         retval=mSCBADR.Byte.Low;
         return retval;
      case (SCBADRH&0xff):
         retval=mSCBADR.Byte.High;
         return retval;
      case (PROCADRL&0xff):
         retval=mPROCADR.Byte.Low;
         return retval;
      case (PROCADRH&0xff):
         retval=mPROCADR.Byte.High;
         return retval;
      case (MATHD&0xff):
         retval=mMATHABCD.Bytes.D;
         return retval;
      case (MATHC&0xff):
         retval=mMATHABCD.Bytes.C;
         return retval;
      case (MATHB&0xff):
         retval=mMATHABCD.Bytes.B;
         return retval;
      case (MATHA&0xff):
         retval=mMATHABCD.Bytes.A;
         return retval;

      case (MATHP&0xff):
         retval=mMATHNP.Bytes.P;
         return retval;
      case (MATHN&0xff):
         retval=mMATHNP.Bytes.N;
         return retval;

      case (MATHH&0xff):
         retval=mMATHEFGH.Bytes.H;
         return retval;
      case (MATHG&0xff):
         retval=mMATHEFGH.Bytes.G;
         return retval;
      case (MATHF&0xff):
         retval=mMATHEFGH.Bytes.F;
         return retval;
      case (MATHE&0xff):
         retval=mMATHEFGH.Bytes.E;
         return retval;
      case (MATHM&0xff):
         retval=mMATHJKLM.Bytes.M;
         return retval;
      case (MATHL&0xff):
         retval=mMATHJKLM.Bytes.L;
         return retval;
      case (MATHK&0xff):
         retval=mMATHJKLM.Bytes.K;
         return retval;
      case (MATHJ&0xff):
         retval=mMATHJKLM.Bytes.J;
         return retval;
      case (SUZYHREV&0xff):
         retval=0x01;
         return retval;

      case (SPRSYS&0xff):
         retval=0x0000;
         //	retval+=(mSPRSYS_Status)?0x0001:0x0000;
         // Use gSystemCPUSleep to signal the status instead, if we are asleep then
         // we must be rendering sprites
         retval+=(gSystemCPUSleep)?0x0001:0x0000;
         retval+=(mSPRSYS_StopOnCurrent)?0x0002:0x0000;
         retval+=(mSPRSYS_UnsafeAccess)?0x0004:0x0000;
         retval+=(mSPRSYS_LeftHand)?0x0008:0x0000;
         retval+=(mSPRSYS_VStretch)?0x0010:0x0000;
         retval+=(mSPRSYS_LastCarry)?0x0020:0x0000;
         retval+=(mSPRSYS_Mathbit)?0x0040:0x0000;
         retval+=(mSPRSYS_MathInProgress)?0x0080:0x0000;
         return retval;

      case (JOYSTICK&0xff):
         if(mSPRSYS_LeftHand) {
            retval= mJOYSTICK.Byte;
         } else {
            TJOYSTICK Modified=mJOYSTICK;
            Modified.Bits.Left=mJOYSTICK.Bits.Right;
            Modified.Bits.Right=mJOYSTICK.Bits.Left;
            Modified.Bits.Down=mJOYSTICK.Bits.Up;
            Modified.Bits.Up=mJOYSTICK.Bits.Down;
            retval= Modified.Byte;
         }
         return retval;

      case (SWITCHES&0xff):
         retval=mSWITCHES.Byte;
         return retval;

         // Cartridge reading ports

      case (RCART0&0xff):
         if(cart_GetAudin() && mikie_SwitchAudInValue()){
            retval=cart_Peek0A();
         }else{
            retval=cart_Peek0();
         }
         eeprom_ProcessEepromCounter(cart_GetCounterValue());
         return retval;
      case (RCART1&0xff):
         if(cart_GetAudin() && mikie_SwitchAudInValue()){
            retval=cart_Peek1A();
         }else{
           retval=cart_Peek1();
         }
         eeprom_ProcessEepromCounter(cart_GetCounterValue());
         return retval;

         // These are no so important so lets ignore them for the moment

      case (LEDS&0xff):
      case (PPORTSTAT&0xff):
      case (PPORTDATA&0xff):
      case (HOWIE&0xff):
         break;

         // Errors on write only register accesses

      case (SPRCTL0&0xff):
      case (SPRCTL1&0xff):
      case (SPRCOLL&0xff):
      case (SPRINIT&0xff):
      case (SUZYBUSEN&0xff):
      case (SPRGO&0xff):
         break;

         // Errors on illegal location accesses

      default:
         break;
   }

   return 0xff;
}
