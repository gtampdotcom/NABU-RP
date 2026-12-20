/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            psram.c
// Created:         Jan 2025
// Version:         v1.0
// Author(s):       Philip Smart
// Description:     Functions to initialise, configure and test the PSRAM and QSPI interace.
// Credits:         Original code came from the internet but I dont have the authors details.
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:   v1.00 Jan 2025 - Initial write.
//
// Notes:           See Makefile to enable/disable conditional components
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and#or modify
// it under the terms of the GNU General Public License as published
// by the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This source file is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
/////////////////////////////////////////////////////////////////////////////////////////////////////////
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/qmi.h"
#include "hardware/structs/xip_ctrl.h"
#include "hardware/structs/clocks.h"
#include "hardware/clocks.h"
#include "hardware/sync.h"
#include "psram.h"

//Add module "hardware_structs and hardware_sync"

void __no_inline_not_in_flash_func(psram_set_qmi_timing)()
{
    // Make sure flash is deselected - QMI doesn't appear to have a busy flag(!)
    int timeout = 10000;
    while ((ioqspi_hw->io[1].status & IO_QSPI_GPIO_QSPI_SS_STATUS_OUTTOPAD_BITS) != IO_QSPI_GPIO_QSPI_SS_STATUS_OUTTOPAD_BITS)
    {
        timeout--;
        if (!timeout)
            break;
    }

    // At sys_clk <= 320MHz, use the full 133MHz flash spec (divisor=3, SCK=106.7MHz,
    // rxdelay=3 — sample point at the SCK period boundary, safe with PCB round-trip
    // margin).  Above 320MHz, the shorter system-clock period makes rxdelay=divisor
    // marginal at divisor=3, so fall back to 100MHz limit (divisor=4, more headroom).
    const int clock_hz = clock_get_hz(clk_sys);
    const int max_flash_freq = (clock_hz <= 320000000) ? 133000000 : 100000000;
    const int divisor = (clock_hz + max_flash_freq - 1) / max_flash_freq;
    int rxdelay = divisor;
    if (rxdelay > 7)
        rxdelay = 7;
    qmi_hw->m[0].timing = (1 << QMI_M0_TIMING_COOLDOWN_LSB) | (rxdelay << QMI_M0_TIMING_RXDELAY_LSB) | (divisor << QMI_M0_TIMING_CLKDIV_LSB);

    // Force a read through XIP to ensure the timing is applied
    volatile uint32_t *ptr = (volatile uint32_t *) 0x14000000;
    (void) *ptr;
}

void __no_inline_not_in_flash_func(psram_set_flash_timing_for_freq)(uint32_t target_sys_hz)
{
    // Pre-set flash QMI M0 timing conservatively for a target system clock frequency.
    // Called BEFORE set_sys_clock_hz() — the timing must be safe at BOTH the current
    // boot frequency AND the target frequency, because set_sys_clock_pll() runs from
    // flash and the clock transitions mid-function.
    //
    // Uses 100MHz max flash SCK so the divisor is high enough to keep flash safe
    // during the entire transition.  psram_set_qmi_timing() is called immediately
    // AFTER set_sys_clock_hz() to apply the final optimized timing.
    int timeout = 10000;
    while ((ioqspi_hw->io[1].status & IO_QSPI_GPIO_QSPI_SS_STATUS_OUTTOPAD_BITS) != IO_QSPI_GPIO_QSPI_SS_STATUS_OUTTOPAD_BITS)
    {
        timeout--;
        if (!timeout)
            break;
    }

    // Conservative 100MHz limit ensures safe flash access at all points during the
    // clock transition (boot freq → 48MHz USB PLL → target freq).
    const int max_flash_freq = 100000000;
    const uint32_t current_hz = clock_get_hz(clk_sys);
    const uint32_t max_hz = (target_sys_hz > current_hz) ? target_sys_hz : current_hz;
    const int divisor = (max_hz + max_flash_freq - 1) / max_flash_freq;
    int rxdelay = divisor;
    if (rxdelay > 7)
        rxdelay = 7;
    qmi_hw->m[0].timing = (1 << QMI_M0_TIMING_COOLDOWN_LSB) | (rxdelay << QMI_M0_TIMING_RXDELAY_LSB) | (divisor << QMI_M0_TIMING_CLKDIV_LSB);

    // Force a read through XIP to ensure the timing is applied.
    volatile uint32_t *ptr = (volatile uint32_t *) 0x14000000;
    (void) *ptr;
}

// Busy-wait helper with timeout. Returns true if condition cleared, false on timeout.
// Timeout is in iterations (~10ns each at 150MHz), not wall-clock.
#define QMI_BUSY_TIMEOUT 100000

static bool __no_inline_not_in_flash_func(qmi_wait_not_busy)(void)
{
    for (int t = QMI_BUSY_TIMEOUT; t > 0; t--)
    {
        if ((qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) == 0)
            return true;
    }
    return false;
}

