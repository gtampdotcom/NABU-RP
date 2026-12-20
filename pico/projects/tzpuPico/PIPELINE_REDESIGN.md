# pico6502 Bus Pipeline — PIO-Native Redesign

Status: DESIGN (2026-09-14). Prereq reading: memory notes 14o..14w; serialized shipping state = commit 856e812.

## 1. Problem statement

Serialized bus discipline is correct but costs ~2 host cycles per operation → 310k vs the real 6502's
631k fetches/s (Elite measurement), and 2x interrupt-service jitter (the split-line shimmer). Release
bar (user): Z80-class near-full-speed physical operation — only the occasional op may lose a cycle to
the latch → emulate → next-cycle race.

Seven C-side fast-path variants all corrupted (JAM-derails) under real execution while passing
memtest/busverify. Conclusion: C code cannot make the phase decision — by the time C acts, the phase
has moved. The decision must be made INSIDE the PIO, in the same cycle it is acted on.

## 2. Established facts (hardware-measured)

- Transparent latch (capture-loop, push at fall) is correct: 0/16384 memtest across all variants.
- Immediate address issue is safe EXCEPT when it lands in the tail of PHI2-low: setup collapses to
  ~234ns which fails ONLY on multi-line address transitions (carry boundaries $xx5F/$xx60/$xxE0).
- The failing element in every C variant: the pairing/timing between address emergence and the
  latch's chosen sample fall, decided in C, goes wrong under real interleaved execution.
- busstate proves failures are corruption, not SM deadlock (all SMs park cleanly).
- memtest/busverify CANNOT reproduce the failure (uniform pattern, dbgsh pacing); only real
  execution triggers it. A dedicated harness is mandatory (see §5 Phase 0).

## 3. Design principles

P1. PIO makes every timing decision; C only supplies address/data and consumes results.
P2. The latch's sample fall must be DERIVED FROM the address SM's actual drive moment, never
    independently inferred — pairing by construction (the one-early bug class dies).
P3. Writes remain exactly as shipped (1-strobe, R/W-slaved data SM) — proven.
P4. Correctness gates first (harness, memtest, busverify, boot), speed measured last.

## 4. Architecture

### 4.1 Address SM v2 (replaces m6502_addr)

FIFO word repurposed: high 16 = address, low 16 = flags (dirs were constant 0xFFFF — pindirs set
once at init via pio_sm_set_consecutive_pindirs).

    .program m6502_addr2
    public start:
        irq set 0
        wait 0 irq 0            ; C releases; word already in FIFO
        out y, 16               ; flags: bit0 = read (strobe the latch); 0 for writes
        jmp pin, drive_now      ; PHASE DECISION IN-SM (see jmp_pin mapping per stage below)
        wait 1 gpio CLK2_IN     ; fresh-fall discipline (the proven slow path)
        wait 0 gpio CLK2_IN
        mov osr, osr [15]       ; tADS hold (nop with delay; osr untouched)
    public drive_now:
        out pins, 16            ; drive the address
        jmp !y, park            ; write: no latch strobe
        irq set 4               ; ADDRESS-VALID strobe -> releases the latch (P2)
    park:
        ; wrap -> irq set 0, park

Stage v2a (no extra pin needed): jmp_pin = CLK2_IN.
  - Released while PHI2 HIGH  -> drive_now. Latch (below) samples the fall after the next rise:
    setup >= remaining-high + low = always safe. Op cost ~1.2-1.5 cycles.
  - Released while PHI2 LOW   -> fresh-fall (serialized, 2 cycles). Safe, conservative.
  Expected mix >50% high-releases -> ~1.5-1.7 cycles average. Correctness identical to shipped.

