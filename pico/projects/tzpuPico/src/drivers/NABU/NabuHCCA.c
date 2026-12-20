/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuHCCA.c
// Created:         Nov 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     Z80 CPU DRIVER - NABU PC virtual network adapter (HCCA)
//
//                  The NABU boots from its network adapter: the IPL talks to it through the HCCA UART
//                  (port 0x80) and loads image 000001 packet by packet. This interface puts the
//                  adapter inside the picoZ80 and serves images from the SD card, so a NABU boots
//                  with nothing on its HCCA socket.
//
//                  What is virtualised:
//                    - Port 0x80: reads return the adapter's next byte, writes feed its protocol.
//                    - PSG port A (register 14, interrupt mask): shadowed; bit 7 (HCCA RX) is held
//                      clear on the physical PSG so the idle physical UART can never interrupt.
//                    - PSG port B (register 15, interrupt status): the HCCA RX source is merged in,
//                      the physical HCCA error bits are cleared.
//                    - The HCCA RX interrupt: raised through the Z80CPU software interrupt hook with
//                      the vector the F9318 gives it (0x00, the highest priority input).
//                  HCCA TX stays physical: the motherboard UART never gets a byte, so its TBRE line
//                  reads "empty" exactly as a UART that has just sent one, and its interrupt (vector
//                  0x02) still comes from the real encoder.
//
//                  Received bytes are presented as fast as the program takes them; the NABU's
//                  receive paths are interrupt or status driven, so none depend on the 111.86 kbaud
//                  line rate.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#include "Z80CPU.h"
#include <string.h>
#include <stdlib.h>
#include <strings.h>
#include <pico/printf.h>
#include <pico/stdlib.h>
#include "pico/util/queue.h"
#include "hardware/watchdog.h"
#include "ESP.h"
#include "intercore.h"
#include "drivers/NABU/NabuPC.h"
#include "drivers/NABU/NabuHCCA.h"

// ---------------------------------------------------------------------------
// Module state
// ---------------------------------------------------------------------------
static t_NabuHCCA *hcca = NULL;
static t_Z80CPU   *hccaCpu = NULL;

#define HCCA_NO_IMAGE   0xFFFFFFFFu

// ---------------------------------------------------------------------------
// Adapter -> NABU byte queue and the UART receive latch.
// ---------------------------------------------------------------------------
static inline uint16_t hccaTxqCount(void)
{
    return (uint16_t)((hcca->txqHead - hcca->txqTail + NABU_HCCA_TXQ_SIZE) % NABU_HCCA_TXQ_SIZE);
}

static void hccaSend(uint8_t b)
{
    if (hccaTxqCount() >= NABU_HCCA_TXQ_SIZE - 1)
    {
        debugf("NabuHCCA: TX queue overflow, byte %02X dropped\r\n", b);
        return;
    }
    hcca->txq[hcca->txqHead] = b;
    hcca->txqHead = (hcca->txqHead + 1) % NABU_HCCA_TXQ_SIZE;
}

static void hccaSendSeq(const uint8_t *seq, int len)
{
    for (int i = 0; i < len; i++)
        hccaSend(seq[i]);
}

// The receive interrupt follows DR gated by the mask in PSG port A, as on the motherboard.
static inline void __func_in_RAM(hccaUpdateInt)(void)
{
    hccaCpu->swIntAssert = hcca->rxReady && (hcca->psgPortA & NABU_INT_HCCA_RX) != 0;
}

// Move the next queued byte into the receive latch once the program has taken the last one.
static void __func_in_RAM(hccaRefill)(void)
{
    if (!hcca->rxReady && hcca->txqTail != hcca->txqHead)
    {
        hcca->rxLatch = hcca->txq[hcca->txqTail];
        hcca->txqTail = (hcca->txqTail + 1) % NABU_HCCA_TXQ_SIZE;
        hcca->rxReady = true;
    }
    hccaUpdateInt();
}

// IM2 vector for the software interrupt: the F9318 encodes HCCA RX (input 7) as 000.
static uint8_t __func_in_RAM(hccaIntAckVector)(t_Z80CPU *cpu)
{
    (void)cpu;
    return NABU_VEC_HCCA_RX;
}