static bool __no_inline_not_in_flash_func(qmi_wait_tx_empty)(void)
{
    for (int t = QMI_BUSY_TIMEOUT; t > 0; t--)
    {
        if ((qmi_hw->direct_csr & QMI_DIRECT_CSR_TXEMPTY_BITS) != 0)
            return true;
    }
    return false;
}

size_t __no_inline_not_in_flash_func(psram_detect)()
{
    // Locals.
    int psram_size = 0;

    // Try and read the PSRAM ID via direct_csr.
    qmi_hw->direct_csr = 30 << QMI_DIRECT_CSR_CLKDIV_LSB | QMI_DIRECT_CSR_EN_BITS;

    // Need to poll for the cooldown on the last XIP transfer to expire
    // (via direct-mode BUSY flag) before it is safe to perform the first
    // direct-mode operation
    if (!qmi_wait_not_busy())
        goto detect_fail;

    // Send PSRAM Reset Enable (0x66) + Reset (0x99) in SPI mode to force known state.
    // This handles the case where PSRAM retained QPI mode from a previous RP2350 run
    // (PSRAM keeps state across soft-reset, and may survive brief power glitches).
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    qmi_hw->direct_tx = 0x66;
    if (!qmi_wait_not_busy())
        goto detect_fail;
    (void) qmi_hw->direct_rx;
    qmi_hw->direct_csr &= ~(QMI_DIRECT_CSR_ASSERT_CS1N_BITS);

    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    qmi_hw->direct_tx = 0x99;
    if (!qmi_wait_not_busy())
        goto detect_fail;
    (void) qmi_hw->direct_rx;
    qmi_hw->direct_csr &= ~(QMI_DIRECT_CSR_ASSERT_CS1N_BITS);

    // Brief delay for reset to complete (~50us for APS6404)
    for (volatile int d = 0; d < 10000; d++) {}

    // Exit out of QMI in case we've inited already (quad-mode exit)
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;

    // Transmit as quad.
    qmi_hw->direct_tx = QMI_DIRECT_TX_OE_BITS | QMI_DIRECT_TX_IWIDTH_VALUE_Q << QMI_DIRECT_TX_IWIDTH_LSB | 0xf5;

    if (!qmi_wait_not_busy())
        goto detect_fail;

    (void) qmi_hw->direct_rx;

    qmi_hw->direct_csr &= ~(QMI_DIRECT_CSR_ASSERT_CS1N_BITS);

    // Read the id
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    uint8_t kgd = 0;
    uint8_t eid = 0;

    for (size_t i = 0; i < 7; i++)
    {
        if (i == 0)
        {
            qmi_hw->direct_tx = 0x9f;
        }
        else
        {
            qmi_hw->direct_tx = 0xff;
        }

        if (!qmi_wait_tx_empty())
            goto detect_fail;
        if (!qmi_wait_not_busy())
            goto detect_fail;

        if (i == 5)
        {
            kgd = qmi_hw->direct_rx;
        }
        else if (i == 6)
        {
            eid = qmi_hw->direct_rx;
        }
        else
        {
            (void) qmi_hw->direct_rx;
        }
    }

    // Disable direct csr.
    qmi_hw->direct_csr &= ~(QMI_DIRECT_CSR_ASSERT_CS1N_BITS | QMI_DIRECT_CSR_EN_BITS);

    if (kgd == 0x5D)
    {
        psram_size = 1024 * 1024;  // 1 MiB
        uint8_t sizeId = eid >> 5;
        if (eid == 0x26 || sizeId == 2)
        {
            psram_size *= 8;  // 8 MiB
        }
        else if (sizeId == 0)
        {
            psram_size *= 2;  // 2 MiB
        }
        else if (sizeId == 1)
        {
            psram_size *= 4;  // 4 MiB
        }
    }

    return psram_size;

detect_fail:
    // Timed out waiting for QMI — clean up and return 0.
    qmi_hw->direct_csr &= ~(QMI_DIRECT_CSR_ASSERT_CS1N_BITS | QMI_DIRECT_CSR_EN_BITS);
    return 0;
}

