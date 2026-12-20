# picoZ80 Simulator (`pZ80sim`) — Design & Implementation Plan

**Status:** Proposal / plan — not yet implemented
**Author:** Philip Smart / Claude analysis
**Date:** August 2026
**Target:** `projects/tzpuPico/sim/`

---

## 1. Goal

Build a **single desktop application** that runs the real, unmodified picoZ80 firmware C
sources — **both the RP2350 side and the ESP32 side** — natively on Linux/macOS/Windows,
socketed into a **real emulated Sharp machine** (a Common Source Code Project VM core),
with a **Tcl/Tk GUI** for visualisation and debugging.

One process, six threads:

| Thread | Role |
|---|---|
| `main` | Tcl/Tk GUI + virtual host board timing |
| `rp0` | RP2350 **Core 0** — management loop (`main()` service loop, USB/CDC, ESP services, intercore queue) |
| `rp1` | RP2350 **Core 1** — `Z80CPU_cpu()` Z80 emulation loop |
| `esp0` | ESP32 **PRO_CPU** — FreeRTOS tasks affine to ESP32 core 0 (SPI-slave `CommandProcessor`, `IO`) |
| `esp1` | ESP32 **APP_CPU** — FreeRTOS tasks affine to ESP32 core 1 (WiFi / web server / SD) |
| `io` | PTY/TCP pumps for the 4 virtual USB CDC channels |

The firmware sources compiled are **the same files** both real builds use — RP2350:
`Z80CPU.c`, `dbgsh.c`, `ESP.c`, `FSPI.c`, `drivers/**`, `model/BaseZ80/main.c`;
ESP32: `tzpuPico.cpp`, `CommandProcessor.cpp`, `SDCard.cpp`, `FSPI.cpp`, `IO.cpp`,
`NVS.cpp`, `WiFi.cpp`. A change tested in the simulator is a change tested in the
firmware, on both MCUs, **including the SPI/IPC link between them**.

### What this buys us

* **Regression tests in CI** — boot every persona to its prompt, headlessly, on every commit
  (slots straight into the existing Jenkins picoZ80 pipeline).
* **Visibility we cannot get on hardware** — a live bus-cycle trace, a live picture of
  `_membankPtr` (the memory-map array), the intercore queues, decoded IPC frames, the
  ESP32 FreeRTOS task list.
* **The full RP2350 ↔ ESP32 link under test** — `FSPI.c` master, `FSPI.cpp` slave, the
  real `ipc_protocol.h` frames, CRC32 both sides, burst transfers, the HS handshake, OOB
  UART resets, reverse commands. Protocol regressions get caught before a reflash.
* **An accurate host machine for free** — CSP already implements MZ-80K/A/1200, MZ-700/800/1500,
  MZ-80B, MZ-2000/2200/2500 and X1/turbo, with real video, PCG, sound, keyboard,
  cassette and FDC. The picoZ80 drops into its Z80 socket. Essentially the whole Sharp
  persona set, without hand-writing a single board.
* **The web GUI testable in a browser** against the simulator, over virtual WiFi *and*
  USB NCM, with the real `WiFi.cpp` handlers serving the real `webfs/` files — including
  the NCM connect/backoff ladder, which runs on virtual time so a 60-second retry cycle
  completes in milliseconds.
* **Deterministic replay** — same input, same T-state sequence, every run. Heisenbugs in
  driver state machines become reproducible.
* **Fast edit/test loop** — seconds, not "rebuild two firmwares, reflash, power-cycle the MZ".

### What it explicitly does *not* buy us

Be clear about this up front, because it shapes where effort should go. The simulator
finds **logic** bugs. It does **not** find the class of bug that has dominated this
project's history:

* PIO instruction-stream timing, `/WAIT` sampling edges, T-state jitter
* Bus contention, drive strength, slew rate, floating-pin glitches
* PSRAM/QMI vs SPI AHB contention (the SPI FIFO overflow saga)
* XIP cache coherency, DMA alignment
* ESP32 FreeRTOS/SPI-slave behaviour

On the ESP32 side specifically, the shim reproduces the *structure* of dual-core
FreeRTOS (two runnable tasks at a time, priorities, affinity, blocking primitives) but
not the Xtensa ISA, the real ISR latencies, the D-cache, or GDMA. So it can surface a
**task-starvation or priority-inversion design flaw**, but it cannot reproduce the
"SPI ISR at MHz rates starves the timer task" crash chain faithfully.

Those remain hardware-only. The simulator's job is to make sure that by the time you
reach for the hardware, the *banking, driver state machines, config parsing, protocol
sequencing, web handlers and debug shell* are already known-good.

---

## 2. Codebase analysis — where the seams are

Four findings from the existing tree make this project tractable.

### 2.1 The physical bus is already a narrow, well-defined interface

Every access to the real Z80 socket goes through **ten functions** in `src/Z80CPU.c`:

| Function | Line (approx) |
|---|---|
| `Z80CPU_fetchPhysicalMem` | 3793 |
| `Z80CPU_readPhysicalMem` | 3891 |
| `Z80CPU_writePhysicalMem` | 3948 |
| `Z80CPU_readPhysicalIO` | 4009 |
| `Z80CPU_writePhysicalIO` | 4077 |
| `Z80CPU_waitPhysicalStates` | 4158 |
| `Z80CPU_syncPhysical` | 4172 |
| `Z80CPU_syncPhysicalStates` | 4185 |
| `Z80CPU_fetchPhysicalIntVectorIM02` | 4203 |
| `Z80CPU_fetchPhysicalNMIAck` | 4261 |

Plus `Z80CPU_init_pio()`, `Z80CPU_applyGpioConfig()`, `Z80CPU_disableBusrq()`,
`Z80CPU_ForceHostResetActive()`.

**This is the cut line.** Replace those bodies and the whole memory-map / driver /
config layer above them runs untouched.

### 2.2 Flash and PSRAM are absolute-address memory-mapped regions

```
FLASH_RAM_BASE                   0x10000000   (16 MB)
FLASH_APP_START_ADDR             0x10020000
FLASH_APP_START_CONFIG_ADDR      0x10A20000
FLASH_START_CONFIG_ADDR          0x10F20000
FLASH_START_PARTITION_TABLE_ADDR 0x10FFF000
PSRAM_LOCATION                   0x11000000   (8 MB)
```

Contiguous: `0x10000000 .. 0x11800000` = 24 MB.

**Verified on this machine:** a `mmap(MAP_FIXED_NOREPLACE)` of 24 MB at `0x10000000`
succeeds, and reads/writes at `0x10FFF000` and `0x11000000` behave. So the simulator can
map a flash image and a PSRAM image at their *real* addresses and **every pointer cast in
the firmware works unchanged** — `(t_FlashPartitionHeader *)(FLASH_START_PARTITION_TABLE_ADDR)`
just works.

### 2.3 SDK coupling is concentrated, not diffuse

| File | pico-sdk / hardware references |
|---|---|
| `Z80CPU.c` | 355 (almost all inside the ten physical functions + the PIO macros in `Z80CPU.h`) |
| `usb_bridge.c` | 24 |
| `dbgsh.c` | 52 (mostly `tud_cdc_n_*`) |
| `FSPI.c` | 37 (SPI + DMA to ESP32) |
| `ESP.c` | 9 |
| `psram.c` | 7 |
| `drivers/**` | modest — mostly `time_us_64` / `busy_wait_us`; only `MZ8BFI.c` (physical FDC, 17) touches GPIO heavily |

A shim header set (`picohal/`) covering ~25 SDK headers absorbs nearly all of it.

### 2.4 The PIO IRQ registers are the *only* asynchronous signal path

`Z80CPU_cpu()` and the fetch/read/write macros test exactly three bits:

* `pio_2->irq` bit 3 → host `/RESET`
* `pio_2->irq` bit 4 → host `/NMI`
* `pio_1->irq` bit 6 → host `/BUSRQ`

If the simulator defines `pio_0/pio_1/pio_2` as pointers to a small fake struct with an
`irq` word, then `SERVICE_REQUESTS()`, `SERVICE_BUSRQ()`, `WAIT_CYCLE_READY()` and
`CLEAR_IRQ()` compile and behave **without editing a single line of `Z80CPU.h`**.

### 2.5 The ESP32 application has a small, shimmable ESP-IDF surface

`esp32/main/` is 17,246 lines across 8 translation units. Measured API usage:

| Surface | Distinct symbols | Notes |
|---|---|---|
| FreeRTOS | ~15 | `xTaskCreate`, `vTaskDelay`, `xQueueCreate/Send/Receive/Reset/SendToFront`, `xSemaphoreCreateBinary/Mutex`, `xSemaphoreTake/Give`, `xQueueTakeMutexRecursive`, `xEventGroupCreate/SetBits/WaitBits`, `xPortGetFreeHeapSize`, `portMAX_DELAY`, `pdMS_TO_TICKS` |
| `esp_http_server` | **21** | `httpd_start/stop`, `httpd_register_uri_handler`, `httpd_req_t`, `httpd_resp_send{,_chunk,str,str_chunk,_err}`, `httpd_resp_set_{type,hdr,status}`, `httpd_req_recv`, `httpd_req_get_{hdr_value_str,hdr_value_len,url_query_str,url_query_len}`, `httpd_query_key_value`, `httpd_uri_match_wildcard`, `httpd_req_to_sockfd` |
| VFS / FAT / SD | ~8 | `esp_vfs_fat_sdspi_mount`, `sdmmc_*`, then plain POSIX `fopen/fread/stat/opendir` |
| SPI slave | ~6 | `spi_slave_initialize/transmit/free`, `spi_bus_initialize`, `spi_slave_transaction_t` |
| NVS | ~10 | `nvs_flash_init`, `nvs_open/get_*/set_*/commit/close` |
| WiFi / netif / event | ~20 | `esp_wifi_*`, `esp_netif_*`, `esp_event_*` |
| OTA / partition / efuse | ~15 | `esp_ota_*`, `esp_partition_*`, `esp_efuse_*` |
| Misc | ~12 | `esp_log_*`, `esp_timer_get_time`, `esp_restart`, `esp_reset_reason`, `esp_rom_crc32_le`, `esp_rom_delay_us`, `gpio_*`, `uart_*` |