// ---------------------------------------------------------------------------
// Packet construction (layout and CRC as nabud: libnabud/nabu_proto.h, crc16_genibus.c).
// ---------------------------------------------------------------------------

// CRC-16/GENIBUS: poly 0x1021, init 0xFFFF, not reflected, final XOR 0xFFFF. Stored big-endian.
static uint16_t hccaCrc(const uint8_t *buf, int len)
{
    uint16_t crc = 0xFFFF;
    for (int i = 0; i < len; i++)
    {
        crc ^= (uint16_t)buf[i] << 8;
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc ^ 0xFFFF;
}

// Wrap `len` payload bytes into hcca->pkt as packet `packet` of `image`.
static void hccaWrapPayload(uint32_t image, uint8_t packet, uint32_t offset,
                            const uint8_t *payload, int len, bool last)
{
    uint8_t *p = hcca->pkt;

    p[0]  = (uint8_t)(image >> 16);                     // Image number, big-endian.
    p[1]  = (uint8_t)(image >> 8);
    p[2]  = (uint8_t)(image);
    p[3]  = packet;                                     // Segment LSB.
    p[4]  = 0x01;                                       // Owner.
    p[5]  = 0x7F; p[6] = 0xFF; p[7] = 0xFF; p[8] = 0xFF; // Tier.
    p[9]  = 0x7F; p[10] = 0x80;                         // Mystery bytes.
    p[11] = (packet == 0 ? 0xA1 : 0x20) | (last ? 0x10 : 0x00);
    p[12] = packet;                                     // Segment number, little-endian.
    p[13] = 0x00;
    p[14] = (uint8_t)(offset >> 8);                     // Offset, big-endian.
    p[15] = (uint8_t)(offset);
    memcpy(&p[NABU_PKT_HEADER], payload, len);

    int n = NABU_PKT_HEADER + len;
    uint16_t crc = hccaCrc(p, n);
    p[n++] = (uint8_t)(crc >> 8);
    p[n++] = (uint8_t)(crc);
    hcca->pktLen = (uint16_t)n;
}

// Build the requested packet from the cached image. Returns false if it lies beyond the image.
static bool hccaBuildPacket(void)
{
    uint8_t  packet = hcca->reqPacket;
    uint8_t *img    = hcca->imageBuf;

    if (hcca->imageIsPak)
    {
        // .pak: packets are stored pre-wrapped, each preceded by a 2-byte length.
        uint32_t off = (uint32_t)packet * NABU_MAX_PACKET + 2u * packet + 2u;
        uint32_t len = NABU_MAX_PACKET;
        if (off >= hcca->imageLen)
            return false;
        if (off + len >= hcca->imageLen)
            len = hcca->imageLen - off;
        if (len < NABU_PKT_HEADER + NABU_PKT_FOOTER)
            return false;
        memcpy(hcca->pkt, &img[off], len);
        uint16_t crc = hccaCrc(hcca->pkt, (int)len - 2);
        hcca->pkt[len - 2] = (uint8_t)(crc >> 8);
        hcca->pkt[len - 1] = (uint8_t)(crc);
        hcca->pktLen = (uint16_t)len;
        return true;
    }

    uint32_t off = (uint32_t)packet * NABU_MAX_PAYLOAD;
    if (off >= hcca->imageLen)
        return false;
    uint32_t len  = NABU_MAX_PAYLOAD;
    bool     last = false;
    if (off + len >= hcca->imageLen)
    {
        len  = hcca->imageLen - off;
        last = true;
    }
    hccaWrapPayload(hcca->reqImage, packet, off, &img[off], (int)len, last);
    return true;
}

// Image 0x7FFFFF: the adapter's clock. The picoZ80 has no RTC, so the date is fixed and the time
// of day counts up from power on (year 84, as every adapter sends).
static void hccaBuildTimePacket(void)
{
    uint32_t secs = (uint32_t)(time_us_64() / 1000000ULL);
    uint8_t t[9] = {
        0x02, 0x02,                                     // Mystery bytes.
        1,                                              // Week day (Sunday = 1).
        84,                                             // Year.
        1,                                              // Month.
        1,                                              // Day of month.
        (uint8_t)((secs / 3600) % 24),
        (uint8_t)((secs / 60) % 60),
        (uint8_t)(secs % 60),
    };
    hccaWrapPayload(NABU_IMAGE_TIME, 0, 0, t, sizeof(t), true);
}

// ---------------------------------------------------------------------------
// Protocol responses.
// ---------------------------------------------------------------------------
static void hccaSendAck(void)
{
    static const uint8_t ack[] = { NABU_MSG_ESCAPE, NABU_STATUS_GOOD };
    hccaSendSeq(ack, sizeof(ack));
}

static void hccaAuthorize(bool ok)
{
    hccaSend(ok ? NABU_SERVICE_AUTHORIZED : NABU_SERVICE_UNAUTHORIZED);
    hcca->sendPacketOnAck = ok;
    hcca->ackCount = 0;
    hcca->state = HCCA_WAIT_ACK;
    if (ok)
        hcca->packetsSent++;
}

// Core 0: load hcca->loadName. A file too big for the buffer counts as not found. The card may not be
// mounted yet shortly after power on.
static void hccaLoadJob(void *ctx)
{
    (void)ctx;
    int len = 0;
    for (int attempt = 0; attempt < 10 && len <= 0; attempt++)
    {
        uint8_t *buf = hcca->imageBuf;
        if (attempt > 0)
        {
            if (time_us_64() > 30000000ULL)
                break;
            watchdog_update();
            sleep_ms(500);
        }
        len = ESP_readFile(hcca->loadName, NULL, NULL, NULL, &buf, NABU_IMAGE_BUF_SIZE, false, 0);
    }
    if (len > NABU_IMAGE_BUF_SIZE)
    {
        debugf("NabuHCCA: '%s' is too big (%d bytes)\r\n", hcca->loadName, len);
        len = 0;
    }
    hcca->loadLen = len > 0 ? (uint32_t)len : 0;
}

// Queue an SD card load of the requested image. The format to try is in hcca->loadIsPak.
static bool hccaQueueLoad(void)
{
    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type      = MSG_CORE0_JOB;
    msg.context   = hcca;
    msg.requestId = ++hcca->loadRequestId;
    msg.jobOp.fn  = hccaLoadJob;
    msg.jobOp.ctx = hcca;

    if (hcca->reqImage == NABU_IMAGE_BOOT && hcca->bootFile[0] != '\0' && hcca->loadIsPak == hcca->bootIsPak)
        snprintf(hcca->loadName, sizeof(hcca->loadName), "%s", hcca->bootFile);
    else
        snprintf(hcca->loadName, sizeof(hcca->loadName), "%s%s%06lX.%s", hcca->dir, hcca->dir[0] ? "/" : "",
                 (unsigned long)hcca->reqImage, hcca->loadIsPak ? "pak" : "nabu");

    if (!queue_try_add(&hccaCpu->requestQueue, &msg))
        return false;

    debugf("NabuHCCA: loading '%s'\r\n", hcca->loadName);
    hcca->state = HCCA_WAIT_IMAGE;
    return true;
}

// A packet request has been confirmed: answer it now if possible, else start the image load.
static void hccaServePacket(void)
{
    if (hcca->reqImage == NABU_IMAGE_TIME)
    {
        if (hcca->reqPacket == 0)
            hccaBuildTimePacket();
        hccaAuthorize(hcca->reqPacket == 0);
        return;
    }

    if (hcca->imageId == hcca->reqImage)
    {
        hccaAuthorize(hccaBuildPacket());
        return;
    }

    hcca->imageId   = HCCA_NO_IMAGE;
    hcca->loadIsPak = hcca->reqImage == NABU_IMAGE_BOOT && hcca->bootFile[0] != '\0' && hcca->bootIsPak;
    if (!hccaQueueLoad())
    {
        debugf("NabuHCCA: request queue full, image %06lX refused\r\n", (unsigned long)hcca->reqImage);
        hccaAuthorize(false);
    }
}

// Collect the response to an image load (Core 0 answers on the shared response queue).
static void hccaCheckLoad(void)
{
    t_CoreMsg msg;

    if (!queue_try_peek(&hccaCpu->responseQueue, &msg))
        return;
    if (msg.type != MSG_JOB_COMPLETE || msg.context != hcca)
        return;                                         // Not ours: leave it for its owner.
    queue_try_remove(&hccaCpu->responseQueue, &msg);

    // A load orphaned by a reset or a NABU restart: drop it.
    if (hcca->state != HCCA_WAIT_IMAGE || msg.requestId != hcca->loadRequestId)
        return;

    __dmb();
    if (msg.response.success && hcca->loadLen > 0)
    {
        hcca->imageId    = hcca->reqImage;
        hcca->imageLen   = hcca->loadLen;
        hcca->imageIsPak = hcca->loadIsPak;
        debugf("NabuHCCA: image %06lX loaded (%lu bytes, %s)\r\n", (unsigned long)hcca->imageId,
               (unsigned long)hcca->imageLen, hcca->imageIsPak ? "pak" : "nabu");
        hccaAuthorize(hccaBuildPacket());
        return;
    }

    // No .nabu: try the pre-wrapped .pak before giving up.
    if (!hcca->loadIsPak)
    {
        hcca->loadIsPak = true;
        if (hccaQueueLoad())
            return;
    }

    hcca->loadFailures++;
    debugf("NabuHCCA: image %06lX not found\r\n", (unsigned long)hcca->reqImage);
    hccaAuthorize(false);
}

// A message's argument bytes are complete.
static void hccaFinishMessage(void)
{
    hcca->state = HCCA_IDLE;

    switch (hcca->msg)
    {
        case NABU_MSG_MYSTERY:
        case NABU_MSG_CHANGE_CHANNEL:
            hccaSend(NABU_STATE_CONFIRMED);
            break;

        case NABU_MSG_GET_STATUS:
            if (hcca->argBuf[0] == NABU_STATUS_SIGNAL || hcca->argBuf[0] == NABU_STATUS_TRANSMIT)
            {
                // Channel always "tuned": images come from the SD card whatever the channel.
                static const uint8_t yes[] = { NABU_SIGNAL_STATUS_YES, NABU_MSG_ESCAPE, NABU_STATE_DONE };
                hccaSendSeq(yes, sizeof(yes));
            }
            break;

        case NABU_MSG_PACKET_REQUEST:
            hcca->reqPacket = hcca->argBuf[0];
            hcca->reqImage  = (uint32_t)hcca->argBuf[1] | ((uint32_t)hcca->argBuf[2] << 8) |
                              ((uint32_t)hcca->argBuf[3] << 16);
            hccaSend(NABU_STATE_CONFIRMED);
            hccaServePacket();
            break;

        default:
            break;
    }
}

static void hccaStartMessage(uint8_t b)
{
    hcca->msg = b;
    hcca->argLen = 0;

    switch (b)
    {
        case NABU_MSG_RESET:
        case NABU_MSG_START_UP:
            hccaSendAck();
            hccaSend(NABU_STATE_CONFIRMED);
            break;

        case NABU_MSG_MYSTERY:
        case NABU_MSG_CHANGE_CHANNEL:
            hccaSendAck();
            hcca->argNeed = 2;
            hcca->state = HCCA_COLLECT;
            break;

        case NABU_MSG_GET_STATUS:
            hccaSendAck();
            hcca->argNeed = 1;
            hcca->state = HCCA_COLLECT;
            break;

        case NABU_MSG_PACKET_REQUEST:
            hccaSendAck();
            hcca->argNeed = 4;
            hcca->state = HCCA_COLLECT;
            break;

        default:
            // RetroNet / NHACP extensions are not provided by this adapter.
            break;
    }
}

// A byte written by the NABU to the HCCA.
static void hccaFromNabu(uint8_t b)
{
    switch (hcca->state)
    {
        case HCCA_IDLE:
            hccaStartMessage(b);
            break;

        case HCCA_COLLECT:
            hcca->argBuf[hcca->argLen++] = b;
            if (hcca->argLen >= hcca->argNeed)
                hccaFinishMessage();
            break;

        case HCCA_WAIT_IMAGE:
            // The NABU gave up waiting and started over.
            if (b >= NABU_MSG_RESET && b <= NABU_MSG_CHANGE_CHANNEL)
            {
                hcca->loadRequestId++;                  // Orphan the in-flight load's response.
                hcca->state = HCCA_IDLE;
                hccaStartMessage(b);
            }
            break;

        case HCCA_WAIT_ACK:
            if ((hcca->ackCount == 0 && b == NABU_MSG_ESCAPE) ||
                (hcca->ackCount == 1 && b == NABU_STATUS_GOOD))
            {
                if (++hcca->ackCount < 2)
                    break;

                hcca->state = HCCA_IDLE;
                if (hcca->sendPacketOnAck)
                {
                    for (int i = 0; i < hcca->pktLen; i++)
                    {
                        if (hcca->pkt[i] == NABU_MSG_ESCAPE)
                            hccaSend(NABU_MSG_ESCAPE);
                        hccaSend(hcca->pkt[i]);
                    }
                    static const uint8_t done[] = { NABU_MSG_ESCAPE, NABU_STATE_DONE };
                    hccaSendSeq(done, sizeof(done));
                }
            }
            else
            {
                debugf("NabuHCCA: expected ACK, got %02X\r\n", b);
                hcca->state = HCCA_IDLE;
                hccaStartMessage(b);
            }
            break;
    }
}

// ---------------------------------------------------------------------------
// I/O handlers
// ---------------------------------------------------------------------------

// Port 0x80: HCCA UART data.
static uint8_t __func_in_RAM(NabuHCCA_IO_Data)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    uint8_t result;

    if (!hcca->attached)
    {
        if (read)
            return Z80CPU_readPhysicalIO(cpu, addr);
        Z80CPU_writePhysicalIO(cpu, addr, data);
        return data;
    }

    if (read)
    {
        result = hcca->rxLatch;
        hcca->rxReady = false;
    }
    else
    {
        hccaFromNabu(data);
        result = data;
    }
    hccaCheckLoad();
    hccaRefill();

    VIRTUAL_IO_WAIT(cpu);
    return result;
}

