// license:BSD-3-Clause
// copyright-holders:Karl Stenerud
/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            m68k.inl
// Description:     The 68010: Musashi 4.50 as MAME has it (src/devices/cpu/m68000/m68kcpu.h, m68kcpu.cpp), in C,
//                  for the 68010 alone. The handlers are made by m68kmake.py from m68k_in.lst.
//
//                  Included by the board, which first defines:
//                    u32  M68K_READ8(u32 a), M68K_READ16(u32 a)   a is 24 bits, even for 16
//                    void M68K_WRITE8(u32 a, u32 v), M68K_WRITE16(u32 a, u32 v)
//                    u32  M68K_FETCH16(u32 a)                      opcodes and immediates
//                    M68K_OP(name), M68K_HOT(name)                 how a handler is declared: flash, RAM
//
//                  Not here: bus and address errors, the trace exception (no 68010 program of this board
//                  uses them), the instruction cache and MMU of the later CPUs.
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include <stdint.h>
#include <stdbool.h>

typedef uint8_t  u8;
typedef int8_t   s8;
typedef uint16_t u16;
typedef int16_t  s16;
typedef uint32_t u32;
typedef int32_t  s32;
typedef uint64_t u64;
typedef int64_t  s64;

typedef struct
{
    u32 dar[16];            // D0-D7, A0-A7
    u32 ppc, pc;
    u32 sp[7];              // USP, -, -, -, ISP, -, MSP
    u32 vbr, sfc, dfc;
    u32 ir;
    u32 t1_flag, t0_flag, s_flag, m_flag;
    u32 x_flag, n_flag, not_z_flag, v_flag, c_flag;
    u32 int_mask, int_level, virq_state;
    u32 stopped;
    u32 pref_addr, pref_data;
    u32 instr_mode, run_mode;
    int icount;
    int reset_cycles;
    bool nmi_pending;
} m68k_t;

static m68k_t M68;

#define m_dar           M68.dar
#define m_ppc           M68.ppc
#define m_pc            M68.pc
#define m_sp            M68.sp
#define m_vbr           M68.vbr
#define m_sfc           M68.sfc
#define m_dfc           M68.dfc
#define m_ir            M68.ir
#define m_t1_flag       M68.t1_flag
#define m_t0_flag       M68.t0_flag
#define m_s_flag        M68.s_flag
#define m_m_flag        M68.m_flag
#define m_x_flag        M68.x_flag
#define m_n_flag        M68.n_flag
#define m_not_z_flag    M68.not_z_flag
#define m_v_flag        M68.v_flag
#define m_c_flag        M68.c_flag
#define m_int_mask      M68.int_mask
#define m_int_level     M68.int_level
#define m_stopped       M68.stopped
#define m_pref_addr     M68.pref_addr
#define m_pref_data     M68.pref_data
#define m_instr_mode    M68.instr_mode
#define m_run_mode      M68.run_mode
#define m_icount        M68.icount

// The 68010's (init_cpu_m68010).
#define m_sr_mask           0xa71f
#define m_cyc_bcc_notake_b  (-4)
#define m_cyc_bcc_notake_w  0
#define m_cyc_dbcc_f_noexp  0
#define m_cyc_dbcc_f_exp    6
#define m_cyc_scc_r_true    0
#define m_cyc_movem_w       4
#define m_cyc_movem_l       8
#define m_cyc_shift         2
#define m_cyc_reset         130

#define EXCEPTION_RESET                     0
#define EXCEPTION_BUS_ERROR                 2
#define EXCEPTION_ADDRESS_ERROR             3
#define EXCEPTION_ILLEGAL_INSTRUCTION       4
#define EXCEPTION_ZERO_DIVIDE               5
#define EXCEPTION_CHK                       6
#define EXCEPTION_TRAPV                     7
#define EXCEPTION_PRIVILEGE_VIOLATION       8
#define EXCEPTION_TRACE                     9
#define EXCEPTION_1010                      10
#define EXCEPTION_1111                      11
#define EXCEPTION_FORMAT_ERROR              14
#define EXCEPTION_UNINITIALIZED_INTERRUPT   15
#define EXCEPTION_SPURIOUS_INTERRUPT        24
#define EXCEPTION_INTERRUPT_AUTOVECTOR      24
#define EXCEPTION_TRAP_BASE                 32

#define FUNCTION_CODE_USER_DATA             1
#define FUNCTION_CODE_USER_PROGRAM          2

#define STOP_LEVEL_STOP     1
#define STOP_LEVEL_HALT     2

#define INSTRUCTION_YES     0
#define INSTRUCTION_NO      0x08
#define RUN_MODE_NORMAL     0

