/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            BBCNet.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Virtual Econet interface for the BBC persona - the BBC glue around the host-independent
//                  MC6854 ADLC model in drivers/MC6854.c, carrying Econet over IP as AUN.
//
//                  Hardware: the BBC's Econet module is a 68B54 ADLC decoded at $FEA0-$FEBF (register =
//                  address & 3) with its IRQ on /NMI, plus the station-number links read at $FE18-$FE1F.
//                  NFS 3.60 / ANFS 4.x program it (CR1 $C1 -> CR4 $1E, CR3 $00, CR1 $82, CR2 $67 at init;
//                  receive with RIE and 2-byte transfers, transmit with TIE/RTS two bytes per NMI) and
//                  run the four-way Econet handshake - scout, ack, data, ack - frame by frame.
//
//                  This glue: (1) overlays both windows with FUNC entries that feed the chip model and
//                  return the configured station (writes never reach the bus - the real ADLC stays idle
//                  with no clock); (2) turns the ADLC IRQ into an NMI edge; (3) translates the four-way
//                  handshake into AUN (Acorn Universal Networking: one UDP datagram per Econet packet,
//                  port 32768, 8-byte header: type, port, control, pad, 32-bit sequence) the way a
//                  bridge does - a scout is acknowledged locally, the data frame becomes an AUN unicast,
//                  the AUN ack becomes the final frame; an incoming unicast is presented as a scout, the
//                  ROM's ack brings the data frame, the ROM's final ack is returned as an AUN ack;
//                  immediates and broadcasts map to their AUN types. The handshake runs on Core 1 (fast
//                  tick) beside the chip; Core 0's main loop moves datagrams between two PSRAM rings and
//                  the ESP32's UDP socket.
//
//                  Addressing: stations map to IP:port by the AUN convention (station = low byte of the
//                  address, port 32768), with explicit entries for the fileserver and any host that
//                  does not follow it; incoming datagrams are attributed the same way.
//
//                  Stack rule (as the other BBC devices): FUNC handlers, chip callbacks and the fast
//                  tick run on Core 1 - no printing there; the poll reports.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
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

#include "drivers/Acorn/BBCNet.h"
#include "drivers/MC6854.h"
#include "drivers/Acorn/BBCModelB.h"
#ifdef BUILD_SIM
#include <unistd.h>
#endif

// PSRAM rings: 0x0F0000-0x0FFFFF (between the FDC cache and the cassette buffers). Uncached alias only.
#define NET_RING_BASE   0x0F0000u
#define NET_SLOT_BYTES  1600u
#define NET_OUT_SLOTS   8u
#define NET_IN_SLOTS    16u
_Static_assert(NET_RING_BASE + (NET_OUT_SLOTS + NET_IN_SLOTS) * NET_SLOT_BYTES <= 0x100000u, "net rings overlap the cassette buffers");

// AUN.
#define AUN_PORT          32768u
#define AUN_TYPE_BCAST    1
#define AUN_TYPE_UNICAST  2
#define AUN_TYPE_ACK      3
#define AUN_TYPE_NAK      4
#define AUN_TYPE_IMM      5
#define AUN_TYPE_IMMREPLY 6
#define AUN_HDR           8
#define NET_MAX_PAYLOAD   (NET_SLOT_BYTES - 8u - AUN_HDR)

// Econet timing (emulated protocol time, microseconds): the scout ack a real peer returns ~ a frame
// time later; a transfer that gets no answer is abandoned after the ROM's own timeout anyway.
#define NET_SCOUT_ACK_US   300u      // a real receiver's scout ack arrives within a few hundred us (after the sender has turned the line round).
// AUN peer answer (ack / immediate reply). Under the ROM's 4s "Line jammed" count: a dead transfer must
// release the line before the ROM's retry polls for idle.
#define NET_STAGE_TIMEOUT_US 2000000u
#define NET_RX_RETRY_US      20000u    // scout/immediate presented and the ROM let it pass (no turn-round): a sender re-sends its scout...
#define NET_RX_REJECT_US     60000u    // ...a few times before it gives up: not listening on that port (AUN: NAK, the bridge drops the packet).
#define NET_PEND_FORCE_US    2000u     // a scheduled frame blocked by unread bytes in the chip: the peer transmits anyway (they overrun).
#define NET_PEND_DROP_US     200000u   // a scheduled frame the receiver (in reset) never took: lost on the wire.
// After a transfer of the ROM's dies (no answer): the line stays quiet this long before anything new is
// presented - the ROM must see the idle and leave its ack-wait first.
#define NET_SETTLE_US        1500u
#define NET_TICK_CYCLES      80u       // ADLC byte time at the 2MHz host clock: 40us = 200kbit/s Econet. Drives the core's second device timer.
#define NET_BYTE_US        40u          // 200 kbit/s line.

typedef struct { uint32_t ip; uint16_t port; uint16_t len; uint8_t data[NET_SLOT_BYTES - 8u]; } t_NetPkt;

typedef struct { uint8_t station, net; uint32_t ip; uint16_t port; } t_NetHost;

enum { ST_IDLE = 0, ST_SCOUT_SENT, ST_SCOUT_ACKED, ST_DATA_SENT, ST_IMM_SENT, ST_SCOUT_RX, ST_DATA_RX, ST_IMM_RX };

static struct
{
    uint8_t    enable, clock;
    uint8_t    station, net;           // ours.
    uint8_t    stationCfg;             // configured (0 = derive from IP).
    uint8_t    stationRom;             // the station the ROM last transmitted as, when it differed from ours (Core 0 logs it once).
    uint8_t    stationWas;             // ... and what ours was at the time.
    uint16_t   aunPort;
    uint32_t   ourIp;                  // network byte order, from the ESP32.
    t_NetHost  server;                 // the fileserver (station 254 unless configured).
    t_NetHost  hosts[BBCNET_MAX_HOSTS];
    uint8_t    nHosts;
    t_M6502CPU *cpu;
    t_MC6854   adlc;
    t_MC6854Host host;
    // Four-way handshake.
    uint8_t    stage;
    uint64_t   stageUs;                // when the stage was entered / the pending event is due.
    uint8_t    peerStn, peerNet;
    uint32_t   peerIp; uint16_t peerPort;
    uint8_t    ctrl, port;
    uint32_t   seq, peerSeq;           // our next sequence; sequence of the packet we are acking.
    uint8_t    pend[NET_SLOT_BYTES];   // frame waiting to be presented to the ROM (fabricated or payload).
    uint16_t   pendLen;
    uint8_t    pendDue;                // 1 = present pend when due and the receiver is idle.
    uint8_t    rxPayload[NET_SLOT_BYTES];
    uint16_t   rxPayloadLen;
    // Rings (indices in SRAM, slots in PSRAM). out: Core 1 -> Core 0; in: Core 0 -> Core 1.
    volatile uint32_t outHead, outTail, inHead, inTail;
    // Core 0 service.
    uint8_t    sockOpen, sockNum;
    uint32_t   lastPollMs, lastTrafficMs;
    uint32_t   svcCalls, svcPolls, svcMaxGapMs, svcLastMs;   // Core 0 service cadence (diagnostics).
    uint32_t   openTryMs;              // last socket open/bind attempt (retried every 2 s, not every call).
    volatile uint8_t evBindFail;       // the AUN port could not be bound (reported once from the poll).
    uint32_t   sendMaxMs, recvMaxMs, sendTotMs, recvTotMs, sends, recvs;   // SPI transaction cost.
    uint32_t   replyLastMs, replyMaxMs, dropRxReset, dropCr1;             // reply latency; frames lost to RX reset.
    uint64_t   lastUdpOutUs;
    uint32_t   tickMinUs; uint64_t lastTickUs;   // debug: throttle FastTick to the board's coarse cadence.
    uint8_t    deviceMode;                       // catalogue device, not the BBC persona's interface: no window, IRQ via hook.
    void     (*irqHook)(void *ctx, bool asserted); void *irqCtx;
    uint32_t   stallUs, stallEvery, stallCnt;    // debug (sim): inject CPU-thread stalls between slices.
    uint32_t   lagMs, lossPct, rnd, lostDbg;     // debug: link impairment - socket poll interval override, random datagram loss.
    // Duplicate suppression: the last unicast we acknowledged (the peer repeats it when our ack is lost).
    uint32_t   dups;
    uint32_t   rejectRun;                        // consecutive scouts the ROM did not take.
    uint64_t   rxFirstUs; uint32_t rxTries, retries;   // receive side: when the scout was first presented, how often re-sent.
    uint32_t   refused, flushed;                 // frames the ROM would not take (dropped after the scout retries) / queued frames dropped with them.
    struct { uint32_t ip, seq; uint16_t port; } seen[8]; uint8_t seenHead;   // unicasts already presented (or refused): a repeat is dropped, not shown twice.
    volatile uint8_t evWedge; uint32_t wedgeMs;  // Core 1 -> Core 0: the engine looks wedged, dump the trace.
    uint64_t   irqSinceUs; uint8_t irqWedge; uint32_t irqWedges;   // IRQ level standing with nobody servicing it (no edge can follow).
    uint64_t   settleUntilUs;                    // no inbound presentation before this (line settling after a dead transfer).
    uint32_t   ackMiss;                          // acks that matched no transfer in progress (late, or for a datagram the link lost).
    uint32_t   collisions;                       // the ROM transmitted its own frame while one of ours waited for its answer.
    uint8_t    traceRec;                         // trace rings record (always, cheap); trace_on = stream them.
    // Reporting.
    uint32_t   txFrames, rxFrames, udpOut, udpIn, acks, naks, timeouts, nmis, dropsBusy, delivered;
    volatile uint8_t evInit, evUp, evStage;
    volatile uint16_t trHead, trTail;
    uint32_t   trace[256];
    volatile uint8_t trace_on;
} s_net;

