/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            FDImage.h
// Created:         Oct 2026
// Author(s):       Philip Smart
// Description:     Floppy disc image media for the WD177x / WD279x chip model (pico6809): up to four
//                  drives of .vdk / JVC (.dsk) images held whole in PSRAM, behind the chip's media
//                  callbacks. Shared by the Dragon persona's DragonDOS interface and the WD2797
//                  catalogue device an experimenter board places itself. See FDImage.c.
// Credits:
// Copyright:       (c) 2019-2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Oct 2026 v1.0 - Initial write: the image layer of DragonDOS.c, made reusable.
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
#ifndef FDIMAGE_H
#define FDIMAGE_H

#include <stdint.h>
#include <stdbool.h>
#include "intercore.h"
#include "drivers/WD177x.h"

#define FDIMG_DRIVES       4
#define FDIMG_SLOT_SIZE    0x0C0000u                  // PSRAM per drive: 80 cyl x 2 heads x 18 x 256 + header.
#define FDIMG_MAX_CYLS     80
#define FDIMG_MAX_SECTORS  (FDIMG_MAX_CYLS * 2 * 18)
#define FDIMG_WB_INFLIGHT  16                         // write-backs queued to Core 0 at once.
#define FDIMG_NO_SLOT      0xFFFFFFFFu

#define FDIMG_FMT_NONE     0
#define FDIMG_FMT_VDK      1
#define FDIMG_FMT_JVC      2

typedef struct
{
    char     file[MAX_IC_FILENAME_LEN];
    uint8_t  readOnly;
    // Mounted image (written by the Core 0 mount while 'mounting' or with Core 1 held, then Core 1's).
    uint8_t  fmt;                                     // FDIMG_FMT_*.
    uint8_t  cyls, heads, spt, sizeCode, first;
    uint8_t  wp;
    uint16_t hdr;                                     // header bytes before cylinder 0.
    uint32_t bytes;                                   // header + data now.
    uint8_t  dirty[FDIMG_MAX_SECTORS / 8];
    uint16_t dirtyCount;
    uint8_t  hdrDirty;
    uint16_t scan;                                    // write-back scan cursor.
    uint32_t reads, writes, formats, wbSent, wbDone, wbFail;
} t_FDImgDrive;

typedef struct t_FDImage
{
    const char   *tag;                                // log prefix ("DragonDOS", a device id).
    void         *cpu;                                // t_M6809CPU * (PSRAM pool, inter-core queues).
    uint8_t       drives;                             // drives with a PSRAM slot.
    uint32_t      slot[FDIMG_DRIVES];                 // RAM[] offset of each drive's image.
    t_FDImgDrive  drv[FDIMG_DRIVES];
    volatile uint8_t mounting;                        // Core 0 mount job in progress.
    volatile uint8_t mounted;                         // job finished (reported once by the poll).
    uint8_t       inflight;
    uint32_t      jobsQueued, lastCmdCount;
    // The chip the images are behind: told when a disc is changed so a command on that drive is
    // abandoned and the head re-homed.
    t_WD177x     *wd;
} t_FDImage;

// Configuration (Core 1 init). slotOfs: RAM[] offset per drive, FDIMG_NO_SLOT = no such drive.
void    FDImage_Setup(t_FDImage *fi, void *cpu, const char *tag, uint8_t drives, const uint32_t *slotOfs, t_WD177x *wd);
void    FDImage_SetFile(t_FDImage *fi, int drive, const char *file, bool readOnly);
void    FDImage_Media(t_FDImage *fi, t_WD177xMedia *media);   // ready / writeProtected / track / sector / dirty / format.
bool    FDImage_StartMount(t_FDImage *fi);            // queue the boot mount on Core 0 (the CPU start waits for it).
void    FDImage_Publish(t_FDImage *fi);               // the web GUI Floppy menu: drive count, single-sided slots, names.
bool    FDImage_Mounting(const t_FDImage *fi);
int     FDImage_Images(const t_FDImage *fi);          // drives with a file configured.

// Core 1 driver poll.
bool    FDImage_Response(t_FDImage *fi, const t_CoreMsg *rsp);   // true = the response was ours (consumed).
void    FDImage_Poll(t_FDImage *fi);                  // write back dirty sectors while the chip is idle; report.
void    FDImage_Status(const t_FDImage *fi);

// Core 0, Core 1 held: flush the drive's dirty sectors, then mount 'file' ("" = eject).
void    FDImage_ChangeDisk(t_FDImage *fi, int drive, const char *file);
t_FDImage *FDImage_Active(void);                       // the published instance (web GUI disc changes), or NULL.

#endif // FDIMAGE_H