#define CPU_TYPE_IS_010_LESS()  1
#define CPU_TYPE_IS_000()       0
#define CPU_TYPE_IS_010()       1

static const u8 m68ki_cyc_exception[256] =      // m68ki_exception_cycle_table[2], the 68010's
{
    40,  4,126,126, 38, 44, 44, 34, 38, 38,  4,  4,  4,  4,  4, 44,
     4,  4,  4,  4,  4,  4,  4,  4, 46, 46, 46, 46, 46, 46, 46, 46,
    38, 38, 38, 38, 38, 38, 38, 38, 38, 38, 38, 38, 38, 38, 38, 38,
     4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4, 4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,
     4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4, 4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,
     4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4, 4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,
     4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4, 4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,
     4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4, 4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,
     4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,4,
};
#define m_cyc_exception     m68ki_cyc_exception

static const u8 m68ki_shift_8_table[65] =
{
    0x00, 0x80, 0xc0, 0xe0, 0xf0, 0xf8, 0xfc, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff
};
static const u16 m68ki_shift_16_table[65] =
{
    0x0000, 0x8000, 0xc000, 0xe000, 0xf000, 0xf800, 0xfc00, 0xfe00, 0xff00,
    0xff80, 0xffc0, 0xffe0, 0xfff0, 0xfff8, 0xfffc, 0xfffe, 0xffff, 0xffff,
    0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff,
    0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff,
    0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff,
    0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff,
    0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff,
    0xffff, 0xffff
};
static const u32 m68ki_shift_32_table[65] =
{
    0x00000000, 0x80000000, 0xc0000000, 0xe0000000, 0xf0000000, 0xf8000000,
    0xfc000000, 0xfe000000, 0xff000000, 0xff800000, 0xffc00000, 0xffe00000,
    0xfff00000, 0xfff80000, 0xfffc0000, 0xfffe0000, 0xffff0000, 0xffff8000,
    0xffffc000, 0xffffe000, 0xfffff000, 0xfffff800, 0xfffffc00, 0xfffffe00,
    0xffffff00, 0xffffff80, 0xffffffc0, 0xffffffe0, 0xfffffff0, 0xfffffff8,
    0xfffffffc, 0xfffffffe, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff,
    0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff,
    0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff,
    0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff,
    0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff,
    0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff
};

// ---------------------------------------------------------------------------
// General macros
// ---------------------------------------------------------------------------
#define MAKE_INT_8(A)       ((s32)(s8)(A))
#define MAKE_INT_16(A)      ((s32)(s16)(A))
#define MAKE_INT_32(A)      ((s32)(A))

#define BIT_0(A)  ((A) & 0x00000001)
#define BIT_1(A)  ((A) & 0x00000002)
#define BIT_2(A)  ((A) & 0x00000004)
#define BIT_3(A)  ((A) & 0x00000008)
#define BIT_4(A)  ((A) & 0x00000010)
#define BIT_5(A)  ((A) & 0x00000020)
#define BIT_6(A)  ((A) & 0x00000040)
#define BIT_7(A)  ((A) & 0x00000080)
#define BIT_8(A)  ((A) & 0x00000100)
#define BIT_9(A)  ((A) & 0x00000200)
#define BIT_A(A)  ((A) & 0x00000400)
#define BIT_B(A)  ((A) & 0x00000800)
#define BIT_C(A)  ((A) & 0x00001000)
#define BIT_D(A)  ((A) & 0x00002000)
#define BIT_E(A)  ((A) & 0x00004000)
#define BIT_F(A)  ((A) & 0x00008000)
#define BIT_1F(A) ((A) & 0x80000000)

#define GET_MSB_8(A)    ((A) & 0x80)
#define GET_MSB_9(A)    ((A) & 0x100)
#define GET_MSB_16(A)   ((A) & 0x8000)
#define GET_MSB_17(A)   ((A) & 0x10000)
#define GET_MSB_32(A)   ((A) & 0x80000000)
#define GET_MSB_33(A)   ((A) & 0x100000000ULL)

#define LOW_NIBBLE(A)   ((A) & 0x0f)
#define HIGH_NIBBLE(A)  ((A) & 0xf0)

#define MASK_OUT_ABOVE_2(A)     ((A) & 3)
#define MASK_OUT_ABOVE_8(A)     ((A) & 0xff)
#define MASK_OUT_ABOVE_16(A)    ((A) & 0xffff)
#define MASK_OUT_BELOW_2(A)     ((A) & ~3)
#define MASK_OUT_BELOW_8(A)     ((A) & ~0xff)
#define MASK_OUT_BELOW_16(A)    ((A) & ~0xffff)
#define MASK_OUT_ABOVE_32(A)    ((u32)(A))
#define MASK_OUT_BELOW_32(A)    ((A) & ~(u64)0xffffffffU)