// Port 0x41: PSG register latch. Shadowed, then written through.
static uint8_t __func_in_RAM(NabuHCCA_IO_PsgAddr)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (read)
        return Z80CPU_readPhysicalIO(cpu, addr);

    hcca->psgLatch = data;
    Z80CPU_writePhysicalIO(cpu, addr, data);
    return data;
}

// Port 0x40: PSG data. Registers 14/15 carry the interrupt mask/status and are virtualised for the
// HCCA RX source; everything else is the physical PSG.
static uint8_t __func_in_RAM(NabuHCCA_IO_PsgData)(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data)
{
    if (!hcca->attached)
    {
        if (read)
            return Z80CPU_readPhysicalIO(cpu, addr);
        Z80CPU_writePhysicalIO(cpu, addr, data);
        return data;
    }

    if (!read)
    {
        if (hcca->psgLatch == NABU_PSG_REG_PORTA)
        {
            hcca->psgPortA = data;
            Z80CPU_writePhysicalIO(cpu, addr, data & (uint8_t)~NABU_INT_HCCA_RX);
            hccaUpdateInt();
        }
        else
        {
            Z80CPU_writePhysicalIO(cpu, addr, data);
        }
        return data;
    }

    if (hcca->psgLatch == NABU_PSG_REG_PORTA)
    {
        (void)Z80CPU_readPhysicalIO(cpu, addr);         // Keep the bus cycle.
        return hcca->psgPortA;
    }

    uint8_t result = Z80CPU_readPhysicalIO(cpu, addr);
    if (hcca->psgLatch == NABU_PSG_REG_PORTB)
    {
        // A program polling for the adapter is a good moment to collect a finished load.
        hccaCheckLoad();
        hccaRefill();

        // The physical UART has no line attached: its framing/overrun flags mean nothing.
        result &= (uint8_t)~0x60;

        // HCCA RX is the encoder's top input: when it is pending and enabled it wins outright,
        // giving vector 000 with the "interrupt pending" bit set.
        if (hcca->rxReady && (hcca->psgPortA & NABU_INT_HCCA_RX))
            result = (result & 0xF0) | (NABU_VEC_HCCA_RX << 1) | 0x01;
    }
    return result;
}