Stage v2b — THE POLLING LADDER (no spare GPIO exists on this board - confirmed 2026-09-14; the
window-GPIO idea is dead, and its replacement is better). The address SM becomes a FREE-RUNNING,
grid-locked engine that polls its own FIFO for work at successive safe points within each PHI2 low,
using the only branchable status besides pins: OSR-empty (`jmp !osre`, with autopull ON so the OSR
loads the moment C pushes a word):

    .program m6502_addr3          ; free-running address engine (replaces the parked/irq model)
    .wrap_target
        wait 1 gpio CLK2_IN
        wait 0 gpio CLK2_IN       ; THE FALL - rung 0, the maximal-setup drive point
        jmp !osre, drive          ; work queued -> drive at the fall
        jmp !osre, drive [7]      ; rung 1 (~fall+Xns) - late-arriving work, still early in the low
        jmp !osre, drive [7]      ; rung 2 ... a LADDER of polls down the SAFE portion of the low;
        jmp !osre, drive [7]      ;   work arriving in the unsafe tail simply misses the last rung
        jmp !osre, drive [7]      ;   and is picked up at the NEXT fall (rung 0) - safe by structure
        jmp !osre, drive [7]
        jmp !osre, drive [7]
        jmp wrapend               ; tail reached: idle to the next fall
    drive:
        out y, 16                 ; flags (bit0 = read -> strobe latch; writes = 0)
        out pins, 16              ; drive the address
        jmp !y, wrapend
        irq set 4                 ; ADDRESS-VALID -> releases the latch (P2 pairing)
    wrapend:
    .wrap

Properties:
- Work arriving anywhere in the safe zone is driven within one rung (~25ns granularity) and the
  latch (unchanged, `wait 1 irq 4` slaved) samples the IMMINENT fall = the true 1-cycle op.
- Work arriving in the tail or during the high is driven at the next fall = the serialized-safe op.
- The window is ENCODED IN THE LADDER (rung count x delays): no pin, no cross-SM signal, no C
  timing, and even the irq0 release handshake disappears - C just pushes the FIFO word.
- Host calibration: rung delays are SM-cycle-based; patch the instruction delay fields in the
  program array at LOAD time (pio_add_program copies from RAM) from f_sys and the measured host
  clock, so the ladder spans exactly (lowNs - ~120ns margin) on any host/sysclk combination. A
  ladder tuned for the fastest host is automatically safe (merely sub-optimal) on slower ones.
- Writes flow through the same engine (flags=0): their address emerges at a rung at or before the
  write cycle-stream's own F1 - earlier is safe; implementation must verify the ordering bound.
- Instruction budget pio_0: addr3 ~15 + data 7 + latch2 ~8 = ~30/32. Tight but fits.

### 4.2 Latch v2 (replaces m6502_latch fast/slow duality)

ONE path, slaved to the address strobe (wait irq auto-clears the flag):

    .program m6502_latch2
    public start:
        irq set 2
        wait 0 irq 2            ; armed by C (per read)
        wait 1 irq 4            ; block until the address SM HAS DRIVEN (either path) - P2
        wait 0 gpio CLK2_IN     ; belt: if somehow in a high, defer to its fall (older addr = safe)
        wait 1 gpio CLK2_IN     ; the rise beginning the sample high
    loop:
        mov isr, pins           ; transparent-latch capture (in_base = data pins)
        jmp pin, loop           ; jmp_pin = CLK2_IN
        push block

Pairing is now structural: the sampled fall is always "first full high after THIS op's address" —
both addr paths converge to the same contract. The fast/slow exec-jmp entries, the C-side phase
checks, systick, spin loops: ALL deleted.

irq4 hygiene: only reads strobe it (flags bit0); wait-irq consumes it; writes never set it.
Ordering: C arms latch (CLEAR 2) BEFORE releasing addr (CLEAR 0); latch cannot pass wait-irq4
until this op's address is actually out.

### 4.3 C-side read/fetch (complete)

    PUSH_FIFO(addr2, (addr << 16) | 1);
    CLEAR_IRQ(pio_0, 2);        // arm latch
    CLEAR_IRQ(pio_0, 0);        // release address
    WAIT_RX + POP (latch)       // data

Four steps, zero timing. Writes: unchanged shipped path, but addr word gains flags=0.
Read-after-write ordering: unchanged guard (WAIT_IRQ_SET(pio_1,0) blocks until the write's cycle
stream completes) — carry it into the new read path unchanged.

### 4.4 Deferred / documented limitations

