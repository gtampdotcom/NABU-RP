/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            dbgsh_devices.inl
// Created:         Aug 2026
// Author(s):       Philip Smart
// Description:     Debug shell commands for the virtual device framework and the signal interlink.
//                  Included directly by dbgsh.c so it shares its shPrintf/argument helpers.
//
//                    dev                       - list configured devices
//                    sig [set <ref> <0|1>]     - list or force signal levels
//                    dma [id] [regs|force]     - Z80 DMA register dump / manual trigger
//                    ctc [id]                  - Z80 CTC channel dump
//                    pio [id]                  - Z80 PIO port dump
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Aug 2026 v1.0 - Initial write.
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////
// This source file is free software: you can redistribute it and/or modify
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

#include "devices.h"
#include "drivers/Z80DMA.h"
#include "drivers/Z80CTC.h"
#include "drivers/Z80PIO.h"
#include "drivers/MC6850.h"
#include "drivers/I8251.h"
#include "drivers/MSM5832.h"
#include "drivers/Centronics.h"
#include "drivers/Z80SIO.h"

// ---------------------------------------------------------------------------------------------------
// dev - list the configured devices.
// ---------------------------------------------------------------------------------------------------
static void cmdDev(t_CPU *cpu, int argc, char **argv)
{
    int count = devicesCount();

    (void)cpu;

    // The trace is checked before the empty-device guard: a fall-through with nothing configured is
    // itself a legitimate thing to look at.
    if (argc >= 2 && strcasecmp(argv[1], "trace") == 0)
    {
        if (argc >= 3 && strcasecmp(argv[2], "on") == 0)
        {
            devicesTraceClear();
            devicesTraceEnable(true);
            shPrintf("Device I/O trace ON, ring cleared (%d entries).\r\n", DEVICE_TRACE_MAX);
            return;
        }
        if (argc >= 3 && strcasecmp(argv[2], "off") == 0)
        {
            devicesTraceEnable(false);
            shPrintf("Device I/O trace OFF.\r\n");
            return;
        }
        if (argc >= 3 && strcasecmp(argv[2], "clear") == 0)
        {
            devicesTraceClear();
            shPrintf("Device I/O trace cleared.\r\n");
            return;
        }

        // Compact one-line-per-access form, for diffing a whole boot against a reference trace from
        // another implementation.  The table form wraps and carries decoration that defeats diff.
        if (argc >= 3 && strcasecmp(argv[2], "raw") == 0)
        {
            int held = devicesTraceCount();

            shPrintf("# raw trace, %d entry(s), oldest first: <R|W> <addr> <value>\r\n", held);
            for (int t = 0; t < held; t++)
            {
                const t_devTraceEntry *e = devicesTraceAt(t);
                if (e == NULL)
                    continue;
                shPrintf("%c %04X %02X%s\r\n", e->isRead ? 'R' : 'W', e->addr, e->value,
                         e->claimed ? "" : " !undecoded");
            }
            shPrintf("# end\r\n");
            return;
        }

        {
            int held = devicesTraceCount();

            shPrintf("Device I/O trace (%s), %d entry(s), oldest first:\r\n",
                     devicesTraceEnabled() ? "recording" : "stopped", held);
            if (held == 0)
            {
                shPrintf("  nothing recorded - 'dev trace on', run the program, then 'dev trace'.\r\n");
                return;
            }
            shPrintf("  #   Addr    Dir    Value  Decoded by\r\n");
            shPrintf("  --- ------  -----  -----  ----------\r\n");
            for (int t = 0; t < held; t++)
            {
                const t_devTraceEntry *e = devicesTraceAt(t);
                if (e == NULL)
                    continue;
                // "not decoded" is the interesting line: the access missed every device and the Z80
                // was handed 0xFF rather than anything the device model produced.
                shPrintf("  %3d 0x%04X  %-5s  0x%02X   %s\r\n", t, e->addr,
                         e->isRead ? "read" : "write", e->value,
                         e->claimed ? devicesAt(e->devIdx)->id : "-- NOT DECODED --");
            }
        }
        return;
    }

    if (count == 0)
    {
        shPrintf("No devices configured.  Add a \"device\" array to config.json.\r\n");
        return;
    }

    // "dev <id>" - the instance's live internals.  The decode table below says what a device IS; this says
    // what it is DOING, which is what matters when a transfer stops halfway and the host sits polling it.
    if (argc >= 2)
    {
        t_devInstance *dev = devicesFindById(argv[1]);

        if (dev == NULL)
        {
            shPrintf("No device with id '%s'.  'dev' lists them.\r\n", argv[1]);
            return;
        }
        shPrintf("%s (%s) at %s 0x%04lX size %lu\r\n", dev->id, dev->name, dev->isIO ? "IO" : "MEM",
                 (unsigned long) dev->addr, (unsigned long) dev->size);

#ifdef TARGET_CPU_Z80
        if (strcasecmp(dev->name, "Z80DMA") == 0 && dev->ctx != NULL)
        {
            static const char *stateName[] = { "disabled", "inactive", "suspended", "active" };
            t_Z80DMA *dma = (t_Z80DMA *) dev->ctx;

            shPrintf("  enabled    %s%s\r\n", dma->enabled ? "yes" : "no",
                     dma->forceReady ? " (force ready)" : "");
            shPrintf("  state      %s, RDY line %s -> %s\r\n",
                     stateName[dma->state & 3], dma->readyLine ? "high" : "low",
                     Z80DMA_isReady(dma) ? "READY" : "not ready");
            shPrintf("  port A     %04X (programmed %02X%02X)  port B     %04X\r\n",
                     dma->addrA, dma->regs[0][2], dma->regs[0][1], dma->addrB);
            shPrintf("  counter    %ld of %ld\r\n", (long) dma->upcount, (long) dma->blocklen);
            shPrintf("  status     %02X   read mask %02X   vector %02X\r\n",
                     Z80DMA_statusByte(dma), dma->regs[6][1], dma->vector);
            shPrintf("  WR0 %02X  WR1 %02X  WR2 %02X  WR3 %02X  WR4 %02X  WR5 %02X  WR6 %02X\r\n",
                     dma->regs[0][0], dma->regs[1][0], dma->regs[2][0], dma->regs[3][0],
                     dma->regs[4][0], dma->regs[5][0], dma->regs[6][0]);
            if (dma->burstThrottled)
                shPrintf("  burst guard cut %lu visit(s) short - maxBurst may be too low\r\n",
                         (unsigned long) dma->burstThrottled);
        }
#endif
        return;
    }

    shPrintf("Id           Type        Space  Addr    Size  BusAck  MaxBurst\r\n");
    shPrintf("------------ ----------- -----  ------  ----  ------  --------\r\n");
    for (int idx = 0; idx < count; idx++)
    {
        t_devInstance *dev = devicesAt(idx);
        shPrintf("%-12s %-11s %-5s  0x%04lX  %4lu  %-6s  %lu\r\n",
                 dev->id, dev->name, dev->isIO ? "IO" : "MEM",
                 (unsigned long)dev->addr, (unsigned long)dev->size,
                 dev->busack ? "yes" : "no", (unsigned long)dev->maxBurst);
    }
}