#define LSL(A, C)       ((A) << (C))
#define LSR(A, C)       ((A) >> (C))
static inline u32 LSR_32(u32 A, u32 C) { return C < 32 ? A >> C : 0; }
static inline u32 LSL_32(u32 A, u32 C) { return C < 32 ? A << C : 0; }
#define LSL_32_64(A, C) ((u64)(A) << (C))
#define LSR_32_64(A, C) ((u64)(A) >> (C))
#define ROL_33_64(A, C) (LSL_32_64(A, C) | LSR_32_64(A, 33 - (C)))
#define ROR_33_64(A, C) (LSR_32_64(A, C) | LSL_32_64(A, 33 - (C)))

#define ROL_8(A, C)     MASK_OUT_ABOVE_8(LSL(A, C) | LSR(A, 8-(C)))
#define ROL_9(A, C)     (LSL(A, C) | LSR(A, 9-(C)))
#define ROL_16(A, C)    MASK_OUT_ABOVE_16(LSL(A, C) | LSR(A, 16-(C)))
#define ROL_17(A, C)    (LSL(A, C) | LSR(A, 17-(C)))
#define ROL_32(A, C)    MASK_OUT_ABOVE_32(LSL_32(A, C) | LSR_32(A, 32-(C)))
#define ROR_8(A, C)     MASK_OUT_ABOVE_8(LSR(A, C) | LSL(A, 8-(C)))
#define ROR_9(A, C)     (LSR(A, C) | LSL(A, 9-(C)))
#define ROR_16(A, C)    MASK_OUT_ABOVE_16(LSR(A, C) | LSL(A, 16-(C)))
#define ROR_17(A, C)    (LSR(A, C) | LSL(A, 17-(C)))
#define ROR_32(A, C)    MASK_OUT_ABOVE_32(LSR_32(A, C) | LSL_32(A, 32-(C)))

// ---------------------------------------------------------------------------
// Registers
// ---------------------------------------------------------------------------
#define REG_DA()        m_dar
#define REG_D()         m_dar
#define REG_A()         (m_dar + 8)
#define REG_SP_BASE()   m_sp
#define REG_USP()       m_sp[0]
#define REG_ISP()       m_sp[4]
#define REG_MSP()       m_sp[6]
#define REG_SP()        m_dar[15]

#define m68ki_trace_t1()            ((void)0)
#define m68ki_trace_t0()            ((void)0)
#define m68ki_clear_trace()         ((void)0)
#define m68ki_exception_if_trace()  ((void)0)
#define m68ki_check_address_error(a, m, f)  ((void)0)

#define DX()    (m_dar[(m_ir >> 9) & 7])
#define DY()    (m_dar[m_ir & 7])
#define AX()    (m_dar[8 + ((m_ir >> 9) & 7)])
#define AY()    (m_dar[8 + (m_ir & 7)])

// ---------------------------------------------------------------------------
// Flags
// ---------------------------------------------------------------------------
#define CFLAG_8(A)      (A)
#define CFLAG_16(A)     ((A)>>8)
#define CFLAG_ADD_32(S, D, R) ((((S) & (D)) | (~(R) & ((S) | (D))))>>23)
#define CFLAG_SUB_32(S, D, R) ((((S) & (R)) | (~(D) & ((S) | (R))))>>23)
#define VFLAG_ADD_8(S, D, R)  (((S)^(R)) & ((D)^(R)))
#define VFLAG_ADD_16(S, D, R) ((((S)^(R)) & ((D)^(R)))>>8)
#define VFLAG_ADD_32(S, D, R) ((((S)^(R)) & ((D)^(R)))>>24)
#define VFLAG_SUB_8(S, D, R)  (((S)^(D)) & ((R)^(D)))
#define VFLAG_SUB_16(S, D, R) ((((S)^(D)) & ((R)^(D)))>>8)
#define VFLAG_SUB_32(S, D, R) ((((S)^(D)) & ((R)^(D)))>>24)
#define NFLAG_8(A)      (A)
#define NFLAG_16(A)     ((A)>>8)
#define NFLAG_32(A)     ((A)>>24)
#define NFLAG_64(A)     ((u32)((A)>>56))
#define ZFLAG_8(A)      MASK_OUT_ABOVE_8(A)
#define ZFLAG_16(A)     MASK_OUT_ABOVE_16(A)
#define ZFLAG_32(A)     MASK_OUT_ABOVE_32(A)

