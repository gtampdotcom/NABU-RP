# PICO6809: 6809/6309 emulation and simulator plan

Planning document, started 30 Oct 2026. Revised the same day with:
- the user's board update (R1-R3 implemented);
- the first target: **Dragon 32/64**;
- the core design (house-style core built to the Z80CPU/M6502CPU contract, with the 6502's
  read-to-next-cycle lessons designed in);
- **HD6309 support from the start**.

Hardware facts come from the PICO6809 v2.3 PCB pad nets (`/mnt/hgfs/CAD/PICO6809`, saved 18:36).
Bus-timing and Dragon figures quoted from memory of the Motorola/Hitachi data sheets and Dragon
documentation are marked *(verify)*. Check them before they are coded into PIO.

## 1. Board

### 1.1 Pin map (RP2350 side), as updated 30 Oct 2026

| GPIO | Signal | 6809E mode (Dragon) | 6809 mode | Path to socket |
|---|---|---|---|---|
| 0-15 | A0-A15 | out | out | U9/U10 244, `~EN` gated, 22R |
| 16-23 | D0-D7 | bidir | bidir | U8 245, `DIR = /(R/W)`, `/CE = /(E · EN)` |
| 24 | R/W | out | out | U11 244, `~EN` gated |
| 25 | BA | out | out | U11 244, always enabled |
| 26 | BS | out | out | U11 244, always enabled |
| 27 | LIC / EXTAL return | out (LIC, pin 38) | **in** (EXTAL readback via R85) | U16 half a + R85 2K2 |
| 28 | AVMA / MRDY | out (pin 36) | in (MRDY) | U16 out + 10K return |
| 29 | BUSY / DMA-BREQ | out (pin 33) | in (DMA/BREQ) | U16 out + 10K return |
| **30** | **Q** | in | out | 22R return, and U16 half b drives it in 6809 mode. 10K pull-down. |
| **31** | **E** | in | out | 1K return, and U16 half b drives it in 6809 mode. 10K pull-down. |
| 32 | ~FIRQ | in | in | 0R |
| 33 | ~IRQ | in | in | 0R |
| 34 | ~HALT | in | in | 1K |
| **35** | **TSC_OVR = BUSFLOAT** | out | out | U13A NOR. **R66 10K pull-up: the bus is floated until firmware drives GPIO35 low.** |
| 36 | ~NMI | in | in | 0R |
| 38 | ~RESET | in | in | 0R |

- The ESP32's old TSC_OVR pin (its GPIO38) is now unconnected. TSC (pin 39) reaches only the
  hardware NOR via JP2; it is tied low on the Dragon.
- **Firmware rules from the board change:**
  - The mode self-detect watches **GPIO31** for E edges (not GPIO35).
  - GPIO35 is driven low (bus on) only once the core is ready.
  - In 6809 mode GPIO27 is an input.
- All bus timing references (E = 31, Q = 30) are now inside PIO0's GPIO0-31 window, so the 6502
  structure carries over: the bus SMs wait on board pins, as the 6502's do on CLK2_IN (GPIO29).

### 1.2 Open board points

