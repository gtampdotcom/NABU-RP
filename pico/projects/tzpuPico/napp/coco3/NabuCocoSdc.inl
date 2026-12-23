// NabuCocoSdc.inl - a hard disk's image (.vhd) for NabuCoco3.c, and the CoCo SDC card that programs read it with. Included by NabuCocoDisk.inl.
// The image is read in blocks of 8K into a cache; what is written goes back a while later. It has an OS-9 disk, BASIC's floppies of 35 tracks
// after it (as HDB-DOS has them), or one of the two. The floppy controller's drives are parts of it: OS-9's start, or the floppies from one on.
// The SDC: 43h in the latch makes FF48-FF4B its command and three parameters. (As NitrOS-9's llcocosdc uses it; one image, in its slot 0.)
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.

#define HD_BLOCK        8192u                           // The SD card's most in a job.
#define HD_BLOCKS       192
#define HD_FLOPPY       630u                            // Sectors: 35 tracks of 18.
#define HD_OS9          (-1)
static bool            fdHd;                            // The disk is one of these.
static uint8_t        *hdPool;                          // HD_BLOCKS of HD_BLOCK.
static uint32_t        hdSecs;                          // The image's sectors of 256.
static uint32_t        hdOs9;                           // The OS-9 disk's; 0 none.
static int             hdFloppies, hdVol;               // How many; the one in drive 0, or HD_OS9.
static uint32_t       *hdTag, *hdUse, *hdNew, hdClock;  // A block's number + 1; when it was used; its written sectors. (After the blocks.)
#define HD_TABLES       (HD_BLOCKS * 3 * sizeof(uint32_t))
static uint8_t         hdAge;                           // Frames since the first that is not saved.
static uint8_t         hdName[11];

static bool hdIo(bool write, uint32_t at, uint8_t *p, uint32_t len);

static void hdPut(int i)                                // A block's written sectors, to the card (512 at a time).
{
    uint32_t end = hdSecs * 256u, from = (hdTag[i] - 1) * HD_BLOCK;
    for (int s = 0; s < 32;)
    {
        int n = 0;
        while (s + n < 32 && ((hdNew[i] >> (s + n)) & 3))
            n += 2;
        if (n > 0)
        {
            uint32_t at = (uint32_t)s * 256u, len = (uint32_t)n * 256u;
            if (from + at + len > end)
                len = end - from - at;
            if (!hdIo(true, from + at, hdPool + (uint32_t)i * HD_BLOCK + at, len))
                C3_LOG("CoCo 3 disk: sector %u not saved", (unsigned)((from + at) >> 8));
        }
        s += n + 2;
    }
    hdNew[i] = 0;
}

static uint8_t *hdSector(uint32_t lsn)                  // It stays till many others were read.
{
    uint32_t tag = lsn / 32 + 1;
    int      at = 0;
    if (lsn >= hdSecs)
        return NULL;
    for (int i = 0; i < HD_BLOCKS; i++)
    {
        if (hdTag[i] == tag)
        {
            hdUse[i] = ++hdClock;
            return hdPool + (uint32_t)i * HD_BLOCK + (lsn & 31) * 256u;
        }
        if (hdUse[i] < hdUse[at])
            at = i;
    }
    if (hdNew[at] != 0)
        hdPut(at);
    uint32_t from = (tag - 1) * HD_BLOCK, len = hdSecs * 256u - from;
    hdTag[at] = hdUse[at] = 0;
    if (!hdIo(false, from, hdPool + (uint32_t)at * HD_BLOCK, len < HD_BLOCK ? len : HD_BLOCK))
        return NULL;
    hdTag[at] = tag;
    hdUse[at] = ++hdClock;
    return hdPool + (uint32_t)at * HD_BLOCK + (lsn & 31) * 256u;
}

static void hdWrote(const uint8_t *at)                  // Something in that sector.
{
    uint32_t o = (uint32_t)(at - hdPool);
    hdNew[o / HD_BLOCK] |= 1u << ((o / 256u) & 31);
}

static bool hdFlush(bool all)                           // One block, or all. True: there are more.
{
    for (int i = 0, n = 0; i < HD_BLOCKS; i++)
        if (hdNew[i] != 0)
        {
            if (n++ != 0 && !all)
                return true;
            hdPut(i);
        }
    return false;
}

static inline uint32_t hdBase(int vol) { return vol == HD_OS9 ? 0 : hdOs9 + (uint32_t)vol * HD_FLOPPY; }