enum { NT_TXFRAME = 1, NT_RXFRAME, NT_UDPOUT, NT_UDPIN, NT_STAGE, NT_NMI, NT_DROP, NT_TIMEOUT, NT_TIME };

// The chip's clock is the 6502's: emulated time from the core's cycle count (2MHz host -> two cycles
// per microsecond), not the wall clock. The ROMs' handlers are timed against the line in 6502 cycles
// (RDA must be read before the idle detector fires, two bytes per NMI, FC before the next TDRA...),
// and on the board Core 1 loses hundreds of microseconds at a time to flash contention while Core 0
// talks to the ESP32. Against a wall clock those stalls made the ROM late and the chip's priority
// tree then hid the data behind an idle it had no right to see yet - the ROM gave up on a half-read
// ack and left the receiver wedged. In 6502 time a stalled core is simply not late. Core 1 only (it
// carries the 32-bit counter's wrap); Core 0's statistics use netRealUs.
static uint64_t s_cycHi;
static uint32_t s_cycLast;
static inline uint64_t __not_in_flash_func(netNowUs)(void)
{
    uint32_t c = s_net.cpu ? s_net.cpu->_M6502.cycles : 0;
    if (c < s_cycLast) s_cycHi += 0x100000000ull;
    s_cycLast = c;
    return ((s_cycHi + c) >> 1);
}

static inline uint64_t netRealUs(void)
{
    #ifndef BUILD_SIM
    uint32_t hi, lo;
    do { hi = timer_hw->timerawh; lo = timer_hw->timerawl; } while (timer_hw->timerawh != hi);
    return (((uint64_t) hi << 32) | lo);
    #else
    return (time_us_64());
    #endif
}

static inline void __not_in_flash_func(netTrace)(uint8_t kind, uint32_t v)
{
    if (!s_net.traceRec)
        return;
    uint16_t h = s_net.trHead;
    s_net.trace[h & 255] = ((uint32_t) kind << 24) | (v & 0x00FFFFFFu);
    s_net.trHead = h + 1;
}

static inline t_NetPkt *netOutSlot(uint32_t i)
{
    return ((t_NetPkt *) PSRAM_UNCACHED(&s_net.cpu->_PSRAM->RAM[NET_RING_BASE + (i % NET_OUT_SLOTS) * NET_SLOT_BYTES]));
}
static inline t_NetPkt *netInSlot(uint32_t i)
{
    return ((t_NetPkt *) PSRAM_UNCACHED(&s_net.cpu->_PSRAM->RAM[NET_RING_BASE + (NET_OUT_SLOTS + (i % NET_IN_SLOTS)) * NET_SLOT_BYTES]));
}

static inline void __not_in_flash_func(netSetStage)(uint8_t st)
{
    s_net.stage   = st;
    if (!s_net.pendDue) s_net.stageUs = netNowUs();   // a frame already scheduled keeps its due time.
    netTrace(NT_TIME, (uint32_t) netNowUs());
    netTrace(NT_STAGE, st);
}

// ---------------------------------------------------------------------------------------------------
// Addressing.
// ---------------------------------------------------------------------------------------------------
static void __not_in_flash_func(netResolve)(uint8_t stn, uint8_t net, uint32_t *ip, uint16_t *port)
{
    for (uint8_t i = 0; i < s_net.nHosts; i++)
        if (s_net.hosts[i].station == stn && s_net.hosts[i].net == net) { *ip = s_net.hosts[i].ip; *port = s_net.hosts[i].port; return; }
    if (stn == s_net.server.station && (net == s_net.server.net || net == 0) && s_net.server.ip)
        { *ip = s_net.server.ip; *port = s_net.server.port; return; }
    // AUN convention: our subnet, station in the low byte (addresses are network byte order).
    *ip   = (s_net.ourIp & 0x00FFFFFFu) | ((uint32_t) stn << 24);
    *port = s_net.aunPort;
}

static void __not_in_flash_func(netAttribute)(uint32_t ip, uint16_t port, uint8_t *stn, uint8_t *net)
{
    for (uint8_t i = 0; i < s_net.nHosts; i++)
    {
        if (s_net.hosts[i].ip == ip && (s_net.hosts[i].port == port || s_net.hosts[i].port == 0))
        {
            *stn = s_net.hosts[i].station;
            *net = s_net.hosts[i].net;
            return;
        }
    }
    if (s_net.server.ip == ip && (s_net.server.port == port || s_net.server.port == 0)) { *stn = s_net.server.station; *net = s_net.server.net; return; }
    *stn = (uint8_t) (ip >> 24);
    *net = 0;
}

// ---------------------------------------------------------------------------------------------------
// AUN datagrams (Core 1 side of the rings).
// ---------------------------------------------------------------------------------------------------
static bool __not_in_flash_func(netSendAun)(uint32_t ip, uint16_t port, uint8_t type, uint8_t ecoPort, uint8_t ctrl, uint32_t seq,
                                            const uint8_t *data, uint16_t len)
{
    if (s_net.outHead - s_net.outTail >= NET_OUT_SLOTS || len > NET_MAX_PAYLOAD)
    {
        s_net.dropsBusy++;
        netTrace(NT_DROP, type);
        return (false);
    }
    t_NetPkt *p = netOutSlot(s_net.outHead);
    p->ip = ip; p->port = port; p->len = (uint16_t) (AUN_HDR + len);
    p->data[0] = type; p->data[1] = ecoPort; p->data[2] = (uint8_t) (ctrl & 0x7F); p->data[3] = 0;
    p->data[4] = (uint8_t) seq; p->data[5] = (uint8_t) (seq >> 8); p->data[6] = (uint8_t) (seq >> 16); p->data[7] = (uint8_t) (seq >> 24);
    if (len) memcpy(&p->data[AUN_HDR], data, len);
    __dmb();
    s_net.outHead++;
    s_net.udpOut++;
    netTrace(NT_UDPOUT, ((uint32_t) type << 16) | ((seq & 0xFFu) << 8) | (len & 0xFFu));   // UDP>:<type><seq lo><len lo>
    return (true);
}

// Queue a frame for the ROM: presented when due and the receiver is idle.
static void __not_in_flash_func(netPresent)(const uint8_t *hdr, uint8_t hdrLen, const uint8_t *data, uint16_t len, uint32_t delayUs)
{
    if ((uint32_t) hdrLen + len > sizeof(s_net.pend)) len = (uint16_t) (sizeof(s_net.pend) - hdrLen);
    memcpy(s_net.pend, hdr, hdrLen);
    if (len) memcpy(&s_net.pend[hdrLen], data, len);
    s_net.pendLen = (uint16_t) (hdrLen + len);
    s_net.pendDue = 1;
    s_net.stageUs = netNowUs() + delayUs;
}

