/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            DragonCMT.c
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Virtual cassette deck for the Dragon persona (pico6809): .cas images played into the
//                  cassette comparator (PIA1 PA0, $FF20 bit 0) and the 6-bit DAC (PIA1 PA2-7) recorded
//                  back into a .cas.
//
//                  Play. A .cas is the byte stream the Dragon's BASIC writes: leader ($55), sync ($3C),
//                  blocks, LSB first. Each bit is one cycle of the tape tone: a '0' a cycle of 813 E
//                  cycles (~1100 Hz), a '1' 435 (~2057 Hz) - XRoar's CAS timing, the Dragon's own
//                  write speed - as two half cycles, LOW first then HIGH (XRoar's pulse order). The
//                  tape only moves while the motor runs (PIA1 CA2, CRA b5-b3 = 111) and its position
//                  is a function of the core's E-cycle counter, so a read of $FF20 computes the level
//                  "now": it is exact for the ROM's cycle-counted bit timing in either bus mode (the
//                  Dragon in physical mode, PSRAM at any speed in virtual mode). Nothing runs between
//                  reads. The comparator bit replaces bit 0 of the host's PIA1 PA byte (physical and
//                  virtual: $FF20 is always a host cycle); the other bits are the host's.
//                  Motor-on padding: BASIC switches the motor on and waits ~0.5s (the delay at $95)
//                  before it looks for the leader, and CAS files often carry short leaders, so at each
//                  motor-on, when the tape is in or just before a leader, "pad" ms of synthetic $55
//                  bytes are played first (XRoar pads for the same reason). "pad": 0 disables it.
//                  Queue: the "param" files play in order; when one ends (at a motor stop) the next
//                  is loaded.
//
//                  Record. While the motor runs, writes of the DAC (PA, data register selected) are
//                  decoded: the ROM's sine table rises through $80 at the start of each bit and falls
//                  back through it half way, so the rise-to-fall time is half a bit cycle (~396 E
//                  cycles for a '0', ~207 for a '1'; threshold 300). Bits are aligned on the first sync
//                  byte ($3C) after a leader; the leader seen is written as $55 bytes before it. At
//                  motor stop the segment's bytes are appended to the recording, which is written to
//                  "record" on the SD card (whole file, MSG_WRITE_FILE); a segment that recorded data
//                  leaves the play position where it was.
//
//                  Stack rule: the PIA hooks run inside m6809_run on Core 1 - no printing; the poll reports.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write.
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

// Included by Dragon.c (after DragonDOS.c).

#define CMT_HALF0        406u                         // half cycle of a '0' (E cycles).
#define CMT_HALF1        218u                         // half cycle of a '1'.
#define CMT_REC_THRESH   300u                         // recorded half cycle: below = '1'.
#define CMT_REC_MAXHALF  1500u                        // longer = not a tone (silence / motor noise).

typedef struct
{
    uint32_t pos;                                     // next file byte.
    uint32_t padLeft;                                 // synthetic leader bytes still to play first.
    uint8_t  curByte, bitIdx, half, level;
    uint8_t  atEnd;
    uint32_t halfRemain;                              // E cycles left of the current half (motor stopped).
} t_CmtPlay;

typedef struct
{
    bool       enabled;
    char       queue[DRAGON_CMT_QUEUE][MAX_IC_FILENAME_LEN];
    uint8_t    qCount, qIdx;
    char       recFile[MAX_IC_FILENAME_LEN];
    uint32_t   padMs;
    // Play.
    volatile uint8_t loading;
    uint8_t    loaded;
    uint32_t   size;
    t_CmtPlay  p;
    t_CmtPlay  segStart;                              // play state at motor-on (restored after a recording).
    uint64_t   halfEnd;                               // absolute end of the current half (motor running).
    bool       motor;
    uint8_t    evLoaded, evEnd, evLoadFail;
    // Record.
    uint32_t   recLen;                                // bytes in the recording.
    uint32_t   segRecStart;                           // recLen at motor-on.
    uint8_t    dacHigh, riseValid, aligned, accBits, acc;
    uint8_t    win;                                   // the last 8 bits, LSB first (sync search).
    uint32_t   leaderBits;
    uint64_t   tRise;
    uint8_t    recPending;                            // a segment finished: write the file.
    uint8_t    recWriting;
    // Statistics.
    uint32_t   motorOns, bytesPlayed, padsPlayed, recBits, recSegments, recFails, loads;
    uint32_t   reportedLoads, reportedSegments, reportedEnds;
} t_DragonCMT;