// ---------------------------------------------------------------------------------------------------
// sig - list every declared pin with its level, or force one for bring-up.
// ---------------------------------------------------------------------------------------------------
static void cmdSig(t_CPU *cpu, int argc, char **argv)
{
    (void)cpu;

    if (argc >= 4 && strcasecmp(argv[1], "set") == 0)
    {
        int handle = Signal_find(argv[2]);
        if (handle < 0)
        {
            shPrintf("Unknown signal '%s'\r\n", argv[2]);
            return;
        }
        Signal_drive(handle, (argv[3][0] == '1'));
        shPrintf("%s = %c\r\n", argv[2], argv[3][0] == '1' ? '1' : '0');
        return;
    }

    if (Signal_count() == 0)
    {
        shPrintf("No signals declared (no devices configured).\r\n");
        return;
    }

    shPrintf("Signal                 Dir    Level\r\n");
    shPrintf("---------------------- -----  -----\r\n");
    for (int idx = 0; idx < Signal_count(); idx++)
    {
        const char *devId = NULL;
        const char *pin   = Signal_nameAt(idx, &devId);
        uint8_t     dir   = Signal_dirAt(idx);
        char        ref[40];

        if (pin == NULL || pin[0] == '\0')
            continue;

        snprintf(ref, sizeof(ref), "%s.%s", devId ? devId : "?", pin);
        shPrintf("%-22s %-5s  %d\r\n", ref,
                 dir == SIG_IN ? "in" : (dir == SIG_OUT ? "out" : "bidir"),
                 Signal_level(idx) ? 1 : 0);
    }
    shPrintf("\r\nUse: sig set <dev.pin> <0|1>\r\n");
}

