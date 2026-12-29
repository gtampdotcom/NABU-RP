// NabuXtFuji.inl - a FujiNet for the PC: its programs' INT F5h (as FUJINET.SYS has it) is the plugin's own network, napp_fuji.inl,
// and the lobby's disks go in A:, which the PC then starts from. Included by NabuXt.c, after NabuXtMem.inl.
//   INT F5h: AL the device, AH the command, DL 40h it reads, 80h it writes, 0 neither; CX the first two parameters, SI the
//   others; ES:BX DI bytes. Back: AL 'C' or 'E', DX the bytes read.
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#pragma GCC push_options
#pragma GCC optimize ("Os")
static bool f5On;                                       // A command is under way: the INT is come to again until it is done.

static void f5Done(int r)
{
    uint16_t n = 0;
    f5On = false;
    if (r == FN_OK && (DX & 0xC0) == 0x40)
    {
        n = (uint16_t)(fnAnsN < DI ? fnAnsN : DI);
        for (uint32_t i = 0; i < n; i++)
            cWr8(S_ES, (uint16_t)(BX + i), fnAns[i]);
    }
    cLeft -= 200 + n * 20;
    AL = r == FN_OK ? 'C' : 'E';
    DX = n;
}

static bool f5Hook(void)
{
    int r;
    if (f5On)
        r = fnPoll();
    else if (!lbReady())
        r = FN_NODEV;
    else
    {
        uint32_t n = (DX & 0xC0) == 0x80 ? DI : 0;
        uint8_t  dev = AL, cmd = AH, a1 = (uint8_t)CX, a2 = (uint8_t)(CX >> 8);
        if (n > FN_IN - 260)
            n = FN_IN - 260;
        for (uint32_t i = 0; i < n; i++)
            fnInBuf[i] = cRd8(S_ES, (uint16_t)(BX + i));
        memset(fnInBuf + n, 0, 260);
        if (dev == 0x70 && cmd == 0xE2)                 // Its third is the way it is opened.
            a2 = (uint8_t)(a2 << 4 | (SI & 15));
#ifdef NABU_HOST
        if (getenv("FNMB") != NULL)
            debugf("int f5: %02X, %02X (%c), %02X %02X, %u bytes, to read %u", dev, cmd, cmd >= 32 && cmd < 127 ? cmd : '.', a1, a2, (unsigned)n, (DX & 0xC0) == 0x40 ? DI : 0);
#endif
        r = fnStart(dev, cmd, a1, a2, n);
    }
    if (r != FN_PENDING)
    {
        f5Done(r);
        return true;
    }
    f5On   = true;                                      // About a line of the NABU's, and the interrupts, till it is asked again.
    cIp    = cIp0;
    cLeft -= (int32_t)(PC_LINE_CYCLES * pcRate >> 8);
    return true;
}

// The lobby's disk is read into A:'s own memory.
static uint8_t f5Kept[4];
static uint8_t *f5Disk(void)
{
    if (pcDiskMax == 0 && !emDiskRoom())
        return NULL;
    memcpy(f5Kept, pcDisk, 4);
    memcpy(pcDisk, "\x01NET", 4);
    return pcDisk;
}

static void f5Back(void)                                // None came, or it was not one: what was there is again.
{
    if (pcDiskMax == 0)
        return;
    if (memcmp(pcDisk, "\x01NET", 4) == 0)
        memcpy(pcDisk, f5Kept, 4);
    else if (!pcDiskLoad())
        pcDiskPath[0] = 0;
}

// Is this file in the disk's first folder?
static bool f5Has(const uint8_t *d, uint32_t n, const char *name)
{
    uint32_t at = 512u * (uint32_t)((d[14] | (d[15] << 8)) + d[16] * (d[22] | (d[23] << 8)));
    for (int i = d[17] | (d[18] << 8); i > 0 && at + 32 <= n && d[at] != 0; i--, at += 32)
        if (memcmp(d + at, name, 11) == 0 && !(d[at + 11] & 8))
            return true;
    return false;
}

static bool f5Boots(const uint8_t *d, uint32_t n)
{
    return f5Has(d, n, "IO      SYS") || f5Has(d, n, "IBMBIO  COM") || f5Has(d, n, "KERNEL  SYS") || d[17] == 0 || d[11] != 0 || d[12] != 2;
}

static const char *f5Check(const uint8_t *d, uint32_t n)
{
    if (n < 0x28000 || d[0] == 0 || n % 512 != 0)
        return "Not a PC's floppy disk";
    return !msArmed || f5Boots(d, n) ? NULL : "It needs DOS: start DOS first";
}

static void f5Start(void)                               // It is there. With a DOS of its own the PC starts from it; else DOS runs it.
{
    bool boots = f5Boots(pcDisk, lbSize);
    pcDiskPath[0] = 0;                                  // Not on the card: what is written to it is not kept.
    pcDiskSize    = lbSize;
    pcDiskGeometry();
    pcDiskChanged = true;
    f5On          = false;
    lbTake(true);
    if (!boots)
    {
        bdaSet16(0x1A, bda16(0x80));
        bdaSet16(0x1C, bda16(0x80));
        for (const char *s = f5Has(pcDisk, pcDiskSize, "AUTOEXECBAT") ? "A:\rAUTOEXEC\r" : "A:\rDIR\r"; *s; s++)
            kbBufPut((uint16_t)(*s == '\r' ? 0x1C0D : *s));
        return;
    }
    bdaSet16(0x72, 0x1234);
    cS[S_CS] = 0xFFFF;
    cIp      = 0;
    cF       = (uint16_t)(cF & ~(F_IF | F_TF));
    cHalted  = false;
}
#pragma GCC pop_options