// The ROM did not take the frame we presented (not listening on that port, or busy with its own
// transfer). On the wire the sender's scout retries fail and the packet is simply lost; here it was
// acknowledged on receipt (see BBCNet_Core0Service) and is now dropped. Never NAK the bridge: its
// fileserver re-runs the whole operation on a NAK (a NAKed LOAD reply re-sends every block of the
// file), and an unanswered packet blocks everything the bridge has for us, our own requests included.
static void __not_in_flash_func(netRefuse)(void)
{
    s_net.refused++;                                  // acknowledged on receipt; the ROM's own timeout covers it, as a lost frame would.
    // What the same peer has already queued behind it was sent before it could know, and belongs to the
    // same operation the ROM has walked away from (a fileserver talks to a station one operation at a
    // time): drop it now rather than offer each piece in turn while the ROM's next request waits behind.
    for (uint32_t i = s_net.inTail; i != s_net.inHead; i++)
    {
        t_NetPkt *p = netInSlot(i);
        if (p->len >= AUN_HDR && p->data[0] == AUN_TYPE_UNICAST && p->ip == s_net.peerIp && p->port == s_net.peerPort)
        { p->len = 0; s_net.flushed++; }
    }
}

// ---------------------------------------------------------------------------------------------------
// ADLC host callbacks.
// ---------------------------------------------------------------------------------------------------
// A frame left the ROM: the four-way handshake, transmit side and the acks of the receive side.
static void __not_in_flash_func(hostTxFrame)(void *ctx, const uint8_t *f, uint16_t len)
{
    (void) ctx;
    s_net.txFrames++;
    netTrace(NT_TIME, (uint32_t) netNowUs());
    netTrace(NT_TXFRAME, ((uint32_t) s_net.stage << 16) | len);
    if (len < 4)
        return;
    uint8_t dstStn = f[0], dstNet = f[1];
    // The source station the ROM writes is the one it holds: the station links on a Model B, CMOS 0
    // on a Master. In virtual mode both are ours to serve, so they always agree with s_net.station.
    // On a real Master host the CMOS is the machine's own and may hold something else entirely - and
    // every frame we present is addressed to s_net.station, so a ROM holding a different number reads
    // the first byte, decides the frame is not for it and resets the receiver (the fileserver answers
    // every retry and ANFS still reports "not present"). Follow the ROM: its number is the station.
    if (s_net.stage == ST_IDLE && f[2] != s_net.station && f[2] != 0 && f[2] != 0xFF)
    {
        s_net.stationWas = s_net.station;
        s_net.station    = f[2];
        s_net.stationRom = f[2];
    }
    // Is this the ROM's answer to the frame we presented? An Econet ack is exactly four bytes, from us
    // to the station the frame came from. Anything else means the ROM is not answering but talking -
    // starting its own transfer over a frame it did not take (the FS's retried reply to a request it
    // has given up on, say). On the wire that is a collision the sender backs off from; here we drop
    // what we were presenting (the peer gets a NAK and will retry) and take the ROM's frame as its own.
    bool toPeer = (len >= 4 && dstStn == s_net.peerStn && dstNet == s_net.peerNet && f[2] == s_net.station && f[3] == s_net.net);
    bool isAck  = (len == 4 && toPeer);
    switch (s_net.stage)
    {
        case ST_SCOUT_RX:                             // ROM acknowledged our scout: now the data frame.
            if (isAck)
            {
                uint8_t hdr[4] = {s_net.station, s_net.net, s_net.peerStn, s_net.peerNet};
                s_net.rejectRun = 0;
                netPresent(hdr, 4, s_net.rxPayload, s_net.rxPayloadLen, NET_SCOUT_ACK_US);
                netSetStage(ST_DATA_RX);
                return;
            }
            break;
        case ST_DATA_RX:                              // ROM acknowledged the data: tell the sender.
            if (isAck)
            {
                s_net.delivered++;                    // the ROM took the data (the peer was acknowledged on receipt).
                netSetStage(ST_IDLE);
                return;
            }
            break;
        case ST_IMM_RX:                               // ROM answered an immediate: the reply payload.
            if (toPeer)
            {
                netSendAun(s_net.peerIp, s_net.peerPort, AUN_TYPE_IMMREPLY, s_net.port, s_net.ctrl, s_net.peerSeq, &f[4], (uint16_t) (len - 4));
                netSetStage(ST_IDLE);
                return;
            }
            break;
        case ST_SCOUT_ACKED:                          // the data frame of our own transfer -> AUN unicast.
            if (toPeer)
            {
                s_net.seq += 4;
                netSendAun(s_net.peerIp, s_net.peerPort, AUN_TYPE_UNICAST, s_net.port, s_net.ctrl, s_net.seq, &f[4], (uint16_t) (len - 4));
                netSetStage(ST_DATA_SENT);
                return;
            }
            break;
        default:
            break;
    }
    if (s_net.stage == ST_SCOUT_RX || s_net.stage == ST_DATA_RX || s_net.stage == ST_IMM_RX)
    {
        s_net.collisions++;
        mc6854_rxFlush(&s_net.adlc);
        netRefuse();
        s_net.pendDue = 0;
        netSetStage(ST_IDLE);
    }
    else if (s_net.stage != ST_IDLE)                  // SCOUT_SENT/SCOUT_ACKED/DATA_SENT/IMM_SENT: the ROM restarted its transfer.
    {
        s_net.pendDue = 0;
        netSetStage(ST_IDLE);
    }
    // Idle (or stale): this is a scout.
    if (len < 6)
        return;
    uint8_t ctrl = f[4], port = f[5];
    s_net.peerStn = dstStn; s_net.peerNet = dstNet; s_net.ctrl = ctrl; s_net.port = port;
    netResolve(dstStn, dstNet, &s_net.peerIp, &s_net.peerPort);
    if (dstStn == 0xFF)                               // broadcast: one frame, no handshake.
    {
        s_net.seq += 4;
        netSendAun(0xFFFFFFFFu, AUN_PORT, AUN_TYPE_BCAST, port, ctrl, s_net.seq, &f[6], (uint16_t) (len - 6));   // every AUN host listens on 32768.
        netSetStage(ST_IDLE);
        return;
    }
    if (port == 0)                                    // immediate operation (peek/poke/JSR/machine type...).
    {
        s_net.seq += 4;
        netSendAun(s_net.peerIp, s_net.peerPort, AUN_TYPE_IMM, 0, ctrl, s_net.seq, &f[6], (uint16_t) (len - 6));
        netSetStage(ST_IMM_SENT);
        return;
    }
    // Normal scout: the peer "acknowledges" after a frame time; the ROM then sends the data.
    {
        uint8_t hdr[4] = {s_net.station, s_net.net, dstStn, dstNet};
        netPresent(hdr, 4, NULL, 0, NET_SCOUT_ACK_US);
        netSetStage(ST_SCOUT_SENT);
    }
}

static void __not_in_flash_func(hostSetIrq)(void *ctx, bool level)
{
    (void) ctx;
    if (s_net.irqHook)                                // device mode: the IRQ pin is a netlist signal.
    {
        s_net.irqHook(s_net.irqCtx, level);
        if (level) { s_net.nmis++; netTrace(NT_TIME, (uint32_t) netNowUs()); netTrace(NT_NMI, s_net.adlc.cr1); }
        return;
    }
    if (level)
    {
        s_net.cpu->_M6502.nmiEdge = 1;
        s_net.nmis++;
        netTrace(NT_TIME, (uint32_t) netNowUs());
        netTrace(NT_NMI, s_net.adlc.cr1);
    }
}

static bool     __not_in_flash_func(hostLineUp)(void *ctx) { (void) ctx; return (s_net.clock != 0); }
static uint64_t __not_in_flash_func(hostNowUs)(void *ctx) { (void) ctx; return (netNowUs()); }

// ---------------------------------------------------------------------------------------------------
// Register window overlays.
// ---------------------------------------------------------------------------------------------------
static uint8_t *__not_in_flash_func(bbcAdlcFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (!cpu->_M6502.devDelay2) cpu->_M6502.devDelay2 = NET_TICK_CYCLES;   // the ROM is talking to the chip: run it at the line's byte rate.
    uint8_t reg = (uint8_t) (addr & 3);
    if (read)
        return ((uint8_t *)(uintptr_t) mc6854_read(&s_net.adlc, reg));
    mc6854_write(&s_net.adlc, reg, data);             // never passed to the bus (the real ADLC stays idle).
    return (NULL);
}