void __no_inline_not_in_flash_func(psram_timing)(int freq)
{
    // Set PSRAM timing for APS6404
    //
    // Using an rxdelay equal to the divisor isn't enough when running the APS6404 close to 133MHz.
    // So: don't allow running at divisor 1 above 100MHz (because delay of 2 would be too late),
    // and add an extra 1 to the rxdelay if the divided clock is >= 100MHz (i.e. sys clock >= 200MHz).
    if (freq <= 0)
        freq = 133000000;
    const int max_psram_freq = freq;
    const int clock_hz = clock_get_hz(clk_sys);
    int divisor = (clock_hz + max_psram_freq - 1) / max_psram_freq;
    if (divisor == 1 && clock_hz > 100000000)
    {
        divisor = 2;
    }
    int rxdelay = divisor;
    if (clock_hz / divisor >= 100000000)
    {
        rxdelay += 1;
    }
    if (rxdelay > 7)
        rxdelay = 7;

    // - Max select must be <= 8us.  The value is given in multiples of 64 system clocks.
    // - Min deselect must be >= 18ns.  The value is given in system clock cycles - ceil(divisor / 2).
    const int clock_period_fs = 1000000000000000ll / clock_hz;
    int maxSelect = (125 * 1000000) / clock_period_fs;  // 125 = 8000ns / 64
    if (maxSelect > 63)
        maxSelect = 63;
    const int minDeselect = (18 * 1000000 + (clock_period_fs - 1)) / clock_period_fs - (divisor + 1) / 2;

    qmi_hw->m[1].timing = 1 << QMI_M1_TIMING_COOLDOWN_LSB | QMI_M1_TIMING_PAGEBREAK_VALUE_1024 << QMI_M1_TIMING_PAGEBREAK_LSB |
                          maxSelect << QMI_M1_TIMING_MAX_SELECT_LSB | minDeselect << QMI_M1_TIMING_MIN_DESELECT_LSB | rxdelay << QMI_M1_TIMING_RXDELAY_LSB |
                          divisor << QMI_M1_TIMING_CLKDIV_LSB;

    // Set PSRAM commands and formats
    qmi_hw->m[1].rfmt = QMI_M1_RFMT_PREFIX_WIDTH_VALUE_Q << QMI_M1_RFMT_PREFIX_WIDTH_LSB | QMI_M1_RFMT_ADDR_WIDTH_VALUE_Q << QMI_M1_RFMT_ADDR_WIDTH_LSB |
                        QMI_M1_RFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M1_RFMT_SUFFIX_WIDTH_LSB | QMI_M1_RFMT_DUMMY_WIDTH_VALUE_Q << QMI_M1_RFMT_DUMMY_WIDTH_LSB |
                        QMI_M1_RFMT_DATA_WIDTH_VALUE_Q << QMI_M1_RFMT_DATA_WIDTH_LSB | QMI_M1_RFMT_PREFIX_LEN_VALUE_8 << QMI_M1_RFMT_PREFIX_LEN_LSB |
                        6 << QMI_M1_RFMT_DUMMY_LEN_LSB;

    qmi_hw->m[1].rcmd = 0xEB;

    qmi_hw->m[1].wfmt = QMI_M1_WFMT_PREFIX_WIDTH_VALUE_Q << QMI_M1_WFMT_PREFIX_WIDTH_LSB | QMI_M1_WFMT_ADDR_WIDTH_VALUE_Q << QMI_M1_WFMT_ADDR_WIDTH_LSB |
                        QMI_M1_WFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M1_WFMT_SUFFIX_WIDTH_LSB | QMI_M1_WFMT_DUMMY_WIDTH_VALUE_Q << QMI_M1_WFMT_DUMMY_WIDTH_LSB |
                        QMI_M1_WFMT_DATA_WIDTH_VALUE_Q << QMI_M1_WFMT_DATA_WIDTH_LSB | QMI_M1_WFMT_PREFIX_LEN_VALUE_8 << QMI_M1_WFMT_PREFIX_LEN_LSB;

    qmi_hw->m[1].wcmd = 0x38;

    for (int i = 0; i < 1024; i++)
    {                                                      // 1024 is usually enough
        *(volatile uint8_t *) (0x18000000 + (i * 8)) = 0;  // invalidate only
    }
}

size_t __no_inline_not_in_flash_func(psram_init)(uint cs_pin, int freq)
{
    gpio_set_function(cs_pin, GPIO_FUNC_XIP_CS1);

    size_t psram_size = psram_detect();

    if (!psram_size)
    {
        return 0;
    }

    //
    // Enable writes to PSRAM
    hw_set_bits(&xip_ctrl_hw->ctrl, XIP_CTRL_WRITABLE_M1_BITS);

    psram_set_qmi_timing();
    //
    //    return psram_size;

    // Enable direct mode, PSRAM CS, clkdiv of 10.
    qmi_hw->direct_csr = 10 << QMI_DIRECT_CSR_CLKDIV_LSB | QMI_DIRECT_CSR_EN_BITS | QMI_DIRECT_CSR_AUTO_CS1N_BITS;
    if (!qmi_wait_not_busy())
    {
        qmi_hw->direct_csr = 0;
        return 0;
    }

    // Enable QPI mode on the PSRAM
    const uint CMD_QPI_EN = 0x35;
    qmi_hw->direct_tx = QMI_DIRECT_TX_NOPUSH_BITS | CMD_QPI_EN;

    if (!qmi_wait_not_busy())
    {
        qmi_hw->direct_csr = 0;
        return 0;
    }

    // Setup default timing.
    psram_timing(freq);

    // Disable direct mode
    qmi_hw->direct_csr = 0;

    // Enable writes to PSRAM
    hw_set_bits(&xip_ctrl_hw->ctrl, XIP_CTRL_WRITABLE_M1_BITS);

    // One single safe dummy read to confirm PSRAM is alive
    volatile uint32_t dummy = *(volatile uint32_t *) 0x14000000;
    (void) dummy;
    return psram_size;
}