// ---------------------------------------------------------------------------
// Interface entry points
// ---------------------------------------------------------------------------
uint8_t NabuHCCA_Reset(t_Z80CPU *cpu)
{
    (void)cpu;
    if (hcca == NULL)
        return 0;

    hcca->rxReady = false;
    hcca->txqHead = hcca->txqTail = 0;
    hcca->psgLatch = 0;
    hcca->psgPortA = 0;
    hcca->state = HCCA_IDLE;
    hcca->loadRequestId++;                              // Orphan any in-flight load.
    hccaUpdateInt();
    return 0;
}

uint8_t NabuHCCA_PollCB(t_Z80CPU *cpu)
{
    (void)cpu;
    if (hcca == NULL)
        return 0;

    hccaCheckLoad();
    hccaRefill();
    return 0;
}

uint8_t NabuHCCA_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param)
{
    (void)cpu;
    (void)task;
    (void)param;
    return 0;
}

bool NabuHCCA_Install(t_Z80CPU *cpu)
{
    if (hcca == NULL)
    {
        hcca = (t_NabuHCCA *)calloc(1, sizeof(t_NabuHCCA));
        if (hcca == NULL)
            return false;
    }
    hccaCpu = cpu;
    hcca->imageBuf = &cpu->_z80PSRAM->RAM[NABU_HCCA_BANK * MEMORY_PAGE_SIZE];
    hcca->imageId = HCCA_NO_IMAGE;
    hcca->attached = false;
    NabuHCCA_Reset(cpu);

    // Software interrupt source for HCCA RX.
    cpu->swIntAckVector = hccaIntAckVector;
    cpu->swIntReti      = NULL;

    // Only the low 8 address bits are decoded on the NABU.
    for (int idx = 0; idx < IO_PAGE_SIZE; idx++)
    {
        uint8_t port = idx & 0xFF;
        if (port == NABU_IO_HCCA)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)NabuHCCA_IO_Data;
        if (port == NABU_IO_PSG_ADDR)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)NabuHCCA_IO_PsgAddr;
        if (port == NABU_IO_PSG_DATA)
            cpu->_z80PSRAM->ioPtr[idx] = (t_MemoryFunc)NabuHCCA_IO_PsgData;
    }
    return true;
}