// ---------------------------------------------------------------------------------------------------
// Helper: find a device of a given type, either by explicit id or the first of that type.
// ---------------------------------------------------------------------------------------------------
static t_devInstance *devByTypeOrId(const char *type, int argc, char **argv)
{
    if (argc >= 2)
    {
        t_devInstance *dev = devicesFindById(argv[1]);
        if (dev != NULL)
            return (dev);
    }
    for (int idx = 0; idx < devicesCount(); idx++)
    {
        t_devInstance *dev = devicesAt(idx);
        if (strcasecmp(dev->name, type) == 0)
            return (dev);
    }
    return (NULL);
}

#ifdef TARGET_CPU_Z80
// ---------------------------------------------------------------------------------------------------
// dma - register dump and manual trigger.
// ---------------------------------------------------------------------------------------------------
static void cmdDma(t_CPU *cpu, int argc, char **argv)
{
    t_devInstance *dev = devByTypeOrId("Z80DMA", argc, argv);
    t_Z80DMA      *dma;
    static const char *stateName[] = { "DISABLED", "ENABLED/inactive", "ENABLED/SUSPENDED", "ACTIVE" };

    (void)cpu;

    if (dev == NULL || dev->ctx == NULL)
    {
        shPrintf("No Z80DMA device configured.\r\n");
        return;
    }
    dma = (t_Z80DMA *)dev->ctx;

    if (argc >= 3 && strcasecmp(argv[2], "force") == 0)
    {
        shPrintf("Forcing a transfer on '%s'...\r\n", dev->id);
        Z80DMA_run(dma);
    }

    shPrintf("Z80DMA '%s' at 0x%04lX\r\n", dev->id, (unsigned long)dev->addr);
    shPrintf("  WR0=%02X WR1=%02X WR2=%02X WR3=%02X WR4=%02X WR5=%02X WR6=%02X\r\n",
             dma->regs[0][0], dma->regs[1][0], dma->regs[2][0], dma->regs[3][0],
             dma->regs[4][0], dma->regs[5][0], dma->regs[6][0]);
    shPrintf("  class=%d %s   portA=%s/%s   portB=%s/%s\r\n",
             dma->regs[0][0] & 3,
             (dma->regs[0][0] & 4) ? "A->B" : "B->A",
             (dma->regs[1][0] & 0x08) ? "IO " : "MEM",
             ((dma->regs[1][0] >> 4) & 2) == 2 ? "fixed" : ((dma->regs[1][0] & 0x10) ? "inc" : "dec"),
             (dma->regs[2][0] & 0x08) ? "IO " : "MEM",
             ((dma->regs[2][0] >> 4) & 2) == 2 ? "fixed" : ((dma->regs[2][0] & 0x10) ? "inc" : "dec"));
    shPrintf("  mode=%s  timingA=%02X timingB=%02X  blocklen=%04X\r\n",
             ((dma->regs[4][0] >> 5) & 3) == 0 ? "byte" :
             (((dma->regs[4][0] >> 5) & 3) == 1 ? "continuous" : "burst"),
             dma->regs[1][1], dma->regs[2][1],
             (unsigned)((dma->regs[0][4] << 8) | dma->regs[0][3]));
    shPrintf("  addrA=%04X addrB=%04X count=%ld  status=%02X  state=%s\r\n",
             dma->addrA, dma->addrB, (long)dma->upcount, Z80DMA_statusByte(dma),
             stateName[dma->state & 3]);
    shPrintf("  enabled=%d ready=%d forceReady=%d busMaster=%d intPending=%d vector=%02X\r\n",
             dma->enabled, Z80DMA_isReady(dma), dma->forceReady, dma->busMaster,
             dma->reqIntr, dma->vector);
    if (dma->burstThrottled)
        shPrintf("  burst guard hit %lu time(s) - maxburst=%lu\r\n",
                 (unsigned long)dma->burstThrottled, (unsigned long)dev->maxBurst);
    shPrintf("\r\nUse: dma [id] force   to trigger a transfer by hand.\r\n");
}

