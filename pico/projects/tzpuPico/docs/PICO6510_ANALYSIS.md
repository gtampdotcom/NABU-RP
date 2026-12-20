# PICO6510: can the pico6502 PIO programs drive a 6510?

Analysis of the PICO6510 v2.3 board (`/mnt/hgfs/CAD/PICO6510`, 30 Oct 2026) against the pico6502
firmware (`src/M6502.pio`, `src/M6502CPU.c`). The pin map was taken from the PCB pad nets. The saved
`PICO6510_v23.kicad_pcb` is out of date (see Board issue 1), so the analysis uses the newer autosave,
`_autosave-PICO6510_v23.kicad_pcb`.

## Verdict

**The bus engine carries over unchanged: no new bus state machines are needed.** `m6502_addr`,
`m6502_data`, `m6502_latch`, `m6502_cycle`, `m6502_irq` and `m6502_nmi` all work for the 6510, which
has the same bus cycle, the same RDY behaviour and the same NMOS core as the 6502. M6502.c already
implements every undocumented opcode, and C64 software depends on them.

That holds only if one net swap is made on the RP2350 before the PCB is fabricated (Board issue 2).
As drawn, the PHI2 timing reference that every bus SM waits on is not visible to PIO0. On top of the
swap, the firmware needs one new 5-instruction clock program, some pin-configuration changes, two
6502-only SMs left unloaded, and Core 1 code for the P0-P5 I/O port.

## Pin map: 6502 board vs 6510 board

| GPIO | PICO6502 v2.3 | PICO6510 v2.3 | Consequence for the 6502 firmware |
|---|---|---|---|
| 0-15 | A0-A15 | A0-A15 | same |
| 16-23 | D0-D7 | D0-D7 | same |
| 24 | R/W | R/W | same |
| 25 | SYNC (out) | **P0** | addr/cycle SMs `set pins` R/W+SYNC (count 2) would toggle P0 (LORAM). Use count 1. |
| 26 | CLK1_IN (PHI1 return) | **P1** | 6512-only use (rdyclk output). Must not be loaded. |
| 27 | ~OE_CLK | ~OE_CLK | same (enables the PHI2 output buffer) |
| 28 | DBE (in) | **P2** | `M6502CPU_busReleased()` would read CHAREN as DBE. Disable it. |
| 29 | **CLK2_IN (PHI2 return)** | **P3** | **Every bus SM waits on this pin.** On the 6510 board there is no PHI2 return below GPIO32. |
| 30 | ~SO (in) | **P4** | `m6502_so` would turn the cassette-sense line into Set Overflow. Do not load it. |
| 31 | CLK1 (out) | **P5** | `m6502_clock_6502` drives CLK1+CLK2 (set base 31, count 2), so it would run the cassette motor line at 1MHz. Needs a new program. |
| 32 | CLK2 (out) | CLK2 (out, PHI2) | PHI2 output only. PHI1 does not exist on the 6510. |
| 33 | ~IRQ | ~IRQ | same |
| 34 | RDY | RDY | same (C64 BA) |
| 35 | PHI0 in | PHI0 in | same |
| 36 | ~NMI | ~NMI | same |
| 38 | ~RES | ~RES | same |
| ESP32 IO pin 43 | DBE_OVR | AEC_OVR | both force the bus buffers on |

AEC (socket pin 5) feeds only the U13 NOR: `~EN = NOR(AEC, AEC_OVR)`. It tri-states A0-A15 and,
through U11 gate 2, R/W. It does not reach a GPIO, so the firmware cannot see it. On the C64 that is
acceptable: the VIC-II lowers BA (= RDY) three cycles before it takes the bus with AEC in PHI2, so the
existing RDY handling halts the CPU first. In PHI1, AEC is low on every cycle, which simply keeps the
address buffers off while the firmware sets up the next address. The 6510 behaves the same way.

## Board issues (all fixable while the PCB is still being edited)

1. **Save the PCB.** In the saved `PICO6510_v23.kicad_pcb`, U11 is the new 74AHCT125, but R69/R70
   still sit on the stale nets `Net-(U11-O1a)` / `Net-(U11-O0b)` left over from the old 244 symbol.
   That means **PHI2 and R/W never reach the socket.** The autosave already has R69=`PHI2_OUT` and
   R70=`RW_OUT`; save the board so the real file has them.