#define NFLAG_SET       0x80
#define NFLAG_CLEAR     0
#define CFLAG_SET       0x100
#define CFLAG_CLEAR     0
#define XFLAG_SET       0x100
#define XFLAG_CLEAR     0
#define VFLAG_SET       0x80
#define VFLAG_CLEAR     0
#define ZFLAG_SET       0
#define ZFLAG_CLEAR     0xffffffff
#define SFLAG_SET       4
#define SFLAG_CLEAR     0
#define MFLAG_SET       2
#define MFLAG_CLEAR     0

#define XFLAG_1()   ((m_x_flag>>8)&1)
#define NFLAG_1()   ((m_n_flag>>7)&1)
#define VFLAG_1()   ((m_v_flag>>7)&1)
#define ZFLAG_1()   (!m_not_z_flag)
#define CFLAG_1()   ((m_c_flag>>8)&1)

#define COND_CS()   (m_c_flag&0x100)
#define COND_CC()   (!COND_CS())
#define COND_VS()   (m_v_flag&0x80)
#define COND_VC()   (!COND_VS())
#define COND_NE()   (m_not_z_flag)
#define COND_EQ()   (!COND_NE())
#define COND_MI()   (m_n_flag&0x80)
#define COND_PL()   (!COND_MI())
#define COND_LT()   ((m_n_flag^m_v_flag)&0x80)
#define COND_GE()   (!COND_LT())
#define COND_HI()   (COND_CC() && COND_NE())
#define COND_LS()   (COND_CS() || COND_EQ())
#define COND_GT()   (COND_GE() && COND_NE())
#define COND_LE()   (COND_LT() || COND_EQ())
#define COND_NOT_CS()   COND_CC()
#define COND_NOT_CC()   COND_CS()
#define COND_NOT_VS()   COND_VC()
#define COND_NOT_VC()   COND_VS()
#define COND_NOT_NE()   COND_EQ()
#define COND_NOT_EQ()   COND_NE()
#define COND_NOT_MI()   COND_PL()
#define COND_NOT_PL()   COND_MI()
#define COND_NOT_LT()   COND_GE()
#define COND_NOT_GE()   COND_LT()
#define COND_NOT_HI()   COND_LS()
#define COND_NOT_LS()   COND_HI()
#define COND_NOT_GT()   COND_LE()
#define COND_NOT_LE()   COND_GT()
#define COND_XS()   (m_x_flag&0x100)
#define COND_XC()   (!COND_XS())

static inline u32 m68ki_get_ccr(void)
{
    return (COND_XS() >> 4) | (COND_MI() >> 4) | (COND_EQ() << 2) | (COND_VS() >> 6) | (COND_CS() >> 8);
}
static inline u32 m68ki_get_sr(void)
{
    return m_t1_flag | m_t0_flag | (m_s_flag << 11) | (m_m_flag << 11) | m_int_mask | m68ki_get_ccr();
}

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
static inline u32 m68ki_read_8(u32 a)   { return M68K_READ8(a & 0xffffff); }
static inline u32 m68ki_read_16(u32 a)  { return M68K_READ16(a & 0xffffff); }
static inline u32 m68ki_read_32(u32 a)  { return (M68K_READ16(a & 0xffffff) << 16) | M68K_READ16((a + 2) & 0xffffff); }
static inline void m68ki_write_8(u32 a, u32 v)  { M68K_WRITE8(a & 0xffffff, v & 0xff); }
static inline void m68ki_write_16(u32 a, u32 v) { M68K_WRITE16(a & 0xffffff, v & 0xffff); }
static inline void m68ki_write_32(u32 a, u32 v) { M68K_WRITE16(a & 0xffffff, v >> 16); M68K_WRITE16((a + 2) & 0xffffff, v & 0xffff); }
static inline void m68ki_write_32_pd(u32 a, u32 v) { M68K_WRITE16((a + 2) & 0xffffff, v >> 16); M68K_WRITE16(a & 0xffffff, v & 0xffff); }
#define m68ki_read_8_fc(a, fc)          m68ki_read_8(a)
#define m68ki_read_16_fc(a, fc)         m68ki_read_16(a)
#define m68ki_read_32_fc(a, fc)         m68ki_read_32(a)
#define m68ki_write_8_fc(a, fc, v)      m68ki_write_8(a, v)
#define m68ki_write_16_fc(a, fc, v)     m68ki_write_16(a, v)
#define m68ki_write_32_fc(a, fc, v)     m68ki_write_32(a, v)
#define m68ki_read_data_32(a)           m68ki_read_32(a)