static t_DragonCMT s_cmt;

static inline uint8_t *cmtPlayBuf(void)
{
    return (PSRAM_UNCACHED(&s_drg.cpu->_PSRAM->RAM[DRAGON_PS_CMT_PLAY]));
}

static inline uint8_t *cmtRecBuf(void)
{
    return (PSRAM_UNCACHED(&s_drg.cpu->_PSRAM->RAM[DRAGON_PS_CMT_REC]));
}

//-------------------------------------------------------------------------------------------------------
// Play.
//-------------------------------------------------------------------------------------------------------
static void cmtRewind(void)
{
    memset(&s_cmt.p, 0, sizeof(s_cmt.p));
    s_cmt.p.bitIdx = 7;                               // the first advance fetches byte 0.
    s_cmt.p.half   = 1;
    s_cmt.p.level  = 1;
    s_cmt.p.halfRemain = 0;
}

static inline uint32_t cmtHalfWidth(void)
{
    return (((s_cmt.p.curByte >> s_cmt.p.bitIdx) & 1) ? CMT_HALF1 : CMT_HALF0);
}

// Step to the next half cycle. False at the end of the tape (the level then stays high).
static bool __not_in_flash_func(cmtNextHalf)(void)
{
    t_CmtPlay *p = &s_cmt.p;
    if (p->atEnd)
        return (false);
    if (p->half == 0)
    {
        p->half  = 1;
        p->level = 1;
        return (true);
    }
    if (++p->bitIdx >= 8)
    {
        p->bitIdx = 0;
        if (p->padLeft)
        {
            p->padLeft--;
            p->curByte = 0x55;
            s_cmt.padsPlayed++;
        }
        else if (p->pos < s_cmt.size)
        {
            p->curByte = cmtPlayBuf()[p->pos++];
            s_cmt.bytesPlayed++;
        }
        else
        {
            p->atEnd = 1;
            p->level = 1;
            s_cmt.evEnd = 1;
            return (false);
        }
    }
    p->half  = 0;
    p->level = 0;
    return (true);
}

uint8_t __not_in_flash_func(DragonCMT_ReadBit)(uint8_t hostByte)
{
    if (!s_cmt.enabled || !s_cmt.loaded || !s_cmt.motor)
        return (hostByte);
    uint64_t now = DragonNow();
    while (now >= s_cmt.halfEnd)
    {
        if (!cmtNextHalf())
            break;
        s_cmt.halfEnd += cmtHalfWidth();
    }
    return ((uint8_t) ((hostByte & ~1u) | s_cmt.p.level));
}

//-------------------------------------------------------------------------------------------------------
// Record.
//-------------------------------------------------------------------------------------------------------
static inline void __not_in_flash_func(cmtRecByte)(uint8_t b)
{
    if (s_cmt.recLen < DRAGON_PS_CMT_SIZE)
        cmtRecBuf()[s_cmt.recLen++] = b;
}

static void __not_in_flash_func(cmtRecBit)(uint8_t bit)
{
    s_cmt.recBits++;
    if (!s_cmt.aligned)
    {
        s_cmt.win = (uint8_t) ((s_cmt.win >> 1) | (bit << 7));
        s_cmt.leaderBits++;
        if (s_cmt.win == 0x3C && s_cmt.leaderBits >= 24)
        {
            uint32_t n = (s_cmt.leaderBits - 8) / 8;
            if (n > 255) n = 255;
            for (uint32_t i = 0; i < n; i++)
                cmtRecByte(0x55);
            cmtRecByte(0x3C);
            s_cmt.aligned = 1;
            s_cmt.acc = 0;
            s_cmt.accBits = 0;
        }
        return;
    }
    s_cmt.acc |= (uint8_t) (bit << s_cmt.accBits);
    if (++s_cmt.accBits == 8)
    {
        cmtRecByte(s_cmt.acc);
        s_cmt.acc = 0;
        s_cmt.accBits = 0;
    }
}