void NabuHCCA_Detach(t_Z80CPU *cpu)
{
    if (hcca == NULL)
        return;
    hcca->attached = false;
    NabuHCCA_Reset(cpu);
}

void NabuHCCA_Attach(t_Z80CPU *cpu, const char *path)
{
    const char *dot = strrchr(path, '.');

    hcca->bootIsPak   = dot != NULL && strcasecmp(dot, ".pak") == 0;
    hcca->bootFile[0] = '\0';
    snprintf(hcca->dir, sizeof(hcca->dir), "%s", path);
    if (dot != NULL && (hcca->bootIsPak || strcasecmp(dot, ".nabu") == 0))
    {
        snprintf(hcca->bootFile, sizeof(hcca->bootFile), "%s", path);
        char *slash = strrchr(hcca->dir, '/');
        *(slash != NULL ? slash : hcca->dir) = '\0';
    }
    else
    {
        size_t dlen = strlen(hcca->dir);
        while (dlen > 0 && hcca->dir[dlen - 1] == '/')
            hcca->dir[--dlen] = '\0';
    }

    NabuHCCA_Reset(cpu);
    hcca->imageId  = HCCA_NO_IMAGE;
    hcca->attached = true;
    debugf("NabuHCCA: Virtual adapter, images from '%s'%s%s\r\n",
           hcca->dir[0] ? hcca->dir : "/", hcca->bootFile[0] ? ", boot " : "", hcca->bootFile);
}

uint8_t NabuHCCA_Init(t_Z80CPU *cpu, t_drvIFConfig *config)
{
    // A physical HCCA is the real adapter (or a serial bridge) on the motherboard socket: nothing
    // to do, the UART and its interrupts are left alone.
    if (config->isPhysical)
    {
        debugf("NabuHCCA: Physical mode, HCCA on the motherboard socket\r\n");
        return 1;
    }
    if (!NabuHCCA_Install(cpu))
        return 0;

    // "file": a directory of images, or a .nabu / .pak to boot (its directory serves the rest).
    const char *path = "nabu";
    if (config->ifParamCount > 0 && config->ifParam != NULL &&
        config->ifParam[0].file != NULL && config->ifParam[0].file[0] != '\0')
        path = config->ifParam[0].file;
    NabuHCCA_Attach(cpu, path);
    return 1;
}