// ---------------------------------------------------------------------------------------------------
// ctc - channel dump.
// ---------------------------------------------------------------------------------------------------
#endif  // TARGET_CPU_Z80 (Z80 DMA)

static void cmdCtc(t_CPU *cpu, int argc, char **argv)
{
    t_devInstance *dev = devByTypeOrId("Z80CTC", argc, argv);
    t_Z80CTC      *ctc;

    (void)cpu;

    if (dev == NULL || dev->ctx == NULL)
    {
        shPrintf("No Z80CTC device configured.\r\n");
        return;
    }
    ctc = (t_Z80CTC *)dev->ctx;

    shPrintf("Z80CTC '%s' at 0x%04lX  vectorBase=%02X\r\n",
             dev->id, (unsigned long)dev->addr, ctc->vectorBase);
    shPrintf("Ch  Ctrl  Mode     Presc  TC   Count  Run  Int  Pend\r\n");
    shPrintf("--  ----  -------  -----  ---  -----  ---  ---  ----\r\n");
    for (int idx = 0; idx < CTC_CHANNELS; idx++)
    {
        t_ctcChannel *c = &ctc->ch[idx];
        shPrintf("%d   %02X    %-7s  %-5d  %3d  %5d  %-3s  %-3s  %s\r\n",
                 idx, c->control,
                 (c->control & CTC_CW_COUNTER) ? "counter" : "timer",
                 (c->control & CTC_CW_PRESCALE256) ? 256 : 16,
                 c->timeConstant == 0 ? 256 : c->timeConstant,
                 c->counter,
                 c->running ? "yes" : "no",
                 (c->control & CTC_CW_INT_ENABLE) ? "on" : "off",
                 c->intPending ? "yes" : "no");
    }
    shPrintf("Next event in %lu phi cycles\r\n", (unsigned long)Z80CTC_cyclesToNextEvent(ctc));
}

// ---------------------------------------------------------------------------------------------------
// pio - port dump.
// ---------------------------------------------------------------------------------------------------
static void cmdPio(t_CPU *cpu, int argc, char **argv)
{
    t_devInstance *dev = devByTypeOrId("Z80PIO", argc, argv);
    t_Z80PIO      *pio;
    static const char *modeName[] = { "0 output", "1 input", "2 bidir", "3 control" };

    (void)cpu;

    if (dev == NULL || dev->ctx == NULL)
    {
        shPrintf("No Z80PIO device configured.\r\n");
        return;
    }
    pio = (t_Z80PIO *)dev->ctx;

    shPrintf("Z80PIO '%s' at 0x%04lX\r\n", dev->id, (unsigned long)dev->addr);
    shPrintf("Port  Mode       Out  In   IOSel  OutMask  IntCtrl  Mask  Rdy  Vec  Pend\r\n");
    shPrintf("----  ---------  ---  ---  -----  -------  -------  ----  ---  ---  ----\r\n");
    for (int idx = 0; idx < 2; idx++)
    {
        t_pioPort *p = &pio->port[idx];
        shPrintf("%c     %-9s  %02X   %02X   %02X     %02X       %02X       %02X    %d    %02X   %s\r\n",
                 idx == 0 ? 'A' : 'B', modeName[p->mode & 3],
                 p->outReg, p->inReg, p->ioSelect, Z80PIO_outputMask(pio, (uint8_t)idx),
                 p->intCtrl, p->intMask, p->rdy ? 1 : 0, p->vector,
                 p->intPending ? "yes" : "no");
    }
}