- SYNC pin: v2 reads bypass the cycle SM; SYNC becomes best-effort (pushed untimed) or deferred.
  BBC and Apple I ignore SYNC. Hosts requiring cycle-exact SYNC use the serialized path (knob) until
  addressed (option: side-set on addr2's drive instruction).
- RDY wait-states: not supported on the v2 fast path (RDY never toggles on BBC/Apple I — 1 edge in
  every capture). Serialized path retains RDY. Config/knob per host.
- 6512 mode: same PHI2-referenced logic applies (host supplies the clock); verify separately.

## 5. Phased plan with gates

Phase 0 — REPRODUCTION HARNESS (before any redesign code):
  dbgsh `pipetest <N>` runs ON CORE 1 (request flag serviced by the emulation loop): mixed
  read-A / read-far-B / write-C / read-A patterns with verification against known RAM content,
  millions of iterations, reporting mismatches + failing sequence. GATE: it must reproduce the
  v1.97x fast-path corruption on demand (buspipe on). If it cannot, the corruption involves other
  Core-1 activity (IRQ sampler etc.) — investigate before proceeding.

Phase 1 — v2a implementation (pin-free): addr2 + latch2 + C simplification, behind `buspipe on`
  (serialized remains default OFF until acceptance). GATES in order: pipetest clean (millions of
  ops) -> memtest/busverify clean -> BBC boots + 32K + keyboard -> Elite soak -> Apple I boot.
  Measure: Elite LA (fetch rate + IRQ jitter) vs 310k/631k baselines.

Phase 2 — v2b polling ladder: replace addr2's jmp-pin branch with the free-running addr3 engine
  (load-time-calibrated rungs). Same gates. Target: >500k fetches/s, shimmer approaching the real
  6502's 34us stdev.

Phase 3 — acceptance + default flip: buspipe default ON only after both hosts pass full acceptance;
  serialized path retained permanently as the RDY/SYNC-exact fallback and A/B reference.

## Phase 3 — INTERPRETER OVERLAP: operand streaming (DESIGN 2026-09-16)

Status after Phase 1/2 + the envelope fix (v1.997, checkpointed): STABLE with buspipe+fetch on;
measured 2.06x from the real 6502 (A0 321k vs 661k tgl/s; IRQ handler 278us vs 128us), jitter
bimodal 73.7us = ~50% ladder-window hit rate.

### 3.0 Where the remaining 2x lives (measured + derived)

Per bus op, fast path: prep ~5-6 MMIO (~60-90ns) + blocking wait to the sample fall + pop/post
(~30ns) + membank/glue (~50-80ns). The pop returns AT a PHI2 fall; the ladder window spans
~48-208ns after a fall (drive completion; the real 6502's own address-change envelope ends 225ns
- widening is EXHAUSTED, taken-rungs burn their own delay). So an op issued within ~200ns of the
previous pop rides the SAME low = 1 cycle; later = next fall = 2 cycles.

The opcode-fetch overlap (v1.997) already hides the inter-instruction tail. The misses now come
from INSIDE instructions: opcode-collect -> dispatch (~90-180ns) -> operand fetch prep (~90ns)
lands the operand push at ~270-360ns after the fall = IN THE HIGH = miss = 2-cycle operand. Same
for byte 3. The final data access (computed address) is intrinsically serial.

### 3.1 Generalized in-flight slot

Reuse the Phase-2 fetchIssue/fetchCollect machinery; add a kind flag (opcode vs operand):
  - t_M6502.fetchIssue(context, addr, isOpcode); t_M6502CPU.prefetchIsOpcode.
  - collect(): fast pop is identical; DEFERRED collect calls fetchOpcodeByte (opcode) or
    M6502CPU_fetchByte (operand); dbg-capture/SERVICE_REQUESTS duties only for opcodes (parity
    with the classic paths), operand bytes append to g_dbgInstrBytes as the classic path does.

### 3.2 Core changes (M6502.c)

  - static const uint8_t m6502OperandBytes[256]: EXTRACTED MECHANICALLY from the switch (script:
    count addr_*/fetch8/fetch16 per case; scratchpad/oplen.txt) - 47x0, 128x1, 81x2, none >2.
    BRK/KIL = 0 (this core bumps pc without a bus fetch). Never hand-edit; regenerate on any
    switch change.
  - After opcode collect + pc++: if (operandBytes[opcode]) issue(pc, operand) - the operand fetch
    rides the bus DURING the dispatch jump and addressing-helper C.
  - fetch8: if prefetchLive -> collect (addr==pc by construction); else classic.
  - fetch16 chains: lo = fetch8() then issue(pc, operand) then hi = fetch8() - byte 3 rides the
    bus during byte 2's post-processing.
  - Post-switch SAFETY guard: a still-live prefetch (table/flow mismatch - none known) is
    collected and discarded before the next-opcode issue; keeps the bus engine coherent no
    matter what.
  - Interrupt/exit drains from Phase 2 unchanged and already proven (resets exercised clean).

### 3.3 Expected outcome

Operand ops go from ~2-cycles-plus-serial-C to ~1 cycle with the C hidden: instruction time
approaches fetch(1) + operands(1 each) + data(1-1.5) + residual, i.e. ~1.1-1.4x real-6502 with
the window hit rate (and therefore the 73.7us jitter) improving correspondingly.

### 3.4 Follow-on micro-levers (measure first, apply if still short)

  - Computed-goto dispatch (GCC labels-as-values) - saves the switch bounds-check + table jump.
  - Direct-call bus for the target build (M6502_DIRECT_BUS define replacing the function-pointer
    callbacks) - enables inlining/constant-folding of the gate checks into the core.
  - Asymmetric rung tail delays ([15,15,15,4]-style: last poll ~191ns, burn 4) - buys ~27ns of
    window at the envelope edge.
  - SERVICE_REQUESTS cost audit.

### 3.5 Gates

pipetest full mix (pattern 9 streams through the harness), serialized-off regression (streaming
defers to classic when the pipeline is off), BBC boot + CTRL/SHIFT+BREAK hammering, Elite soak,
Apple I, LA #7: cmp6502.py A0-toggle + IRQ-low metrics vs 661k/128us/34.4us (SYNC metric is dead
on fast builds - fast fetches do not pulse it).