2. **Swap GPIO29 and GPIO32 (CLK2 and P3).** PIO0, which holds `m6502_addr`, `m6502_data` and
   `m6502_latch`, has GPIO base 0 and sees only GPIO0-31. PIO1 and PIO2 have base 16. Every bus SM
   synchronises on `M6502_PIN_CLK2_IN` = 29, and on this board PHI2 exists only at GPIO32. With the
   swap:
   - PIO2 (base 16) reads PHI0 on GPIO35 and drives PHI2 on GPIO29. This is the same pattern the
     6512 repeater (`m6502_clock_6512`) already uses to drive GPIO29 from PIO2.
   - PIO0 and PIO1 wait on GPIO29 exactly as today. **`M6502.pio` keeps every bus program and every
     `.define` as it is.**
   - P3 (cassette write) moves to GPIO32. It is a software-driven port line, so its GPIO number
     doesn't matter.

   Skipping the swap means re-synchronising PIO0 through RP2350 cross-PIO IRQs (`irq next/prev` from
   the PIO2 clock SM). That rewrites the sync points of the address, latch and data SMs, which are
   the most heavily tuned code in the 6502 port. Not recommended.

3. **Add a 10K pull-up on V6510.R/W (RP2350 side, to 3V3).** U11's R/W gate is enabled whenever AEC
   is high, including while the RP2350 boots and its pads sit at their reset pull-down. During that
   time the C64 would see R/W low (a write) in every PHI2 for 1-3 seconds. Most of those writes only
   scribble RAM, which the KERNAL clears, but the floating address can land in VIC/SID/CIA space (the
   P0-P2 pull-ups leave I/O mapped in). Pulling R/W up makes every boot-time cycle a read. The 6502
   board avoids this because PHI2 is gated off there.

4. **Add a 10K pull-down on socket PHI2 (`PHI2_OUT`).** `~OE_CLK` is pulled up, so the PHI2 output is
   tri-stated until the firmware enables it, which is correct. But the C64 has no pull on PHI2: the
   PLA, CIAs and SID would see a floating clock during boot. A pull-down holds it low.

5. **The P0-P5 level shifter (U15, TXS0108E) needs a bench check.** The TXS family is auto-direction
   and is specified for lightly loaded CMOS. On the C64, P0-P2 have pull-ups, and P5 drives the
   cassette motor transistor through a resistor. Both are loads TI warns about for these parts. Check
   it on a real C64: P0-P2 must reach a solid VOL and VOH against the pull-ups, and P5 must switch the
   motor. If either fails, the usual fix is a fixed-direction buffer per bit driven from the DDR.
   There are no spare GPIOs for direction pins, so that would mean an open-drain output plus a
   pull-up for the lines whose C64 circuit tolerates it.

### Status after the board update (30 Oct 2026, saved PCB checked)

- Issue 1: done. R69/R70 are on PHI2_OUT/RW_OUT.
- Issue 2: done. CLK2 (φ2) is on GPIO29 (pad 37) and P3 on GPIO32 (pad 40).
- Issue 4: done. R83 10K to GND is on PHI2_OUT, the buffer output, which is right: that gate is
  disabled (`~OE_CLK` pulled up) during boot.
- **Issue 3: not yet effective.** R84 (10K to +5V) sits on `RW_OUT`, the buffer **output**. During
  boot U11's R/W gate is *enabled* (~EN follows AEC), so the buffer actively drives its output from
  GPIO24, which the RP2350 holds low with its pad pull-down. A pull-up on the output can't override
  an enabled driver, so the C64 still sees a write in every PHI2 while the pico boots. **Add the 10K
  pull-up on `V6510.R/W` (GPIO24, buffer input) to +3V3.** R84 can stay; it only matters when AEC
  has disabled the buffer.
- Issue 5: the fallback if the bench shows the TXS0108E failing is a 74AHCT244 with fixed C64
  directions and P4 as a plain input.

## Firmware work (small, inside the existing 6502 model)

- New persona value `"cputype": "6510"` (`M6502_MODEL_MOS_6510`), alongside 6502/6512. Same core,
  same timing.