static inline u32 m68ki_readimm16(u32 a) { return M68K_FETCH16(a & 0xffffff); }

static inline u32 m68ki_read_pcrel_8(u32 address)
{
    return (m68ki_readimm16(address & ~1) >> (8 * (1 - (address & 1)))) & 0xff;
}
static inline u32 m68ki_read_pcrel_16(u32 address)
{
    if (address & 1)
        return ((m68ki_readimm16(address - 1) << 8) | (m68ki_readimm16(address + 1) >> 8)) & 0xffff;
    return m68ki_readimm16(address);
}
static inline u32 m68ki_read_pcrel_32(u32 address)
{
    if (address & 1)
        return (m68ki_readimm16(address - 1) << 24) | (m68ki_readimm16(address + 1) << 8) | (m68ki_readimm16(address + 3) >> 8);
    return (m68ki_readimm16(address) << 16) | m68ki_readimm16(address + 2);
}

// The prefetch, as MAME has it: which words are read, and when, is what the slapstic sees.
static inline u32 m68ki_read_imm_16(void)
{
    u32 result;
    if (m_pc != m_pref_addr)
    {
        m_pref_data = m68ki_readimm16(m_pc);
        m_pref_addr = m_pc;
    }
    result = MASK_OUT_ABOVE_16(m_pref_data);
    m_pc += 2;
    m_pref_data = m68ki_readimm16(m_pc);
    m_pref_addr = m_pc;
    return result;
}
static inline u32 m68ki_read_imm_32(void)
{
    u32 temp_val;
    if (m_pc != m_pref_addr)
    {
        m_pref_addr = m_pc;
        m_pref_data = m68ki_readimm16(m_pref_addr);
    }
    temp_val = MASK_OUT_ABOVE_16(m_pref_data);
    m_pc += 2;
    m_pref_addr = m_pc;
    m_pref_data = m68ki_readimm16(m_pref_addr);
    temp_val = MASK_OUT_ABOVE_32((temp_val << 16) | MASK_OUT_ABOVE_16(m_pref_data));
    m_pc += 2;
    m_pref_data = m68ki_readimm16(m_pc);
    m_pref_addr = m_pc;
    return temp_val;
}
#define m68ki_read_imm_8()  MASK_OUT_ABOVE_8(m68ki_read_imm_16())

static inline u32 m68ki_get_ea_ix(u32 An)
{
    u32 extension = m68ki_read_imm_16();
    u32 Xn = REG_DA()[extension >> 12];
    if (!BIT_B(extension))
        Xn = MAKE_INT_16(Xn);
    return An + Xn + MAKE_INT_8(extension);
}
static inline u32 m68ki_get_ea_pcdi(void)
{
    u32 old_pc = m_pc;
    return old_pc + MAKE_INT_16(m68ki_read_imm_16());
}
#define m68ki_get_ea_pcix() m68ki_get_ea_ix(m_pc)

// Effective addresses
#define EA_AY_AI_8()    AY()
#define EA_AY_AI_16()   EA_AY_AI_8()
#define EA_AY_AI_32()   EA_AY_AI_8()
#define EA_AY_PI_8()    (AY()++)
#define EA_AY_PI_16()   ((AY()+=2)-2)
#define EA_AY_PI_32()   ((AY()+=4)-4)
#define EA_AY_PD_8()    (--AY())
#define EA_AY_PD_16()   (AY()-=2)
#define EA_AY_PD_32()   (AY()-=4)
#define EA_AY_DI_8()    (AY()+MAKE_INT_16(m68ki_read_imm_16()))
#define EA_AY_DI_16()   EA_AY_DI_8()
#define EA_AY_DI_32()   EA_AY_DI_8()
#define EA_AY_IX_8()    m68ki_get_ea_ix(AY())
#define EA_AY_IX_16()   EA_AY_IX_8()
#define EA_AY_IX_32()   EA_AY_IX_8()
#define EA_AX_AI_8()    AX()
#define EA_AX_AI_16()   EA_AX_AI_8()
#define EA_AX_AI_32()   EA_AX_AI_8()
#define EA_AX_PI_8()    (AX()++)
#define EA_AX_PI_16()   ((AX()+=2)-2)
#define EA_AX_PI_32()   ((AX()+=4)-4)
#define EA_AX_PD_8()    (--AX())
#define EA_AX_PD_16()   (AX()-=2)
#define EA_AX_PD_32()   (AX()-=4)
#define EA_AX_DI_8()    (AX()+MAKE_INT_16(m68ki_read_imm_16()))
#define EA_AX_DI_16()   EA_AX_DI_8()
#define EA_AX_DI_32()   EA_AX_DI_8()
#define EA_AX_IX_8()    m68ki_get_ea_ix(AX())
#define EA_AX_IX_16()   EA_AX_IX_8()
#define EA_AX_IX_32()   EA_AX_IX_8()
#define EA_A7_PI_8()    ((REG_A()[7]+=2)-2)
#define EA_A7_PD_8()    (REG_A()[7]-=2)
#define EA_AW_8()       ((u32)MAKE_INT_16(m68ki_read_imm_16()))
#define EA_AW_16()      EA_AW_8()
#define EA_AW_32()      EA_AW_8()
#define EA_AL_8()       m68ki_read_imm_32()
#define EA_AL_16()      EA_AL_8()
#define EA_AL_32()      EA_AL_8()
#define EA_PCDI_8()     m68ki_get_ea_pcdi()
#define EA_PCDI_16()    EA_PCDI_8()
#define EA_PCDI_32()    EA_PCDI_8()
#define EA_PCIX_8()     m68ki_get_ea_pcix()
#define EA_PCIX_16()    EA_PCIX_8()
#define EA_PCIX_32()    EA_PCIX_8()