## Phase 4 — THE 1-CYCLE REGIME (DESIGN 2026-09-16, after the histogram verdict)

The op-latency histogram (213M ops, Elite): 1cyc=0.000%, 2cyc=76%, 3cyc=13%, more=10%. The
1-cycle window is NEVER hit: the pop-to-push turnaround (~250-400ns even fully RAM-resident)
cannot beat the ladder window's ~208ns ceiling at 340MHz. The machine is a clean 2-cycle engine;
the ladder's 1-cycle path is dead weight AS CURRENTLY SAMPLED. Three sub-phases:

### 4a (BUILT, v2.000): write-fence shortcut
A fast op after a fire-and-forget write only needs the write's ADDR DRIVE done - signalled by
pio_0 irq4 (cleared before every write release, so deterministic) - not the whole envelope (a
full cycle later). Fast paths take the irq4 fence when g_writeInFlight; gated paths keep the full
cycle-SM fence and clear the flag. Recovers most of the 'more' bucket (~writes are 12% of ops).

### 4b: free-running EARLY-SAMPLE latch — the actual 1-cycle unlock
Replace the armed latch with a free-running one slaved purely to irq4:
    { wait 1 irq 4; wait 0 gpio; wait 1 gpio; [delay ~55-60cyc]; mov isr,pins; push }