static uint8_t *__not_in_flash_func(bbcStationFunc)(t_M6502CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    (void) cpu; (void) addr; (void) data;
    if (read)
        return ((uint8_t *)(uintptr_t) s_net.station);  // the station links.
    return (NULL);
}

// ---------------------------------------------------------------------------------------------------
// Fast tick (Core 1): chip pacing, pending presentations, inbound datagrams, stage timeouts.
// ---------------------------------------------------------------------------------------------------
static void netTick(t_M6502CPU *cpu);

// Slice tick (Core 1, once per execution slice - ~1ms on the board): the glue's housekeeping, and the
// debug throttle point. Byte pacing itself comes from the core's second device timer (netDevTimer), so
// a transfer runs at the line rate whatever the slice length.
void __not_in_flash_func(BBCNet_FastTick)(t_M6502CPU *cpu)
{
    if (!s_net.enable)
        return;
    if (s_net.tickMinUs)                              // debug throttle on the slice tick only (emulates the board's cadence in the sim).
    {
        uint64_t now = netNowUs();
        if (now - s_net.lastTickUs < s_net.tickMinUs) return;
        s_net.lastTickUs = now;
    }
    #ifdef BUILD_SIM
    if (s_net.stallUs && ++s_net.stallCnt >= s_net.stallEvery)   // the board's Core 1 loses the bus to flash contention for 100s of us at a time.
    {
        s_net.stallCnt = 0;
        usleep(s_net.stallUs);
    }
    #endif
    netTick(cpu);
}

// The chip has work when a frame is entering or leaving it, a reply is scheduled, a handshake is in
// progress, datagrams wait in the inbound ring, or the idle detector is still timing the quiet line.
static inline bool __not_in_flash_func(netBusy)(void)
{
    const t_MC6854 *c = &s_net.adlc;
    return (c->rxActive || c->rxCount || c->txCount || c->txReadyPending || c->idleArmed || (c->cr2 & MC6854_CR2_RTS) ||
            s_net.pendDue || s_net.stage != ST_IDLE || s_net.inHead != s_net.inTail);
}

static void __not_in_flash_func(netDevTimer)(void *context)
{
    t_M6502CPU *cpu = (t_M6502CPU *) context;
    netTick(cpu);
    if (netBusy()) cpu->_M6502.devDelay2 = NET_TICK_CYCLES;   // keep ticking at the byte rate while there is work.
}

// The ROM owns the line while its RTS is up or its frame is still leaving: nothing of ours is presented then.
static inline bool __not_in_flash_func(netRomTransmitting)(void)
{
    const t_MC6854 *c = &s_net.adlc;
    return ((c->cr2 & MC6854_CR2_RTS) || c->txCount || c->txClosing);
}