#define OPER_I_8()      m68ki_read_imm_8()
#define OPER_I_16()     m68ki_read_imm_16()
#define OPER_I_32()     m68ki_read_imm_32()

#define OPER_DEF(n, sz, rd) static inline u32 OPER_##n##_##sz(void) { u32 ea = EA_##n##_##sz(); return rd(ea); }
OPER_DEF(AY_AI, 8, m68ki_read_8)  OPER_DEF(AY_AI, 16, m68ki_read_16)  OPER_DEF(AY_AI, 32, m68ki_read_32)
OPER_DEF(AY_PI, 8, m68ki_read_8)  OPER_DEF(AY_PI, 16, m68ki_read_16)  OPER_DEF(AY_PI, 32, m68ki_read_32)
OPER_DEF(AY_PD, 8, m68ki_read_8)  OPER_DEF(AY_PD, 16, m68ki_read_16)  OPER_DEF(AY_PD, 32, m68ki_read_32)
OPER_DEF(AY_DI, 8, m68ki_read_8)  OPER_DEF(AY_DI, 16, m68ki_read_16)  OPER_DEF(AY_DI, 32, m68ki_read_32)
OPER_DEF(AY_IX, 8, m68ki_read_8)  OPER_DEF(AY_IX, 16, m68ki_read_16)  OPER_DEF(AY_IX, 32, m68ki_read_32)
OPER_DEF(AX_AI, 8, m68ki_read_8)  OPER_DEF(AX_AI, 16, m68ki_read_16)  OPER_DEF(AX_AI, 32, m68ki_read_32)
OPER_DEF(AX_PI, 8, m68ki_read_8)  OPER_DEF(AX_PI, 16, m68ki_read_16)  OPER_DEF(AX_PI, 32, m68ki_read_32)
OPER_DEF(AX_PD, 8, m68ki_read_8)  OPER_DEF(AX_PD, 16, m68ki_read_16)  OPER_DEF(AX_PD, 32, m68ki_read_32)
OPER_DEF(AX_DI, 8, m68ki_read_8)  OPER_DEF(AX_DI, 16, m68ki_read_16)  OPER_DEF(AX_DI, 32, m68ki_read_32)
OPER_DEF(AX_IX, 8, m68ki_read_8)  OPER_DEF(AX_IX, 16, m68ki_read_16)  OPER_DEF(AX_IX, 32, m68ki_read_32)
OPER_DEF(A7_PI, 8, m68ki_read_8)  OPER_DEF(A7_PD, 8, m68ki_read_8)
OPER_DEF(AW, 8, m68ki_read_8)     OPER_DEF(AW, 16, m68ki_read_16)     OPER_DEF(AW, 32, m68ki_read_32)
OPER_DEF(AL, 8, m68ki_read_8)     OPER_DEF(AL, 16, m68ki_read_16)     OPER_DEF(AL, 32, m68ki_read_32)
OPER_DEF(PCDI, 8, m68ki_read_pcrel_8) OPER_DEF(PCDI, 16, m68ki_read_pcrel_16) OPER_DEF(PCDI, 32, m68ki_read_pcrel_32)
OPER_DEF(PCIX, 8, m68ki_read_pcrel_8) OPER_DEF(PCIX, 16, m68ki_read_pcrel_16) OPER_DEF(PCIX, 32, m68ki_read_pcrel_32)