1. **R85 is on the wrong socket pin.** It runs from V6809.TSC, the **pin 39** node, to GPIO27. On the
   MC6809, **pin 38 is EXTAL** and **pin 39 is XTAL**. A host that supplies a TTL clock drives EXTAL
   and ties XTAL to ground ([pinout reference](https://izabella.sbprojects.net/html/6809_cpu.html);
   [lecture notes](https://www.scribd.com/document/582218508/Microprocessor-Lecture-7)). As placed,
   GPIO27 would read a grounded XTAL in 6809 mode.
   - **Move R85 to the pin 38 node** (`Net-(U14-LIC)`, the socket side of R76). It is better in both
     modes:
     - In 6809E mode pin 38 is LIC, driven from GPIO27 itself through U16, so R85 just parallels the
       same signal: no fight current, and no 1.5mA load into the Dragon's grounded TSC.
     - In 6809 mode U16 half a is disabled and GPIO27 reads EXTAL through R85.
   - Keep 2K2. The RC argument is unchanged.
2. **JP1 misset = clock contention.** If JP1 selects 6809 mode on a 6809E host (a Dragon), U16 drives
   E and Q into the SAM's E and Q from power-on, and firmware can't prevent it. A silkscreen warning
   next to JP1 is the cheap guard. The firmware self-detect can only report the mismatch.
3. HALT's 1K series resistor (the other inputs use 0R): confirm it is intentional.

## 2. Bus behaviour to reproduce *(verify against the MC6809E / HD63C09E data sheets)*

- **Clocks.** E and Q are in quadrature; Q leads E by 90°. On a 6809E host both are inputs.
- **Cycle shape.**
  - Address, R/W and BA/BS change after E falls and must be valid tAQ before Q rises.
  - Read data is latched on E falling (tDSR setup, tDHR hold).
  - Write data goes out after Q rises and holds past E falling.
- **Status per cycle.**
  - BA/BS: 00 run, 01 vector fetch, 10 SYNC acknowledge, 11 HALT/bus grant (bus floated).
  - 6809E only: LIC is high in an instruction's last cycle. AVMA is high in the cycle **before** a
    valid memory access. BUSY is high on read-modify-write cycles, the first byte of 16-bit operands
    and the first vector byte.
- **Dummy cycles.** "Don't care" cycles drive address **$FFFF** with R/W high and AVMA low. On the
  Dragon $FFFF decodes to the ROM vector, so they are harmless reads. Hosts still count them, because
  the SAM clocks every E.
- **Inputs.** NMI, IRQ, FIRQ and HALT are sampled on Q falling. NMI is edge-triggered; IRQ and FIRQ
  are level.
- **HD6309.**
  - Emulation mode keeps 6809 cycle counts.
  - Native mode (MD bit 0) runs many instructions in fewer cycles, **with fewer dummy cycles**.
  - Native mode adds registers E, F, W = E:F, Q = D:W, V and MD.
  - New instructions on pages 10/11 and in some page-0 slots: TFM, MULD/DIVD/DIVQ, bit ops, LDQ/STQ,
    the inter-register ALU ops and more.
  - Traps: illegal opcode and divide-by-zero, both through vector $FFF0.
  - In native mode FIRQ can stack all registers (MD bit 1).
  - Which address the 6309's dummy cycles drive *(verify; not guaranteed $FFFF)*.

## 3. First target: Dragon 32 / 64 *(verify details against the Dragon technical references)*

- **CPU:** MC6809E. The **SAM (MC6883)** generates E and Q from 14.31818MHz.
  - Normal speed is ÷16 = 0.894886MHz.
  - The "address-dependent" poke runs ROM cycles at ÷8 = 1.79MHz and RAM cycles at 0.89MHz.
  - Full fast mode (1.79MHz) breaks video.
  - **The E period can change cycle to cycle**, so every PIO timing decision must be edge-driven,
    never counted from an assumed period. This is the lesson of the 6512's stretched PHI2.
- **Video:** the SAM refreshes DRAM and feeds the VDG in E-low, so the CPU owns the bus in E-high.
  There is no DMA in a stock machine.
- **Map:**
  - RAM at $0000-$7FFF; on the Dragon 64, 64K RAM via SAM map type 1.
  - BASIC ROM at $8000-$BFFF; the Dragon 64 has a second ROM, switched by PIA1 PB2.
  - Cartridge at $C000-$FEFF (DragonDOS).
  - PIA0 at $FF00, PIA1 at $FF20.
  - On the Dragon 64, a 6551 ACIA at $FF04.
  - SAM control at $FFC0-$FFDF. These registers are write-only, set and cleared by address: **any
    access** toggles a bit.
- **Interrupts:** IRQ = field/line sync via PIA0; FIRQ = cartridge CART line via PIA1; NMI = from the
  cartridge (DragonDOS FDC). DragonDOS does **not** use HALT for DRQ pacing (unlike the CoCo FD-502).
  Verified in stage B: a DSKINIT produced about 440,000 FIRQs (DRQ, through the CART line) and NMIs
  from INTRQ, with no HALT cycles.
- **Why the dummy cycles matter here:** a dummy cycle that went to an address other than $FFFF could
  hit $FFC0-$FFDF and silently reprogram the SAM. **The emulator must never let an idle or late cycle
  show any address but $FFFF.**

Consequences:
- **Physical mode:** every access goes over the bus at SAM speed, so the ceiling is the real 0.89MHz
  machine.
- **Virtual mode** (RAM/ROM served from PSRAM, $FF00-$FFFF and video-RAM writes on the bus) can run
  faster than real, as on the BBC. The SAM register writes must still go to the bus, because the SAM
  also sets the video base and mode.

## 4. The CPU core

### 4.1 Decision: a house-style core, with XRoar as the test oracle

The core is written in the structure of `M6502.c` / Zeta Z80, not ported. The reasoning:
- Both existing CPUs plug into the firmware the same way:
  - a core struct with registers and state;
  - a `context` pointer;
  - `fetchOpcode` / `fetch` / `read` / `write` callbacks;
  - `irqLine` / `fetchIssue` / `fetchCollect` pipelining hooks;
  - device timers (`devDelay`);
  - `M6502_HOT` / `M6502_HOTI` RAM-resident, force-inlined hot paths.
- Everything above it (M6502CPU.c's physical/virtual/shadow layers, dbgsh, the sim) depends on that
  shape.
- XRoar's `mc6809.c`/`hd6309.c` are excellent, but they are built around their own per-cycle
  `mem_cycle` state machine. Porting means restructuring them into this contract anyway, and owning
  the result.

So **XRoar (GPLv3+, MC6809 + HD6309, Dragon/CoCo-proven) is used as the reference oracle**, in two
places:
1. The host test suite compares every instruction's **registers and per-cycle bus trace**, including
   dummy cycles and the LIC/AVMA/BUSY/BA/BS state of each cycle, against XRoar.
2. XRoar is the Dragon host for the simulator (section 6).

MAME's m6809/hd6309 (BSD-3) is a second oracle where the two disagree.

### 4.2 Files (mirror the 6502 port)

| Piece | 6502 | 6809 |
|---|---|---|
| Core | `M6502.c`, `M6502.h` | `M6809.c`, `M6809.h`: one core, `cpu->h6309` + `cpu->native` (MD bit 0) select the instruction set and cycle tables |
| Bus glue | `M6502CPU.c/.h` | `M6809CPU.c/.h`: membank map, PSRAM, physical/virtual/shadow, drivers, dbgsh hooks |
| PIO | `M6502.pio` | `M6809.pio` (section 5) |
| Disassembler/assembler | `M6502dis.c` | `M6809dis.c`: indexed post-byte decode, page 10/11 prefixes, the 6309 additions |
| Debug shell | `dbgsh.c` `t_CpuOps` | a 6809 ops table (registers A B D X Y U S PC DP CC, plus E F W Q V MD on a 6309) |
| Feature gates | `M6502Features.h` | `M6809Features.h` (same measurement method) |
| Tests | `src/test/M6502/` | `src/test/M6809/` |
| Model / build | `Base6502`, `add_m6502_model_targets()` | `Base6809` then `Dragon6809`, `add_m6809_model_targets()`, `TARGET_CPU_M6809` in `include/cpu.h` |

`include/cpu.h` contract fields (`_drivers`, `hostClkHz`, `emulSpeedHz`, `floppyDriveCount`, ...)
are honoured by `t_M6809CPU` from day one, so `ESP.c` stays single-sourced.

### 4.3 The core is a bus-cycle generator, not just an instruction interpreter

The 6502 port's hardest lesson (`PIPELINE_REDESIGN.md`, `PHYSICAL_SPEED_PLAN.md`):
- Read data arrives at the clock edge, and the next cycle's address is due a few hundred ns after
  that same edge.
- C cannot make that phase decision. Seven C-side fast paths corrupted under real code. **PIO must
  own every timing decision; C only supplies addresses and data, and consumes results.**
- What finally won: burst instruction streaming, issue-ahead/collect, shadow-served reads and a
  run-ahead decode.

Dragon numbers, per *(verify)*:

| Mode | E-low quarter | Window from E fall to address valid |
|---|---|---|
| Slow (0.89MHz) | ~279ns | ~200ns ≈ 60 RP2350 cycles at 300MHz |
| Fast (1.79MHz) | — | ~90ns ≈ 27 cycles |

The fast-mode window is far too short for C. So the 6809 core is designed around it from the
start:

1. **Every instruction is a cycle script.** The core emits one descriptor per bus cycle:
   `{kind = FETCH | READ | WRITE | DUMMY | VECTOR, addr, data (writes), status (BA/BS/LIC/AVMA/BUSY)}`.
   The cycle tables come from the data sheets' cycle-by-cycle flow charts and are checked
   mechanically against XRoar. They are not hand-tuned.

2. **The 6809's dummy cycles are the slack the 6502 never had.** Many dependent sequences already
   have a dummy cycle between the operand that forms an address and the access that uses it:
   extended mode, most indexed modes, JSR, branches taken, the stack sequences. Their descriptor
   (`DUMMY`, $FFFF) needs no data, so the core **issues it ahead** and computes the effective address
   while the PIO runs it. That is a full bus cycle (~1.1µs slow, ~560ns fast) of compute, where the
   6502 had ~200ns. The cycle tables mark each dependency so the issue-ahead is mechanical:
   *"cycle n+1's address needs cycle n's data"* versus *"cycle n+1 is independent"*.

3. **The protocol has a defined "nothing" cycle, so lateness is safe.** When C has not queued the
   next descriptor by the time the address SM must drive, the SM emits a **$FFFF dummy**:
   - R/W high, AVMA low, BA/BS 00, nothing captured.
   - On the 6502 a late cycle had to repeat a stale address, which is dangerous for read-sensitive
     I/O. Here the host sees an extra VMA-false cycle, the same thing the real CPU produces dozens of
     times per instruction.
   - The cost is only speed (counted, like the 6502's lost cycles). Never correctness, and never a
     SAM register access.

4. **AVMA comes from queue depth.** AVMA must announce cycle n+1 during cycle n. The address SM
   asserts AVMA only if the next descriptor is already in its FIFO when cycle n starts; otherwise it
   drives AVMA low and cycle n+1 becomes the late-dummy above. This is correct by construction, and
   it doesn't matter on the Dragon, which ignores AVMA. LIC and BUSY travel in the descriptor of the
   cycle they belong to.
   *(Phase 5: this rule is the STRICT AVMA mode. The default is RELAXED: the window keeps polling, and AVMA
   may be false-low. Strict costs a late-dummy before nearly every cycle that follows a read, 49% of
   cycles measured. See section 5.)*

5. **Burst streaming for instruction bytes**, as in the 6502's Phase 5 inverted-decrement stepper:
   opcode, the page-10/11 prefix, the post-byte and operands stream at one cycle per byte with no C
   in the loop. The core consumes them from the latch FIFO.

6. **Shadow-served reads and virtual mode** come from M6502CPU.c's design:
   - RAM/ROM reads whose value the firmware already holds are served from PSRAM/SRAM.
   - In physical mode the cycle still goes on the bus as a no-capture read (the 6502's "rdrive"),
     keeping SAM cycle counting and video-RAM coherency.
   - In virtual mode only I/O ($FF00-$FFFF) and video/SAM writes reach the bus.

7. **6309 native mode** removes many dummy cycles, so it has less slack. The same mechanism still
   holds, just with more late-dummies under load. It is measured, not assumed.

**As built in phase 6 (30 Oct 2026).** Of items 2, 5 and 6, item 6 does the work; 2 and 5 turned out not
to be needed:
- **The read shadow** (`src/M6809CPU_shadow.inl`, the PHYSICAL route of `M6809CPU_cycle`). Host RAM/ROM
  reads are served from a 64K SRAM copy (lazy fill: the first read of a byte is a real capture; writes go
  through to the host and into the copy). The cycle still goes out with its own address, R/W, BA/BS, LIC
  and BUSY; only the capture is skipped. Nothing the core issues then waits for the socket except I/O
  reads, first touches and vectors after an invalidation, so C runs ahead (up to the 8-word FIFO + OSR)
  and the PIO drains one descriptor per E cycle. C's turnaround drops out of the critical path, and so
  does the "late-dummy cliff".
- **Why not issue-ahead / burst.** With reads served locally the core never blocks on data, so the
  core's synchronous `cycle()` contract can stay. An issue/collect split (the 6502's fetchIssue /
  fetchCollect) would only help blocking reads, and those are now I/O reads. For those, two cheap bus-layer
  tricks cover the common shapes (below). Instruction-stream bursts are moot: the instruction bytes are
  shadow hits.
- **Exact line timing with run-ahead: `M6809_LINECAP_POSTLIC`** (M6809.h). With C ahead of the bus,
  "sample the pins now" would be several cycles early. The core takes each latch-critical sample (the LIC
  cycles + the few `SMP`-flagged ones) right after its cycle call, and flags that descriptor
  `M6809_DESC_SAMPLE`. The bus layer pushes that word marked (FIFO bit 31 → PIO0 irq 6 at its drive),
  waits for the drive and samples GPIO32-36 + the NMI edge catcher at that moment: the start of the
  cycle, XRoar's "latch before each cycle" point. The next cycle still has a whole E period to be queued.
  So the lead collapses at every instruction end, which is cheap: C is 3-4x faster than the bus.
  `src/test/M6809` checks POSTLIC against XRoar like the other two contracts (0 failures).
- **Next-read speculation.** After a read the core waits for that is an instruction's LIC cycle, the
  next cycle is a read at the core's PC: the opcode fetch, or an interrupt entry's discarded PC read
  (same pins). `src/test/M6809` checks this over 20M LIC reads: 0 misses outside HALT. The bus layer
  queues that read as soon as the I/O read is seen driven, so `LDA $FF20` / `LDB $FF02` loops do not pay
  a late-dummy. A miss (HALT asserted at that boundary, a flush) is an extra harmless read of code memory.
  It is only speculated below $FF00 in a non-HW, non-FUNC block, with HALT not already low.
- **Dummy absorption.** When a waited-for read is followed by a late-dummy (C too late) and the core's
  next cycle is a plain DUMMY (no LIC/BUSY, same BA/BS), that late-dummy was it: the bus layer does not
  issue it again. The two are pin-identical.

### 4.4 Core hot-path rules (carried over from the 6502)

- Interpreter and hot helpers live in SRAM (`__not_in_flash_func`). An XIP stall from Core 0's flash
  traffic once corrupted bus envelopes on the 6502.
- One aligned load per per-instruction check: soft IRQs as one halfword, device timers in a union,
  the engine switches as one word. Feature checks go behind gates measured on the board.
- Lines sampled live, never a latched slice value (the BBC's "phantom IRQ through an unset vector"
  bug class) - and as of each bus cycle, like the chip: before every cycle by default, or at the
  latch-critical cycles only when the bus layer latches /NMI edges (`M6809_LINECAP_NMIEDGE`, M6809.h).
- Partial LTO across the core / bus-glue boundary, as with `M6502.c` / `M6502CPU.c`.

## 5. PIO (M6809.pio)

As built in phase 5 (`src/M6809.pio`, driven by `src/M6809CPU_bus.inl`). Every claim is measured on the
PIO emulator bench, `sim/pio6809` (README there).

| PIO (GPIO base) | SM | Program | Size | Role |
|---|---|---|---|---|
| 0 (0) | 0 | `m6809_addr` | 20 | One E cycle per pass: lockout Q↑ E↑ Q↓ E↓, R/W pulse, window (first poll, then a counted 2-cycle poll loop), descriptor drive (`out pins, 30`) or the `$FFFF` late-dummy (`mov pins, isr`), latch strobe, AVMA announce (side-set) |
| 0 (0) | 1 | `m6809_latch` / `m6809_latch_fall` | 7 / 6 | Read capture, one word per capture cycle. Default pre-fall ("one pass back", 2-4 cyc before the GPIO31 pad fall); at-fall variant optional |
| 1 (16) | 0 | `m6809_nmi` | 3 | /NMI falling-edge catcher (PIO1 irq 0), folded into `busLines` once |
| 1 (16) | 1 | `m6809_float` | 5 | BUSFLOAT (GPIO35) = BA·BS while the bus is on, 5-6 cyc behind the address SM's drive |
| 2 (16) | 0 | `m6809_data` | 5 | Write data, slaved to R/W (the 6502 shape), started at its release point |
| 2 (16) | 1 | `m6809_clock` / `m6809_clock_extal` | 5 / 13 | 6809 mode only: E/Q at E = sysclk/(8·clkdiv), or locked to EXTAL (GPIO27); MRDY stretch |
| 2 (16) | 2 | `m6809_detect` | 3 | Boot self-detect: counts E falls for 2 ms; loaded only for `detectClock` |

Instruction memory: PIO0 30/32 (m6809_addr 23 + latch 7, phase 6), PIO1 8/32, PIO2 ≤ 21/32.

The FIFO word **is the pin image** of GPIO0-29:
- bits 0-15: A0-15; bits 24-29: R/W, BA, BS, LIC, AVMA (0: side-set), BUSY;
- bit 30: K (capture); bit 31: M (mark - irq 6 when driven; phase 6 POSTLIC); bits 16-23 are zero.
- GPIO16-23 belong to PIO2, so PIO0's writes to them never reach the pads.
- `busCycle` builds the word with one 128-entry table lookup on `(desc >> 16) & 0x7F` and an OR.

Design changes made in phase 5, against 4.3 and the draft above:
1. **AVMA.**
   - AVMA is raised a few cycles after the drive, only if the next word is already in the OSR. It may
     precede a DUMMY, because the next word's kind is not visible before it is consumed.
   - Two modes:
     - RELAXED (default; the Dragon ignores AVMA): the window still polls, so AVMA can be false-low.
     - STRICT: the first poll reads AVMA back (`jmp pin`), so an unannounced cycle is always a late-dummy,
       as 4.3 item 4 states. Measured cost: 49% of cycles become late-dummies.
2. **Run-state late pattern.** The late-dummy carries the run state's BA/BS (00, SYNC 10, HALT 11):
   - ISR holds the pattern;
   - it is reloaded after a flush at SYNC/HALT entry and exit, with the SM restarted at `addr_top`.
3. **BUSFLOAT in the PIO.** The float follows BA·BS from a PIO1 SM, so float and un-float land in quarter
   1 behind the address drive, never mid-cycle. `busEnable` switches at an idle late-dummy.
4. **Pre-fall read sample.** At-fall sampling races the 1K E return against the '245 closing, and lost at
   the bench's latch-worst board corner.
5. **No IRQ/FIRQ/HALT watchers.** `busLines` reads GPIO32-36 live. Only NMI needs an edge catcher.
6. **Burst streaming** was not needed (phase 6: the read shadow makes instruction bytes local). Bit 31 of
   the word is now the POSTLIC mark (irq 6 at the drive). After a drive the AVMA announce comes first
   (side-set on a jmp), then the K/M flags: X and Y take K and M, and X is free until the next window.

Status pins: R/W, BA, BS, LIC, AVMA and BUSY are GPIO24-29, inside the one 30-pin `out pins` group. In 6809
mode GPIO27-29 are inputs (EXTAL, MRDY, DMA/BREQ): only 24-26 get PIO output directions there, and strict
AVMA is forced off.

## 6. Simulator

**Stage A: standalone, headless** (the pico6502sim model, `sim/6809/`).
- Builds the real Base6809 firmware with M6809.c, M6809CPU.c and dbgsh, plus the real ESP32 firmware,
  on `picohal/` and `espidfhal/`.
- `sim/src/bus6809_sim.c` stands in for M6809.pio and **consumes the same cycle descriptors**, so the
  descriptor stream is exercised before any PIO exists.
- Synthetic host: a minimal SBC (32K RAM, 6850 ACIA on a pty, ASSIST09 or 6809 BASIC ROM), to reach
  a prompt with no external emulator.

**Stage B: the Dragon, with XRoar as the host machine** (the pZ80sim idea, with XRoar in place of
CSP, since CSP has no Dragon).
- XRoar models the Dragon cycle by cycle through its CPU's `mem_cycle` calls: the SAM, VDG and PIAs
  react to each bus cycle.
- A `pico6809` CPU module in XRoar forwards the firmware's descriptor stream into `mem_cycle`, one
  cycle per descriptor, dummies and late-dummies included. Read data comes back as a capture.
- This gives a cycle-honest Dragon 32/64 that boots BASIC with the real firmware in its socket.
  - It catches descriptor and status errors (a stray non-$FFFF dummy reprogramming the SAM).
  - It catches virtual-mode coherency errors, such as video writes that never reach the host.
- XRoar is GPLv3+; the project is GPLv3, so linking it into the sim build is fine.
- Gotchas carried over from pZ80sim (`docs/PICOZ80_SIMULATOR_DESIGN.md`):
  - PIO inline copies need `BUILD_SIM` guards;
  - `core1Main()` must never return;
  - honour the raw SIO address.

**Stage C (later): the FM-7 in CSP** (`vm/mc6809.cpp`) for a crystal-clocked 6809-mode host, if one
becomes a target.

## 7. Phased plan

| Phase | Work | Exit criteria |
|---|---|---|
| 0 | Board: move R85 to pin 38; JP1 silkscreen warning | done in CAD, ERC/Update PCB clean |
| 1 | `M6809.c` core (6809 + 6309 emulation + native), cycle-script tables, host test suite with the XRoar oracle | 0 failures; registers **and** per-cycle bus trace match XRoar over N million instructions on both CPUs and both 6309 modes |
| 2 | `M6809dis.c` + dbgsh ops table | dbgsh disassembles, steps and breakpoints in the stage A sim |
| 3 | Base6809 model, build wiring, `cpu.h`, ESP32 "6809" processor family + personas, stage A sim | SBC prompt; web GUI and personas served |
| 4 | Stage B: XRoar Dragon host | Dragon 32 and 64 boot to BASIC in the sim in physical mode, then virtual |
| 5 | `M6809.pio` + `M6809CPU.c` physical bus (6809E), busdiag on the bench | correct cycle shape, $FFFF dummies, status lines; Dragon boots on hardware |
| 6 | Speed: issue-ahead on dummies, burst streaming, shadow serve; feature gates, pcprof | physical mode at or near 100% of a real Dragon, slow and address-dependent rates |
| 7 | Virtual mode, Dragon personas (32 / 64 / 64-in-32 mode), virtual devices: DragonDOS FDC (WD2797), cassette, Dragon 64 ACIA, MMC-style storage | per device |
| 8 | 6809 mode (crystal / EXTAL-locked E/Q generation, MRDY, DMA/BREQ + auto-refresh, HALT float via BUSFLOAT) for a second host | runs in a 6809-mode host |

## 8. Decisions taken (30 Oct 2026)

- First target: Dragon 32/64, so 6809E mode first and 6809 mode later (phase 8).
- Core: house-style, built to the Z80CPU/M6502CPU contract and to the cycle-descriptor design above.
  XRoar is the test oracle and the sim host.
- HD6309: in the core from phase 1, emulation and native mode.
- Board: R1 (E/Q into PIO0's window), R2 (RP2350 BUSFLOAT with pull-up) and R3 (EXTAL return) are
  implemented. R3 needs R85 moved to pin 38 (section 1.2).

## 9. Implementation status (30 Oct 2026)

Phases 1-4 are in the tree (phase 4 = the stage B simulator); phases 5 (the PIO bus) and 6 (speed: the read shadow, POSTLIC sampling) are done in emulation (pending hardware) - see "Phase 6" below; phase 7 (the Dragon personas, the virtual DragonDOS controller and the virtual cassette) is done in the stage B simulator (pending hardware) - see "Phase 7" below.

| Piece | Where | State |
|---|---|---|
| Core (6809 + 6309 emulation/native) | `src/M6809.c`, `include/M6809.h` | Done, XRoar-verified (`make -C src/test/M6809 run`, 0 failures) |
| Disassembler / one-line assembler | `src/M6809dis.c`, `include/M6809dis.h` | Done |
| Bus glue | `src/M6809CPU.c`, `include/M6809CPU.h` | Done for stage A (below) |
| Board pin map (v2.3, section 1.1) | `include/M6809pins.h` | Done |
| Persona driver | `src/drivers/Other/Open6809.c` | Generic persona: driver ROMs from the flash store, top-of-memory default |
| Dragon personas + virtual devices (phase 7) | `src/drivers/Dragon/` (`Dragon.c`, `DragonDOS.c`, `DragonCMT.c`), `include/drivers/Dragon/Dragon.h`, WD2797 variant in `src/drivers/WD177x.c`, model `src/model/Dragon6809/` | Done in stage B: Dragon 32 / 64, physical and virtual, MC6809E / HD6309E; virtual DragonDOS and cassette (below) |
| Debug shell | `src/dbgsh.c` `m6809Ops` | Done: regs (E F W Q V MD on a 6309), set, dis/asm/instrLen/isCall via M6809dis (model-aware), step/next/bp/trace |
| Model + build | `src/model/Base6809/`, `src/model/Dragon6809/`, `add_m6809_model_targets()`, `build_tzpuPico.sh 6809` / `dragon` | 4 variants each, 0 warnings |
| ESP32 | `tzpuPico.h/.cpp`, `WiFi.cpp`, `CommandProcessor.h` | Device types `6809` / `6309` (%SK_PROCESSOR%), INF cpuFamily 3 = "pico6809" |
| Web GUI | `webserver/js/configgui.js`, `configdev.js`, `personality.htm` | Structured 6809 partition editor (31 Oct): CPU type / bus mode / read shadow, core, memory map, Open6809 / Dragon32 / Dragon64 drivers with video, System ROMs, DragonDOS (drives 1-4, read-only) and CMT-CAS (pad, record, tape queue) panels, devices with the 6809 cpu.* pins; lossless round trip (only edited fields are written). Persona page lists Base6809 / Dragon 32 / Dragon 64. Verified on pico6809sim (6809sbc) and pico6809-xroar (dragon64) |
| Stage A simulator | `sim/6809/`, `sim/src/bus6809_sim.c`, `sim6809_main.c`, `host_6809sbc.c` | Done: SBC09MON boots on MC6809E and HD6309E, physical and virtual |
| Stage B simulator | `sim/xroar/`, `sim/src/bus6809_xroar.c` | Done: the firmware in an XRoar Dragon 32/64 (XRoar built unmodified, headless). Dragon 32 / 64 BASIC boots to OK and runs typed programs; DragonDOS 1.2a signs on; physical and virtual, MC6809E and HD6309E (`run.sh dragon32 / dragon32v / dragon32-6309 / ... dragon64v-6309`, `sim/xroar/test_stage_b.sh`) |
| `M6809.pio` + target bus layer | `src/M6809.pio`, `src/M6809CPU_bus.inl` (included by `M6809CPU.c`'s target section) | Phase 5 done in emulation (below); not yet on hardware |
| PIO timing bench | `sim/pio6809/` | `make -C sim/pio6809 test`: 36 scenarios (dragontest, SBC09MON, Dragon 32 BASIC from the user's ROM) on the real PIO programs + real bus layer + real read shadow + real core against a modelled Dragon (SAM) host, 0 failures |
| Read shadow (phase 6) | `src/M6809CPU_shadow.inl` (in `M6809CPU.c` and the bench) | Done; persona key `"shadow"`: `"off"` (default), `"on"` or `"verify"` |

**M6809CPU.c.**
- Persona: `rp2350."6809"` array by partition, `"cputype": "6809" | "6809e" | "6309" | "6309e"` (default
  6809e) -> core model + clock mode; `memory`, `drivers`, `device`, `interlink` with the pico6502 keys and
  memory types. `parseJSONStore` captures every file the persona names (driver/interface `rom`, memory
  `file`) into the partition's flash ROM store, so Core 1 never reads the ESP32 at init.
- Routing (`M6809CPU_cycle`, RAM resident): BA/BS added per cycle (SYNC = 10 from `state`, HALT/grant =
  11 from `busAck`). PHYSICAL mode: every cycle goes to the bus, DUMMY included; firmware-served reads
  go out re-kinded DISCARD, writes as written. VIRTUAL mode (a `VIRTUAL` driver or `"busmode"`): only
  PHYSICAL* blocks reach the bus.
- Bus-layer API (`M6809CPU.h`): `busCycle` (WRITE/DUMMY/DISCARD may be queued without waiting; read
  kinds block for their data, so they are the only synchronisation point), `busFlush`, `busLines`,
  `busResetAsserted`, `busHostReset`, `busEnable` (BUSFLOAT), `busAttach`.
- Board: `init_pio` drives GPIO35 (BUSFLOAT) high and configures the control inputs; `cpu_init`
  drives it low once the core is configured. `M6809CPU_detectClock` counts E edges on GPIO31 at boot
  and logs 6809E host vs no clock; `applyCpuModel` warns if that disagrees with `cputype` (JP1 check).
  The live line sampler reads /IRQ /FIRQ /NMI /HALT from GPIO 32-36 directly.
- Not carried from M6502CPU.c: all 6502/BBC bus-timing machinery (ladder, latch, burst, shadow serve,
  pacing). Issue-ahead, burst streaming and shadow serve belong to phase 6, behind the bus-layer API.

**Image sizes (Base6809, RP2350):** release 221,568 B flash / 166,052 B SRAM (32%); `_DBGSH` 316,288 B
flash / 182,128 B SRAM (35%).

**Stage B (phase 4).**
- The PICO6809 CPU: XRoar's own MC6809/HD6309 part with its `run()`/`reset()` replaced (a link-time
  wrap of `part_create`). XRoar's thread lends the machine to the firmware's unmodified Core 1 loop, and
  each descriptor becomes exactly one `mem_cycle`:
  - READ / FETCH / OPERAND / VECTOR / DISCARD read the address;
  - DUMMY and HALT/grant cycles read $FFFF;
  - WRITE writes.

  The machine is handed back once per XRoar run slice, never per cycle.
- VIRTUAL mode: core cycles served from PSRAM are passed to the Dragon as idle $FFFF cycles, so the host
  runs 1:1 with the core (`PICO6809_VPAD` scales it).
- Details: `sim/6809/README.md`, "Stage B".
- Verified against XRoar's own core on the same machine (`PICO6809_NATIVE=1`), with a self-written test
  ROM (`sim/xroar/dragontest.asm`) and the real ROMs:
  - screens, IRQ counts and cycle counts identical;
  - the full bus trace (R/W, address and data of every cycle; 2.68M cycles with keyboard input)
    identical on both CPUs.

Stage B findings (both fixed, 30 Oct 2026):
1. **Interrupt latching was per instruction, now per cycle.** `M6809.c` used to sample /IRQ and /FIRQ
   once per instruction; the real chip and XRoar latch them on every bus cycle, so the FS IRQ that rises
   during the $FFFF dummy of `LDA $FF00` was taken one instruction late.
   - The core now reproduces XRoar's latching for lines changing at ANY cycle: IRQ/FIRQ latched as of
     each cycle (the last latch before the end of an instruction goes active), NMI edges OR-accumulated
     with the arming rule, HALT read at the boundary and after each SYNC/CWAI idle cycle, the NMI edge
     flag dropped where XRoar drops it (at NMI dispatch, after the stacking).
   - Two sampling contracts (`linesCaps`, `M6809.h`): by default the sampler runs before every bus cycle
     (exact with any bus layer); with `M6809_LINECAP_NMIEDGE` the bus layer latches /NMI edges in
     hardware (the PIO edge catcher) and reports them as `M6809_LINE_NMIEDGE`, and the core samples only
     at each step start, before each LIC (last) cycle and at a few explicit points - about two
     `busLines()` per instruction, bus-identical. The target PIO layer should declare the latter in
     `busAttach`.
   - The host suite (`src/test/M6809`) now changes the lines at random bus cycles mid-instruction, in
     both contracts, plus targeted cases; stage B's default bus trace equals XRoar's.
2. **VRAM writes through in VIRTUAL mode.** `M6809CPU_cycle` sends VRAM writes to the host in both modes
   (reads stay local). The Dragon virtual personas map $0400-$1DFF (text screen and BASIC's four default
   PMODE pages) as VRAM.

**Phase 5 (the PIO bus), as built.** Verified on `sim/pio6809`, the cycle-accurate PIO emulator, against a
modelled Dragon. Details and tables: `sim/pio6809/README.md`.
- **What runs.**
  - The real `M6809.pio` and the real bus layer: init, attach, busCycle, busFlush, busLines, busEnable and
    detectClock, through pioemu's SDK adapter. `M6809CPU.c`'s target section is now just
    `#include "M6809CPU_bus.inl"`.
  - The real `M6809.c` running a Dragon-like test ROM (slow / address-dependent / fast SAM phases, IRQ,
    FIRQ, NMI pulses, HALT, SYNC, CWAI) and SBC09MON.
  - Sysclk 250, 300 and 340 MHz; four board corners; 1, 1.5 and 2 MHz parts; 6809 mode with generated E/Q
    and MRDY.
- **Verified.** The host's cycle stream equals the core's descriptor stream, with ground truth from the
  address SM's own drive per E cycle. Every other cycle is a `$FFFF` late-dummy, with no other address ever.
  Data, SAM-register access counts and the NMI count are all correct, with no contention.
- **Minimum socket margins**, Dragon at 300 MHz, typical board:

  | tAQ | tAH | read setup | read hold | read vs '245 close | write setup | write vs SAM CAS |
  |---|---|---|---|---|---|---|
  | 6.7 ns | 16.7 ns | 63 ns | 23 ns | 17 ns | 187 ns | 60 ns |

  The worst corner (250 MHz, slow board) has a tAQ margin of 2.0 ns.
- **Late-dummies** are a cliff in C turnaround (capture → next push), at about window close − 45 ns:
  - about 40 ns with the Dragon-safe 85 ns close;
  - about 180 ns with a 220 ns close (`M6809CPU_busSetTiming`, slow-only hosts).
  - Over the cliff every read costs one late-dummy: 32% of bus cycles, ≈68% of a real Dragon. The estimated
    C cost (~150 ns per descriptor + ~100 ns after a read) is over it.
  - Phase 6 (below) removes them.
- **Board-inherent findings** (no firmware fix):
  - The '245 opens only at E rise, so write data reaches the socket about 10 ns after E rise, later than a
    real 6809E's Q rise + tDDQ.
  - Write data is actively held only 6-16 ns past E fall (gate + '245 disable), against tDHW 30 ns; bus
    capacitance holds it after that.
- **Images.** Base6809 builds with 0 warnings: release 246,656 B flash / 184,608 B SRAM; `_DBGSH` 341,368 B
  / 201,140 B. The SRAM figure includes others' concurrent `devices.c` growth; the bus layer itself is about
  1.5 KB of SRAM.

**Phase 7 (the Dragon personas and their virtual devices), as built.** Verified in stage B
(`sim/xroar/test_stage_b.sh`, against XRoar's own core and its own DragonDOS cartridge).
- **Personas.** Driver names `Dragon32` / `Dragon64` (or `Dragon` + `"model"`), in the new `Dragon6809`
  firmware model (`INCLUDE_DRAGON6809_DRIVERS`; Base6809 is unchanged). Driver `"type"` PHYSICAL / VIRTUAL,
  `"rom"` = the BASIC ROM(s) for virtual mode (D64: [0] 32K mode, [1] 64K mode), `"video"`, and an `"if"`
  array with the two virtual cards `DRAGONDOS` and `CMT-CAS`. ESP32 personas: `Base6809`, `Dragon-32`,
  `Dragon-64` (9 pairings, `esp32/personas/generate_combos.sh`); the sim's `run.sh` writes the same shape
  (`PICO6809_PERSONA=dragon`, implied by `DRAGON_VDOS` / `DRAGON_CAS` / `DRAGON_CASREC`).
- **What a physical pico must do.** Nothing for RAM/ROM/I/O (the Dragon's own), but it shadows the SAM (writes
  to $FFC0-$FFDF) because a virtual DOS ROM at $C000 must step aside while a Dragon 64 is in map type 1 (64K
  RAM), and it shadows PIA1 for the cassette and the cartridge FIRQ (below).
- **Virtual mode.** RAM (64K, bank 0) and ROM from PSRAM; the I/O page $FF00-$FFDF stays on the bus. The persona
  does the SAM's and the D64's job: TY=0 RAM/ROM/cartridge, TY=1 64K RAM, P1 paging, $FFE0-$FFFF always the
  selected ROM's last 32 bytes (the SAM's vector routing), PIA1 PB2 = ROM select (input = pull-up = 32K ROM).
  Verified: D64 `EXEC 48000` to 64K BASIC, `PRINT MEM`, programs; screens equal to XRoar, physical and virtual,
  with and without the virtual DOS (in physical mode its ROM steps aside in map type 1, as the cartridge does).
- **Video (the VRAM type, now written through).** `"video": "track"` (default): the SAM shadow gives the
  displayed RAM (F x 512, the size of the V mode); each 512-byte block becomes VRAM when first displayed, is
  copied PSRAM -> Dragon once at that moment, and stays VRAM (sticky) - so a page-flipping program pays one
  copy per page, ever (blocks below $0400 drop back to RAM when the display leaves them). Verified with a
  PMODE 4 page-flip program (PCLEAR 8, pages 1 and 5): the displayed RAM read back from the Dragon equals
  XRoar's own run, with 38,977 bus writes in virtual mode against 1,202,217 in physical. `"all"` = every RAM
  write goes to the host; `"none"` = no host display.
- **Physical snoop** (new, `M6809CPU.h`): a memio handler on a PHYSICAL address is called after the host cycle;
  on a read its value replaces the host's byte, on a write it sees the byte. Its cost on the hot path is one
  SRAM bitmap test per PHYSICAL cycle (a handful of instructions; measure it in phase 6 with the rest). That is how PIA1 reads get the
  virtual bits merged without a second cycle. Two other framework additions: the `t_VirtualFuncMap` config
  column (a persona parses its own JSON keys while the persona JSON is alive) and `g_m6809StartHold` (Core 1
  does not start the CPU until a persona's Core 0 start-up job has finished - the disc images loading).
- **Virtual DragonDOS** (`DragonDOS.c`). The DOS ROM (8K at $C000, mirrored to $FEFF) from the flash store,
  the WD2797 at $FF40 (mirror $FF50), the latch at $FF48 (b0-1 drive, b2 motor, b3 single density, b5 NMI
  enable), 4 drives of `.vdk` / `.dsk` (JVC) images read whole into PSRAM (768K slot each) by a Core 0 job at
  boot, written back per 256-byte sector (`MSG_WRITE_SECTOR`, from the driver poll), DSKINIT grows the image
  (cylinders, and a 1-head VDK to 2 heads). No host cartridge may be fitted. The chip runs in emulated time:
  its clock is the core's E-cycle counter, its byte timer the core's device timer 1, its engine tick device
  timer 2 - so it takes the cycles it takes on a Dragon in either bus mode.
  - **WD2797 = a `WD177x.c` variant** (`WD177X_2797`), backward compatible for the BBC's 1770: status bit 7 is
    NOT READY (READY tied high) instead of MOTOR ON, no spin-up / motor timeout (the latch has the motor), the
    side from the Type II/III U bit (SSO), Type I bit 5 not reported, and the bytes follow the disc's byte clock
    (one byte time after the previous DRQ, not after the host's access - without it a Write Track came out short
    and DSKINIT left tracks unformatted), and Write Track formats blank media (no formatted-track check - the
    second side of a one-head image). Also fixed for every variant: a byte loaded after the index ended a
    Write Track, before its completion fired, re-armed the command.
  - **FIRQ / PIA1 CB1.** The cartridge CART line is PIA1 CB1 on a real Dragon; the pico cannot drive the host
    PIA's CB1. Disassembly of DragonDOS 1.2a (`C2D0`-`C380`): CRB = $37 (CB1 IRQ enabled, rising edge), the
    first DRQ is polled with `LDA <$23 / BMI` (DP = $FF), then each byte is `SYNC / LDA <$43 (data) / LDB <$22`
    (reading PRB clears the flag) with FIRQ masked - SYNC wakes on /FIRQ whatever the mask. So the persona
    models that one PIA flag: CRB shadowed from the $FF23 writes (which still reach the host PIA), a DRQ edge
    of the CRB bit 1 polarity sets the flag, the flag is ORed into bit 7 of every $FF23 read, a $FF22 read (data
    register selected) clears it, and flag AND CRB bit 0 is a soft /FIRQ line (`g_m6809DrvLines`). The DOS's
    FIRQ vector ($010F -> `TST $FF21 / TST $FF23 / RTI`) is untouched. NMI: INTRQ AND latch b5 drives a soft
    /NMI level; `M6809CPU_lines` turns a rising soft NMI into `M6809_LINE_NMIEDGE` (the NMIEDGE contract
    ignores the level).
  - **Verified** (dragon32, MC6809E, physical): DSKINIT on a blank 40-track VDK then DIR = `175104 FREE BYTES`;
    the screen, the NMI count (919 = XRoar) and **the written image, byte for byte**, identical to XRoar's own
    DragonDOS on the same blank image (DRQ edges 452,336 vs XRoar's 453,256 FIRQ edges - the format's index
    timing). SAVE / NEW / LOAD / RUN on the formatted image: screen and image identical to XRoar on dragon32,
    dragon32v, dragon32-6309 and dragon64v-6309. `DSKINIT 2,2` (double-sided, drive 2) on a one-head VDK:
    the image grows to two heads and comes out byte-identical to XRoar's (dragon32v); a headerless JVC .dsk
    formats to the same sector data. `"trace": 1` on the interface logs the chip's commands and results from
    the driver poll (`DRAGON_VDOS_TRACE=1` in run.sh).
- **Virtual cassette** (`DragonCMT.c`). Play: the .cas bytes as the Dragon's tone, a '0' = 813 E cycles, a
  '1' = 435 (XRoar's CAS timing), each as LOW then HIGH halves; the position is a function of the core's E-cycle
  count while the motor (PIA1 CA2) runs, computed when $FF20 is read and merged into bit 0 of the host's byte
  (both bus modes) - exact for the ROM's cycle-counted bit timing at any core speed. At each motor-on in or
  before a leader, `"pad"` ms (default 500) of synthetic $55 cover BASIC's motor delay. The `"param"` files
  are a queue (the next loads when one ends at a motor stop; a rest of only $55 counts as ended). Record: DAC
  writes ($FF20, data register) are decoded while the motor runs (the ROM's sine rises through $80 at each bit
  start and falls half way: rise-to-fall < 300 cycles = '1'), aligned on the first $3C after a leader, and the
  recording is written to `"record"` at each motor stop (`MSG_WRITE_FILE`).
  - **Verified**: CLOAD + RUN of an ASCII BASIC program and CLOADM + EXEC of a machine-code title routine from
    a two-file queue: screens identical to XRoar's own core playing the same bytes (`-no-tape-fast`), on
    dragon32, dragon32v, dragon32-6309, dragon64v-6309. CSAVE into the recording: XRoar's own core CLOADs the
    pico's .cas and RUNs it; the physical and virtual recordings are byte-identical. (The user's .cas
    collection was unreachable - the VMware share was down - so the test media are generated by
    `sim/xroar/make_cas.py` and checked against XRoar first.)
- **Images** (0 warnings, at the time of writing - other work is landing concurrently): Dragon6809 release
  265,072 B flash / 264,208 B SRAM, `_DBGSH` 359,304 / 280,616; Base6809 (no Dragon code, no WD177x)
  234,632 / 245,464 and 330,016 / 261,868.
- **Not done / open.** The Dragon 64 ACIA stays the host's (physical, both modes); no MMC-style storage; the
  web GUI has no Dragon editor (6809 partitions are still shown as a notice) and no disc/tape swap at run time
  (images and tapes come from the persona at boot); single-density discs are not served (DragonDOS formats
  double density only); the cassette timing is in E cycles, so a program that runs the SAM fast during a
  load would see the tape too fast; the PSRAM layout assumes the 6809 persona owns the whole 4MB pool
  (`Dragon.h`). The FS IRQ edge counts over a long DSKINIT differ from XRoar's (Type I verify and the restore
  at TR00 take no rotational / step time in the WD177x model), without any effect on the results.

**Phase 6 (speed), as built** (design in 4.3, "as built"; tables in `sim/pio6809/README.md`):
- **Pieces.**
  - The read shadow (`M6809CPU_shadow.inl`, the PHYSICAL route of `M6809CPU_cycle`), with lazy fill,
    write-through, the Dragon/CoCo coherency rules, a verify mode, and Core 0's physical accesses kept
    in step.
  - The line contract on the target: `busAttach` sets `M6809_LINECAP_NMIEDGE | M6809_LINECAP_POSTLIC`
    (POSTLIC in PHYSICAL mode only); the NMI catcher is reported as `M6809_LINE_NMIEDGE`.
  - The POSTLIC mark: FIFO bit 31 → PIO0 irq 6 at the drive; `busLines` samples there.
  - Next-read speculation, dummy absorption, and a capture ring (in-order matching of WANT / SKIP /
    VERIFY captures by address).
  - `M6809CPU_linesPeek` / `M6809CPU_busLinesPeek` for dbgsh. The register view used to swallow NMI
    edges; it now consumes nothing, and it shows the shadow / speculation counters.
- **Core change (additive)**: `M6809_LINECAP_POSTLIC`, the `M6809_DESC_SAMPLE` descriptor bit and the
  internal SMP flag that replaced `LATCH_LAST()`. The latch-critical cycles are out of line (`busSampled`),
  which made the core about 2 KB smaller. The plain `cycle()` contract is unchanged.
  - `make -C src/test/M6809 run`: 0 failures, with POSTLIC episodes in the differential run and in the
    targeted line tests.
  - Every LIC read is checked to be followed by a read at the PC (the speculation's premise): 20M held,
    0 misses outside HALT.
- **Measured** (bench; C cost modelled: 150 ns per core cycle + 100 ns after reads, 0-60 ns jitter, 2 µs per
  1024 cycles):

  | Workload | Shadow | Late-dummies | Speed vs a real Dragon |
  |---|---|---|---|
  | dragontest | off | 30.7% | ~69% |
  | dragontest | on | 0.7% | 99.3% |
  | Dragon 32 BASIC cold start to OK, SAM slow | on | 0.3% | 99.7% |
  | Dragon 32 BASIC cold start to OK, SAM address-dependent | on | 0.4% | 99.6% |
  | Dragon 32 BASIC cold start to OK, SAM fast | on | 0.6% | 99.4% |

  - The same at 250 / 340 MHz and at every board corner.
  - The cliff is gone: flat to ~400-500 ns per descriptor in fast mode and beyond 600 ns in slow mode.
- **Margins**: every socket margin and check as in phase 5: 1021 checks in `make test`, 3912 in
  `make report`, 0 failures.
- **Coherency**: `PICO6809_SHADOW=verify sim/xroar/test_stage_b.sh` gives 0 mismatches over 170M
  shadow-served reads. That run covers XRoar's Dragon 32/64 (BASIC, DragonDOS, the Dragon 64's 64K mode,
  virtual DOS and cassette) on both CPUs.
- **Images** (Base6809, 0 warnings):

  | Build | Before (flash / SRAM) | After (flash / SRAM) |
  |---|---|---|
  | release | 232,216 / 170,632 B | 234,632 / 245,464 B |
  | `_DBGSH` | 326,968 / 187,116 B | 330,016 / 261,868 B |

  - The SRAM growth is the shadow (64 KB) + its validity bitmap (8 KB) + ~1.3 KB of bus layer / routing.
    The core's RAM text shrank by ~2 KB.
- **Not done / open:**
  - Instruction-stream bursts and a core issue/collect split were not needed.
  - Strict AVMA still pays a late-dummy per instruction.
  - The shadow is off by default: the physical Dragon personas must set `"shadow": "on"` (or `"verify"`
    for bring-up).

**Next:**
1. Phases 5 and 6 on hardware: busdiag on the bench, then the Dragon boot.
   - Watch the open risks in `sim/pio6809/README.md`: E glitches, the read-sample corner, write hold, the
     SAM decision point.
   - Bring up the shadow in verify mode first. Then measure the real C cost per descriptor (pcprof)
     against the sweep.
2. Phase 7 on hardware: the Dragon6809 firmware with the virtual DragonDOS (no cartridge fitted) and cassette;
   then the web GUI's Dragon editor and run-time disc / tape changes.