Only **three** explicit `xTaskCreate` calls exist in the application
(`setupUSBTask`, `CommandProcessor::waitForCommand`, `IO_stdinReaderTask`); the rest of
the concurrency comes from WiFi/lwip/httpd internals, which the shim owns and can
therefore schedule honestly onto the two virtual cores.

That is roughly **100–120 shimmed functions** — comparable in size to `picohal/`, and
much of it (VFS, NVS, OTA, efuse) is thin file-backed code.

**Both MCUs run TinyUSB.** The RP2350 uses 4 × CDC-ACM; the ESP32-S3 runs a TinyUSB
composite CDC-ACM + **CDC-NCM** (`tinyusb_net_init/send_sync`, `tud_mounted`,
`tud_connect/disconnect`, `tud_network_link_state`). The `tud_*` namespace therefore
**collides between the two firmwares** and must be handled by the same separation scheme
as `cJSON` and `FSPI_*` (§5).

### 2.6 CSP gives us the host machines instead of hand-writing them

`common_source_project-fm7` wires its CPU through a two-line context binding
(`cpu->set_context_mem/io`) onto a `DEVICE` base class whose `read_data8` / `write_data8` /
`read_io8` / `write_io8` — and crucially the `read_data8w(addr, int* wait)` wait-state
variants and `get_intr_ack()` — are a direct match for the picoZ80's physical bus
functions. Dropping a `PICOZ80 : public DEVICE` in place of `new Z80(...)` is the whole
integration. Details, coverage and the Qt-decoupling problem in §4.4.

---

## 3. Architecture

```
┌───────────────────────────── pZ80sim (one process) ──────────────────────────────┐
│                                                                                  │
│ ┌── main thread ───────────────────────────────────────────────────────────────┐ │
│ │ Tcl/Tk 8.6 embedded (Tk_Init in-process, NOT a separate wish)                 │ │
│ │  screen · registers · memory map · bus trace · signals · disasm · memory      │ │
│ │  dbgsh + serial terminals · intercore queues · IPC frames                     │ │
│ │  ESP32: FreeRTOS task list · SD · NVS · WiFi · HTTP request log               │ │
│ │  after 20ms → sim::refresh → one C call, snapshot under mutex                 │ │
│ │  Virtual host-board timing (8253 / vblank / CMT) from the master T-state clock │ │
│ └──────────────────────────────────────────────────────────────────────────────┘ │
│        ▲ snapshot (mutex)                     ▲ lock-free SPSC trace rings        │
│ ───────┴───────────── RP2350 ────────────────┬┴──────────── ESP32 ─────────────── │
│                                              │                                    │
│ ┌── rp0 (Core 0) ──────────┐ ┌── rp1 (Core 1) ─────────┐ │ ┌── esp0 (PRO_CPU) ──┐ │
│ │ model/BaseZ80/main.c     │ │ Z80CPU_cpu()            │ │ │ CommandProcessor   │ │
│ │  pollUSBtoUART()         │ │  z80_run(T_STATES/LOOP) │ │ │  ::waitForCommand  │ │
│ │  dbgshPoll()             │ │   ├ virtual → PSRAM img │ │ │ IO_stdinReaderTask │ │
│ │  processInterCoreCmds()  │ │   │         → driver fn │ │ │ SDCard (+ cache,   │ │
│ │  ESP_pollNop / INF       │ │   └ physical → bus_sim ─┼─┼┐│  8-sec readahead)  │ │
│ │  ESP.c → FSPI.c (master) │ │                         │ ││└────────┬───────────┘ │
│ └──────────┬───────────────┘ └─────────────────────────┘ ││         │ FreeRTOS    │
│            │ queue_t (mutex+condvar)                     ││  ┌──────▼───────────┐ │
│            │                                             ││  │ esp1 (APP_CPU)   │ │
│ ┌──────────▼───────────────────────┐                     ││  │ WiFi.cpp         │ │
│ │ vspi.c — virtual SPI link        │◄────────────────────┼┼─►│  esp_http_server │ │
│ │  master(FSPI.c) ↔ slave(FSPI.cpp)│                     ││  │  webserver/ files│ │
│ │  ipc_protocol frames + CRC32     │                     ││  │ NVS · OTA        │ │
│ │  HS handshake GPIO · OOB UART    │                     ││  └──────────────────┘ │
│ └──────────────────────────────────┘                     ││   sd/ ← host FS       │
│                                                          ▼│   :8080 ← browser     │
│         ┌── Virtual host board (run-token hand-off) ──────┐│                      │
│         │ CSP VM core via cspshim/  — PICOZ80 : DEVICE     ││ ┌── io thread ─────┐ │
│         │  mz700 → MZ-700/800/1500   mz80k → MZ-80K/A/1200 ││ │ cdc_sim.c        │ │
│         │  mz2500 → MZ-80B/2000/2200/2500   x1 → X1/turbo  ││ │ tud_cdc_n_* →    │ │
│         │  video · PCG · sound · keyboard · datarec · FDC  ││ │ 4×{PTY,TCP,pane} │ │
│         │ hb_generic / hb_pcw9512 (hand-written)           ││ └──────────────────┘ │
│         └─────────────────────────────────────────────────┘│                      │
│                                                                                  │
│ Address space: mmap MAP_FIXED 0x10000000 +24MB → flash.img (16M) + psram.img (8M)│
└──────────────────────────────────────────────────────────────────────────────────┘
```

---

## 4. Component specifications

### 4.1 `picohal/` — pico-sdk shim

Header-compatible stand-ins on the include path *ahead of* any real SDK. Headers to
provide (measured from the tree):

```
pico/stdlib.h  pico/printf.h  pico/multicore.h  pico/time.h  pico/util/queue.h
pico/bootrom.h pico/binary_info.h
hardware/gpio.h  hardware/pio.h  hardware/pwm.h  hardware/vreg.h  hardware/clocks.h
hardware/watchdog.h  hardware/xip_cache.h  hardware/dma.h  hardware/spi.h
hardware/sync.h  hardware/flash.h  hardware/irq.h  hardware/structs/{sio,pio,watchdog,...}.h
tusb.h  device/usbd.h
```

Key mappings:

| SDK construct | Simulator implementation |
|---|---|
| `multicore_launch_core1(fn)` | `pthread_create` |
| `multicore_fifo_push/pop_blocking` | 8-deep mutex+condvar FIFO |
| `queue_t`, `queue_init/add/remove/try_*` | mutex+condvar ring — **API-compatible**, so `intercore.h` traffic is unchanged |
| `time_us_64()`, `get_absolute_time()`, `to_ms_since_boot()` | master virtual clock (§4.7), or `CLOCK_MONOTONIC` in realtime mode |
| `busy_wait_us()`, `sleep_ms()` | advance virtual clock / `nanosleep` |
| `gpio_get/put/init/set_dir/pull_up` | virtual GPIO array; the bits the firmware actually reads (`Z80_PIN_RESET`, `PIN_ESP_HS`, `sio_hw->gpio_in`) are driven by the host board |
| `sio_hw`, `pio_0/1/2` | fake structs in `bus_sim.c`; `->irq` carries RESET/NMI/BUSRQ |
| `watchdog_enable/update/reboot`, `watchdog_hw->scratch[]` | scratch array in a persisted file so boot-history logic is exercised |
| `flash_range_erase/program` | write into the mmap'd image, `msync` to `flash.img` |
| `xip_cache_invalidate_all()` | no-op |
| `vreg_*`, `pwm_*`, `clock_get_hz`, `set_sys_clock_khz` | record values, return plausible results |
| `__not_in_flash_func(f)`, `__no_inline_not_in_flash`, `__dsb/__dmb`, `tight_loop_contents` | no-ops / `__sync_synchronize()` |
| `tud_cdc_n_*`, `tud_task`, `tusb_init`, `tud_mounted` | `cdc_sim.c` (§4.6) |
| `spi_*`, `dma_*` (used by `FSPI.c`) | Phase 0: `FSPI.c` excluded, `esp_sim.c` used. Phase 4: in-process channel carrying real IPC frames |

