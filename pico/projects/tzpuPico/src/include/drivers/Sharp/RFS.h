/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            RFS.h
// Created:         Sep 2024
// Author(s):       Philip Smart
// Description:     Z80 CPU DRIVER - RFS Monitor
//                  This file contains setup and driver logic to implement the Rom Filing System on the
//                  picoZ80. RFS had its origins on the MZ-80A Rom Disk board and later cards.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2024 v1.0 - Initial write of the z80 struct.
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

#ifndef RFS_H
#define RFS_H

#ifdef __cplusplus
extern "C"
{
#endif

// Device constants.
#define MROM_ADDR                   0x00000                  // Base address of the 512K Monitor ROM.
#define USER_ROM_I_ADDR             0x80000                  // Base address of the first 512K User ROM.
#define USER_ROM_II_ADDR            0x100000                 // Base address of the second 512K User ROM.
#define USER_ROM_III_ADDR           0x180000                 // Base address of the third 512K User ROM.
#define MROM_BANK                   32                       // Bank of the 512K Monitor ROM.
#define USER_ROM_I_BANK             40                       // Bank of the first 512K User ROM.
#define USER_ROM_II_BANK            48                       // Bank of the second 512K User ROM.
#define USER_ROM_III_BANK           56                       // Bank of the third 512K User ROM.
#define RFS_MAX_ROM_TIMINGS         32                       // Max per-ROM (loadaddr) memory-timing regions from config.
#define MROM_1Z013A_40C_BANK_OFFSET 0x0000                   // Offset in the MROM Bank to the Original 1Z-013A Monitor ROM
#define MROM_1Z013A_80C_BANK_OFFSET 0x1000                   // Offset in the MROM Bank to the 80Char 1Z-013A Monitor ROM
#define MROM_CBIOS_BANK_OFFSET      0x2000                   // Offset in the MROM Bank to the CPM CBIOS ROM.
#define MROM_RFS_BANK_OFFSET        0x3000                   // Offset in the MROM Bank to the RFS extensions ROM.
#define MROM_SA1510_40C_BANK_OFFSET 0x4000                   // Offset in the MROM Bank to the Original SA1510 Monitor ROM
#define MROM_SA1510_80C_BANK_OFFSET 0x5000                   // Offset in the MROM Bank to the 80Char SA1510 Monitor ROM
#define MROM_IPL_BANK_OFFSET        0x6000                   // Offset in the MROM Bank to the MZ800 IPL ROM.
#define UROM_RFS_BANK_OFFSET        0x0000                   // Offset in the UROM Bank to the RFS BIOS.
#define UROM_CBIOS1_BANK_OFFSET     0x4000                   // Offset in the UROM Bank to the CPM CBIOS 1.
#define UROM_CBIOS2_BANK_OFFSET     0x4800                   // Offset in the UROM Bank to the CPM CBIOS 2.
#define UROM_CBIOS3_BANK_OFFSET     0x5000                   // Offset in the UROM Bank to the CPM CBIOS 3.
#define UROM_CBIOS4_BANK_OFFSET     0x5800                   // Offset in the UROM Bank to the CPM CBIOS 4.

// RFS Control Registers.
#define MEMSW                       0xE00C                   // 0000-->C000 Swap, an MZ-80A feature simulated in RFS.
#define MEMSWR                      0xE010                   // 0000<--C000 Swap, an MZ-80A feature simulated in RFS.
#define BNKCTRLRST                  0xEFF8                   // Bank control reset, returns all registers to power up default.
#define BNKCTRLDIS                  0xEFF9                   // Disable bank control registers by resetting the coded latch.
#define HWSPIDATA                   0xEFFB                   // Hardware SPI Data register (read/write).
#define HWSPISTART                  0xEFFC                   // Start an SPI transfer.
#define BNKSELMROM                  0xEFFD                   // Select RFS Bank1 (MROM)
#define BNKSELUSER                  0xEFFE                   // Select RFS Bank2 (User ROM)
#define BNKCTRL                     0xEFFF                   // Bank Control register (read/write).

// SFD700-style bank registers (used by the MZ-800 host instead of the ROMDISK coded latch above).
// These are I/O PORTS, not memory-mapped. Page registers: D7 = RAM enable, D6:0 = 4K flash page index.
//   REG_EXXX selects the 4K page shown in the 0xE300:0xEFFF window (UROM / RFS bank).
//   REG_FXXX selects the 4K page shown in the 0xF000:0xFFFF window (MROM / MZ-800 IOCS).
//   SFD700_MODE (read) returns the configuration-jumper target machine.
#define SFD700_REG_EXXX             0x60                     // Port: E300:EFFF page register (UROM/RFS bank).
#define SFD700_REG_FXXX             0x61                     // Port: F000:FFFF page register (MROM/IOCS).
#define SFD700_REG_0XXX             0x62                     // Port: 0000:0FFF page register (lower MROM/monitor). MZ-800 only; the SFD700 hardwires this window.
#define SFD700_MODE                 0x63                     // Port (read): target-machine jumper.
#define SFD700_REG_ROMSEL           0x64                     // Port (write): picoZ80 512K-section select. D7:4 = MROM
                                                             // section (0XXX MROM base), D3:0 = UROM section (FXXX
                                                             // base). Lets DIRROM/LOADROM reach UROM II/III (banks
                                                             // 48/56) beyond REG_FXXX's 7-bit 512K reach.
#define SFD700_REG_SPI              0x65                     // Port: SD-card SPI. OUT loads the byte + clocks an 8-bit
                                                             // transfer (transfer-on-write); IN reads the received byte.
                                                             // MZ-800 replacement for the memory-mapped HWSPIDATA/START
                                                             // (0xEFFB/C), which sit in the EXXX window RFS overwrites.
#define SFD700_REG_MEMSW            0x66                     // Port (write): MZ-800 CP/M memory switch. D0=1 relocates
                                                             // the 0XXX/MROM window (the CBIOS pages, selected via
                                                             // REG_0XXX) up to 0xC000 and pages the DRAM that was at
                                                             // 0xC000 down into 0x0000 - giving CP/M a clean page zero /
                                                             // TPA at 0x0000 with the CBIOS executing at 0xC000. D0=0
                                                             // reverts. I/O-port equivalent of the MZ-80A memory-mapped
                                                             // MEMSW (0xE00C), which the SFD700 build cannot register
                                                             // (the MZ-800 host legitimately touches 0xE00C).
#define SFD700_PAGE_RAM             0x80                     // D7 of a page register: 1 = RAM, 0 = FlashROM.
#define SFD700_PAGE_MASK            0x7F                     // D6:0 = 4K page index.
#define SFD700_ROMSEL_UROM_MASK     0x0F                     // Low nibble of REG_ROMSEL = UROM 512K section (x8 banks).
#define SFD700_ROMSEL_MROM_SHIFT    4                        // High nibble of REG_ROMSEL = MROM 512K section (x8 banks).
#define SFD700_ROM_SECTION_BANKS    8                        // 512K = 8 x 64K PSRAM banks per ROM section.
#define SFD700_DEF_EXXX_PAGE        0x00                     // Reset default: UROM window -> RFS bank 0 (page 0).
#define SFD700_DEF_FXXX_PAGE        0x01                     // Reset default: MROM window -> bank 0 IOCS page (page 1, 0xF400).
#define SFD700_DEF_0XXX_PAGE        0x00                     // Reset default: 0000:0FFF window -> MROM page 0 (1Z-013B lower monitor).
#define SFD700_BANK0_MAX_PAGE       0x01                     // EXXX <= this = the 8K bank-0 region (pages 0,1): FXXX locked to page 1.

// 40/80 Video Module control registers.
//
#define DSPCTL                      0xDFFF                   // Display 40/80 select register (bit 7)

//
// RFS v2 Control Register constants.
//
#define BBCLK                       1                        // BitBang SPI Clock.
#define SDCS                        2                        // SD Card Chip Select, active low.
#define BBMOSI                      4                        // BitBang MOSI (Master Out Serial In).
#define CDLTCH1                     8                        // Coded latch up count bit 1
#define CDLTCH2                     16                       // Coded latch up count bit 2
#define CDLTCH3                     32                       // Coded latch up count bit 3
#define BK2A19                      64                       // User ROM Device Select Bit 0 (or Address bit 19).
#define BK2A20                      128                      // User ROM Device Select Bit 1 (or Address bit 20).
                                                             // BK2A20 : BK2A19
                                                             //    0        0   = Flash RAM 0 (default).
                                                             //    0        1   = Flash RAM 1.
                                                             //    1        0   = Flasm RAM 2 or Static RAM 0.
                                                             //    1        1   = Reserved.`

#define BNKCTRLDEF                  BBMOSI + SDCS + BBCLK    // Default on startup for the Bank Control register.

// picoZ80 hardware microsecond timer — I/O port accessible from Z80.
// Write: two bytes (low then high) = delay in microseconds, starts on high-byte write.
// Read:  returns 0 while counting, 1 when expired.
// Provides CPU-speed-independent delays for CMT tape timing etc.
// picoZ80 hardware one-shot timers — two I/O ports for CMT tape timing.
// Write (OUT (C),A): sets delay in µs. addr[15:8]=B (high byte), data=A (low byte).
// Read (IN A,(port)): first read starts countdown & returns 0.
//                     subsequent reads return 0 while counting, 1 when expired (auto-resets).
#define RFS_TIMER0_PORT             0x51     // DLY3 timer (~324µs for CMT bit sampling)
#define RFS_TIMER1_PORT             0x52     // DLY2/L0760 timer (~101µs for CMT write timing)
#define RFS_TIMER2_PORT             0x53     // DLY1/L0759 timer (~107µs for CMT timing)

// RFS Board ROM rom load and size definitions.
#define ROM_MROM_LOAD_ADDR          0x000000
#define ROM_USER_I_LOAD_ADDR        0x080000
#define ROM_USER_II_LOAD_ADDR       0x100000
#define ROM_USER_III_LOAD_ADDR      0x180000
#define ROM_MZ_1E05_ADDR            ((Z80_VIRTUAL_ROM_SIZE - 0x10000) + 0xF000)
#define ROM_MROM_SIZE               0x80000
#define ROM_USER_I_SIZE             0x80000
#define ROM_USER_II_SIZE            0x80000
#define ROM_USER_III_SIZE           0x80000
#define ROM_MZ_1E05_SIZE            0x1000

// SD Drive constants.
#define SD_DIR                      "/apps/FusionX/host/MZ-80A/RFS/"
#define SD_CARD_FILENAME            "roms/SHARP_MZ80A_RFS_CPM_IMAGE_1.img"  // SD Card Binary Image.

// MMC/SD command (SPI mode)
#define CMD0                        0x40 + 0                 // GO_IDLE_STATE
#define CMD1                        0x40 + 1                 // SEND_OP_COND
#define ACMD41                      0x40 + 41                // SEND_OP_COND (SDC)
#define CMD8                        0x40 + 8                 // SEND_IF_COND
#define CMD9                        0x40 + 9                 // SEND_CSD
#define CMD10                       0x40 + 10                // SEND_CID
#define CMD12                       0x40 + 12                // STOP_TRANSMISSION
#define CMD13                       0x40 + 13                // SEND_STATUS
#define ACMD13                      0x40 + 13                // SD_STATUS (SDC)
#define CMD16                       0x40 + 16                // SET_BLOCKLEN
#define CMD17                       0x40 + 17                // READ_SINGLE_BLOCK
#define CMD18                       0x40 + 18                // READ_MULTIPLE_BLOCK
#define CMD23                       0x40 + 23                // SET_BLOCK_COUNT
#define ACMD23                      0x40 + 23                // SET_WR_BLK_ERASE_COUNT (SDC)
#define CMD24                       0x40 + 24                // WRITE_BLOCK
#define CMD25                       0x40 + 25                // WRITE_MULTIPLE_BLOCK
#define CMD32                       0x40 + 32                // ERASE_ER_BLK_START
#define CMD33                       0x40 + 33                // ERASE_ER_BLK_END
#define CMD38                       0x40 + 38                // ERASE
#define CMD55                       0x40 + 55                // APP_CMD
#define CMD58                       0x40 + 58                // READ_OCR
#define SD_SECSIZE                  512                      // Default size of an SD Sector
#define SD_RETRIES                  0x0100                   // Number of retries before giving up.

// Card type flags (CardType)
#define CT_MMC                      0x01                     // MMC ver 3
#define CT_SD1                      0x02                     // SD ver 1
#define CT_SD2                      0x04                     // SD ver 2
#define CT_SDC                      CT_SD1 | CT_SD2          // SD
#define CT_BLOCK                    0x08                     // Block addressing

    // SD Card control variables.
    typedef struct
    {
        uint8_t  trainingCnt;                                // Count of training bits to indicate card being initialised.
        uint8_t  initialised;                                // Flag to indicate the SD card has been initialised.
        uint32_t lbaAddr;                                    // Active address to read or write.
        uint8_t  writeFlag;                                  // Flag to indicate an SD Write is taking place, assembling data prior to file write.
        uint8_t  cmdBuf[6 + SD_SECSIZE];                     // SD Command Input Buffer.
        uint16_t rcvCntr;                                    // SD Received byte counter.
        uint8_t const *respBuf;                              // SD Response buffer.
        uint16_t respCntr;                                   // SD Response buffer counter.
        uint16_t respLen;                                    // SD size of data in response buffer.
        struct file *fhandle;                                // Filehandle for the SD card image.
        uint8_t  regDataIn;                                  // SD Card data in (from virtual card) register.
        uint8_t  regDataOut;                                 // SD Card data out (to virtual card) register.
        uint8_t  dataOutFlag;                                // Flag to indicate data written to the SPI.
        uint8_t  warmedUp;                                   // MZ-800: background warm-up read of the SD image done.
        uint32_t warmupNextMs;                               // MZ-800: next allowed warm-up retry (ms since boot).
    } t_SDCtrl;

    // RFS Board registers.
    typedef struct
    {
        uint8_t  regBank1;                                   // Bank 1, MROM, bank select register.
        uint8_t  regBank2;                                   // Bank 2, UROM, bank select register.
        uint8_t  regCtrl;                                    // Control register.
        uint8_t  upCntr;                                     // Register enable up counter.
        uint32_t mromAddr;                                   // Actual address in MROM of active bank.
        uint32_t uromAddr;                                   // Actual address in UROM of active bank.
        uint8_t  memSwitch;                                  // MZ-80A can relocate the lower 4K ROM by swapping RAM at 0xC000.
        bool     loadPending;                                // A queued read is pending receipt when true.
        t_SDCtrl sd;                                         // SD Control.
        struct {
            uint16_t delayUs;                                // Configured delay in microseconds.
            uint64_t targetTime;                             // Absolute target time (time_us_64).
            bool     running;                                // True while countdown is active.
        } timer[3];                                          // timer[0]=port 0x51, timer[1]=port 0x52, timer[2]=port 0x53.

        // SFD700-style banking (MZ-800 host). When isSFD700 is set, RFS uses I/O ports 0x60/0x61/0x63
        // (paged windows 0xE300:EFFF and 0xF000:FFFF) instead of the ROMDISK coded-latch registers.
        bool     isSFD700;                                   // True when the host is MZ-800 (SFD700 register set).
        uint8_t  regExxx;                                    // REG_EXXX page register (D7=RAM, D6:0=4K page, UROM window).
        uint8_t  regFxxx;                                    // REG_FXXX page register (D7=RAM, D6:0=4K page, MROM/IOCS window).
        uint8_t  regZxxx;                                    // REG_0XXX page register (0000:0FFF window, MZ-800 lower-MROM paging).
        uint8_t  regRomSel;                                  // REG_ROMSEL: D7:4 MROM section, D3:0 UROM section (x8 banks).
        uint8_t  modeJumper;                                 // SFD700_MODE byte returned on a 0x63 read.
        // Per-ROM memory timing captured from the interface ROM "loadaddr" config. Each entry gives the wait-state /
        // T-cycle-sync (JSON "tcycwait"/"tcycsync") for one region, keyed by its absolute banked-RAM address
        // (bank*64K + addr) so it resolves at 512-byte block granularity even as the MROM/UROM windows page across the
        // 512K banks. A user can narrow a region (e.g. just 0x0000:0x0FFF) to make that slice slower/faster; later
        // entries override earlier overlapping ones. Regions with no entry use the default: 1 wait state, T-cycle synced.
        struct
        {
            uint16_t bank;      // Base RAM bank of the region.
            uint32_t addr;      // Byte offset within that bank where the region starts.
            uint32_t size;      // Region length in bytes (may span multiple 64K banks, e.g. a 512K ROM).
            uint8_t  wait;      // Wait-state count for this region.
            bool     sync;      // T-cycle host-clock sync for this region.
        } romTiming[RFS_MAX_ROM_TIMINGS];
        uint8_t  romTimingCount;                             // Number of populated romTiming[] entries.
    } t_RFSCtrl;

    // Public prototypes.
    uint8_t RFS_Init(t_Z80CPU *cpu, t_drvIFConfig *config);
    uint8_t RFS_Reset(t_Z80CPU *cpu);
    uint8_t RFS_PollCB(t_Z80CPU *cpu);
    uint8_t RFS_TaskProcessor(t_Z80CPU *cpu, enum Z80CPU_TASK_NAME task, char *param);

    // Private prototypes.
    int RFS_ProcessQueueResponses(t_Z80CPU *cpu);
    uint8_t RFS_IO_BNKCTRLRST(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_BNKCTRLDIS(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_HWSPIDATA(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_HWSPISTART(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_BNKSELMROM(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_BNKSELUSER(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_BNKCTRL(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    // SFD700 (MZ-800) bank-register port handlers.
    uint8_t RFS_IO_SFD700EXXX(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_SFD700FXXX(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_SFD700ZXXX(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_SFD700MODE(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_SFD700ROMSEL(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_SFD700SPI(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_SFD700MEMSW(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    void    RFS_mapSFD700Windows(t_Z80CPU *cpu);
    uint8_t RFS_IO_MEMSW(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_MEMSWR(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_Timer0(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_Timer1(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    uint8_t RFS_IO_Timer2(t_Z80CPU *cpu, bool read, uint16_t addr, uint8_t data);
    void rfsSDCard(t_Z80CPU *cpu);


#ifdef __cplusplus
}
#endif
#endif  // RFS_H