void __not_in_flash_func(DragonCMT_Dac)(uint8_t value)
{
    if (!s_cmt.enabled || !s_cmt.motor || !s_cmt.recFile[0])
        return;
    uint8_t high = (value & 0xFC) >= 0x80 ? 1 : 0;
    if (high && !s_cmt.dacHigh)
    {
        s_cmt.tRise = DragonNow();
        s_cmt.riseValid = 1;
    }
    else if (!high && s_cmt.dacHigh && s_cmt.riseValid)
    {
        uint64_t half = DragonNow() - s_cmt.tRise;
        s_cmt.riseValid = 0;
        if (half < CMT_REC_MAXHALF)
            cmtRecBit(half < CMT_REC_THRESH ? 1 : 0);
    }
    s_cmt.dacHigh = high;
}

//-------------------------------------------------------------------------------------------------------
// Motor (PIA1 CA2).
//-------------------------------------------------------------------------------------------------------
void __not_in_flash_func(DragonCMT_Motor)(bool on)
{
    if (!s_cmt.enabled || on == s_cmt.motor)
        return;
    uint64_t now = DragonNow();
    s_cmt.motor = on;
    if (on)
    {
        s_cmt.motorOns++;
        s_cmt.segStart    = s_cmt.p;
        s_cmt.segRecStart = s_cmt.recLen;
        s_cmt.aligned = 0; s_cmt.win = 0; s_cmt.leaderBits = 0; s_cmt.riseValid = 0;
        if (s_cmt.loaded && !s_cmt.p.atEnd && s_cmt.padMs)
        {
            // In or just before a leader: play the pad first (between whole bytes).
            uint32_t nxt = s_cmt.p.pos < s_cmt.size ? cmtPlayBuf()[s_cmt.p.pos] : 0;
            if (s_cmt.p.pos == 0 || s_cmt.p.curByte == 0x55 || nxt == 0x55)
                s_cmt.p.padLeft = (uint32_t) (((uint64_t) s_cmt.padMs * DRAGON_E_HZ) / (1000u * 8u * (CMT_HALF0 + CMT_HALF1)));
        }
        s_cmt.halfEnd = now + s_cmt.p.halfRemain;
        return;
    }
    // Motor stop: freeze the tape where it is.
    if (s_cmt.loaded)
    {
        (void) DragonCMT_ReadBit(0);                  // bring the position up to now.
        s_cmt.p.halfRemain = (s_cmt.halfEnd > now) ? (uint32_t) (s_cmt.halfEnd - now) : 0;
        s_cmt.p.padLeft = 0;
    }
    if (s_cmt.aligned && s_cmt.accBits)              // a part byte at the end: complete it.
    {
        cmtRecByte(s_cmt.acc);
        s_cmt.acc = 0; s_cmt.accBits = 0;
    }
    if (s_cmt.recLen != s_cmt.segRecStart)
    {
        s_cmt.recSegments++;
        s_cmt.recPending = 1;
        s_cmt.p = s_cmt.segStart;                     // the deck was recording: the play tape did not move.
        s_cmt.p.padLeft = 0;
    }
    s_cmt.aligned = 0;
}