static void __not_in_flash_func(netTick)(t_M6502CPU *cpu)
{
    mc6854_tick(&s_net.adlc);
    uint64_t now = netNowUs();
    // The host's NMI is the EDGE of the chip's IRQ level: a request that joins a standing level, and a
    // handler that exits without clearing it, leave the ROM waiting for service that cannot come (its
    // transmit-start poll then reports Line jammed). Flag it for the Core 0 dump as soon as it stands.
    if (s_net.adlc.irq)
    {
        if (!s_net.irqSinceUs) s_net.irqSinceUs = now;
        else if (!s_net.irqWedge && (int64_t) (now - s_net.irqSinceUs) > 2000)
        { s_net.irqWedge = 1; s_net.irqWedges++; s_net.evWedge = 1; }
    }
    else { s_net.irqSinceUs = 0; s_net.irqWedge = 0; }
    if (!cpu->_M6502.devDelay2 && netBusy()) cpu->_M6502.devDelay2 = NET_TICK_CYCLES;   // work appeared between slices: start the byte timer.
    // A frame waiting for the ROM (fabricated ack, data frame, incoming scout...).
    // Flag fill: an Econet station holds the line with flags while it prepares its reply, so the other
    // end's idle detector never fires mid-handshake. Here the "peer" is us: we hold the line while a
    // frame of ours is scheduled (the ack/data we present after the turn-round) and while we wait for
    // the AUN peer's answer to the ROM's data or immediate. Between a scout ack and the data, and after
    // the final ack, the line idles - the ROM's transmit path waits for exactly that idle.
    mc6854_setFlagFill(&s_net.adlc, s_net.pendDue || s_net.stage == ST_DATA_SENT || s_net.stage == ST_IMM_SENT);
    bool rxReset = (s_net.adlc.cr1 & MC6854_CR1_RXRS) != 0;
    if (s_net.pendDue && now >= s_net.stageUs && !rxReset && !mc6854_rxIdle(&s_net.adlc) && !s_net.adlc.rxActive
        && (int64_t) (now - s_net.stageUs) > (int64_t) NET_PEND_FORCE_US)
        mc6854_rxDiscard(&s_net.adlc);                // bytes the ROM never read are overrun by the frame now arriving.
    if (s_net.pendDue && now >= s_net.stageUs && rxReset && (int64_t) (now - s_net.stageUs) > (int64_t) NET_PEND_DROP_US)
    {
        s_net.pendDue = 0;                            // receiver held in reset: the frame passed unheard, as on the wire.
        s_net.dropRxReset++; s_net.dropCr1 = s_net.adlc.cr1;
        if (s_net.stage != ST_IDLE) netSetStage(ST_IDLE);
    }
    // (After acknowledging our scout the ROM keeps RTS up - its own flag fill while it waits for the data
    // frame - so the data presentation must not wait for RTS to drop.)
    if (s_net.pendDue && now >= s_net.stageUs && mc6854_rxIdle(&s_net.adlc) && !rxReset
        && (s_net.stage == ST_DATA_RX || !netRomTransmitting()))   // wait for the ROM's receiver (a real peer's ack follows the line turn-round).
    {
        if (mc6854_rxFrame(&s_net.adlc, s_net.pend, s_net.pendLen))
        {
            s_net.pendDue = 0;
            s_net.rxFrames++;
            netTrace(NT_TIME, (uint32_t) now);
            netTrace(NT_RXFRAME, ((uint32_t) s_net.stage << 16) | s_net.pendLen);
            if (s_net.stage == ST_SCOUT_SENT) netSetStage(ST_SCOUT_ACKED);
            else s_net.stageUs = now;
        }
    }
    // Inbound datagrams. Acks and immediate replies answer the transfer in progress and are taken from
    // wherever they sit in the ring: a data block the peer is repeating (our ack to it was lost, or the
    // ROM has not taken it yet) must not stand in front of the ack the ROM is waiting for. Data,
    // immediates and broadcasts are taken in order, only when the engine and the receiver are free.
    for (uint32_t i = s_net.inTail; i != s_net.inHead; i++)
    {
        t_NetPkt *p = netInSlot(i);
        if (p->len < AUN_HDR) continue;
        uint8_t type = p->data[0];
        if (type != AUN_TYPE_ACK && type != AUN_TYPE_NAK && type != AUN_TYPE_IMMREPLY) continue;
        uint32_t seq  = (uint32_t) p->data[4] | ((uint32_t) p->data[5] << 8) | ((uint32_t) p->data[6] << 16) | ((uint32_t) p->data[7] << 24);
        uint16_t plen = (uint16_t) (p->len - AUN_HDR);
        s_net.udpIn++;
        netTrace(NT_UDPIN, ((uint32_t) type << 16) | plen);
        if (type == AUN_TYPE_IMMREPLY)
        {
            if (s_net.stage == ST_IMM_SENT)
            {
                uint8_t hdr[4] = {s_net.station, s_net.net, s_net.peerStn, s_net.peerNet};
                netPresent(hdr, 4, &p->data[AUN_HDR], plen, 0);
                netSetStage(ST_IDLE);
            }
        }
        else if (s_net.stage != ST_DATA_SENT || seq != s_net.seq)
        {
            s_net.ackMiss++;
            // DROP:A<stage><ackseq><ourseq>: an ack/nak nobody waits for.
            netTrace(NT_DROP, 0xA00000u | ((uint32_t) s_net.stage << 16) | ((seq & 0xFFu) << 8) | (s_net.seq & 0xFFu));
        }
        else
        {
            if (type == AUN_TYPE_ACK)
            {
                uint8_t hdr[4] = {s_net.station, s_net.net, s_net.peerStn, s_net.peerNet};
                netPresent(hdr, 4, NULL, 0, 0);       // the final ack frame of the transfer.
                s_net.acks++;
            }
            else
                s_net.naks++;                         // the ROM times out ("not listening") as on the wire.
            netSetStage(ST_IDLE);
        }
        p->len = 0;                                   // consumed in place; the tail skips it.
    }
    while (s_net.inTail != s_net.inHead)
    {
        t_NetPkt *p = netInSlot(s_net.inTail);
        if (p->len < AUN_HDR) { s_net.inTail++; continue; }
        uint8_t  type = p->data[0], port = p->data[1], ctrl = (uint8_t) (p->data[2] | 0x80);
        uint32_t seq  = (uint32_t) p->data[4] | ((uint32_t) p->data[5] << 8) | ((uint32_t) p->data[6] << 16) | ((uint32_t) p->data[7] << 24);
        uint16_t plen = (uint16_t) (p->len - AUN_HDR);
        if (type == AUN_TYPE_ACK || type == AUN_TYPE_NAK || type == AUN_TYPE_IMMREPLY) { s_net.inTail++; continue; }   // handled above.
        if (type == AUN_TYPE_UNICAST)
        {
            // The peer repeats a block until it is acknowledged. One the ROM already took (our ack was
            // lost on the way) is acknowledged again and dropped - presenting it twice would hand the ROM
            // the same data twice. One still in the ROM's hands (scout/data stage) is simply dropped.
            // A repeat of a unicast already presented (our ack to it was lost, so the peer sent it again):
            // the ROM must not see the same data twice. Already acknowledged on receipt.
            bool dup = false;
            for (uint8_t k = 0; k < 8 && !dup; k++)
                dup = (s_net.seen[k].ip == p->ip && s_net.seen[k].port == p->port && s_net.seen[k].seq == seq && (s_net.seen[k].ip || s_net.seen[k].seq));
            if (dup || ((s_net.stage == ST_SCOUT_RX || s_net.stage == ST_DATA_RX) && p->ip == s_net.peerIp && seq == s_net.peerSeq))
            {
                s_net.dups++; s_net.udpIn++; s_net.inTail++;
                continue;
            }
        }
        // Only when the handshake engine and the receiver are free, and the line has been quiet long
        // enough after a dead transfer for the ROM to have noticed (its ack-wait handler would take the
        // first bytes of anything that arrives as the ack it waits for).
        if (s_net.stage != ST_IDLE || s_net.pendDue || !mc6854_rxIdle(&s_net.adlc) || netRomTransmitting() || (int64_t) (now - s_net.settleUntilUs) < 0)
            break;                                    // leave it queued; retry next tick.
        s_net.udpIn++;
        netTrace(NT_UDPIN, ((uint32_t) type << 16) | plen);
        uint8_t stn, net;
        netAttribute(p->ip, p->port, &stn, &net);
        if (type == AUN_TYPE_BCAST)
        {
            uint8_t hdr[6] = {0xFF, 0xFF, stn, net, ctrl, port};
            netPresent(hdr, 6, &p->data[AUN_HDR], plen, 0);
        }
        else if (type == AUN_TYPE_UNICAST || type == AUN_TYPE_IMM)
        {
            s_net.peerStn = stn; s_net.peerNet = net; s_net.peerIp = p->ip; s_net.peerPort = p->port;
            s_net.ctrl = ctrl; s_net.port = port; s_net.peerSeq = seq;
            if (type == AUN_TYPE_UNICAST)
            {
                s_net.seen[s_net.seenHead & 7].ip   = p->ip;
                s_net.seen[s_net.seenHead & 7].port = p->port;
                s_net.seen[s_net.seenHead & 7].seq  = seq;
                s_net.seenHead++;
                if (plen > sizeof(s_net.rxPayload)) plen = sizeof(s_net.rxPayload);
                memcpy(s_net.rxPayload, &p->data[AUN_HDR], plen);
                s_net.rxPayloadLen = plen;
                uint8_t hdr[6] = {s_net.station, s_net.net, stn, net, ctrl, port};
                netPresent(hdr, 6, NULL, 0, 0);       // the scout; the data follows the ROM's ack.
                netSetStage(ST_SCOUT_RX);
                s_net.rxFirstUs = now; s_net.rxTries = 0;
            }
            else
            {
                uint8_t hdr[6] = {s_net.station, s_net.net, stn, net, ctrl, 0};
                netPresent(hdr, 6, &p->data[AUN_HDR], plen, 0);
                netSetStage(ST_IMM_RX);
                s_net.rxFirstUs = now; s_net.rxTries = 0;
            }
        }
        s_net.inTail++;
    }
    // Receive side: a scout (or immediate) the ROM let pass - it was between receive blocks, or not
    // listening on that port. A real sender re-sends its scout for a while before it gives up, and a
    // station that opens its receive block a few milliseconds later catches one of the retries. The
    // fileserver's reply to a request can arrive here within 2ms of the request's ack, inside that gap.
    bool rxStage = (s_net.stage == ST_SCOUT_RX || s_net.stage == ST_IMM_RX);
    if (rxStage && !s_net.pendDue && mc6854_rxIdle(&s_net.adlc) && !netRomTransmitting() && (int64_t) (now - s_net.stageUs) > (int64_t) NET_RX_RETRY_US
        && (int64_t) (now - s_net.rxFirstUs) < (int64_t) NET_RX_REJECT_US)
    {
        s_net.pendDue = 1;                            // s_net.pend still holds the scout: present it again.
        s_net.stageUs = now;
        s_net.rxTries++; s_net.retries++;
    }
    // Stage timeout: a transfer nobody completed (peer gone, ROM gave up) returns the engine to idle.
    // On the receive side the peer is told (AUN NAK = not listening): the bridge then drops the packet
    // instead of repeating it every second in front of everything else it has for us.
    // (Signed compare: stageUs may be a hair later than this tick's clock.)
    if (s_net.stage != ST_IDLE && !s_net.pendDue &&
        (int64_t) (now - (rxStage ? s_net.rxFirstUs : s_net.stageUs)) > (int64_t) (rxStage ? NET_RX_REJECT_US : NET_STAGE_TIMEOUT_US))
    {
        s_net.timeouts++;
        netTrace(NT_TIMEOUT, s_net.stage);
        if (rxStage || s_net.stage == ST_DATA_RX)
        {
            mc6854_rxFlush(&s_net.adlc);              // the ROM did not take the frame: withdraw it (else AP stands and TX reports Line jammed).
            netRefuse();
        }
        // Diagnostics: a ROM that stops taking scouts, or a timeout with the chip holding a frame/IRQ
        // nobody services, is the wedge signature - Core 0 dumps the trace rings once.
        if (rxStage) s_net.rejectRun++; else { s_net.rejectRun = 0; s_net.settleUntilUs = now + NET_SETTLE_US; }   // TX side died: let the ROM see the idle.
        if (s_net.adlc.fv || s_net.adlc.irq || s_net.adlc.rxCount) s_net.evWedge = 1;   // (refused stale replies alone are routine on a lossy link)
        s_net.pendDue = 0;
        netSetStage(ST_IDLE);
    }
}