- `m6502_clock_6510`: PHI2 follows PHI0 on a single pin (set base 29, count 1), the PHI2 half of
  `m6502_clock_6502`. Loaded on PIO2 in place of the 6502 clock program.
- Set pins drop to count 1 wherever `M6502_PIN_RNW, 2` is configured (addr, cycle and the inline
  copies). SYNC does not exist on the 6510.
- Do not load `m6502_so` or any of the 6512 programs (`rdyclk`, `latch_6512`, `fly`, `early`).
  `M6502CPU_busReleased()` returns "bus ours" for a 6510.
- **On-chip I/O port.** `$0000` is the DDR and `$0001` the data register. Core 1 drives the GPIOs
  directly: output bits by `gpio_put_masked` and direction by `gpio_set_dir_masked` from the DDR, so
  no PIO is needed. Reads return the pin state for input bits and the latch for output bits. Bits
  6-7 exist internally only. The bus cycle for $00/$01 must still run externally: a real 6510 puts
  the address and R/W on the bus, and the RAM underneath is written with whatever the VIC left on
  the data bus. A few demos rely on that.
- Board header: a `BOARD_PICO6510` define for the pin numbers that differ (P0-P5 at 25, 26, 28, 30,
  31, 32). `M6502.pio` itself is unchanged now that Board issue 2 is done.

## Later (not needed for physical mode)

The C64's memory map is decided by the host PLA, from P0-P2 plus the cartridge lines /GAME and
/EXROM. The pico can see P0-P2 (it drives them) but not /GAME or /EXROM, so a "virtual" C64 mode that
serves RAM/ROM from PSRAM can only shadow safely what the PLA equations make cartridge-independent.
Physical mode, where every access goes to the host bus, is unaffected.

## Implementation (30 Oct 2026)

Selected at **runtime** by `"cputype": "6510"` in the partition's `6502` object, not by a build define:
every pin that differs is set up in C, and `M6502.pio`'s bus programs and defines are unchanged, so one
firmware image runs both boards. The persona must say 6510; a 6502 persona on a PICO6510 board drives
GPIO25/31/32 as SYNC/PHI1/PHI2 (P0/P5/P3 - LORAM, cassette motor, cassette write) and waits on GPIO32 in the
gated-op path, so it does not work.