//-------------------------------------------------------------------------------------------------------
// Configuration, loading, reporting.
//-------------------------------------------------------------------------------------------------------
bool DragonCMT_Config(cJSON *ifObj)
{
    memset(&s_cmt, 0, sizeof(s_cmt));
    s_cmt.enabled = true;
    s_cmt.padMs   = 500;
    cJSON *pad = cJSON_GetObjectItem(ifObj, "pad");
    if (cJSON_IsNumber(pad) && pad->valueint >= 0)
        s_cmt.padMs = (uint32_t) pad->valueint;
    cJSON *rec = cJSON_GetObjectItem(ifObj, "record");
    if (cJSON_IsString(rec))
        strncpy(s_cmt.recFile, rec->valuestring, sizeof(s_cmt.recFile) - 1);
    cJSON *par = cJSON_GetObjectItem(ifObj, "param");
    int n = cJSON_IsArray(par) ? cJSON_GetArraySize(par) : 0;
    for (int i = 0; i < n && s_cmt.qCount < DRAGON_CMT_QUEUE; i++)
    {
        cJSON *it = cJSON_GetArrayItem(par, i);
        cJSON *en = cJSON_IsObject(it) ? cJSON_GetObjectItem(it, "enable") : NULL;
        cJSON *fl = cJSON_IsObject(it) ? cJSON_GetObjectItem(it, "file") : NULL;
        if ((cJSON_IsNumber(en) && en->valueint != 1) || cJSON_IsFalse(en) || !cJSON_IsString(fl) || !fl->valuestring[0])
            continue;
        strncpy(s_cmt.queue[s_cmt.qCount++], fl->valuestring, MAX_IC_FILENAME_LEN - 1);
    }
    return (true);
}

bool DragonCMT_Enabled(void)
{
    return (s_cmt.enabled);
}

// Ask Core 0 for the queue entry qIdx (MSG_LOAD_FILE into the play buffer).
static void cmtLoad(void)
{
    if (s_cmt.qIdx >= s_cmt.qCount || s_cmt.loading)
        return;
    t_CoreMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.type            = MSG_LOAD_FILE;
    msg.context         = &s_cmt;
    msg.requestId       = s_cmt.qIdx;
    strncpy(msg.fileOp.filename, s_cmt.queue[s_cmt.qIdx], MAX_IC_FILENAME_LEN - 1);
    msg.fileOp.buffer   = cmtPlayBuf();
    msg.fileOp.size     = DRAGON_PS_CMT_SIZE;
    s_cmt.loaded  = 0;
    s_cmt.loading = 1;
    if (!queue_try_add(&s_drg.cpu->requestQueue, &msg))
        s_cmt.loading = 0;
}

static bool cmtResponse(const t_CoreMsg *rsp)
{
    if (rsp->context != (void *) &s_cmt)
        return (false);
    if (rsp->type == MSG_LOAD_COMPLETE && s_cmt.loading)
    {
        s_cmt.loading = 0;
        if (rsp->requestId != s_cmt.qIdx)
        {
            cmtLoad();                                // the web GUI picked another tape meanwhile.
            return (true);
        }
        if (rsp->response.success && rsp->response.size > 0)
        {
            s_cmt.size   = rsp->response.size > DRAGON_PS_CMT_SIZE ? DRAGON_PS_CMT_SIZE : rsp->response.size;
            cmtRewind();
            s_cmt.loaded = 1;
            s_cmt.loads++;
            s_cmt.evLoaded = 1;
            if (s_cmt.motor)
                s_cmt.halfEnd = DragonNow();
        }
        else
            s_cmt.evLoadFail = 1;
    }
    else if (rsp->type == MSG_WRITE_COMPLETE)
    {
        s_cmt.recWriting = 0;
        if (!rsp->response.success)
            s_cmt.recFails++;
    }
    return (true);
}

void DragonCMT_Init(t_M6809CPU *cpu)
{
    (void) cpu;
    if (!s_cmt.enabled)
        return;
    cmtRewind();
    if (s_cmt.qCount)
        cmtLoad();
    cpu->cmtActive = true;
    debugf("DragonCMT: virtual cassette - %u file(s) queued%s%s, motor-on pad %lu ms\r\n", s_cmt.qCount,
           s_cmt.recFile[0] ? ", recording to " : "", s_cmt.recFile, (unsigned long) s_cmt.padMs);
}

void DragonCMT_Reset(void)
{
    if (!s_cmt.enabled)
        return;
    if (s_cmt.motor)
        DragonCMT_Motor(false);
}