// ---------------------------------------------------------------------------------------------------
// Core 0 service: the UDP socket and the rings' far ends. Called from the main loop (every iteration).
// ---------------------------------------------------------------------------------------------------
void BBCNet_Core0Service(void)
{
    if (!s_net.enable || !g_servicesReady)
        return;
    uint32_t nowMs = to_ms_since_boot(get_absolute_time());
    s_net.svcCalls++;
    if (s_net.svcLastMs && nowMs - s_net.svcLastMs > s_net.svcMaxGapMs) s_net.svcMaxGapMs = nowMs - s_net.svcLastMs;
    s_net.svcLastMs = nowMs;
    if (s_net.stationRom)
    {
        debugf("BBC NET: the ROM transmits as station %u (its CMOS 0 / links), not %u - following the ROM; AUN maps us by IP anyway.\n"
               "BBC NET: to make them agree: *FX 162,0,%u then CTRL-BREAK, or 'station': %u in the config.\n",
               s_net.stationRom, s_net.stationWas, s_net.stationWas, s_net.stationRom);
        s_net.stationRom = 0;
    }
    if (!s_net.sockOpen)
    {
        // Open + bind, at most every 2 s: a failed bind (the AUN port already in use on the ESP32)
        // used to be retried on EVERY Core 0 pass - three SPI transactions per pass, which starved
        // the NOP poll the ESP32's queued commands (config apply) travel on. The ESP32 answers a
        // failed LISTEN with status 0 (closed), not 0x22 (UDP bound): that is checked now too, so a
        // station is never reported online with no port to receive on.
        if (s_net.openTryMs && nowMs - s_net.openTryMs < 2000u)
            return;
        s_net.openTryMs = nowMs ? nowMs : 1u;
        uint8_t st = 0, ip[4], gw[4], sn[4], mac[6];
        if (ESP_netCfg(ip, gw, sn, mac))
        {
            memcpy(&s_net.ourIp, ip, 4);
            if (s_net.stationCfg == 0 && s_net.station == 0)
                s_net.station = ip[3] ? ip[3] : 1;    // AUN: station = low byte of our address.
        }
        if (!ESP_netSocket(s_net.sockNum, 0x01, 2, 0, 0, &st) || st == 0)   // OPEN, UDP.
            return;
        if (!ESP_netSocket(s_net.sockNum, 0x02, 2, 0, s_net.aunPort, &st) || st != 0x22)   // LISTEN = bind our port.
        {
            uint8_t cst = 0;
            ESP_netSocket(s_net.sockNum, 0x10, 2, 0, 0, &cst);   // CLOSE: release the unbound socket.
            s_net.evBindFail = 1;
            return;
        }
        s_net.sockOpen = 1;
        s_net.evUp = 1;
        s_net.lastPollMs = nowMs;
    }
    // Outbound.
    while (s_net.outTail != s_net.outHead)
    {
        t_NetPkt *p = netOutSlot(s_net.outTail);
        uint32_t sent = 0;
        uint32_t t0 = to_ms_since_boot(get_absolute_time());
        if (s_net.lossPct && (s_net.rnd = s_net.rnd * 1103515245u + 12345u, (s_net.rnd >> 16) % 100u) < s_net.lossPct)
            s_net.lostDbg++;                          // debug: the link lost it.
        else
            ESP_netSendTo(s_net.sockNum, p->ip, p->port, p->data, p->len, &sent);
        uint32_t dt = to_ms_since_boot(get_absolute_time()) - t0;
        s_net.sends++; s_net.sendTotMs += dt; if (dt > s_net.sendMaxMs) s_net.sendMaxMs = dt;
        __dmb();
        s_net.outTail++;
        s_net.lastTrafficMs = nowMs;
        s_net.lastUdpOutUs = netRealUs();
    }
    // Inbound: poll the socket - quickly while a conversation is on, lazily when the line is quiet.
    uint32_t interval = s_net.lagMs ? s_net.lagMs : ((nowMs - s_net.lastTrafficMs < 3000u) ? 2u : 25u);
    if (nowMs - s_net.lastPollMs >= interval && (s_net.inHead - s_net.inTail) < NET_IN_SLOTS)
    {
        s_net.lastPollMs = nowMs;
        s_net.svcPolls++;
        t_NetPkt *p = netInSlot(s_net.inHead);
        uint32_t got = 0, ip = 0; uint16_t port = 0;
        uint32_t t0 = to_ms_since_boot(get_absolute_time());
        bool ok = ESP_netRecvFrom(s_net.sockNum, p->data, sizeof(p->data), &ip, &port, &got);
        uint32_t dt = to_ms_since_boot(get_absolute_time()) - t0;
        s_net.recvs++; s_net.recvTotMs += dt; if (dt > s_net.recvMaxMs) s_net.recvMaxMs = dt;
        if (ok && got >= AUN_HDR && s_net.lossPct && (s_net.rnd = s_net.rnd * 1103515245u + 12345u, (s_net.rnd >> 16) % 100u) < s_net.lossPct)
        { s_net.lostDbg++; got = 0; }                 // debug: the link lost it.
        if (ok && got >= AUN_HDR && !(ip == s_net.ourIp && port == s_net.aunPort))   // our own broadcasts come back: ignore.
        {
            if (s_net.lastUdpOutUs)
            {
                uint32_t lat = (uint32_t) ((netRealUs() - s_net.lastUdpOutUs) / 1000u);
                s_net.replyLastMs = lat;
                if (lat > s_net.replyMaxMs)
                    s_net.replyMaxMs = lat;
            }
            p->ip = ip; p->port = port; p->len = (uint16_t) got;
            // AUN endpoint duty: acknowledge a unicast the moment it is received. The bridge holds back
            // EVERYTHING else for this station - our own requests included, unacknowledged and
            // unprocessed - while one packet to us stands unacknowledged; waiting for the ROM to take the
            // frame (it may be between receive blocks, or busy with its own transfer) stalls the whole
            // conversation and the ROM's retries then pile replies up at the server. Delivery to the
            // ROM is best effort from here: scout retries, then dropped, as a real sender gives up.
            if (p->data[0] == AUN_TYPE_UNICAST)
            {
                uint8_t ack[AUN_HDR] = {AUN_TYPE_ACK, p->data[1], (uint8_t) (p->data[2] & 0x7F), 0, p->data[4], p->data[5], p->data[6], p->data[7]};
                uint32_t sent = 0;
                ESP_netSendTo(s_net.sockNum, ip, port, ack, AUN_HDR, &sent);
                s_net.acks++;
            }
            __dmb();
            s_net.inHead++;
            s_net.lastTrafficMs = nowMs;
            s_net.lastPollMs = s_net.lagMs ? nowMs : 0;   // more may be waiting: poll again at once.
            // A source that is neither the configured fileserver nor a listed host is attributed by the
            // AUN rule (station = last byte of its IP). Say so once per address: a fileserver bound to
            // several addresses answers from its primary one, and the ROM then sees replies from the
            // wrong station and reports "No reply" (Core 0: printing is allowed here).
            {
                static uint32_t s_reportedIp = 0;
                uint8_t stn, net;
                netAttribute(ip, port, &stn, &net);
                bool listed = (s_net.server.ip == ip) || (stn != (uint8_t) (ip >> 24));
                if (!listed && ip != s_reportedIp)
                {
                    const uint8_t *b = (const uint8_t *) &ip, *sv = (const uint8_t *) &s_net.server.ip;
                    s_reportedIp = ip;
                    debugf("BBC NET: datagram from %u.%u.%u.%u:%u - not the configured fileserver (%u.%u.%u.%u:%u) nor a listed host: "
                           "taken as station %u (AUN rule). "
                           "If this is your fileserver answering from another of its addresses, configure that address.\n",
                           b[0], b[1], b[2], b[3], port, sv[0], sv[1], sv[2], sv[3], s_net.server.port, stn);
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------------
// Public API.
// ---------------------------------------------------------------------------------------------------
void BBCNet_SetConfig(uint8_t enable, uint8_t station, uint8_t net, uint16_t aunPort, uint8_t clock)
{
    s_net.enable     = enable;
    s_net.stationCfg = station;
    s_net.station    = station;
    s_net.net        = net;
    s_net.aunPort    = aunPort ? aunPort : AUN_PORT;
    s_net.clock      = clock;
    s_net.server.station = 254; s_net.server.net = 0; s_net.server.ip = 0; s_net.server.port = AUN_PORT;
    s_net.sockNum    = 3;
}

void BBCNet_SetServer(uint8_t station, uint8_t net, uint32_t ip, uint16_t port)
{
    s_net.server.station = station ? station : 254; s_net.server.net = net; s_net.server.ip = ip;
    s_net.server.port = port ? port : AUN_PORT;
}

void BBCNet_AddHost(uint8_t station, uint8_t net, uint32_t ip, uint16_t port)
{
    if (s_net.nHosts >= BBCNET_MAX_HOSTS) return;
    s_net.hosts[s_net.nHosts].station = station; s_net.hosts[s_net.nHosts].net = net;
    s_net.hosts[s_net.nHosts].ip = ip; s_net.hosts[s_net.nHosts].port = port ? port : AUN_PORT;
    s_net.nHosts++;
}

uint8_t BBCNet_Enabled(void) { return (s_net.enable); }
uint8_t BBCNet_Station(void) { return (s_net.station); }

void BBCNet_CmosEconet(uint8_t *b)
{
    if (!s_net.enable) return;
    if (s_net.station) b[0] = s_net.station;          // CMOS 0: our station.
    b[1] = s_net.server.station;                      // CMOS 1/2: fileserver station / net.
    b[2] = s_net.server.net;
}

void BBCNet_Remap(t_M6502CPU *cpu)
{
    if (!s_net.enable)
        return;
    if (((cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] >> 24) & MEMBANK_TYPE_PTR) == 0)
    {
        cpu->_SRAM.membankPtr[0xFE00 / MEMORY_BLOCK_SIZE] = (MEMBANK_TYPE_PTR << 24) | 0xFE00;
        for (uint32_t a = 0xFE00; a <= 0xFFFF; a++)
            cpu->_PSRAM->memPtr[a] = (MEMBANK_TYPE_PHYSICAL << 24) | a;
    }
    for (uint32_t a = 0xFEA0; a <= 0xFEBF; a++)
    {
        cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
        M6502_SET_MEMIO(cpu, a, bbcAdlcFunc);
    }
    if (!BBCModelB_MasterMode())                      // Model B: station-number links at $FE18. Master: that is the ADC; the station lives in CMOS.
    {
        for (uint32_t a = 0xFE18; a <= 0xFE1F; a++)
        {
            cpu->_PSRAM->memPtr[a]   = (MEMBANK_TYPE_FUNC << 24) | 0xFE00;
            M6502_SET_MEMIO(cpu, a, bbcStationFunc);
        }
    }
    g_qBufLen = 0;
}

void BBCNet_Init(t_M6502CPU *cpu)
{
    if (!s_net.enable)
        return;
    s_net.cpu = cpu;
    s_cycLast = cpu->_M6502.cycles; s_cycHi = 0;
    cpu->_M6502.devTimer2 = netDevTimer;              // our byte clock; devTimer (slot 1) stays with the FDC.
    s_net.host.ctx    = cpu;
    s_net.host.txFrame = hostTxFrame;
    s_net.host.setIrq  = hostSetIrq;
    s_net.host.lineUp  = hostLineUp;
    s_net.host.nowUs   = hostNowUs;
    mc6854_init(&s_net.adlc, &s_net.host, NET_BYTE_US);
    s_net.stage = ST_IDLE; s_net.pendDue = 0; s_net.seq = 4;
    s_net.traceRec = 1; s_net.adlc.trace_on = 1;      // the rings always record; `bbc net trace on` streams them, a wedge dumps them.
    s_net.outHead = s_net.outTail = s_net.inHead = s_net.inTail = 0;
    if (!s_net.deviceMode)
        BBCNet_Remap(cpu);                            // device mode: the framework decodes the registers.
    if (g_core0ServiceHook == NULL)
        g_core0ServiceHook = BBCNet_Core0Service;     // the UDP side needs Core 0 whoever instantiated us.
    s_net.evInit = 1;
}

void BBCNet_DeviceAttach(void (*irqHook)(void *ctx, bool asserted), void *ctx)
{
    s_net.deviceMode = 1;
    s_net.irqHook    = irqHook;
    s_net.irqCtx     = ctx;
}

uint8_t BBCNet_DeviceMode(void) { return (s_net.deviceMode); }

uint8_t __not_in_flash_func(BBCNet_DeviceAccess)(t_M6502CPU *cpu, bool read, uint8_t reg, uint8_t data)
{
    if (!cpu->_M6502.devDelay2) cpu->_M6502.devDelay2 = NET_TICK_CYCLES;   // the ROM is talking to the chip: byte-rate ticks.
    if (read)
        return (mc6854_read(&s_net.adlc, (uint8_t) (reg & 3)));
    mc6854_write(&s_net.adlc, (uint8_t) (reg & 3), data);
    return (0);
}

#ifndef INCLUDE_ACORN_DRIVERS
// Without the BBC persona there is no Master mode (and no window to overlay anyway).
uint8_t BBCModelB_MasterMode(void) { return (0); }
#endif

void BBCNet_HostReset(t_M6502CPU *cpu)
{
    if (!s_net.enable)
        return;
    s_cycHi += s_cycLast; s_cycLast = cpu->_M6502.cycles;   // the core's counter restarts at reset: keep our clock monotonic.
    mc6854_reset(&s_net.adlc);
    s_net.pendDue = 0;
    netSetStage(ST_IDLE);
}

// ---------------------------------------------------------------------------------------------------
// Reporting (Core 0).
// ---------------------------------------------------------------------------------------------------
static const char *netStageName(uint8_t s)
{
    static const char *n[] = {"idle", "scout-sent", "scout-acked", "data-sent", "imm-sent", "scout-rx", "data-rx", "imm-rx"};
    return (s < 8 ? n[s] : "?");
}

// Print what the trace rings hold (Core 0): up to adlcMax ADLC entries and netMax NET-IO entries.
static void netPrintTrace(int adlcMax, int netMax)
{
    char line[100]; int ll = 0; int n = 0;
    t_MC6854 *c = &s_net.adlc;
    uint16_t h = c->trHead;
    if ((uint16_t) (h - c->trTail) > MC6854_TRACE_SIZE) c->trTail = (uint16_t) (h - MC6854_TRACE_SIZE);
    while (c->trTail != h && n < adlcMax)
    {
        uint32_t e = c->trace[c->trTail & (MC6854_TRACE_SIZE - 1)]; c->trTail++;
        uint8_t kind = (uint8_t) (e >> 24), a = (uint8_t) (e >> 16); uint16_t b = (uint16_t) e;
        switch (kind)
        {
            case MC6854_TR_CR1:     ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " CR1=%02X", a); break;
            case MC6854_TR_CR2:     ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " CR2=%02X", a); break;
            case MC6854_TR_CR3:     ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " CR3=%02X", a); break;
            case MC6854_TR_CR4:     ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " CR4=%02X", a); break;
            case MC6854_TR_SR1:     ll += (b > 1) ? snprintf(&line[ll], sizeof(line) - (size_t) ll, " s1:%02Xx%u", a, b)
                                                  : snprintf(&line[ll], sizeof(line) - (size_t) ll, " s1:%02X", a); break;
            case MC6854_TR_SR2:     ll += (b > 1) ? snprintf(&line[ll], sizeof(line) - (size_t) ll, " s2:%02Xx%u", a, b)
                                                  : snprintf(&line[ll], sizeof(line) - (size_t) ll, " s2:%02X", a); break;
            case MC6854_TR_RXBYTE:  ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " r%02X", a); break;
            case MC6854_TR_TXBYTE:  ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, (b & 0x100) ? " W%02X" : " w%02X", a); break;
            case MC6854_TR_TXFRAME: ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " [TX %u->%02X]", b, a); break;
            case MC6854_TR_RXFRAME: ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " [RX %u:%02X]", b, a); break;
            case MC6854_TR_IRQ:     ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " IRQ%u(%02X)", a, b); break;
            case MC6854_TR_RXDROP:  ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " DROP%u", b); break;
            case MC6854_TR_IRQLVL:  ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " IRQ+%u(%02X)", a, b); break;
            default: break;
        }
        if (ll > 80) { debugf("NET:%s\n", line); ll = 0; line[0] = '\0'; }
        n++;
    }
    if (ll > 0) debugf("NET:%s\n", line);
    h = s_net.trHead;
    if ((uint16_t) (h - s_net.trTail) > 256) s_net.trTail = (uint16_t) (h - 256);
    n = 0; ll = 0;
    while (s_net.trTail != h && n < netMax)
    {
        uint32_t e = s_net.trace[s_net.trTail & 255]; s_net.trTail++;
        static const char *kn[] = {"?", "TXF", "RXF", "UDP>", "UDP<", "STAGE", "NMI", "DROP", "TIMEOUT", "t"};
        uint8_t kind = (uint8_t) (e >> 24);
        if (kind == NT_STAGE) ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " [%s]", netStageName((uint8_t) e));
        else if (kind == NT_TIME) ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " t=%lu.%03lums",
                                                 (unsigned long) ((e & 0x00FFFFFFu) / 1000u), (unsigned long) ((e & 0x00FFFFFFu) % 1000u));
        else ll += snprintf(&line[ll], sizeof(line) - (size_t) ll, " %s:%lX", kn[kind < 10 ? kind : 0], (unsigned long) (e & 0x00FFFFFFu));
        if (ll > 80) { debugf("NET-IO:%s\n", line); ll = 0; line[0] = '\0'; }
        n++;
    }
    if (ll > 0) debugf("NET-IO:%s\n", line);
}