| Piece | Where | What |
|---|---|---|
| Model | `M6502CPU.h` `M6502_MODEL_MOS_6510` (0x08), `M6502CPU_configFromJSON` | NMOS core (M6502.c unchanged, undocumented opcodes as before). `dbeoverride` defaults **false** (the ESP32 pin is AEC_OVR on this board; forcing it would drive the address bus under the VIC-II); an explicit `true` is honoured with a warning. The DBE edge sampler is skipped (GPIO28 = P2). |
| PHI2 | `M6502.pio` `m6502_clock_6510` (7 instructions, PIO 2) | PHI2 follows PHI0 (jmp pin GPIO35) on one set pin, GPIO29, with exactly the edge placement of `m6502_clock_6502` (fall 1 cycle after PHI0's fall is seen, rise 3 cycles after its rise). It replaces the 9-slot 6502 clock program, so PIO 2 needs no extra space. Input synchronisers are left as in 6502 mode. |
| Bus SMs | `m6502Apply6510()` in `M6502CPU.c` | The addr (PIO 0) and cycle (PIO 1) SMs' SET group becomes R/W alone (`pio_sm_set_set_pins(..., RNW, 1)`), so every `set pins` that carries SYNC - in `m6502_addr` and the engine's pushed words (`0xE003`) - can only move R/W. The cycle SM's raw waits move from CLK2 (GPIO32) to GPIO29 (`0x208D/0x200D/0x240D`, as on a 6512). `m6502_so` is unloaded and pio_1 flag 6 cleared. None of the 6512 programs are loaded. ~OE_CLK goes low at the end, as in 6502 mode. |
| Boot window | `M6502CPU_init_pio` | SYNC, CLK1 and CLK2 (GPIO25/31/32) are no longer given to the PIO at power-on: they are pulled-down inputs (the pads' own reset state) until `M6502CPU_applyCpuModel` knows the board. The 6502/6512 branches then connect SYNC to PIO 0 and the 6502 branch CLK1/CLK2 to PIO 2 as before. On the 6502 board nothing changes outside the chip: U7's clock half is tri-stated by ~OE_CLK until then, and SYNC was driven low before and is pulled low now. On the 6510 board the cassette motor is no longer clocked during boot. |
| Bus release | `M6502CPU_busReleased` | Always "bus ours" for a 6510 (GPIO28 is P2; AEC reaches no GPIO). |
| I/O port | `M6502CPU.c` before `M6502CPU_readByte` (`m6502PortRead/Write/Drive`, `M6502CPU_port6510Init`) | `$0000` = DDR, `$0001` = data. A write updates the register and drives the pins: values by `gpio_put_masked`, then directions by `gpio_set_dir_masked` (P3 on GPIO32 through `gpio_put`/`gpio_set_dir`). A read of `$0001` returns the latch for output bits, the pin for input bits P0-P5, and the latch for bits 6-7. `/RES` (`M6502CPU_reset`) clears the DDR; the latch keeps its value. Pins start as SIO inputs with no pull. |
| Where the port hooks in | `M6502CPU_readPhysicalMem` / `writePhysicalMem` (board and `sim/src/bus6502_sim.c`), `M6502CPU_readMem` / `writeMem` (block 0 in PSRAM), `M6502_PORT6510_RD/WR` in `M6502CPU.h`, gate `M6502_FEAT_PORT6510` | One `address < 2` compare per call of these out-of-line bus functions - **nothing in the inlined data-access wrappers**. A first version tested in `M6502CPU_readByte/writeByte`; that is ~135 inlined sites in `m6502_run` and overflowed on-chip RAM by ~800 bytes in `BBC6502_*_DBGSH`. The shadow is the only inline route around those functions, so `$0000/$0001` are never filed in it while the port is armed (`m6502ShadowFill/Write`). A read re-enters `readPhysicalMem` once with `g_portBusCycle` set to run the bus cycle. A membank tag was rejected: block 0's entry is rebuilt by ~240 remap sites across the drivers and the tag would silently be lost (the VIRTUAL window needs `M6502CPU_virtTag` discipline for that reason). Not covered: VIRTUAL-mode RAM (no 6510 persona arms it) and opcode/operand fetches from `$0000/$0001`. |
| Debug shell | `busdiag` signal dump | Adds a "6510 I/O port" line (DDR, latch, pin levels, what `$01` reads) and says that the SYNC..PHI2 rows are the port pins on this board. |
| Simulator | `sim/src/bus6502_sim.c`, `sim/run.sh apple1-6510` | The sim's `applyCpuModel` arms the port (same firmware code, simulated GPIOs). `apple1-6510` is the Apple I host with cputype 6510: on its terminal the Woz monitor's `0.1` shows the DDR and port, `0: 2F 37` programs them. |
| GUI | `esp32/webserver/js/configgui.js` | "6510" in the CPU Type list; DBE Override defaults off for it. Needs a filepack rebuild to reach a board. |

**The bus cycle for `$0000/$0001`.** It still runs, as on the real part: a read drives the address with R/W
high through the normal path (the bus value is discarded and the port answers); a write drives the address
with R/W low. A real 6510 does not enable its data drivers for these two addresses, so C64 RAM there latches
whatever the VIC-II left floating; the PIO write envelope always drives the data bus, so here the RAM gets
**the value written**. The difference is visible only to software that reads RAM `$0000/$0001` back through
the VIC (the "$00/$01 bleed" trick some demos use). Opcode/operand fetches from `$0000/$0001` are not
redirected to the port.

**Not done / follow-up**

- A C64 persona in `esp32/personas/generate_combos.sh`: the 6502 personas are generated as every
  machine-pair combination with per-machine about-texts and GUI blurbs, so a new machine regenerates the
  whole set and bumps the filepack - left for a deliberate persona change. A minimal partition entry is
  `{ "cputype": "6510", "core": {...}, "memory": [], "drivers": [ { "name": "Open6502", "enable": 1 } ] }`
  with `"dbeoverride"` absent or false.
- Hardware: untested. Bench checks still open from the board review - the R/W pull-up on GPIO24 (Issue 3)
  and the TXS0108E against the C64's P0-P2 pull-ups and the motor transistor (Issue 5).
- VIRTUAL C64 mode (PSRAM serving RAM/ROM by the PLA map) - see "Later" above.
