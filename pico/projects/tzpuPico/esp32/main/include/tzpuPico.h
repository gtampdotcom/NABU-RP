/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            tzpuPico.h
// Created:         Sep 2024
// Version:         v1.0
// Author(s):       Philip Smart
// Description:     This source file contains application wide constants for the tzpuPico firmware.
// Credits:
// Copyright:       (c) 2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Sep 2024 - Initial write based on logic from the tzpu project.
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

//////////////////////////////////////////////////////////////////////////
// Important:
//
// All configuration is performed via the 'idf.py menuconfig' command.
// The file 'sdkconfig' contains the configured parameter defines.
//////////////////////////////////////////////////////////////////////////

#ifndef TZPUPICO_H_
#define TZPUPICO_H_

#ifdef __cplusplus
extern "C"
{
#endif

#include "esp_system.h"
#include "esp_efuse.h"

// Constants.
#define TZPUPICO_NAME            "tzpuPico"
#define TZPUPICO_VERSION_FILE    "tzpuPico_version.txt"
#define TZPUPICO_MODULES         "tzpuPico esp32 NVS WiFi FilePack WebFS"
#define TZPUPICO_CONFIG_FILE     "config.json"

// Emulated device names.
#define TARGET_DEVICE_NAME_UNDEF "UNDEFINED"
#define TARGET_DEVICE_NAME_Z80   "Z80"
#define TARGET_DEVICE_NAME_6502  "6502"
#define TARGET_DEVICE_NAME_6512  "6512"
#define TARGET_DEVICE_NAME_6809  "6809"
#define TARGET_DEVICE_NAME_6309  "6309"

// Display device names.
#define TARGET_DEVICE_DISP_NAME_UNDEF "Undef"
#define TARGET_DEVICE_DISP_NAME_Z80   "pZ80"
#define TARGET_DEVICE_DISP_NAME_6502  "p6502"
#define TARGET_DEVICE_DISP_NAME_6512  "p6512"
#define TARGET_DEVICE_DISP_NAME_6809  "p6809"
#define TARGET_DEVICE_DISP_NAME_6309  "p6309"

// Emulated device types.
#define TARGET_DEVICE_UNDEF     0x00
#define TARGET_DEVICE_Z80       0x10
#define TARGET_DEVICE_6502      0x20
#define TARGET_DEVICE_6512      0x21
#define TARGET_DEVICE_6809      0x30   // pico6809: MC6809 / MC6809E host.
#define TARGET_DEVICE_6309      0x31   // pico6809: HD6309 / HD63C09E host.

// Tag for ESP main application logging.
#define MAINTAG "tzpuPico"

    // Structure for configuration information stored in NVS. This is seperate storage to other modules, ie. WiFi which have their own storage in NVS saved under
    // the class name.
    typedef struct
    {
        struct
        {
            uint16_t bootMode;       // Flag to indicate the mode tzpuPico should boot into.
                                     // 0 = No boot mode configured, 1 = WiFi (configured), 2 = WiFi (default).
            uint16_t deviceMode;     // Device being emulated by the RP2350B.
            char     ncmIp[16];      // NCM gateway IP, e.g. "192.168.7.1" (default from Kconfig).
            char     ncmNetmask[16]; // NCM netmask, e.g. "255.255.255.0" (default from Kconfig).
            char     usbProduct[32]; // USB product string, e.g. "picoZ80-3C4E" (default: auto from MAC).
        } params;
    } t_tzpuPicoConfig;

    // Structure to hold name to value mappings.
    typedef struct
    {
        const char *constant;  // String to compare against
        uint8_t value;         // Value to return on match
    } t_StringValuePair;

    // Revision control, stored in EFUSE block.
    typedef struct
    {
        uint16_t hardwareRevision;  // Hardware revision, stored as x/1000 - gives range 0.000 - 64.999
        uint16_t serialNo;          // Serial Number of the device.
        uint8_t buildDate[3];       // Build date of the hardware.
        bool disableRestrictions;   // Flag to indicate all firmware restrictions should be disabled.
        bool enableBluetooth;       // Flag to indicate Bluetooth functionality should be enabled.
    } t_EFUSE;

#ifdef __cplusplus
}
#endif

// Global NVS-persisted configuration — defined in tzpuPico.cpp.
extern t_tzpuPicoConfig tzpuPicoConfig;

#endif  // TZPUPICO_H_