// ---------------------------------------------------------------------------------------------------
// ser - serial device state (ACIA / USART / DART), and a way to inject and capture characters without
//       needing a terminal attached to the USB channel.
//       ser            - show every serial device
//       ser <id> tx <text>  - push text into the device's receive path, as if it arrived from the host
//       ser <id> rx    - drain and print whatever the guest has transmitted
// ---------------------------------------------------------------------------------------------------
static void cmdSer(t_CPU *cpu, int argc, char **argv)
{
    t_devInstance *dev = NULL;
    int            shown = 0;

    (void)cpu;

    if (argc >= 2)
        dev = devicesFindById(argv[1]);

    // ---- Inject or drain. --------------------------------------------------------------------------
    if (dev != NULL && argc >= 3 && dev->ctx != NULL)
    {
        bool isAcia  = (strcasecmp(dev->name, "MC6850")  == 0);
        bool isUsart = (strcasecmp(dev->name, "I8251")   == 0);
        bool isDart  = (strcasecmp(dev->name, "Z80DART") == 0);

        if (strcasecmp(argv[2], "tx") == 0 && argc >= 4)
        {
            int n = 0;
            for (int a = 3; a < argc; a++)
            {
                for (const char *c = argv[a]; *c; c++)
                {
                    if (isAcia)       MC6850_rxPush((t_MC6850 *)dev->ctx, (uint8_t)*c);
                    else if (isUsart) I8251_rxPush((t_I8251 *)dev->ctx, (uint8_t)*c);
                    else if (isDart)  Z80SIO_rxPush((t_Z80SIO *)dev->ctx, SIO_CH_A, (uint8_t)*c);
                    n++;
                }
                if (a + 1 < argc)
                {
                    if (isAcia)       MC6850_rxPush((t_MC6850 *)dev->ctx, ' ');
                    else if (isUsart) I8251_rxPush((t_I8251 *)dev->ctx, ' ');
                    else if (isDart)  Z80SIO_rxPush((t_Z80SIO *)dev->ctx, SIO_CH_A, ' ');
                    n++;
                }
            }
            // Most software expects a line to be terminated.
            if (isAcia)       MC6850_rxPush((t_MC6850 *)dev->ctx, '\r');
            else if (isUsart) I8251_rxPush((t_I8251 *)dev->ctx, '\r');
            else if (isDart)  Z80SIO_rxPush((t_Z80SIO *)dev->ctx, SIO_CH_A, '\r');

            shPrintf("Injected %d character(s) into '%s' receive path.\r\n", n + 1, dev->id);
            return;
        }

        if (strcasecmp(argv[2], "rx") == 0)
        {
            uint8_t b;
            int     n = 0;

            shPrintf("Transmitted by the guest: \"");
            for (;;)
            {
                bool got = false;
                if (isAcia)       got = MC6850_txPop((t_MC6850 *)dev->ctx, &b);
                else if (isUsart) got = I8251_txPop((t_I8251 *)dev->ctx, &b);
                else if (isDart)  got = Z80SIO_txPop((t_Z80SIO *)dev->ctx, SIO_CH_A, &b);
                if (!got) break;
                shPrintf("%c", (b >= 32 && b < 127) ? b : '.');
                n++;
            }
            shPrintf("\"  (%d byte(s))\r\n", n);
            return;
        }
    }

    // ---- Summary. ----------------------------------------------------------------------------------
    for (int idx = 0; idx < devicesCount(); idx++)
    {
        t_devInstance *d = devicesAt(idx);

        if (d->ctx == NULL)
            continue;

        if (strcasecmp(d->name, "MC6850") == 0)
        {
            t_MC6850 *a = (t_MC6850 *)d->ctx;
            shPrintf("%-8s MC6850  ctrl=%02X status=%02X  rdrf=%d tdre=%d irq=%d  dcd=%d cts=%d\r\n",
                     d->id, a->control, a->status,
                     (a->status & ACIA_SR_RDRF) ? 1 : 0, (a->status & ACIA_SR_TDRE) ? 1 : 0,
                     (a->status & ACIA_SR_IRQ) ? 1 : 0, a->dcd, a->cts);
            shown++;
        }
        else if (strcasecmp(d->name, "I8251") == 0)
        {
            t_I8251 *u = (t_I8251 *)d->ctx;
            static const char *exp[] = { "mode", "sync1", "sync2", "command" };
            shPrintf("%-8s I8251   mode=%02X cmd=%02X status=%02X  expecting=%s  dsr=%d cts=%d\r\n",
                     d->id, u->mode, u->command, u->status, exp[u->expect & 3], u->dsr, u->cts);
            shown++;
        }
        else if (strcasecmp(d->name, "Z80DART") == 0)
        {
            t_Z80SIO *sio = (t_Z80SIO *)d->ctx;
            shPrintf("%-8s Z80DART chA rr0=%02X wr1=%02X  chB rr0=%02X wr1=%02X  ius=%d\r\n",
                     d->id, sio->ch[0].rr[0], sio->ch[0].wr[1],
                     sio->ch[1].rr[0], sio->ch[1].wr[1], sio->iusSp);
            shown++;
        }
    }

    if (shown == 0)
        shPrintf("No serial devices configured.\r\n");
    else
        shPrintf("\r\nUse: ser <id> tx <text>   inject into the guest\r\n"
                 "     ser <id> rx          read what the guest sent\r\n");
}