void BBCNet_Poll(t_M6502CPU *cpu)
{
    (void) cpu;
    if (s_net.evInit)
    {
        s_net.evInit = 0;
        debugf("BBC NET: virtual Econet (68B54 ADLC %s) - station %u net %u, fileserver %u.%u, AUN port %u%s\n",
               s_net.deviceMode ? "as a catalogue device, registers decoded by the device framework"
                                : BBCModelB_MasterMode() ? "at $FEA0, station in CMOS 0-4" : "at $FEA0, station links $FE18",
               s_net.station, s_net.net, s_net.server.net, s_net.server.station, s_net.aunPort, s_net.clock ? "" : " [NO CLOCK]");
    }
    if (s_net.evBindFail)
    {
        s_net.evBindFail = 0;
        debugf("BBC NET: cannot bind AUN port %u on the ESP32 (in use) - retrying every 2 s; station is OFFLINE until it binds (try another \"aunport\", e.g. 32769, if it persists)\n",
               (unsigned) s_net.aunPort);
    }
    if (s_net.evUp)
    {
        s_net.evUp = 0;
        uint8_t *ip = (uint8_t *) &s_net.ourIp;
        debugf("BBC NET: online as station %u (%u.%u.%u.%u:%u), fileserver %u -> %s\n", s_net.station, ip[0], ip[1], ip[2], ip[3],
               s_net.aunPort, s_net.server.station, s_net.server.ip ? "configured address" : "AUN convention (subnet.station:32768)");
    }
    if (s_net.trace_on)
        netPrintTrace(400, 160);
    if (s_net.evWedge)                                // Core 1 saw the wedge signature: the state and the last events, once per 10s.
    {
        s_net.evWedge = 0;
        uint32_t nowMs = to_ms_since_boot(get_absolute_time());
        if (!s_net.wedgeMs || nowMs - s_net.wedgeMs > 10000u)
        {
            s_net.wedgeMs = nowMs;
            debugf("BBC NET: WEDGE - the ROM stopped taking frames (or a frame/IRQ stands unserviced); state and trace tail follow\n");
            BBCNet_DbgTraceDump();
        }
    }
}