7 instructions (frees 2 of the 32-budget; the irq2 arm handshake disappears from C = 2 MMIO less
per op). THE KEY: sample at rise+~180ns instead of the fall. SPEC-VALID: the BBC must present
data by rise+150ns (the real 6502's own tDSU=100ns-before-fall requirement) and holds it to the
fall - we sample inside the guaranteed-valid window, just earlier than the fall. The pop then
lands ~70-90ns sooner, raising the turnaround budget to ~280ns: pop at F+430, push by F+708 hits
the NEXT low's rungs, next pop at F+930 - a SUSTAINED 500ns/op 1-cycle steady state becomes
reachable for the trimmed opcode/operand paths.
Consequences to engineer: every gated op's drive also strobes irq4 -> the free latch pushes a
spurious capture -> each gated path pops-and-discards one word; slow reads simply pop the capture
their own gated drive triggered (the arm handshake dies everywhere); the sample delay is patched
at load time from sysclk/host-clock like the ladder rungs. Verification: pipetest value-checks
catch any too-early sample immediately (wrong data), plus an LA pass.

### 4c: the 3cyc tail (13%)
Slow C paths: RMW instructions, pointer-chase modes, IRQ-window SERVICE. Levers: computed-goto
dispatch, direct-call bus (M6502_DIRECT_BUS), per-case audit of the worst offenders.

Projection: 4a+4b+4c with the current 2.3 ops/instr against the real chip's 3.17 cycles/instr
puts REAL-SPEED-OR-BETTER within reach; each phase is measured by the histogram (1cyc% is the
scoreboard) before the next is attempted.

## Phase 5 — THE PIO BURST-FETCH ENGINE (DESIGN 2026-09-16, GO from user)

Verdict driving this phase: the C pop-to-push turnaround has a MEASURED hard floor of 347ns
(118 cycles; 0.000% below 300ns over 24M issues) against a host-physics window cap of
~200-225ns. One-cycle ops are impossible with C in the per-op loop. The escape: instruction
bytes are CONSECUTIVE addresses, and the PIO can generate ascending addresses itself.

### 5.1 The inverted-decrement address stepper
PIO has no adder, but `jmp x--` decrements: hold X = ~addr and drive `mov pins, !x` — each
decrement of X ascends the address (16-bit wrap comes free). One burst word from C:
{~addr:16, count-1:16}; the engine drives count consecutive addresses, one per PHI2 cycle on
the fall+tADS grid, strobing irq4 each time; the free-running fall-sample latch (v4) captures
each byte into RX; C pops asynchronously (RX depth 4 absorbs C jitter).

### 5.2 Unified addr program v3 (19 instr; pio_0 = 19+7+6 = 32 exact)
    0  start_addr: wait 1 gpio CLK2
    1  wait 0 gpio CLK2 [15]          ; the fall + tADS
    2  jmp !osre, burst [12]          ; polls at ~cycles 17/30/43/68 (window ~200ns,
    3  jmp !osre, burst [12]          ;  worst drive ~206-215ns - v2.103's proven shape)
    4  jmp !osre, burst [24]
    5  jmp !osre, burst
    6  jmp start_addr
    7  addr_gated: irq set 0          ; classic handshake shrinks to 3 instructions: parking
    8  wait 0 irq 0                   ; only exists so C controls WHEN the word becomes
    9  jmp start_addr                 ; visible; the drive itself is the ladder's (same
                                      ; fresh-fall + tADS timing as ever)
    10 bcont: wait 1 gpio CLK2        ; burst continuation: next fall...
    11 wait 0 gpio CLK2 [15]
    12 jmp burst_next
    13 burst: out x, 16               ; ~addr
    14 out y, 16                      ; count-1
    15 burst_next: mov pins, !x       ; drive (ascending via inverted decrement)
    16 irq set 4                      ; latch captures this byte
    17 jmp x--, 18                    ; post-decrement (branch target = next either way)
    18 jmp y--, bcont                 ; more bytes; y exhausted -> .wrap -> start_addr
The pindirs word dies (pindirs constant, set at init - tri-state is the host's DBE, not ours).
ALL addr words become {~addr, count-1}, gated included.

### 5.3 C-side (5a: exact + speculative bursts)
- Every push site converts to the {~addr,count-1} format.
- The next-OPCODE prefetch becomes a SPECULATIVE 3-byte burst (pc,pc+1,pc+2): opcode pops at
  2 cycles, operands at 1 cycle each (bytes 2/3 ride the grid with zero C). fetch8 pops
  operands straight from the burst; unused bytes become g_latchDebt (the drain machinery
  already exists). Over-fetch semantics: the real 6502 always dummy-fetches pc+1; our +2 is
  side-effect-free on RAM/ROM; bursts degrade to 1 byte when pc is within 3 of the I/O window
  ($FBFD-$FEFF guard). Branches/jumps/IRQs discard via the existing drain paths.
- Gated ops (writes/IO/serialized) push count=0 words through the 3-instr handshake -
  behaviourally identical to today.
- Data reads stay single (count=0) fast ops - 2 cycles, unchanged.
- Expected: 3-byte instr fetch cost 6->4 cycles, 2-byte 4->3; overall toward ~1.2-1.4x with
  the histogram's 1cyc% finally alive as the scoreboard. 5b (later): reuse leftover burst
  bytes as the NEXT instruction's opcode (true prefetch queue, sequential runs stream at
  1 byte/cycle). 5c: sysclk 348, 'more' bucket.

### 5.4 Gates
Full pipetest suite (the real-core pattern 9 exercises bursts + discards heavily), serialized
regression, BBC boot + BREAK hammering, Elite + Galaxians soak, Apple I, LA #16 with
cmp6502.py; watch 1cyc% and A0 vs 661k.

## Phase 6 — RUN-AHEAD SCHEDULER (DESIGN 2026-09-19, user GO)

Goal: attack the C-side floor. Measured: C pop->push = 347ns hard min (118 cyc); every
SYNCHRONOUSLY C-issued bus op is therefore >=2 host cycles. Burst streaming already takes C out of
the per-BYTE loop for instruction fetches (1cyc), but the burst-STARTER opcode (42-53% of ops) and
all data reads/writes (18%) are still synchronous 2-cycle ops. Census after burst tuning:
~1.62 host-cyc/op (~1.35x). The only lever left is to hide the 347ns behind the bus by having C
work AHEAD.

### 6.1 Principle
Today: issue -> WAIT for data -> process -> issue next (synchronous; the wait is the 2nd cycle).
Phase 6: C produces a QUEUE of bus-op descriptors (addr + kind: fetch/read/write+data) and the
free-running PIO engine drains them one PER CYCLE; results return in a separate RX stream that C
consumes when it needs a value. C stays ~4 ops ahead, so its 347ns turnaround overlaps the bus
instead of serialising with it. Stall ONLY when a result determines the next address:
  - taken branch / JMP / JSR / RTS / RTI : next fetch addr depends on operand/stack read
  - (zp,x)/(zp),y indirect               : pointer bytes must be read first
  - RMW (INC/DEC/ASL/ROL/LSR/ROR/xSB)    : new value depends on the read
These are ~15-25% of instructions; the other ~75-85% have their ENTIRE bus sequence known at
decode time (immediate/abs/zp/implied loads, stores, stack pushes) and can be queued ahead.

### 6.2 The address engine already supports it
The burst engine's addr FIFO (4) + FJOIN RX (8) is exactly a descriptor queue + result stream.
Phase 6 generalises the descriptor from "fetch burst" to "any bus op": {addr, count, rw, data}.
The data SM handles writes; the latch RX returns reads/fetches. So the PIO side is largely done -
Phase 6 is mostly a C-CORE restructure.

### 6.3 C core restructure (the hard part, staged)
STAGE A - decouple within an instruction (low risk, partial win): for each opcode whose full bus
sequence is address-known (the ~75%), issue ALL its bus ops up front (already true for fetches via
burst; extend to the data read/write) then consume results. Saves the intra-instruction
issue->wait->issue serialisation. Keeps the per-instruction boundary synchronous.
STAGE B - decouple across instructions (the real win, higher risk): a ring of pending bus ops
spanning multiple instructions; C decodes forward, queuing ops, and only reconciles register/flag
effects as results arrive; hard-stall the queue at the control-flow/indirect/RMW cases in 6.1.
Needs: a decode-only pass that emits bus-op descriptors + a replay that applies results; careful
handling of interrupts (drain+discard the speculative queue, like the burst drain) and RDY.
STAGE C - self-check: the serialized path stays the A/B oracle; pipetest pattern 9 + paged-ROM
(MMFS) + Elite/Galaxians soak gate every stage.

### 6.4 Risk + rollback
This is the deepest change since the ladder. v2.107/1.44x and v2.112/burst are checkpointed.
Stage A is a contained, testable increment (do it first, measure, decide on B). If Stage B's
reconciliation proves too leaky (SMC, undocumented opcodes, timing-sensitive OS loops), Stage A
alone still yields a partial win and B can be abandoned without losing A. Projection: Stage A
~1.62->~1.45 host-cyc/op; A+B ~1.15-1.25 = near-1:1 for straight-line-heavy code.

### 6.5 Gates (every stage)
pipetest full + mask 0x008 + io + serialized regression + BBC boot + BREAK + MMFS disk soak +
Elite + Galaxians + Apple I; buspipe op-class census (host-cyc/op is the scoreboard) + LA A0.

## Phase 6 REVISED (2026-09-20): SHADOW-DECODE RUN-AHEAD

B0/B1 measurement closed the book on C micro-trims (B1a residency: +0%; B1b once-per-instr
servicing: +1% -> 56%). The 347ns pop->push wall means C can never react to a bus byte within
the same cycle. Conclusion: C must stop DEPENDING on bus bytes.

### The shadow
A write-through 64K shadow of the host address space + validity bitmap:
  - Every CPU write updates it (we ARE the CPU - no other bus master mutates BBC RAM; the ULA
    reads DRAM directly but never writes it; disk transfers are CPU-driven via NMI).
  - ROM bytes fill lazily from the existing fall-sample stream (first fetch = fill).
  - The I/O window is never shadowed. A paging-register write (BBC ROMSEL $FE30) invalidates the
    paged region ($8000-$BFFF); with no persona map, any I/O write invalidates the whole shadow
    (conservative-correct).
With a warm shadow, C decodes WHOLE instructions from its own memory: opcode, operands, zp
pointers, stack bytes - every bus address computable BEFORE the bus runs the cycles. C queues
full cycle sequences and runs AHEAD; the engine drains 1 op/cycle. True stalls shrink to: I/O
reads whose VALUE the program consumes, and cold-shadow misses (self-warming).

### Verification before trust (B2a - PASSIVE, no behaviour change)
The latch already captures every bus byte. B2a adds the shadow + write-through + lazy fill +
COHERENCY STATS: on every popped byte whose address is shadow-valid, compare. buspipe prints
valid%, verify count, MISMATCHES. Millions of Elite/MMFS cycles at 0 mismatches = the coherency
argument proven on hardware; any nonzero = a paging/writer path we missed - found BEFORE any
behaviour depends on it. (MMFS paged-ROM soak is the critical case per the burst lesson.)

### Staging
  B2a shadow+stats (passive)  -> prove coherency on hardware.
  B2b shadow-decode fetches: when the next instruction's bytes are shadow-valid, C decodes from
      shadow and the queued fetch cycles become verification-only - C no longer waits on them.
  B2c data-op scheduling: queue reads/writes with computed addresses in-order with fetches
      (new descriptor type in the addr engine; I/O keeps the gated path). Target ~1.1-1.2
      host-cyc/op = 85-90% of real.
  Gates at every stage: cold power + BREAK + MMFS + Elite/Galaxians + pipetest + cpustat.
Vanilla note: the bus still carries every real-6502 cycle in order - closer to real than
today's 2-cycle ops. The shadow only changes WHEN C computes, not what the bus does.

## Phase 7 - PIO LAYOUT RESTRUCTURE (design 2026-09-22): 1-cycle writes + selectable SYNC

Pin map facts that enable it: ADDR=GPIO0-15, DATA=16-23, RNW=24, SYNC=25; pio_0 base 0
(reaches 0-31), pio_1/pio_2 base 16 (reach 16-47). The latch must stay with the addr SM
(same-PIO irq4 pairing); the DATA SM has no same-PIO dependency and its pins (16-23) are
reachable from pio_2 where the clock SM sits nearly alone.

R1 (zero-behaviour): move m6502_data to pio_2. Frees pio_0 to ~25/32.
R2 (the win): addr SM takes the RNW(+SYNC) pins as its SET group:
   burst:      out x,16 / out y,16 / set pins,0b01 (RW high) / burst_next: mov pins,!x /
               irq set 4 / jmp x--,+1 / jmp y--,bcont
   wburst:     wait 1 gpio CLK2 / wait 0 gpio CLK2 [15] / out x,16 / out y,16 /
               set pins,0b00 (RW LOW, same instant as the drive) / jmp burst_next
   - The write drives addr+RW at the SAME fall; strobe = that cycle's high; the NEXT word's
     set pins,0b01 raises RW at its own drive (>=next low) = data hold >> 45ns, no extra strobe
     before RW rises. WRITES BECOME 1 HOST CYCLE.
   - ORDERING IS FIFO-INTERNAL to the addr SM: the next op's word cannot drive before the
     write's fall -> the g_wrPending fence AND pio_1's write2 program are DELETED.
   - I/O writes: wburst + an immediate ioPark dummy word (drives next low, raises RW) =
     exactly one strobe. Gated I/O reads unchanged.
   - AUDIT NEEDED: pio_1's cycle/fetch/read exec paths lose the RNW set-pin mapping - check
     every set-pins user before moving the pin.
R3: SYNC via the same SET group (0b10/0b11 variants): persona-selectable program set -
   SYNC-accurate mode uses a serialized opcode entry that pulses SYNC; BBC mode full speed.
Expected: write class ~1400 -> ~700cyc (24% share => +8-12%); jitter down (no fence).
Gates per stage: oracle pipetest + MISMATCH net + boot/BREAK/MMFS/games + long soak.

## 6. Test/rollback safety

Every stage keeps: `buspipe off` live revert; busstate forensics; fast/slow counters; serialized
shipping ELF checkpoints/Base6502_v1.976_serialized_shipping.elf; commits d289fe1..856e812.