// The image, size bytes of it, its cache in pool. False: neither an OS-9 disk nor floppies.
static bool hdOpen(uint8_t *pool, uint32_t size)
{
    hdPool  = pool;
    hdSecs  = size / 256u;
    hdClock = 0;
    hdTag   = (uint32_t *)(void *)(pool + HD_BLOCKS * HD_BLOCK);
    hdUse   = hdTag + HD_BLOCKS;
    hdNew   = hdUse + HD_BLOCKS;
    memset(hdTag, 0, HD_TABLES);
    const uint8_t *s = hdSector(0);
    if (s == NULL)
        return false;
    uint32_t total = ((uint32_t)s[0] << 16) | (s[1] << 8) | s[2], bits = (uint32_t)((s[4] << 8) | s[5]) * 8u, each = (uint32_t)((s[6] << 8) | s[7]);
    hdOs9 = total > 0 && total <= hdSecs && each != 0 && bits * each >= total && bits * each < total + 4096 * each ? total : 0;
    hdFloppies = (int)((hdSecs - hdOs9) / HD_FLOPPY);
    if (hdFloppies > 256)
        hdFloppies = 256;
    if (hdOs9 == 0 && (hdFloppies == 0 || hdSecs % HD_FLOPPY != 0))
        return false;
    hdVol = hdOs9 != 0 ? HD_OS9 : 0;
    return true;
}

// ---------------------------------------------------------------------------
// The card's commands
// ---------------------------------------------------------------------------
#define SS_BUSY         0x01
#define SS_READY        0x02
#define SS_MISSING      0x90                            // Failed: not there.
#define SS_FAILED       0x80
static bool            sdcOn;                           // Command mode.
static uint8_t         sdcStat, sdcCmd, sdcReg[3], sdcFlash, sdcBuf[256];
static uint8_t        *sdcPtr;
static uint16_t        sdcLeft;
static uint32_t        sdcLsn;

static void sdcDone(uint8_t stat)
{
    sdcStat = stat;
    sdcLeft = 0;
}

static void sdcData(uint8_t *p)                         // 256 bytes, to be read or written.
{
    sdcPtr  = p;
    sdcLeft = 256;
    sdcStat = p != NULL ? SS_BUSY | SS_READY : SS_FAILED;
    if (p == NULL)
        sdcLeft = 0;
}

static void sdcCommand(uint8_t v)
{
    sdcCmd = v;
    sdcLsn = ((uint32_t)sdcReg[0] << 16) | (sdcReg[1] << 8) | sdcReg[2];
    bool there = !(v & 1);
    switch (v & 0xF0)
    {
        case 0x80: case 0xA0:                           // Read, write a sector.
            if (there)
                sdcData(hdSector(sdcLsn));
            else
                sdcDone(SS_FAILED);
            break;
        case 0x90:                                      // Read on and on, from a sector of 512.
            sdcLsn *= 2;
            if (there)
                sdcData(hdSector(sdcLsn));
            else
                sdcDone(SS_FAILED);
            break;
        case 0xC0:
            if (sdcReg[0] == 'Q' && there)              // The image's size.
            {
                sdcReg[0] = (uint8_t)(hdSecs >> 16);
                sdcReg[1] = (uint8_t)(hdSecs >> 8);
                sdcReg[2] = (uint8_t)hdSecs;
                sdcDone(0);
            }
            else if (sdcReg[0] == 'I' && there)         // Its file.
            {
                memset(sdcBuf, 0, sizeof(sdcBuf));
                memcpy(sdcBuf, hdName, 11);
                for (int i = 0; i < 4; i++)
                    sdcBuf[28 + i] = (uint8_t)((hdSecs * 256u) >> (i * 8));
                sdcData(sdcBuf);
            }
            else
                sdcDone(sdcReg[0] == 'g' ? 0 : SS_MISSING);
            break;
        case 0xE0:                                      // Other files of the card: there are none.
            sdcData(sdcBuf);
            break;
        default:                                        // D0h: stop.
            sdcDone(0);
    }
}

static void sdcMoved(void)
{
    if (--sdcLeft != 0)
        return;
    switch (sdcCmd & 0xF0)
    {
        case 0x90:
            sdcData(hdSector(++sdcLsn));
            break;
        case 0xA0:
            hdWrote(sdcPtr - 256);
            fdUnsaved = true;
            fdQuiet   = 0;
            sdcDone(0);
            break;
        case 0xE0:
            sdcDone(SS_MISSING);
            break;
        default:
            sdcDone(0);
    }
}

static uint8_t C3_HOT sdcRead(uint8_t a)
{
    if ((a & 3) == 0)
        return sdcStat;
    if ((a & 3) >= 2 && sdcLeft != 0 && (sdcCmd & 0x20) == 0)
    {
        uint8_t v = *sdcPtr++;
        sdcMoved();
        return v;
    }
    return sdcReg[(a & 3) - 1];
}

static void C3_HOT sdcWrite(uint8_t a, uint8_t v)
{
    if ((a & 3) == 0)
        sdcCommand(v);
    else if ((a & 3) >= 2 && sdcLeft != 0 && (sdcCmd & 0x20) != 0)
    {
        *sdcPtr++ = v;
        sdcMoved();
    }
    else
        sdcReg[(a & 3) - 1] = v;
}
