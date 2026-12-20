/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            NabuHCCA.h
// Created:         Nov 2026
// Author(s):       NABU persona contributors (built on the picoZ80 framework by Philip Smart)
// Description:     Z80 CPU DRIVER - NABU PC virtual network adapter (HCCA)
//
//                  Replaces the cable network adapter with one emulated inside the picoZ80. The HCCA
//                  UART at port 0x80 and its two interrupt lines in the PSG port A/B are virtualised;
//                  program images ("segments") are served from the SD card in the formats nabud and
//                  the NABU Network Server use:
//                    <dir>/<IIIIII>.nabu   raw image, wrapped into 991-byte packets on the fly.
//                    <dir>/<IIIIII>.pak    pre-wrapped packets (unencrypted cycle archives).
//                  Image 0x7FFFFF is the time segment and is generated internally.
//
//                  Interface parameter "file":
//                    a directory      -> images are looked up there (default "nabu").
//                    a .nabu / .pak   -> served as boot image 000001; other images from its directory.
//
// Copyright:       (c) 2026 NABU persona contributors
//
// License:         GNU General Public License v3.0
//                  See LICENSE or <http://www.gnu.org/licenses/>
//
/////////////////////////////////////////////////////////////////////////////////////////////////////////

#ifndef NABUHCCA_H
#define NABUHCCA_H

#include "drivers/NABU/NabuPC.h"

// Adapter protocol (see nabud libnabud/nabu_proto.h).
#define NABU_MSG_RESET              0x80
#define NABU_MSG_MYSTERY            0x81
#define NABU_MSG_GET_STATUS         0x82
#define NABU_MSG_START_UP           0x83
#define NABU_MSG_PACKET_REQUEST     0x84
#define NABU_MSG_CHANGE_CHANNEL     0x85
#define NABU_SERVICE_UNAUTHORIZED   0x90
#define NABU_SERVICE_AUTHORIZED     0x91
#define NABU_MSG_ESCAPE             0x10
#define NABU_STATUS_SIGNAL          0x01
#define NABU_STATUS_GOOD            0x06
#define NABU_STATUS_TRANSMIT        0x1E
#define NABU_STATE_CONFIRMED        0xE4
#define NABU_STATE_DONE             0xE1
#define NABU_SIGNAL_STATUS_YES      0x1F

#define NABU_IMAGE_TIME             0x7FFFFF
#define NABU_IMAGE_BOOT             0x000001
#define NABU_MAX_PAYLOAD            991
#define NABU_PKT_HEADER             16
#define NABU_PKT_FOOTER             2
#define NABU_MAX_PACKET             (NABU_MAX_PAYLOAD + NABU_PKT_HEADER + NABU_PKT_FOOTER)
#define NABU_IMAGE_BUF_SIZE         (2 * MEMORY_PAGE_SIZE)  // Largest .pak: 65536/991 packets of 1009+2.

#define NABU_HCCA_TXQ_SIZE          2560    // Adapter -> NABU byte queue (an escaped packet is <= 2024).
#define NABU_HCCA_PATH_LEN          112     // MAX_IC_FILENAME_LEN

// Adapter (receiver of NABU bytes) states.
enum NABU_HCCA_STATE
{
    HCCA_IDLE = 0,                  // Waiting for a message byte.
    HCCA_COLLECT,                   // Collecting the argument bytes of a message.
    HCCA_WAIT_IMAGE,                // Image load from SD in flight.
    HCCA_WAIT_ACK,                  // Sent AUTHORIZED/UNAUTHORIZED, waiting for 0x10 0x06.
};

typedef struct
{
    // UART receive latch as seen by the Z80.
    volatile bool   rxReady;                            // A byte sits in rxLatch (DR line).
    uint8_t         rxLatch;
    uint8_t         txq[NABU_HCCA_TXQ_SIZE];            // Bytes queued for the NABU.
    volatile uint16_t txqHead;
    volatile uint16_t txqTail;

    // PSG shadow (the interrupt mask is not readable back from the physical PSG once we gate it).
    uint8_t         psgLatch;
    uint8_t         psgPortA;

    // Adapter protocol state.
    enum NABU_HCCA_STATE state;
    uint8_t         msg;                                // Message being processed.
    uint8_t         argBuf[4];
    uint8_t         argLen;
    uint8_t         argNeed;
    uint8_t         ackCount;                           // Bytes of the 0x10 0x06 ACK received.
    bool            sendPacketOnAck;                    // AUTHORIZED sent: packet follows the ACK.
    uint8_t         reqPacket;                          // Requested packet (segment) number.
    uint32_t        reqImage;                           // Requested image number.

    // Image cache.
    uint8_t        *imageBuf;                           // PSRAM buffer (banks NABU_HCCA_BANK..+1).
    uint32_t        imageId;                            // Image held in imageBuf, 0xFFFFFFFF = none.
    uint32_t        imageLen;
    bool            imageIsPak;
    bool            bootIsPak;                          // Format of bootFile.
    bool            attached;                           // Adapter connected; the bus passes through if not.
    bool            loadIsPak;                          // Format of the in-flight load.
    uint32_t        loadRequestId;
    char            loadName[NABU_HCCA_PATH_LEN];       // File being loaded, read by Core 0.
    volatile uint32_t loadLen;                          // Its size once loaded, 0 = not loaded.
    uint8_t         pkt[NABU_MAX_PACKET + 2];           // Packet being sent (unescaped).
    uint16_t        pktLen;

    char            dir[NABU_HCCA_PATH_LEN];            // Directory images are served from.
    char            bootFile[NABU_HCCA_PATH_LEN];       // Optional fixed boot image (000001).

    // Statistics (debug shell / log).
    uint32_t        packetsSent;
    uint32_t        loadFailures;
} t_NabuHCCA;

// Interface API.
uint8_t NabuHCCA_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
uint8_t NabuHCCA_Reset(t_Z80CPU *cpu);

// Put the virtual adapter's port handlers in, passing through to the bus until it is attached.
bool NabuHCCA_Install(t_Z80CPU *cpu);
// Connect it, serving images from a directory or booting a .nabu / .pak file.
void NabuHCCA_Attach(t_Z80CPU *cpu, const char *path);
// Disconnect it: the program talks to the motherboard UART. No effect if never installed.
void NabuHCCA_Detach(t_Z80CPU *cpu);
uint8_t NabuHCCA_PollCB(t_Z80CPU *cpu);
uint8_t NabuHCCA_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);

#endif  // NABUHCCA_H