// ---------------------------------------------------------------------------
// Stack, flow, status register
// ---------------------------------------------------------------------------
static inline void m68ki_push_16(u32 value) { REG_SP() = MASK_OUT_ABOVE_32(REG_SP() - 2); m68ki_write_16(REG_SP(), value); }
static inline void m68ki_push_32(u32 value) { REG_SP() = MASK_OUT_ABOVE_32(REG_SP() - 4); m68ki_write_32(REG_SP(), value); }
static inline u32 m68ki_pull_16(void) { REG_SP() = MASK_OUT_ABOVE_32(REG_SP() + 2); return m68ki_read_16(REG_SP()-2); }
static inline u32 m68ki_pull_32(void) { REG_SP() = MASK_OUT_ABOVE_32(REG_SP() + 4); return m68ki_read_32(REG_SP()-4); }
#define m68ki_fake_push_16()    (REG_SP() = MASK_OUT_ABOVE_32(REG_SP() - 2))
#define m68ki_fake_push_32()    (REG_SP() = MASK_OUT_ABOVE_32(REG_SP() - 4))
#define m68ki_fake_pull_16()    (REG_SP() = MASK_OUT_ABOVE_32(REG_SP() + 2))
#define m68ki_fake_pull_32()    (REG_SP() = MASK_OUT_ABOVE_32(REG_SP() + 4))

#define m68ki_jump(new_pc)      (m_pc = (new_pc))
static inline void m68ki_jump_vector(u32 vector) { m_pc = (vector<<2) + m_vbr; m_pc = m68ki_read_data_32(m_pc); }
#define m68ki_branch_8(o)       (m_pc += MAKE_INT_8(o))
#define m68ki_branch_16(o)      (m_pc += MAKE_INT_16(o))
#define m68ki_branch_32(o)      (m_pc += (o))

static inline void m68ki_set_s_flag(u32 value)
{
    REG_SP_BASE()[m_s_flag | ((m_s_flag>>1) & m_m_flag)] = REG_SP();
    m_s_flag = value;
    REG_SP() = REG_SP_BASE()[m_s_flag | ((m_s_flag>>1) & m_m_flag)];
}
static inline void m68ki_set_sm_flag(u32 value)
{
    REG_SP_BASE()[m_s_flag | ((m_s_flag >> 1) & m_m_flag)] = REG_SP();
    m_s_flag = value & SFLAG_SET;
    m_m_flag = value & MFLAG_SET;
    REG_SP() = REG_SP_BASE()[m_s_flag | ((m_s_flag>>1) & m_m_flag)];
}
static inline void m68ki_set_ccr(u32 value)
{
    m_x_flag = BIT_4(value) << 4;
    m_n_flag = BIT_3(value) << 4;
    m_not_z_flag = !BIT_2(value);
    m_v_flag = BIT_1(value) << 6;
    m_c_flag = BIT_0(value) << 8;
}
static inline void m68ki_set_sr_noint(u32 value)
{
    value &= m_sr_mask;
    m_t1_flag = BIT_F(value);
    m_t0_flag = BIT_E(value);
    m_int_mask = value & 0x0700;
    m68ki_set_ccr(value);
    m68ki_set_sm_flag((value >> 11) & 6);
}

static void m68ki_exception_interrupt(u32 int_level);
static const uint8_t m68k_cycles[0x10000];             // m68kops.inl's, wanted by the exceptions.
static inline void m68ki_check_interrupts(void)
{
    if (M68.nmi_pending)
    {
        M68.nmi_pending = false;
        m68ki_exception_interrupt(7);
    }
    else if (m_int_level > m_int_mask)
        m68ki_exception_interrupt(m_int_level >> 8);
}
static inline void m68ki_set_sr(u32 value)
{
    m68ki_set_sr_noint(value);
    m68ki_check_interrupts();
}