// ---------------------------------------------------------------------------------------------------
// rtc - real time clock state, and a way to see what the guest would read.
// ---------------------------------------------------------------------------------------------------
static void cmdRtc(t_CPU *cpu, int argc, char **argv)
{
    t_devInstance *dev = devByTypeOrId("MSM5832", argc, argv);
    t_MSM5832     *rtc;
    static const char *dayName[] = { "Sun","Mon","Tue","Wed","Thu","Fri","Sat" };

    (void)cpu;

    if (dev == NULL || dev->ctx == NULL)
    {
        shPrintf("No MSM5832 device configured.\r\n");
        return;
    }
    rtc = (t_MSM5832 *)dev->ctx;
    MSM5832_update(rtc);

    shPrintf("MSM5832 '%s' at 0x%04lX  %s  hold=%d  offset=%lld s\r\n",
             dev->id, (unsigned long)dev->addr, rtc->mode24 ? "24 hour" : "12 hour",
             rtc->hold, (long long)rtc->epochOffsetSec);
    shPrintf("  Guest reads: 20%d%d-%d%d-%d%d %d%d:%d%d:%d%d  %s\r\n",
             rtc->reg[MSM_REG_Y10], rtc->reg[MSM_REG_Y1],
             rtc->reg[MSM_REG_MO10], rtc->reg[MSM_REG_MO1],
             rtc->reg[MSM_REG_D10] & 0x03, rtc->reg[MSM_REG_D1],
             rtc->reg[MSM_REG_H10] & 0x03, rtc->reg[MSM_REG_H1],
             rtc->reg[MSM_REG_MI10], rtc->reg[MSM_REG_MI1],
             rtc->reg[MSM_REG_S10], rtc->reg[MSM_REG_S1],
             dayName[rtc->reg[MSM_REG_W] % 7]);
    shPrintf("  Registers:");
    for (int i = 0; i < MSM_REG_COUNT; i++)
        shPrintf(" %X", rtc->reg[i] & 0x0F);
    shPrintf("\r\n");

    if (!rtc->timeValid)
        shPrintf("  NOTE: the system clock has not been set from the network yet.\r\n");
}

// ---------------------------------------------------------------------------------------------------
// prn - printer port state, and a way to see what has been printed without a terminal attached.
//       prn            - show state
//       prn <id> dump  - drain the queue and print it here instead of sending it to USB
// ---------------------------------------------------------------------------------------------------
static void cmdPrn(t_CPU *cpu, int argc, char **argv)
{
    t_devInstance *dev = devByTypeOrId("Centronics", argc, argv);
    t_Centronics  *c;

    (void)cpu;

    if (dev == NULL || dev->ctx == NULL)
    {
        shPrintf("No Centronics device configured.\r\n");
        return;
    }
    c = (t_Centronics *)dev->ctx;

    if (argc >= 3 && strcasecmp(argv[2], "dump") == 0)
    {
        uint8_t b;
        int     n = 0;

        shPrintf("Queued output:\r\n");
        while (Centronics_pop(c, &b))
        {
            shPrintf("%c", (b == '\n' || b == '\r' || (b >= 32 && b < 127)) ? b : '.');
            n++;
        }
        shPrintf("\r\n(%d byte(s) drained - they will NOT now reach the USB printer channel)\r\n", n);
        return;
    }

    shPrintf("Centronics '%s' at 0x%04lX  USB channel %d\r\n",
             dev->id, (unsigned long)dev->addr, VSER_CHANNEL_PRN);
    shPrintf("  data=%02X control=%02X  strobe=%s  busy=%d  sent=%lu byte(s)\r\n",
             c->data, c->control,
             c->strobeMode == CENT_STROBE_AUTO ? "on data write" : "on control strobe",
             byteRingHasSpace(&c->out) ? 0 : 1, (unsigned long)c->bytesSent);
    shPrintf("\r\nUse: prn [id] dump   to read the queue here instead of over USB.\r\n");
}
