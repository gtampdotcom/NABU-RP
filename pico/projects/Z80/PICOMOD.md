# picoZ80 Modifications to Zeta Z80 Library

This document tracks all modifications made to the Zeta Z80 emulator library
for the picoZ80 project.  Refer to this when merging with upstream versions.

## 1. Z80_WITH_RESET_SIGNAL — Must Stay ENABLED

**Status**: ENABLED (FORCE YES in CMakeLists.txt). DO NOT DISABLE.

**Reason**: Sharp MZ machines (MZ-80B through MZ-2500) use /RESET to switch
out IPL ROM during boot.  z80_run MUST detect /RESET and exit so the
Z80CPU_cpu loop can handle the IPL→normal transition.  Disabling this
(tested 14 Jun 2026) caused MZ2500 IPL reset to hang → watchdog timeout.

**Cost**: ~5 cycles per instruction (volatile read of PIO2 IRQ register +
compare + branch in z80_run's main loop).  The loop uses the split form:
```c
DATA[0] = FETCH_OPCODE(PC);
if (self->reset_signal != Z_NULL && (*self->reset_signal & self->reset_signal_mask))
    break;
self->cycles += insn_table[DATA[0]](self);
```

**Configuration**: `reset_signal` points to `&pio2_hw->irq`, mask `(1u << 3)`.
PIO2 SM3 (z80_reset) sets IRQ3 when /RESET goes LOW.

**Files affected**:
- `CMakeLists.txt`: `set(Z80_WITH_RESET_SIGNAL YES CACHE BOOL ... FORCE)`
- `src/model/CMakeLists.txt`: `Z80_WITH_RESET_SIGNAL` in _MODEL_DEFINES
- `src/Z80CPU.c`: reset_signal/reset_signal_mask init in Z80CPU_cpu_init

## 2. Z80_INLINE_INT Macro (13 Jun 2026)

**Change**: `z80_int()` function calls in Z80CPU.c replaced with inline
`Z80_INLINE_INT()` macro that directly accesses Z80 struct fields.

**Reason**: `z80_int()` is a tiny function (3 struct accesses + conditional)
but the function call overhead through libZ80.a (indirect branch + prologue/
epilogue) costs ~10-15 cycles.  Inlining saves these cycles on every
fetchByte and fetchOpcode call.

**The macro** (defined in Z80CPU.h):
```c
#define Z80_INLINE_INT(z80, state) do { \
    if (!((z80)->int_line = (state))) \
        (z80)->request &= ~(zuint8)Z80_REQUEST_INT; \
    else if ((z80)->iff1) \
        (z80)->request |= (zuint8)Z80_REQUEST_INT; \
} while (0)
```

**Files affected**:
- `src/include/Z80CPU.h`: macro definition
- `src/Z80CPU.c`: z80_int() calls replaced with Z80_INLINE_INT()

## 3. Direct Callback Calls (14 Jun 2026)

**Change**: The six hot-path callback macros in Z80.c (FETCH_OPCODE, FETCH,
READ, WRITE, IN, OUT) changed from indirect function pointer dispatch
(`self->func_ptr(CONTEXT, ...)`) to direct extern calls
(`Z80CPU_functionName(CONTEXT, ...)`).

**Reason**: On ARM Cortex-M33, indirect function pointer calls cost ~5 cycles
(load pointer from struct + indirect branch with possible prediction miss).
Direct calls cost ~2 cycles (direct `bl` with known target).  With 2-3
callbacks per instruction, this saves 6-9 cycles per instruction.

**Impact**: The function pointer fields in the Z80 struct (`fetch_opcode`,
`fetch`, `read`, `write`, `in`, `out`) are still set at init but are no
longer called from the hot path.  They remain available for external tools
or for conditional dispatch if needed.

**Files affected**:
- `Z80/sources/Z80.c` lines 301-306: macros replaced with extern declarations
  + direct calls

## 4. Local Cycle Counter in z80_run (15 Jun 2026)

**Change**: The main execution loop in z80_run uses local variables `_cycles`
and `_limit` instead of `self->cycles` and `self->cycle_limit` directly.

**Reason**: The compiler must reload `self->cycles` from memory after every
callback call (the callee could modify it through the context pointer).
Using a local variable lets the compiler keep the counter in a register.
Saves ~3 cycles per instruction (register add vs memory load+add+store).

**Implementation**:
```c
zusize _cycles = self->cycles;
zusize _limit  = self->cycle_limit;
while (_cycles < _limit) {
    ...
    _cycles += insn_table[DATA[0] = FETCH_OPCODE(PC)](self);
    self->cycles = _cycles;        // write back for callbacks to see
    _limit = self->cycle_limit;    // re-read: z80_break may have zeroed it
}
self->cycles = _cycles;
```

**Files affected**:
- `Z80/sources/Z80.c`: z80_run main execution loop