**Naming discipline** (per the project's codebase-style rules): the shim must keep the
exact SDK names — `qmi_hw`, `clock_get_hz`, `gpio_*`, `spi_*`, `pio_*` — untouched.

### 4.2 Memory model — `flashimg.c`

```c
bool  simMem_map(const char *flashImg, const char *psramImg, bool persist);
void  simMem_sync(void);
bool  simMem_buildDefaultFlash(const char *personaJson, const char *romDir);
```

* `mmap(MAP_FIXED_NOREPLACE)` 24 MB at `0x10000000`, `MAP_SHARED` onto two backing
  files so flash contents and PSRAM survive a restart (exactly like the real device).
* `simMem_buildDefaultFlash()` writes a valid `t_FlashPartitionHeader` + a
  `t_FlashAppConfigHeader` containing the minified persona JSON and the ROM filename
  table — the same layout the ESP32 uploads. Sourced from
  `esp32/personas/config_<HOST>_<IF>.json` and `SD/default/roms/`.
* A `--flash-from-device` mode can ingest a real dumped flash image for
  reproducing a field problem exactly.

**Pointer-width note:** the host build is 64-bit, so `t_MemoryFunc` is 8 bytes and
`t_Z80PSRAM` grows from ~5.0 MB to ~5.5 MB — still inside the 8 MB PSRAM window.
`memPtr[]` and `_membankPtr[]` are explicitly `uint32_t` and are unaffected. Add
`_Static_assert(sizeof(t_Z80PSRAM) <= 8*1024*1024)` to the sim build.
An optional `-m32` build mode gives byte-exact struct parity if a layout bug is ever
suspected (needs 32-bit Tcl/Tk, so it would run headless only).

### 4.3 `bus_sim.c` — the physical bus HAL

**Method — preprocessor only, zero risk to the hardware build.** In `Z80CPU.c`, wrap the
ten physical functions plus `Z80CPU_init_pio` / `applyGpioConfig` / `disableBusrq` /
`ForceHostResetActive`:

```c
#ifndef BUILD_SIM
uint8_t __func_in_RAM(Z80CPU_fetchPhysicalMem)(t_Z80CPU *cpu, uint16_t addr)
{ ... existing PIO code, byte-for-byte unchanged ... }
...
#endif  /* BUILD_SIM */
```

and add `sim/src/bus_sim.c` supplying the same symbols for `BUILD_SIM` builds.

> **Acceptance gate:** with `BUILD_SIM` undefined, the RP2350 `.bin` must be
> **md5-identical** before and after this change. That is a mechanical, checkable
> guarantee — it satisfies the standing rule that `Z80CPU.c` must not acquire
> machine-specific behaviour.

`bus_sim.c` also defines the fake PIO blocks:

```c
typedef struct { volatile uint32_t irq; volatile uint32_t fstat; } t_SimPio;
extern t_SimPio *pio_0, *pio_1, *pio_2;
/* pio_2->irq bit3 = /RESET, bit4 = /NMI ; pio_1->irq bit6 = /BUSRQ */
```

so `SERVICE_REQUESTS()`, `SERVICE_BUSRQ()`, `WAIT_CYCLE_READY()`, `CLEAR_IRQ()` and
`VIRTUAL_IO_WAIT()` in `Z80CPU.h` work with no edit at all.

Each sim bus function: charges T-states to the master clock, records a trace entry,
calls the host board, honours `waitStates`, and services `/WAIT` if the board asserts it.

```c
uint8_t Z80CPU_fetchPhysicalMem(t_Z80CPU *cpu, uint16_t addr)
{
    simBus_trace(BUS_M1, addr, 0, cpu->_memAttr[...].waitStates);
    uint8_t d = hb->ops->memRead(hb, addr, /*m1=*/true);
    simTime_advance(4 + waitStates);
    hb->ops->refresh(hb, cpu->refreshRow);
    return d;
}
```

### 4.4 Virtual host board — `sim/host/`

Boards sit behind a vtable so they are pluggable. Two kinds implement it: **CSP-backed
boards** (§4.4.1, the primary route) and a small number of **hand-written boards**
(§4.4.4) for machines CSP does not cover and for fast unit-test fixtures.

```c
typedef struct t_HostBoard t_HostBoard;

typedef struct
{
    const char *name;                                            /* "MZ-700" */
    uint32_t    clkHz;                                           /* 3546895 for MZ-700 */
    int         screenW, screenH;

    bool      (*init)   (t_HostBoard *hb, const char *romDir, const char *opts);
    void      (*reset)  (t_HostBoard *hb);
    uint8_t   (*memRead)(t_HostBoard *hb, uint16_t addr, bool m1);
    void      (*memWrite)(t_HostBoard *hb, uint16_t addr, uint8_t data);
    uint8_t   (*ioRead) (t_HostBoard *hb, uint16_t addr);
    void      (*ioWrite)(t_HostBoard *hb, uint16_t addr, uint8_t data);
    void      (*refresh)(t_HostBoard *hb, uint8_t row);
    void      (*tick)   (t_HostBoard *hb, uint32_t tStates);     /* PIT, vblank, CMT */
    uint8_t   (*intAck) (t_HostBoard *hb);                       /* IM0 opcode / IM2 vector */
    void      (*key)    (t_HostBoard *hb, int hostKeySym, bool down);
    void      (*render) (t_HostBoard *hb, uint8_t *rgb24);       /* into screenW*screenH*3 */
} t_HostBoardOps;

struct t_HostBoard
{
    const t_HostBoardOps *ops;
    void      *priv;
    /* Signals the board drives back at the picoZ80 */
    volatile bool intLine, nmiLine, waitLine, busrqLine, resetLine;
    volatile bool busackIn, haltIn;   /* driven by the picoZ80 side */
    void      *simState;
};
```

#### 4.4.1 Primary board source: the Common Source Code Project

Rather than hand-write each machine, **use the CSP (`common_source_project-fm7`) VM cores
as the host boards** and socket the picoZ80 into them. CSP is already checked out at
`/dvlp/Projects/common_source_project-fm7` and builds on this host (see the recorded
Debian 12 recipe).

**The seam is exact.** `source/src/vm/mz700/mz700.cpp` wires its CPU like this:

```cpp
cpu = new Z80(this, emu);          // line 111
cpu->set_context_mem(memory);      // line 319
cpu->set_context_io(io);           // line 320
cpu->set_context_intr(dev);        // line 338
```

and CSP's `DEVICE` base class (`vm/device.h`) exposes exactly the primitives the picoZ80
physical bus needs:

```cpp
virtual uint32_t read_data8 (uint32_t addr);                    // 271
virtual void     write_data8(uint32_t addr, uint32_t data);     // 265
virtual uint32_t read_io8   (uint32_t addr);                    // 437
virtual void     write_io8  (uint32_t addr, uint32_t data);     // 431
virtual uint32_t read_data8w(uint32_t addr, int* wait);         // 309  ← wait states!
virtual uint32_t read_io8w  (uint32_t addr, int* wait);         // 475
virtual uint32_t get_intr_ack();                                // 797  ← IM0/IM2 vector
```

So `hb_csp.cpp` supplies a **`PICOZ80` class deriving from `DEVICE`**, constructed in
place of `new Z80(...)` with the identical `set_context_*` API. It executes no
instructions of its own — it hands its T-state budget to the firmware's Core 1 and lets
the firmware's `Z80CPU_*Physical*` functions call straight through to `d_mem`/`d_io`.
The `...8w()` variants map cleanly onto `t_memAttr.waitStates`, so wait-state
configuration is genuinely exercised.

**Machine coverage this unlocks** (verified present in the CSP tree):

| CSP target | Machines | picoZ80 personas covered |
|---|---|---|
| `vm/mz700/` | MZ-700, MZ-800, MZ-1500 | `MZ700.c`, `MZ800.c`, `MZ1500.c` |
| `vm/mz80k/` | MZ-80K/C, MZ-1200, **MZ-80A** | `MZ80K.c`, `MZ80A.c` |
| `vm/mz2500/` (incl. `mz80b.cpp`) | MZ-80B, MZ-2000, MZ-2200, MZ-2500 | `MZ80B.c`, `MZ2000.c`, `MZ2200.c`, `MZ2500.c` |
| `vm/x1/` | X1, X1turbo, X1turboZ, X1twin | `X1.c`, `X1FDC.c`, `X1CMT.c` |

That is **essentially the entire Sharp persona set** — with accurate video, PCG, sound,
keyboard, `datarec` cassette (real `.mzt`/`.wav` tape support), `mb8877`/FDC and disk
image handling that would otherwise be months of hand-written board work.

**Not in CSP:** Amstrad PCW-9512 and Tatung Einstein TC01. Those keep hand-written
`hb_pcw9512.c` / `hb_einstein.c` boards, or stay hardware-only.

#### 4.4.2 Thread rendezvous — how CSP and Core 1 share the bus

CSP's VM is single-threaded and its devices are not thread-safe, so the two must never
run concurrently. Use the **same run-token hand-off** as the ESP32 virtual cores:

1. CSP's event scheduler calls `PICOZ80::run(int clock)` on the host-board thread.
2. `run()` posts the T-state budget to the `rp1` thread and **blocks**.
3. `rp1` executes; its physical bus functions call `d_mem->read_data8()` etc. The host
   thread is parked inside `run()` and touches nothing, so exactly one thread is live in
   CSP at any moment.
4. When the budget is spent, `rp1` signals and parks; `run()` returns the cycle count.

Strict alternation, no locking on the hot path, and it preserves CSP's scheduling
semantics exactly. `/INT`, `/NMI` and `/BUSRQ` from CSP devices are latched into the fake
PIO IRQ bits (§4.3) at the hand-off boundary.

#### 4.4.3 `cspshim/` — decoupling the VM from Qt

CSP's `vm/` tree includes `../../emu.h`, which pulls in `qt/osd.h` (or `sdl/`, `win32/`).
`qt/osd_base.h` is itself Qt-dependent (`QObject`, `QThread`, `QImage`, `SDL.h`) with
86 virtuals — so there is **no ready-made headless OSD** to reuse.

Measured surface actually called from `vm/`:

* `emu->` — ~30 methods, dominated by the bitmap/font API
  (`draw_rectangle_to_bitmap`, `draw_point_to_bitmap`, `create/release/clear_bitmap`,
  `get_screen_buffer`, `set_vm_screen_lines`, `create/release_font`), plus
  `out_debug_log`/`force_out_debug_log`, `get_sound_rate`, `get_joy_buffer`, and
  debugger/movie stubs.
* `osd->` — ~11 methods, dominated by `check_feature` / `get_feature_int_value` /
  `get_feature_uint` / `get_feature_double_value` (compile-time config queries), plus
  `get_vm_screen_buffer`, `debug_log`, `sleep`, `mute_sound`.

So `cspshim/` is a third shim in the same style as `picohal/` and `espidfhal/`: our own
`emu.h`, `osd.h` and `config.h` providing that bounded surface, with the screen buffer
being **our own RGB framebuffer that blits straight into the Tk photo** (§4.8), and
`check_feature`/`get_feature_*` answered from a static table. CSP's own `fileio.cpp` /
`common.cpp` are portable and reused as-is.

**CSP itself is never edited** — we add files alongside it and put `cspshim/` first on the
include path, so upstream updates still merge. This is the same discipline that keeps the
RP2350 `.bin` md5-identical.

*Fallback if the shim proves worse than measured:* build against real Qt with
`QT_QPA_PLATFORM=offscreen`, pumping `QCoreApplication::processEvents()` from the Tk
`after` handler. No CSP changes at all, at the cost of a Qt dependency and two event
loops. Decide this in the Phase 2 spike, not on paper.

#### 4.4.4 Hand-written boards that remain

1. **`hb_generic.c`** — 64 KB DRAM, optional ROM image at any address, one echoing I/O
   port, a programmable periodic `/INT`. Small, dependency-free, and the right fixture for
   `BaseZ80` / `OpenZ80`, for the interface cards (MZ-1R12/18/23/37, PIO-3034, MZ-8BIO3,
   Celestite, WD1773), and for fast unit tests where booting a full CSP machine is
   overkill. **Built first, in Phase 1, before any CSP work.**
2. **`hb_pcw9512.c`** — valuable independently of CSP: it is the only board that stresses
   BUSRQ/BUSACK and edge-triggered NMI.
3. **`hb_einstein.c`** — only if the Einstein work needs it.

### 4.5 Virtual ESP32 — two threads, real ESP32 sources

The ESP32 is a **dual-core Xtensa LX6 running FreeRTOS with per-core schedulers**.
The simulator models it as two threads, `esp0` (PRO_CPU) and `esp1` (APP_CPU), running
the *actual* `esp32/main/*.cpp` sources against an ESP-IDF shim.

#### 4.5.1 `espidfhal/` — the ESP-IDF shim

Header-compatible stand-ins on the include path ahead of any real IDF:

```
freertos/{FreeRTOS.h,task.h,queue.h,semphr.h,event_groups.h,portmacro.h}
esp_system.h  esp_log.h  esp_err.h  esp_timer.h  esp_random.h  esp_rom_crc.h
esp_rom_sys.h  esp_app_format.h  esp_ota_ops.h  esp_partition.h  esp_efuse.h
esp_http_server.h  esp_wifi.h  esp_netif.h  esp_event.h  esp_vfs.h  esp_vfs_fat.h
esp_mac.h  nvs.h  nvs_flash.h  sdmmc_cmd.h  sdkconfig.h
driver/{gpio.h,uart.h,spi_slave.h,spi_common.h,sdspi_host.h,sdmmc_host.h}
soc/{soc.h,rtc_cntl_reg.h,timer_group_struct.h,timer_group_reg.h}
hal/gpio_hal.h  lwip/{sys.h,err.h,sockets.h}
```

| IDF construct | Simulator implementation |
|---|---|
| `xTaskCreate` / `xTaskCreatePinnedToCore` | pthread + a `t_SimTask` descriptor recording name, priority, stack size, **core affinity** (`tskNO_AFFINITY` → round-robin assign) |
| Dual-core scheduling | Each virtual core owns a **run token** (counting semaphore, count 1). A task holds its core's token while RUNNING and releases it at every blocking point — `vTaskDelay`, queue/semaphore waits, `taskYIELD`. Result: **at most one task runnable per virtual core**, exactly like the real device. Higher-priority ready tasks preempt at token hand-off. |
| `xQueue*`, `xSemaphore*`, `xEventGroup*` | mutex+condvar implementations that release/re-acquire the core token around blocking waits |
| `esp_timer_get_time()`, FreeRTOS tick | Driven by the **same master clock** as the RP2350 side (§4.7), so the two MCUs share one deterministic timeline |
| `esp_vfs_fat_sdspi_mount`, `sdmmc_*` | mount a host directory (`sim/sd/` → `SD/default/`) as the FAT root; all `fopen`/`opendir` in `SDCard.cpp` then work unmodified. Optional `--sd=image.img` mounts a real FAT image via a tiny FAT layer for byte-exact sector tests. |
| `nvs_*` | key/value store in `sim/run/nvs.json` — persists WiFi creds, config flags across restarts |
| `esp_ota_*`, `esp_partition_*` | file-backed partitions in `sim/run/esp_flash.img` using the real `tzpuPico_partition_table.csv` — so **firmware-update paths are testable** |
| `esp_efuse_*` (custom table) | file-backed efuse block; write-once semantics honoured |
| `esp_wifi_*`, `esp_netif_*`, `esp_event_*` | a scripted WiFi state machine posting the real event IDs (`WIFI_EVENT_STA_START`, `IP_EVENT_STA_GOT_IP`, disconnect/reconnect) — driven from the GUI so `WiFi.cpp`'s reconnect logic can be exercised on demand. IP config comes from the host interface. |
| `esp_http_server` (21 functions) | ~400 LOC shim over a POSIX socket listener on `127.0.0.1:8080`, implementing `httpd_uri_t` matching (incl. `httpd_uri_match_wildcard`), chunked responses, query parsing, header access. **Point a browser at it and the real web GUI loads.** |
| `spi_slave_*` | bound to `vspi.c` (§4.5.2) |
| `driver/uart` | the OOB channel to the RP2350 + a PTY for ESP32 console |
| `driver/gpio` | shared virtual GPIO space with `picohal` — `PIN_ESP_HS`, `PIN_ESP_RST`, `PIN_ESP_MODE` are genuinely wired between the two virtual MCUs |
| `esp_restart()` | tears down the two ESP threads and re-runs `app_main()` — so the RP2350 side really does see its peer disappear and come back |
| `esp_log_*`, `ESP_LOGI/E/W` | routed to the GUI log pane, tagged and colourised |
| `esp_rom_crc32_le` | `zlib`-compatible CRC32 — **must produce bit-identical results to `FSPI_crc32()`** on the RP2350 side; a unit test asserts this |

C++ note: the ESP32 sources are C++ (`<vector>`, `<map>`, `<string>`, `<functional>`),
so that half of the build uses `g++`. Nothing exotic — they compile as ordinary
hosted C++17.

#### 4.5.2 `vspi.c` — the virtual SPI + handshake link

The single most valuable thing the two extra threads buy: **the RP2350↔ESP32 link
itself becomes testable.**

```c
/* Master side — called from picohal's spi_write_read_blocking / DMA shim  */
void vspi_masterXfer(const uint8_t *tx, uint8_t *rx, size_t len);
/* Slave side — called from espidfhal's spi_slave_transmit                 */
esp_err_t vspi_slaveXfer(spi_slave_transaction_t *t, TickType_t timeout);
/* Handshake GPIO (PIN_ESP_HS) and OOB UART are modelled as real signals   */
```

Models the behaviours the protocol depends on:

* **Full-duplex byte exchange** with the slave's response buffer latched at CS assert —
  reproducing why MISO content must be staged *before* the master clocks it.
* **HS handshake line**, with a configurable assert latency, so `ESP.c`'s 100 µs poll
  loop and 3 s timeout are exercised.
* **4-byte DMA alignment** on all three transactions (T1 header, T2 payload, T3 response)
  — the exact thing the v1.1 CRC bug series was about.
* **Configurable fault injection** (GUI + CLI): drop a byte, corrupt a byte, delay the
  HS line, return a stale response buffer, truncate a frame. This lets us *deliberately*
  reproduce the CRC-mismatch class of failure and verify the retry logic actually
  recovers — something almost impossible to provoke on hardware.
* **OOB UART commands** `0xAA5555AA` (reset input) and `0xBB5555BB` (reset MCU) on a
  virtual UART, so the reset choreography in `IO.cpp` is exercised.

Because both `FSPI.c` and `FSPI.cpp` are compiled verbatim, the whole
`ipc_protocol.h` frame layout, the 64-byte header, CRC32 on both sides, burst
transfers up to 16×512 B, and the sector cache / 8-sector read-ahead in `SDCard.cpp`
are all under test.

#### 4.5.3 Fallback: `esp_sim.c` (stub mode)

Retained as `--esp=stub` for fast unit work and for bisecting: implements `ESP.h`
directly over the local SD tree with POSIX I/O, `FSPI.c` excluded. Boots in
milliseconds and removes the ESP32 as a variable when the bug is on the Z80 side.

Three modes, selectable at runtime:

| `--esp=` | RP2350 side | ESP32 side | Use |
|---|---|---|---|
| `stub` | `esp_sim.c` | none | Fast Z80/driver iteration |
| `framed` | real `FSPI.c` | `vspi` loopback + behavioural responder | Protocol/CRC tests without the FreeRTOS shim |
| `full` *(default)* | real `FSPI.c` | real ESP32 sources on `esp0`/`esp1` | Everything, including the web GUI |

#### 4.5.4 Virtual networking — WiFi, USB NCM, and the web GUI

The device has **three network interfaces**, and the web GUI is reachable over all of
them. All three must be virtualised or web-GUI work cannot be tested end to end.

| Interface | Created by | Address | Notes |
|---|---|---|---|
| **WiFi STA** | `WiFi.cpp:5655` `esp_netif_create_default_wifi_sta()` | DHCP from the user's AP | SNTP client points at the gateway (`s_ntpServer`) |
| **WiFi AP** | `WiFi.cpp:5822` `esp_netif_create_default_wifi_ap()` | static, **runs `dhcps`** (`esp_netif_dhcps_stop/start`, `WiFi.cpp:5860`) | Fallback/provisioning mode |
| **USB NCM** | `tzpuPico.cpp:520` `esp_netif_new()` with a custom lwip netstack (`ethernetif_init`/`ethernetif_input`) | `CONFIG_IF_USB_NCM_IP` = **192.168.7.1/24**, **runs `dhcps`** for the host PC | TinyUSB composite CDC-ACM + CDC-NCM on the ESP32-S3 OTG port |

Three build modes exist (`sdkconfig.mode_wifi_only`, `mode_ncm_only`,
`mode_wifi_and_ncm`), so the simulator must be able to present any combination.

**Two important discoveries that reduce the work:**

* **The web files are served from the SD card, not a SPIFFS/LittleFS partition.**
  `WiFi::expandAndSendFile()` (`WiFi.cpp:1181`) is plain `fopen` under
  `SD_CARD_MOUNT_POINT + WIFI_WEBFS_PATH` (`/webfs`). `SD/default/webfs/` already exists
  in the tree with `index.htm`, `personality.htm`, `configgui.htm`, `css/`, `js/`,
  `font-awesome/`. So the Phase 4 VFS shim **already** covers web-file serving — zero
  extra work — and the filepack upload/unpack path (`untar.c`, the gzip/tar magic
  dispatch) becomes testable too.
* **`CommandProcessor.cpp` uses plain BSD sockets** for the Celestite W5100 emulation
  (`socket(AF_INET, …)` at 485, `SOCK_RAW`/`IPPROTO_ICMP` ping at 749). On a POSIX host
  these compile and run **natively with no shim at all** — Celestite LAN works for real
  against real hosts. (Raw ICMP needs `setcap cap_net_raw+ep` on the binary, or the ping
  shim falls back to a TCP-connect probe.)

**Cut line — `--net=` modes.** As with `--esp=`, tiered so the cheap tier lands first:

| `--net=` | Link layer | HTTP endpoint | What it tests |
|---|---|---|---|
| `sim` *(default)* | virtual netifs; `esp_netif_*`, `esp_wifi_*`, `tinyusb_net_*`, `tud_network_*` shimmed as a **virtual link layer** | httpd shim on host sockets, bound to loopback aliases matching the real IPs | Every interface **state machine** for real; browser reaches the GUI at the true address |
| `tap` | real **lwip** compiled in, real netifs, real `dhcps`, bridged to host `TAP` devices (`pz80-ncm`, `pz80-ap`, `pz80-sta`) | the device's own stack, on the real IPs | The **packet path** — ARP, DHCP handshake, NCM framing, MTU, fragmentation |
| `off` | none | none | Fast headless Z80 work |

**`--net=sim` in detail** — this is the tier that answers "test web GUI changes":

* `wifi_shim.c` drives a scriptable state machine that posts the **real** event IDs at
  the **real** timings: `WIFI_EVENT_STA_START` → `STA_CONNECTED` → `IP_EVENT_STA_GOT_IP`,
  disconnect/reconnect with reason codes, AP mode switch, `dhcps` lease events. So
  `WiFi.cpp`'s reconnect and mode-fallback logic executes for real.
* `ncm_shim.c` models the USB host side: `tud_mounted()`, `tud_connect/disconnect()`,
  `tud_network_link_state()`, `tinyusb_net_send_sync()` and the DHCP lease callback
  (`ncm_dhcp_event_handler`). This directly exercises the connect/backoff state machine
  in `tzpuPico.cpp` — the one carrying `USB_NCM_DISCONNECT_INIT_MS` (3000),
  `USB_NCM_DISCONNECT_MAX_MS` (60000), `USB_NCM_BACKOFF_STEP_MS`,
  `USB_NCM_MOUNT_TIMEOUT_MS`, `USB_NCM_LINK_RETRIES`, `USB_NCM_POST_MOUNT_MS`,
  `USB_NCM_DHCP_WAIT_MS`. Because it runs on the master virtual clock (§4.7), a 60-second
  backoff cycle completes in milliseconds of wall time — **the whole retry ladder becomes
  a unit test** instead of an hour at the bench.
* GUI buttons inject: *host unplugged*, *host re-enumerates*, *NCM driver slow to load*,
  *DHCP never answers*, *AP out of range*, *WiFi auth failure*, *IP changed*.
* **Addressing.** Default binds `127.0.0.7:8080` (all of `127/8` is local on Linux, no
  setup, no privileges). `--net-alias` uses the true addresses via one-time
  `ip addr add 192.168.7.1/32 dev lo` (and 192.168.4.1 for the AP), so the browser URL is
  byte-identical to the real device. Port 80 needs `setcap cap_net_bind_service+ep`;
  the setup script offers it.

**Browser-driven web GUI tests.** With `--net=sim` the real `WiFi.cpp` handlers serve the
real `SD/default/webfs/` files, so `tests/web_gui.tcl` can drive the endpoints headlessly
(`/`, `/data`, `/cmt`, `/tasks`, `/ota-*`) *and* a Playwright script can drive
`personality.htm`, `configgui.js` and `cmt.js` in a real headless Chromium against the
running simulator — clicking through a persona change or a CMT queue edit and asserting
the RP2350 actually received the reverse command. That is the regression coverage the web
GUI has never had.

### 4.6 Virtual CDC / serial — `cdc_sim.c`

Implements the TinyUSB device-CDC surface `dbgsh.c` and `usb_bridge.c` use
(`tud_cdc_n_read`, `_write`, `_write_flush`, `_write_available`, `_available`,
`_connected`, `tud_task`, `tud_mounted`).

Four channels, each simultaneously exposed as:

* a **PTY**, symlinked to `sim/run/cdc0..cdc3` → `minicom -D sim/run/cdc1` works
  exactly as it does against the real board;
* a **TCP listener** on `127.0.0.1:5200+n` → `telnet`/scripted access, and the mechanism
  headless CI tests drive `dbgsh` through;
* a **GUI pane** with a built-in VT100-lite terminal widget.

Channel map matches the firmware: `0` console/ESP bridge, `1` **dbgsh**,
`2`/`3` MZ-8BIO3 / MZ-1E24 SIO ports.

### 4.7 Time base & determinism — `simtime.c`

A single 64-bit **master T-state counter** is the simulator's clock.

* The Zeta Z80's own cycle counter is the source of truth: `Z80CPU_cpu()`'s loop
  reports `_Z80.cycles` deltas, and physical bus functions add their cycle cost.
* `hb->ops->tick(hb, delta)` drives the 8253, vblank, HBLANK and CMT.
* `time_us_64()` and friends in `picohal` derive from this counter, so **the firmware's
  own timeouts and delays are part of the deterministic timeline.**
* **The ESP32 shares the same clock.** `esp_timer_get_time()` and the FreeRTOS tick in
  `espidfhal` read the same master counter, and `vTaskDelay()` blocks until it reaches a
  target value rather than sleeping on wall time. This is what makes the *whole system*
  — both MCUs and the link between them — deterministic and replayable, rather than just
  the Z80 half.
* Virtual-core token hand-offs are also stamped, so the ESP32 task interleaving is
  reproducible run-to-run. A `--esp-sched-seed=N` option perturbs the interleaving
  deliberately to shake out race conditions, while keeping each individual seed
  reproducible.

Three modes:

| Mode | Behaviour |
|---|---|
| `--time=virtual` (default) | Free-run as fast as the host allows. Fully deterministic — same run every time. Use for CI. |
| `--time=realtime` | Throttle to the board's real clock (3.546895 MHz for MZ-700), so the screen and CMT behave at human speed. Use for interactive work. |
| `--time=step` | Advance only on GUI/`dbgsh` step commands. |

Determinism enables **record/replay**: log every keystroke and GUI-injected event with
its T-state stamp to a `.simtrace`, then replay it to reproduce a fault exactly. This is
the feature that turns intermittent driver bugs into fixable ones.

### 4.8 GUI — `gui_tk.c` + `gui.tcl`

**Embedded, not a separate `wish` process** — `Tcl_CreateInterp` + `Tcl_Init` + `Tk_Init`
inside the app, with C commands registered via `Tcl_CreateObjCommand`.

**Threading rule (non-negotiable):** Tcl/Tk is not thread-safe. *No worker thread ever
calls a Tcl or Tk API.* Workers publish into shared state; the GUI polls:

```tcl
proc sim::refresh {} {
    sim::snapshot         ;# one C call: copies state under mutex, drains trace rings,
                          ;# blits the framebuffer into the Tk photo
    after 20 sim::refresh
}
```

Screen rendering uses `Tk_PhotoPutBlock()` from C into a `photo` image — fast enough for
640×200 at 50 Hz with room to spare.

**Panes:**

| Pane | Content |
|---|---|
| **Screen** | Host video, `Tk_PhotoPutBlock`, 1×/2×/3× scale, keyboard focus → `hb->ops->key` |
| **Registers** | AF BC DE HL IX IY SP PC AF' …, flags as toggles, IFF1/2, IM, R, I, live |
| **Memory map** | 128 blocks of `_membankPtr` as a colour strip (PHYSICAL / PHYS-VRAM / PHYS-HW / RAM / VRAM / ROM / FUNC / PTR) + bank number + wait-state/T-sync overlay. **Banking bugs become visible at a glance.** |
| **Bus trace** | Scrolling cycle list: `T-state · type(M1/RD/WR/IN/OUT/INTA/NMIA/RFSH) · addr · data · waits`. Filterable, exportable. Not obtainable on hardware. |
| **Disassembly** | Follows PC, uses `dbgsh.c`'s existing disassembler, breakpoint gutter |
| **Memory viewer** | Hex/ASCII, follows `_membankPtr` (physical vs PSRAM) like `dbgsh`'s `dm` |
| **I/O map** | Which of the 64 K `ioPtr[]` entries are claimed, by which driver |
| **Signals** | `/INT /NMI /BUSRQ /BUSACK /HALT /WAIT /RESET` LEDs, host CLK Hz, `emulSpeedHz`, loop count |
| **dbgsh terminal** | CDC 1, full ICE shell |
| **Serial terminals** | CDC 0 / 2 / 3 |
| **Intercore** | Live `requestQueue` / `responseQueue` contents and depths — makes Core0↔Core1 protocol stalls obvious |
| **IPC / SPI link** | Decoded `ipc_frame_hdr_t` frames both directions: opcode, filename, sector, length, CRC (computed vs received), HS timing, retry count. Fault-injection controls live here. |
| **ESP32 tasks** | FreeRTOS task list per virtual core: name, priority, state (RUN/READY/BLOCKED on what), stack high-water, plus a per-core timeline strip showing which task held the run token. **This is where task-starvation designs become visible.** |
| **ESP32 log** | `ESP_LOGI/W/E` stream, tag-filterable, colourised |
| **ESP32 storage** | SD mount point + open files + sector cache hit/miss; NVS key/value table; partition table and OTA slot state |
| **ESP32 network** | All three interfaces side by side — **STA** (state machine `STA_START`→`CONNECTED`→`GOT_IP`, SSID, RSSI), **AP** (clients, `dhcps` leases), **NCM** (`tud_mounted`, link state, DHCP lease to the host, and a live view of the connect/backoff ladder with its current timer). Buttons inject: disconnect, reconnect, auth failure, IP change, host unplug/re-enumerate, slow NCM driver, DHCP timeout. |
| **Web server** | Live HTTP request log (method, URI, status, bytes) and an "Open in browser" button → the bound address, serving the real `SD/default/webfs/` files through the real `WiFi.cpp` handlers |
| **Media** | Mount/eject FDD, QD, CMT tape queue, RAM-file — drives the same task path (`CMT_QUEUE_CHANGE`, `FLOPPY_DISK_CHANGE`) the web GUI uses |
| **Controls** | Run / Halt / Step / Step-over / Reset-Z80 / Reset-host / **Reset-ESP32** / persona selector / time mode / speed slider / `--esp=` mode |

**Headless:** `--headless` skips `Tk_Init` entirely (Tcl only), so the *same binary*
runs CI scripts. `--script foo.tcl` executes a test script against the full C command set.

---

## 5. Build system

Standalone CMake project under `projects/tzpuPico/sim/` — **not** part of the pico-sdk
build, so it can never disturb firmware builds.

The two firmwares must not see each other's shim headers, so each is compiled as its own
object library with its own include path — `rp2350fw` gets `picohal/` first, `esp32fw`
gets `espidfhal/` first. They meet only at link time and through `vspi.c`.

```cmake
cmake_minimum_required(VERSION 3.16)
project(pZ80sim C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

find_package(TCL REQUIRED)          # Debian: tcl-dev tk-dev  (both present on this host)
find_package(TK  REQUIRED)
find_package(Threads REQUIRED)

# ---- RP2350 firmware, compiled against picohal ------------------------------
add_library(rp2350fw OBJECT
    ${TZPU_SRC}/Z80CPU.c ${TZPU_SRC}/ESP.c ${TZPU_SRC}/FSPI.c
    ${TZPU_SRC}/dbgsh.c  ${TZPU_SRC}/cJSON.c ${TZPU_SRC}/usb_bridge.c
    ${TZPU_SRC}/model/BaseZ80/main.c
    ${pZ80_drivers_sharp_src}                     # mirrors src/CMakeLists.txt
    ${Z80_LIB}/sources/Z80.c)
target_include_directories(rp2350fw BEFORE PRIVATE picohal)
target_include_directories(rp2350fw PRIVATE
    ${TZPU_SRC} ${TZPU_SRC}/include ${Z80_LIB}/API ${ZETA_LIB}/API)
target_compile_definitions(rp2350fw PRIVATE
    BUILD_SIM=1 TARGET_MODEL_SHARP INCLUDE_DBGSH DEBUG
    Z80_WITH_RESET_SIGNAL USE_STDIO PICO_FLASH_SIZE_BYTES=0x1000000
    PROJECT_VER=0 PROJECT_DATE="sim")

# ---- ESP32 firmware, compiled against espidfhal (C++) -----------------------
add_library(esp32fw OBJECT
    ${ESP_SRC}/tzpuPico.cpp ${ESP_SRC}/CommandProcessor.cpp ${ESP_SRC}/SDCard.cpp
    ${ESP_SRC}/FSPI.cpp     ${ESP_SRC}/IO.cpp   ${ESP_SRC}/NVS.cpp
    ${ESP_SRC}/WiFi.cpp     ${ESP_SRC}/untar.c  ${ESP_SRC}/cJSON.c)
target_include_directories(esp32fw BEFORE PRIVATE espidfhal)
target_include_directories(esp32fw PRIVATE ${ESP_SRC} ${ESP_SRC}/include)
target_compile_definitions(esp32fw PRIVATE BUILD_SIM=1)

# ---- CSP machine cores, compiled against cspshim (CSP tree never modified) ---
add_library(cspvm OBJECT
    ${CSP}/src/vm/mz700/mz700.cpp ${CSP}/src/vm/mz700/memory.cpp
    ${CSP}/src/vm/mz700/keyboard.cpp ${CSP}/src/vm/mz700/floppy.cpp
    ${CSP}/src/vm/mz700/quickdisk.cpp ${CSP}/src/vm/mz700/ramfile.cpp
    ${CSP}/src/vm/{device,event,i8253,i8255,datarec,disk,mb8877,z80pio,z80sio,and}.cpp
    ${CSP}/src/{fileio,common}.cpp
    cspshim/emu_shim.cpp cspshim/osd_shim.cpp)
target_include_directories(cspvm BEFORE PRIVATE cspshim)
target_include_directories(cspvm PRIVATE ${CSP}/src ${CSP}/src/vm)

# ---- Simulator ---------------------------------------------------------------
add_executable(pZ80sim
    src/main.c src/simcore.c src/simtime.c src/bus_sim.c src/flashimg.c
    src/vspi.c src/esp_sim.c src/cdc_sim.c src/trace.c src/gui_tk.c
    picohal/hal_impl.c
    espidfhal/{freertos_shim.c,httpd_shim.c,vfs_shim.c,nvs_shim.c,
               wifi_shim.c,ncm_shim.c,misc_shim.c}
    host/hb_csp.cpp host/hb_generic.c
    $<TARGET_OBJECTS:rp2350fw> $<TARGET_OBJECTS:esp32fw> $<TARGET_OBJECTS:cspvm>)

target_compile_options(pZ80sim PRIVATE
    -g -O1 -fno-omit-frame-pointer
    -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast)

target_link_libraries(pZ80sim ${TK_LIBRARY} ${TCL_LIBRARY} Threads::Threads m)
```

A third object library, `cspvm`, compiles the CSP machine sources against `cspshim/`
(`-I cspshim` first, then `common_source_project-fm7/source/src`). CSP's tree is
referenced in place and never modified.

**Symbol-collision watch — three colliding namespaces, not one:**

| Collision | Where |
|---|---|
| `cJSON_*` | `src/cJSON.c` **and** `esp32/main/cJSON.c` |
| `FSPI_*` | `src/FSPI.c` (master) **and** `esp32/main/FSPI.cpp` (slave) |
| `tud_*` / TinyUSB | RP2350 4×CDC-ACM **and** ESP32-S3 CDC-ACM+NCM |

`ipc_protocol.h` is intentionally identical on both sides, so it stays shared — with a
`_Static_assert` on `sizeof(ipc_frame_hdr_t)` guarding that it stays that way. The rest
are resolved by compiling the ESP32 object library with `-fvisibility=hidden` plus an
objcopy symbol-prefix pass (`esp32_`), driven from CMake with no source edits.

This is the one genuinely fiddly bit of the build. **Validate it in a Phase 0 spike
before anything else is written** — compile `cJSON.c` twice and link, and prove both
TinyUSB surfaces coexist.

Also build under **ASan** and **TSan** variants — `pZ80sim_asan` / `pZ80sim_tsan`. TSan
in particular will audit the RP2350 Core0/Core1 shared-state discipline (the `volatile`
cross-core flags in `t_Z80CPU`) *and* the ESP32 task-shared state, something neither real
build can ever check.

Per the project's cross-platform convention, ship `sim/setup_sim.sh` / `.ps1` /
`.cmd` that install `tcl-dev`/`tk-dev` (or ActiveTcl on Windows) and build.

---

## 6. Directory layout

```
projects/tzpuPico/sim/
├── CMakeLists.txt
├── README.md
├── setup_sim.sh / .cmd / .ps1
├── picohal/                     # RP2350: pico-sdk stand-ins
│   ├── pico/{stdlib.h,printf.h,multicore.h,time.h,bootrom.h,util/queue.h}
│   ├── hardware/{gpio,pio,pwm,vreg,clocks,watchdog,xip_cache,dma,spi,sync,flash,irq}.h
│   ├── hardware/structs/{sio,pio,watchdog,powman,qmi}.h
│   ├── tusb.h
│   └── hal_impl.c
├── espidfhal/                   # ESP32: ESP-IDF stand-ins
│   ├── freertos/{FreeRTOS.h,task.h,queue.h,semphr.h,event_groups.h,portmacro.h}
│   ├── driver/{gpio,uart,spi_slave,spi_common,sdspi_host,sdmmc_host}.h
│   ├── soc/{soc,rtc_cntl_reg,timer_group_struct,timer_group_reg}.h
│   ├── esp_{system,log,err,timer,http_server,wifi,netif,event,vfs,vfs_fat,ota_ops,
│   │        partition,efuse,app_format,rom_crc,rom_sys,mac,random}.h
│   ├── {nvs,nvs_flash,sdmmc_cmd,sdkconfig}.h  hal/gpio_hal.h  lwip/*.h
│   ├── freertos_shim.c          # 2 virtual cores, run tokens, tasks/queues/sems
│   ├── httpd_shim.c             # esp_http_server over POSIX sockets, :8080
│   ├── vfs_shim.c               # FAT/SD → host directory or FAT image
│   ├── nvs_shim.c               # NVS + partitions + OTA + efuse, file-backed
│   ├── wifi_shim.c              # scripted WiFi/netif/event state machine
│   └── misc_shim.c              # logging, timers, CRC, restart, gpio, uart
├── src/
│   ├── main.c          # args, mmap, thread launch, Tk_Main / headless
│   ├── simcore.c/.h    # shared state, snapshot, run/halt/step, thread lifecycle
│   ├── simtime.c/.h    # master T-state clock (shared by BOTH MCUs), throttle modes
│   ├── bus_sim.c       # Z80CPU_*Physical*, fake pio_0/1/2, sio_hw
│   ├── flashimg.c/.h   # mmap + RP2350 flash-image builder
│   ├── vspi.c/.h       # virtual SPI master/slave, HS line, OOB UART, fault injection
│   ├── esp_sim.c       # --esp=stub: ESP.h directly over local SD tree
│   ├── cdc_sim.c/.h    # tud_cdc_n_* → PTY / TCP / GUI
│   ├── trace.c/.h      # lock-free SPSC bus / exec / IPC / task trace rings
│   └── gui_tk.c        # Tcl/Tk embedding, C commands, photo blit
├── gui/
│   └── gui.tcl         # Tk layout (also embedded as fallback string)
├── cspshim/                     # CSP: decouple vm/ from Qt (never edit CSP itself)
│   ├── emu.h  osd.h  config.h   # ~30 emu-> + ~11 osd-> methods actually used by vm/
│   ├── emu_shim.cpp             # bitmap/font API → our RGB framebuffer → Tk photo
│   └── osd_shim.cpp             # check_feature / get_feature_* static table, logging
├── host/
│   ├── hostboard.h
│   ├── hb_csp.cpp               # PICOZ80 : public DEVICE, run-token hand-off, board vtable
│   ├── hb_generic.c             # dependency-free 64K board for BaseZ80/OpenZ80 + unit tests
│   └── hb_pcw9512.c             # hand-written: not covered by CSP (BUSRQ/BUSACK/NMI)
├── sd/  -> symlink to ../SD/default          # the ESP32's virtual SD card
├── web/ -> symlink to ../esp32/webserver     # served by the real WiFi.cpp handlers
├── run/     # PTY symlinks cdc0..cdc3, flash.img, psram.img, esp_flash.img,
│            # nvs.json, efuse.bin, *.simtrace
└── tests/
    ├── boot_mz700.tcl  boot_mz80a.tcl  dbgsh_smoke.tcl
    ├── banking_mz700.tcl  cmt_save_load.tcl  fdc_wd1773.tcl
    ├── ipc_crc.tcl  ipc_faultinject.tcl  esp_boot.tcl  web_gui.tcl
    └── run_all.sh
```

---

## 7. Phased plan

Estimates are focused engineering days.

### Phase 0 — Scaffolding & RP2350 HAL (4–5 d)
**First**, a half-day spike proving the two-firmware link model: compile `cJSON.c` twice
(once per object library) and confirm the visibility/objcopy-prefix scheme resolves the
collision. Then `picohal/` for every header the RP2350 tree includes; `flashimg.c` mmap +
flash-image builder; `cdc_sim` stubbed to stdout; `--esp=stub` only.

**Deliverable:** `pZ80sim --headless --esp=stub` reaches `main()`'s `while(true)` service
loop and prints the boot banner + `ML>`, with Core 1 running a `hb_generic` board that
returns `0xFF` (Z80 executes `RST 38h` forever).
**Acceptance:** clean under ASan; RP2350 `.bin` md5 unchanged by the `#ifndef BUILD_SIM`
edits; symbol-collision scheme proven.

### Phase 1 — Bus HAL + generic board + dbgsh (3–4 d)
`bus_sim.c` with the ten physical functions, fake PIO IRQs, T-state accounting, trace
ring. `hb_generic.c`. `cdc_sim` PTY + TCP. `simtime.c`.

**Deliverable:** a hand-written Z80 test program in the generic board's ROM runs to
completion; `minicom -D sim/run/cdc1` gives a working ICE — `regs`, `step`, `break`,
`dis`, `dm`, `wm`, `go`.
**Acceptance:** `tests/dbgsh_smoke.tcl` passes headlessly. TSan clean on the Core0/Core1
shared flags.

### Phase 2 — CSP integration, MZ-700 as the test bed (6–8 d)
**Start with a 1-day spike** answering the one open question on paper: does `cspshim/`
(our own `emu.h`/`osd.h`/`config.h`) let `vm/mz700/` + its shared devices compile and run
without Qt? If not, fall back to Qt-offscreen. Decide with code, not analysis.

Then: `cspshim/` for the measured `emu->`/`osd->` surface; `hb_csp.cpp` with
`PICOZ80 : public DEVICE` substituted for `new Z80(...)`; the run-token rendezvous;
CSP framebuffer → our RGB buffer; `esp_sim.c` over `SD/default/`.

**Deliverable:** the real `config_MZ-700_*.json` persona loads from the built flash
image and the picoZ80 boots CSP's MZ-700 to the monitor prompt — with CSP's accurate
video, keyboard, 8253/8255 and `datarec` cassette underneath it.
**Acceptance:** `tests/boot_mz700.tcl` asserts the monitor prompt from the CSP
framebuffer; a bank-switch script asserts `_membankPtr` transitions match `MZ700.c`'s
intent; wait-state config verified through `read_data8w()`.

*Once the shim exists, MZ-800 and MZ-1500 are the same CSP target and should fall out
within a day each.*

### Phase 3 — Virtual SPI link + `--esp=framed` (3–4 d)
`vspi.c`: full-duplex transport, HS handshake line, 4-byte DMA alignment, OOB UART,
fault injection. `FSPI.c` back in the build. ESP32 side is still a behavioural responder
(no FreeRTOS shim yet), but speaking real `ipc_protocol.h` frames with real CRC32.

**Deliverable:** every RP2350 IPC opcode (RDS/WRS/RBURST/WBURST/RFILE/WFILE/INF/RFD/RQD/RRF/NOP)
round-trips correctly.
**Acceptance:** `tests/ipc_crc.tcl` (CRC identical both sides, all frame sizes incl.
non-4-byte-multiple payloads); `tests/ipc_faultinject.tcl` (injected CRC error →
`ESP_readSector` retry recovers within 5 attempts).

### Phase 4 — ESP32 dual-core: `espidfhal` + `esp0`/`esp1` (7–9 d)
The FreeRTOS shim (2 virtual cores, run tokens, tasks/queues/semaphores/event groups),
VFS/SD, NVS, partitions/OTA/efuse, logging, timers, GPIO, UART, `spi_slave` bound to
`vspi`. Compile and run `tzpuPico.cpp`, `CommandProcessor.cpp`, `SDCard.cpp`,
`FSPI.cpp`, `IO.cpp`, `NVS.cpp`, `untar.c`. **`WiFi.cpp` excluded at this stage** —
stubbed at its entry points.

**Deliverable:** `--esp=full` boots the real ESP32 `app_main()` on two virtual cores;
`CommandProcessor::waitForCommand` services genuine SPI frames from the RP2350; the
Z80 boots MZ-700 with all storage served by the real `SDCard.cpp` (sector cache and
8-sector read-ahead included).
**Acceptance:** `tests/esp_boot.tcl`; TSan clean across both MCUs; ESP32 task pane shows
correct per-core scheduling.

### Phase 5 — Tcl/Tk GUI (6–7 d)
`gui_tk.c` + `gui.tcl`: all panes from §4.8 — Z80 side (screen, registers, memory map,
bus trace, signals, disassembly, memory) and ESP32 side (task list, log, storage, NVS,
WiFi, IPC frames, HTTP log), plus terminals, media and controls.

**Deliverable:** interactive `pZ80sim`. Type on the virtual MZ-700, watch the bus trace,
single-step from the GUI or `dbgsh`, see the memory map recolour as banks switch, and
watch the ESP32 tasks hand off the run token while a sector read is in flight.

### Phase 6 — Web server + virtual WiFi/NCM (6–7 d)
`httpd_shim.c` (21 functions), `wifi_shim.c` (STA/AP state machine + `dhcps`) and
`ncm_shim.c` (TinyUSB `tud_network_*` / `tinyusb_net_*` + the USB host model);
`WiFi.cpp` into the build. Web files need no work — they already come off the SD mount
from Phase 4.

**Deliverable:** a browser reaches the real web GUI — `personality.htm`, `configgui.js`,
`cmt.js` — over both virtual interfaces, driven by the real `WiFi.cpp` handlers against
the running simulator. Config changes, CMT queue edits, disk mounts and firmware-update
flows are all exercisable from the browser.
**Acceptance:** `tests/web_gui.tcl` drives `/`, `/data`, `/cmt`, `/tasks`, `/ota-*`
headlessly; `tests/ncm_backoff.tcl` walks the full `USB_NCM_*` retry ladder to the 60 s
cap in milliseconds of wall time; a Playwright script clicks through a persona change in
`personality.htm` and asserts the RP2350 received the reverse command.

### Phase 7 — Storage, media & determinism (4–5 d)
FDD/QD/CMT/RAM-file mounting through the real task path; `WD1773`/`QDDrive`/`CMT`
exercised; reverse-command injector; `.simtrace` record/replay across *both* MCUs;
`--esp-sched-seed` race hunting.

**Deliverable:** boot RFS/TZFS from a virtual floppy; save and re-load a CMT tape;
`DRIVE_MODE_CHANGE` toggles behave; a captured fault replays bit-identically.

### Phase 8 — CI (2–3 d)
`--headless --script`; the `tests/` suite; a Jenkins job running it on every push
alongside the firmware builds.

**Deliverable:** green/red per-persona boot + driver + IPC + web regression signal on
every commit.

### Phase 9 — More machines (ongoing)
Now mostly wiring rather than writing, because CSP supplies the hardware:

| Work | CSP target | Est. |
|---|---|---|
| MZ-800, MZ-1500 | `vm/mz700/` (already built in Phase 2) | ~1 d each |
| MZ-80A, MZ-80K | `vm/mz80k/` | ~2 d for the pair |
| MZ-80B, MZ-2000/2200, MZ-2500 | `vm/mz2500/` (incl. `mz80b.cpp`) | ~3 d for the set |
| X1 / X1turbo | `vm/x1/` | ~2 d |
| PCW-9512 | **hand-written** `hb_pcw9512.c` | 3–4 d |
| Einstein TC01 | **hand-written** `hb_einstein.c` | 3–4 d |

Each new CSP machine costs a persona config, a keyboard map, and whatever slice of
`emu->`/`osd->` surface that machine touches beyond MZ-700's.

| Milestone | Phases | Days |
|---|---|---|
| Z80 side usable, headless, on a real MZ-700 | 0–2 | 13–17 |
| + real SPI/IPC link under test | 0–3 | 16–21 |
| + real ESP32 firmware on two cores | 0–4 | 23–30 |
| + full GUI | 0–5 | 29–37 |
| + web GUI in a browser over virtual WiFi/NCM | 0–6 | 33–42 |
| + media, determinism, CI | 0–8 | 39–50 |

Adopting CSP costs ~2 extra days in Phase 2 (the shim) and saves an estimated **20–30
days** across Phase 9 — plus it delivers accuracy no hand-written board would reach.

The ESP32 half roughly doubles the project. **Phases 0–3 are still independently
valuable and shippable** — if the ESP-IDF shim turns out worse than estimated, the
`--esp=framed` mode from Phase 3 already covers the protocol, which is where most of the
cross-MCU risk lives.

---

## 8. Risks & mitigations

| Risk | Severity | Mitigation |
|---|---|---|
| Editing `Z80CPU.c` destabilises the firmware | **High** | Preprocessor-only wrapping; md5-identical `.bin` as a hard acceptance gate. No code is moved, rewritten or reformatted. |
| Tcl/Tk called from a worker thread → random crashes | High | Architectural rule: Tk only on the main thread; workers publish to shared state; `after 20` polls. Enforce with a `assert(pthread_self()==guiThread)` in every C-command entry point. |
| Simulator passes, hardware fails (timing/electrical) | **High — inherent** | Stated up front as out of scope. The simulator gates *logic*; hardware still gates *timing*. Do not let a green CI create false confidence about bus timing. |
| 64-bit pointer size changes PSRAM struct layout | Medium | `_Static_assert` on `sizeof(t_Z80PSRAM)`; optional `-m32` headless build for parity checks. |
| `mmap` at `0x10000000` blocked (ASLR/hardened kernel, macOS, Windows) | Medium | Verified working on this Debian host. Fallback: build with a `SIM_MEM_BASE` offset and a tiny address-translation macro applied only to the four `FLASH_*_ADDR` constants. Windows uses `VirtualAlloc(MEM_RESERVE|MEM_COMMIT)` at the same base. |
| **ESP-IDF shim is bigger than estimated** (WiFi/lwip/httpd internals pull in more than the measured surface) | **High** | Phases are ordered so `--esp=framed` (Phase 3) delivers the protocol coverage *before* the FreeRTOS shim is attempted. `WiFi.cpp` is deliberately deferred to Phase 6 and can be dropped entirely without losing the rest. Hard rule: shim only what the application actually calls — never chase IDF completeness. |
| **Symbol collisions between the two firmwares** (`cJSON`, `FSPI_*`, `flash_ram.h`, **and `tud_*` — both MCUs run TinyUSB**) | **High** | Separate object libraries with separate include paths; `-fvisibility=hidden` + objcopy symbol prefixing on the ESP32 objects. Proven by a spike in Phase 0 *before* any other work. |
| **Licence incompatibility: CSP is GPL v2, picoZ80 is GPL v3-or-later** | **High — legal, not technical** | CSP's README states "GPL Version 2"; the repo carries no `COPYING` and its source headers carry no "or any later version" clause, so treat it as **GPLv2-only** until confirmed. GPLv2-only and GPLv3 cannot be combined in a *distributed* work. **For an internal, undistributed dev tool this is a non-issue.** Before any public release: (a) ask upstream (Takeda / K.Ohta) to confirm "v2 or later", or (b) don't ship the CSP-backed boards — `hb_generic` and the hand-written boards are unaffected. **Resolve before release, not before starting.** |
| **`cspshim/` is bigger than the measured `emu->`/`osd->` surface** | Medium | Surface was measured, not guessed (~30 `emu->` + ~11 `osd->`), but only for `vm/mz700/`; each new machine may add more. Phase 2 opens with a 1-day spike, and the Qt-offscreen fallback needs no shim at all. |
| **CSP and Core 1 race on CSP's non-thread-safe devices** | Medium | Strict run-token alternation (§4.4.2) — exactly one thread live inside CSP at any moment. TSan on the rendezvous. |
| **Raw ICMP ping needs privileges; port 80 needs `CAP_NET_BIND_SERVICE`; `--net=tap` needs root** | Low | Defaults avoid all three: port 8080, `127/8` addresses (no setup on Linux), TCP-connect fallback for ping. The setup script offers `setcap` and persistent TAP devices for those who want the real addresses. |
| FreeRTOS run-token model deadlocks or starves under load | Medium | Token released at every documented blocking point; a watchdog thread flags any virtual core with no token holder for >1 s and dumps both task lists. TSan on the shim itself. |
| ESP32 dual-core model gives false confidence about ISR-level races | Medium | Documented in §1 as out of scope. The shim has no ISR concept; it models *task* concurrency only. The known SPI-ISR-starves-timer-task crash is explicitly not reproducible. |
| C++ ESP32 sources drag in IDF C++ assumptions | Low | They use only `<vector>/<map>/<string>/<functional>/<sstream>` — plain hosted C++17. |
| Host-board accuracy drifts from real hardware | Medium | Cross-check against `common_source_project-fm7` / MiSTer `SharpMZ` behaviour; treat the board as a *test fixture*, not a competing emulator — when in doubt, the real machine wins. |
| Scope creep into "write a full MZ emulator" | Medium | The board only needs enough fidelity to exercise the *firmware*. Sound, precise raster effects and cycle-exact video are explicitly out of scope. |
| `dbgsh.c` is 5,859 lines and heavily `#ifdef`'d | Low | It compiles as-is once `tud_cdc_n_*` exists; its `romID` linker-GC workaround is a no-op on the host. |

---

## 9. Decisions I need from you

1. **Is the GPLv2/GPLv3 question worth settling now?** CSP is the right technical
   choice regardless, and for an internal tool nothing blocks. But if you ever intend to
   publish the simulator, a short email to upstream asking whether "GPL Version 2" means
   "or later" is cheap to send now and expensive to need later.

2. **GUI look — single window with dockable panes, or notebook tabs?**
   Tk's `ttk::panedwindow` + `ttk::notebook` both work; panes suit a debugger better but
   need more screen area. Note the CSP framebuffer arrives as an RGB buffer we blit into
   a Tk photo, so the host screen is just another pane either way.

3. **Is `WiFi.cpp` + the web server in scope?** It is 6,418 lines and 228 `httpd_*`
   call sites — roughly a third of the whole ESP32 effort, and the only part that pulls
   in an HTTP server shim. Serving the real web GUI in a browser against the simulator is
   a genuinely useful capability, but it is also the easiest thing to cut. I've planned
   it as Phase 6 so it can be dropped without disturbing anything before it.

4. **How faithful should the FreeRTOS scheduler be?**
   *(a)* the run-token model as planned — at most one task per virtual core, preemption
   on priority at hand-off; or *(b)* a simpler "every task is just a pthread, let the OS
   schedule" model, which is a third of the work but loses the per-core serialisation
   that makes starvation bugs visible. I've planned (a).

5. **Repo placement and the CSP dependency** — `projects/tzpuPico/sim/` as planned, or a
   sibling top-level project? It shares `src/` and `esp32/main/` directly, so in-tree is
   simpler. Separately: should CSP be a git submodule / pinned checkout rather than an
   assumed path at `/dvlp/Projects/common_source_project-fm7`? The setup scripts need a
   deterministic answer, and you already mirror CSP to Gitea.

6. **CI scope** — should Phase 8 target the existing picoZ80 Jenkins jobs, or a separate
   `picoZ80-sim` job so a simulator failure never blocks a firmware release?