void DragonCMT_Poll(t_M6809CPU *cpu)
{
    if (!s_cmt.enabled)
        return;
    if (s_cmt.evLoaded)
    {
        s_cmt.evLoaded = 0;
        debugf("DragonCMT: tape %u/%u '%s' loaded, %lu bytes\r\n", s_cmt.qIdx + 1, s_cmt.qCount, s_cmt.queue[s_cmt.qIdx], (unsigned long) s_cmt.size);
    }
    if (s_cmt.evLoadFail)
    {
        s_cmt.evLoadFail = 0;
        debugf("DragonCMT: tape '%s' could not be read\r\n", s_cmt.queue[s_cmt.qIdx]);
        if (s_cmt.qIdx + 1 < s_cmt.qCount) { s_cmt.qIdx++; cmtLoad(); }
    }
    // End of a tape: once the motor stops, the next one in the queue. A tape whose rest is only leader /
    // trailer ($55) is at its end too (BASIC stops the motor after the EOF block, before its trailer).
    if (s_cmt.loaded && !s_cmt.p.atEnd && !s_cmt.motor && s_cmt.qIdx + 1 < s_cmt.qCount)
    {
        const uint8_t *b = cmtPlayBuf();
        uint32_t i = s_cmt.p.pos;
        while (i < s_cmt.size && b[i] == 0x55)
            i++;
        if (i >= s_cmt.size)
            s_cmt.p.atEnd = 1;
    }
    if (s_cmt.loaded && s_cmt.p.atEnd && !s_cmt.motor)
    {
        debugf("DragonCMT: end of tape '%s' (%lu bytes + %lu pad played)\r\n", s_cmt.queue[s_cmt.qIdx],
               (unsigned long) s_cmt.bytesPlayed, (unsigned long) s_cmt.padsPlayed);
        s_cmt.loaded = 0;
        if (s_cmt.qIdx + 1 < s_cmt.qCount)
        {
            s_cmt.qIdx++;
            cmtLoad();
        }
    }
    // A finished recording segment: rewrite the file (whole, from the PSRAM buffer).
    if (s_cmt.recPending && !s_cmt.recWriting && !s_cmt.motor)
    {
        t_CoreMsg msg;
        memset(&msg, 0, sizeof(msg));
        msg.type          = MSG_WRITE_FILE;
        msg.context       = &s_cmt;
        strncpy(msg.fileOp.filename, s_cmt.recFile, MAX_IC_FILENAME_LEN - 1);
        msg.fileOp.buffer = cmtRecBuf();
        msg.fileOp.size   = s_cmt.recLen;
        if (queue_try_add(&cpu->requestQueue, &msg))
        {
            s_cmt.recPending = 0;
            s_cmt.recWriting = 1;
            debugf("DragonCMT: recording %lu: %lu bytes -> '%s' (%lu bits decoded)\r\n", (unsigned long) s_cmt.recSegments,
                   (unsigned long) s_cmt.recLen, s_cmt.recFile, (unsigned long) s_cmt.recBits);
        }
    }
}

//-------------------------------------------------------------------------------------------------------
// Web GUI deck (the navbar cassette menu). The queue rides the INF payload as
// "<active>|<count>|<mode>|<file0>|...", the Sharp / BBC format; mode is always 0 (virtual - the deck
// of a physical-mode Dragon is its own cassette port, untouched while no tape is queued).
//-------------------------------------------------------------------------------------------------------
void DragonCMT_GetQueueString(char *buf, size_t len)
{
    if (buf == NULL || len == 0)
        return;
    buf[0] = '\0';
    if (!s_cmt.enabled)
        return;
    int n = snprintf(buf, len, "%u|%u|0", s_cmt.qCount ? s_cmt.qIdx : 0, s_cmt.qCount);
    for (uint8_t i = 0; i < s_cmt.qCount && n > 0 && (size_t) n < len; i++)
        n += snprintf(buf + n, len - (size_t) n, "|%s", s_cmt.queue[i]);
}