// ---------------------------------------------------------------------------
// Exceptions
// ---------------------------------------------------------------------------
static inline u32 m68ki_init_exception(u32 vector)
{
    u32 sr = m68ki_get_sr();
    m_t1_flag = m_t0_flag = 0;
    m68ki_set_s_flag(SFLAG_SET);
    return sr;
}
static inline void m68ki_stack_frame_0000(u32 pc, u32 sr, u32 vector)
{
    m68ki_push_16(vector<<2);
    m68ki_push_32(pc);
    m68ki_push_16(sr);
}
static void m68ki_exception_trap(u32 vector)
{
    u32 sr = m68ki_init_exception(vector);
    m68ki_stack_frame_0000(m_pc, sr, vector);
    m68ki_jump_vector(vector);
    m_icount -= m_cyc_exception[vector];
}
static void m68ki_exception_trapN(u32 vector)
{
    u32 sr = m68ki_init_exception(vector);
    m68ki_stack_frame_0000(m_pc, sr, vector);
    m68ki_jump_vector(vector);
    m_icount -= m_cyc_exception[vector];
}
static void m68ki_exception_ppc(u32 vector)        // Those that stack the instruction's address and undo its cycles
{
    u32 sr = m68ki_init_exception(vector);
    m68ki_stack_frame_0000(m_ppc, sr, vector);
    m68ki_jump_vector(vector);
    m_icount -= m_cyc_exception[vector] - m68k_cycles[m_ir];
}
#define m68ki_exception_privilege_violation()   m68ki_exception_ppc(EXCEPTION_PRIVILEGE_VIOLATION)
#define m68ki_exception_1010()                  m68ki_exception_ppc(EXCEPTION_1010)
#define m68ki_exception_1111()                  m68ki_exception_ppc(EXCEPTION_1111)
#define m68ki_exception_illegal()               m68ki_exception_ppc(EXCEPTION_ILLEGAL_INSTRUCTION)
static void m68ki_exception_format_error(void)
{
    u32 sr = m68ki_init_exception(EXCEPTION_FORMAT_ERROR);
    m68ki_stack_frame_0000(m_pc, sr, EXCEPTION_FORMAT_ERROR);
    m68ki_jump_vector(EXCEPTION_FORMAT_ERROR);
    m_icount -= m_cyc_exception[EXCEPTION_FORMAT_ERROR] - m68k_cycles[m_ir];
}

static void m68ki_exception_interrupt(u32 int_level)
{
    m_stopped &= ~STOP_LEVEL_STOP;
    if (m_stopped)
        return;
    u32 vector = EXCEPTION_INTERRUPT_AUTOVECTOR + int_level;    // The board's are all autovectors.
    u32 sr = m68ki_init_exception(vector);
    m_int_mask = int_level << 8;
    u32 new_pc = m68ki_read_data_32((vector<<2) + m_vbr);
    if (new_pc == 0)
        new_pc = m68ki_read_data_32((EXCEPTION_UNINITIALIZED_INTERRUPT<<2) + m_vbr);
    m68ki_stack_frame_0000(m_pc, sr, vector);
    m68ki_jump(new_pc);
    m_icount -= m_cyc_exception[vector];
}

#include "m68kops.inl"

// ---------------------------------------------------------------------------
// The API
// ---------------------------------------------------------------------------
static void m68k_set_irq(int level, bool on)            // One input of a mixer of levels 1-7.
{
    u32 old_level = m_int_level;
    if (on)
        M68.virq_state |= 1 << level;
    else
        M68.virq_state &= ~(1 << level);
    u32 blevel;
    for (blevel = 7; blevel > 0; blevel--)
        if (M68.virq_state & (1 << blevel))
            break;
    m_int_level = blevel << 8;
    if (old_level != 0x0700 && m_int_level == 0x0700)
        M68.nmi_pending = true;
}

static void m68k_reset(void)
{
    m_stopped = 0;
    m_t1_flag = m_t0_flag = 0;
    m_int_mask = 0x0700;
    m_vbr = 0;
    m68ki_set_sm_flag(SFLAG_SET | MFLAG_CLEAR);
    m_pref_addr = 0x1000;
    m68ki_jump(0);
    m_run_mode = RUN_MODE_NORMAL;
    M68.reset_cycles = m_cyc_exception[EXCEPTION_RESET];
}

// Runs for about this many cycles; returns how many over (negative: none left).
static int M68K_HOT(m68k_run)(int cycles)
{
    m_icount += cycles;
    if (M68.reset_cycles)
    {
        REG_SP() = m68ki_read_imm_32();
        m_pc = m68ki_read_imm_32();
        m_icount -= M68.reset_cycles;
        M68.reset_cycles = 0;
        if (m_icount <= 0)
            return m_icount;
    }
    m68ki_check_interrupts();
    if (m_stopped)
    {
        if (m_icount > 0)
            m_icount = 0;
        return m_icount;
    }
    while (m_icount > 0)
    {
        m_ppc = m_pc;
        m_ir = m68ki_read_imm_16();
#ifdef M68K_PROFILE
        M68K_PROFILE(m68k_state[m_ir]);
#endif
        m68k_handler[m68k_state[m_ir]]();
        m_icount -= m68k_cycles[m_ir];
    }
    m_ppc = m_pc;
    return m_icount;
}