void BBCNet_DbgStatus(void)
{
    if (!s_net.enable)
    {
        debugf("BBC NET: interface not enabled\n");
        return;
    }
    uint8_t *ip = (uint8_t *) &s_net.ourIp;
    t_MC6854 *c = &s_net.adlc;
    debugf("BBC NET: station %u.%u at %u.%u.%u.%u:%u (%s), fileserver %u.%u, %u extra hosts; stage %s pend=%u flagfill=%u, "
           "ADLC cr1=%02X cr2=%02X rxactive=%u rxfifo %u txfifo %u fv=%u ovrn=%u idle=%u irq=%u\n",
           s_net.net, s_net.station, ip[0], ip[1], ip[2], ip[3], s_net.aunPort, s_net.sockOpen ? "socket up" : "socket not open",
           s_net.server.net, s_net.server.station, s_net.nHosts, netStageName(s_net.stage), s_net.pendDue, c->flagFill,
           c->cr1, c->cr2, c->rxActive, c->rxCount, c->txCount, c->fv, c->overrun, c->idleFlag, c->irq);
    debugf("BBC NET: frames tx %lu rx %lu (ADLC %lu/%lu, %lu bytes in, %lu out, %lu dropped), UDP out %lu in %lu, "
           "acks %lu naks %lu delivered %lu timeouts %lu dups %lu rx-retries %lu refused %lu/%lu irq-wedges %lu ack-miss %lu "
           "collisions %lu, NMIs %lu, ring out %lu/in %lu pending\n",
           (unsigned long) s_net.txFrames, (unsigned long) s_net.rxFrames, (unsigned long) c->txFrames, (unsigned long) c->rxFrames,
           (unsigned long) c->rxBytes, (unsigned long) c->txBytes, (unsigned long) c->drops, (unsigned long) s_net.udpOut, (unsigned long) s_net.udpIn,
           (unsigned long) s_net.acks, (unsigned long) s_net.naks, (unsigned long) s_net.delivered, (unsigned long) s_net.timeouts,
           (unsigned long) s_net.dups, (unsigned long) s_net.retries, (unsigned long) s_net.refused, (unsigned long) s_net.flushed,
           (unsigned long) s_net.irqWedges, (unsigned long) s_net.ackMiss, (unsigned long) s_net.collisions, (unsigned long) s_net.nmis,
           (unsigned long) (s_net.outHead - s_net.outTail), (unsigned long) (s_net.inHead - s_net.inTail));
    debugf("BBC NET: Core 0 service calls %lu, socket polls %lu, longest gap between calls %lu ms; sends %lu (avg %lu ms, max %lu), "
           "recvs %lu (avg %lu ms, max %lu); reply latency last %lu ms max %lu; frames lost to RX reset %lu (cr1=%02X)\n",
           (unsigned long) s_net.svcCalls, (unsigned long) s_net.svcPolls, (unsigned long) s_net.svcMaxGapMs,
           (unsigned long) s_net.sends, (unsigned long) (s_net.sends ? s_net.sendTotMs / s_net.sends : 0), (unsigned long) s_net.sendMaxMs,
           (unsigned long) s_net.recvs, (unsigned long) (s_net.recvs ? s_net.recvTotMs / s_net.recvs : 0), (unsigned long) s_net.recvMaxMs,
           (unsigned long) s_net.replyLastMs, (unsigned long) s_net.replyMaxMs, (unsigned long) s_net.dropRxReset, s_net.dropCr1);
    if (s_net.inHead != s_net.inTail)
    {
        t_NetPkt *p = netInSlot(s_net.inTail);
        debugf("BBC NET: inbound queue head: AUN type %u port %02X ctrl %02X len %u from %u.%u.%u.%u:%u; "
               "presentable: stage %s pendDue %u rxIdle %u (rxActive %u rxCount %u)\n",
               p->data[0], p->data[1], p->data[2] | 0x80, p->len,
               ((uint8_t *) &p->ip)[0], ((uint8_t *) &p->ip)[1], ((uint8_t *) &p->ip)[2], ((uint8_t *) &p->ip)[3], p->port,
               netStageName(s_net.stage), s_net.pendDue, mc6854_rxIdle(&s_net.adlc), c->rxActive, c->rxCount);
    }
}

void BBCNet_DbgTraceDump(void)
{
    if (!s_net.enable) return;
    BBCNet_DbgStatus();
    t_MC6854 *c = &s_net.adlc;
    if ((uint16_t) (c->trHead - c->trTail) > 400u) c->trTail = (uint16_t) (c->trHead - 400u);
    if ((uint16_t) (s_net.trHead - s_net.trTail) > 250u) s_net.trTail = (uint16_t) (s_net.trHead - 250u);
    netPrintTrace(400, 250);
}

void BBCNet_DbgLink(uint32_t lagMs, uint32_t lossPct)
{
    s_net.lagMs = lagMs; s_net.lossPct = lossPct > 100u ? 100u : lossPct;
    debugf("BBC NET: link debug - socket poll every %lu ms (0 = normal), datagram loss %lu%% (lost so far %lu)\n",
           (unsigned long) lagMs, (unsigned long) s_net.lossPct, (unsigned long) s_net.lostDbg);
}

void BBCNet_DbgStall(uint32_t us, uint32_t every)
{
    s_net.stallUs = us; s_net.stallEvery = every ? every : 1; s_net.stallCnt = 0;
    debugf("BBC NET: stall injection %s (%lu us every %lu slice ticks)\n", us ? "on" : "off", (unsigned long) us, (unsigned long) s_net.stallEvery);
}

void BBCNet_DbgTick(uint32_t minUs)
{
    s_net.tickMinUs = minUs;
    debugf("BBC NET: fast tick throttle %lu us\n", (unsigned long) minUs);
}

void BBCNet_DbgTrace(int on)
{
    s_net.trace_on = (uint8_t) (on != 0);             // streaming only: the rings always record (wedge dumps rely on it).
    s_net.trTail = s_net.trHead; s_net.adlc.trTail = s_net.adlc.trHead;
    debugf("BBC NET: trace %s\n", on ? "ON (ADLC registers/bytes/frames; NET-IO frames/UDP/stage/NMI)" : "off");
}