// Queue edits, "<op>:<arg>": A:<file> add, D:<idx> remove, S:<idx> put that tape in the deck (rewound),
// M:<n> deck mode (ignored - virtual only). Core 0, the 6809 HELD (the deck is Core 1's). A load the
// change makes is queued to Core 0 and lands through the poll as usual.
void DragonCMT_QueueChange(const char *param)
{
    if (!s_cmt.enabled || param == NULL || param[0] == '\0' || param[1] != ':')
        return;
    const char *arg = &param[2];
    int idx = atoi(arg);
    switch (param[0])
    {
        case 'A':
            if (!arg[0])
                return;
            if (s_cmt.qCount >= DRAGON_CMT_QUEUE)
            {
                debugf("DragonCMT: queue full (%u) - '%s' not added\r\n", DRAGON_CMT_QUEUE, arg);
                return;
            }
            strncpy(s_cmt.queue[s_cmt.qCount], arg, MAX_IC_FILENAME_LEN - 1);
            s_cmt.queue[s_cmt.qCount][MAX_IC_FILENAME_LEN - 1] = '\0';
            debugf("DragonCMT: tape %u added: '%s'\r\n", s_cmt.qCount + 1, arg);
            if (s_cmt.qCount++ == 0)
            {
                s_cmt.qIdx = 0;                       // the first tape goes straight into the deck.
                cmtLoad();
            }
            else if (!s_cmt.loaded && !s_cmt.loading && s_cmt.qIdx + 1 == s_cmt.qCount - 1)
            {
                s_cmt.qIdx++;                         // the deck had run off the end of the queue.
                cmtLoad();
            }
            return;
        case 'D':
        {
            if (idx < 0 || idx >= s_cmt.qCount)
                return;
            debugf("DragonCMT: tape %d removed: '%s'\r\n", idx + 1, s_cmt.queue[idx]);
            bool current = (idx == s_cmt.qIdx);
            for (int i = idx; i + 1 < s_cmt.qCount; i++)
                memcpy(s_cmt.queue[i], s_cmt.queue[i + 1], MAX_IC_FILENAME_LEN);
            s_cmt.qCount--;
            if (idx < s_cmt.qIdx)
                s_cmt.qIdx--;
            if (current)
            {
                s_cmt.loaded = 0;                     // the tape in the deck went: the next one takes its place.
                if (s_cmt.qIdx >= s_cmt.qCount)
                    s_cmt.qIdx = s_cmt.qCount ? (uint8_t) (s_cmt.qCount - 1) : 0;
                if (s_cmt.qCount)
                    cmtLoad();
            }
            return;
        }
        case 'S':
            if (idx < 0 || idx >= s_cmt.qCount)
                return;
            s_cmt.qIdx   = (uint8_t) idx;
            s_cmt.loaded = 0;
            debugf("DragonCMT: tape %d selected: '%s'\r\n", idx + 1, s_cmt.queue[idx]);
            cmtLoad();                                // in flight already: the response reloads (requestId).
            return;
        default:
            return;
    }
}

void DragonCMT_Status(void)
{
    if (!s_cmt.enabled)
    {
        debugf("DragonCMT: not configured\r\n");
        return;
    }
    debugf("DragonCMT: tape %u/%u %s, %s, motor %s, byte %lu/%lu, %lu motor-ons, record %s (%lu bytes, %lu segments)\r\n",
           s_cmt.qIdx + 1, s_cmt.qCount, s_cmt.qCount ? s_cmt.queue[s_cmt.qIdx] : "-",
           s_cmt.loading ? "loading" : s_cmt.loaded ? (s_cmt.p.atEnd ? "at end" : "loaded") : "none",
           s_cmt.motor ? "on" : "off", (unsigned long) s_cmt.p.pos, (unsigned long) s_cmt.size, (unsigned long) s_cmt.motorOns,
           s_cmt.recFile[0] ? s_cmt.recFile : "off", (unsigned long) s_cmt.recLen, (unsigned long) s_cmt.recSegments);
}
