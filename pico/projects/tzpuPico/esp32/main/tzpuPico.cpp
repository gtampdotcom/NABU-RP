/////////////////////////////////////////////////////////////////////////////////////////////////////////
//
// Name:            tzpuPico.cpp
// Created:         Sep 2024
// Version:         v1.0
// Author(s):       Philip Smart
// Description:     This source file contains the application logic to interface the RP2350 MPU with
//                  Bluetooth, WiFi, SD card services and custom interfaces.
//
//                  Please see the individual classes (singleton obiects) for a specific host logic.
//
//                  The application is configured via the Kconfig system. Use 'idf.py menuconfig' to
//                  configure.
// Credits:
// Copyright:       (c) 2026 Philip Smart <philip.smart@net2net.org>
//
// History:         Sep 2024 - Initial write based on logic from the tzpuPico project.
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <ctype.h>
#include <sys/stat.h>
#include <fstream>
#include <sstream>
#include <iostream>
#include <vector>
#include <iterator>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_app_format.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_efuse.h"
#include "hal/gpio_hal.h"
#include "esp_efuse_table.h"
#include "esp_efuse_custom_table.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"
#include "sdkconfig.h"
#include "esp_vfs_fat.h"
#include "esp_vfs.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"
#include "IO.h"
#include "NVS.h"
#include "WiFi.h"
#include "SDCard.h"
#include "cJSON.h"
#include "CommandProcessor.h"
#if defined(CONFIG_IF_USB_NCM_ENABLED)
#include "tinyusb.h"
#include "tinyusb_net.h"
#include "tusb_cdc_acm.h"
#include "tusb_console.h"
#include "esp_netif.h"
#include "esp_mac.h"
#include "lwip/esp_netif_net_stack.h"
// Private esp_tinyusb API — override string descriptors at runtime.
extern "C" void tinyusb_set_str_descriptor(const char *str, int str_idx);
#endif

// Defined in CommandProcessor.cpp — ESP32→RP2350 reverse command dispatch.
extern void CP_queueCmd(const char *cmd);                     // async: fire and forget
extern bool CP_sendCmd(const char *cmd, uint32_t timeoutMs);  // sync: wait for delivery
extern bool CP_initialSpiDone(void);                          // true once INF is processed
#include "tzpuPico.h"

//////////////////////////////////////////////////////////////////////////
// Important:
//
// All configuration is performed via the 'idf.py menuconfig' command.
// The file 'sdkconfig' contains the configured parameter defines.
//////////////////////////////////////////////////////////////////////////

// Configuration.
t_tzpuPicoConfig tzpuPicoConfig;

// Overloads for the EFUSE Custom MAC definitions. Limited Efuse space and Custom MAC not needed in eFuse in this design
// so we overload with custom flags.
// 0-7 Reserved
// 8-15 defined as Base configuration and enhanced set 1.
static const esp_efuse_desc_t ENABLE_BT[] = {
    {EFUSE_BLK3, 8, 1},
};
const esp_efuse_desc_t *ESP_EFUSE_ENABLE_BT[] = {&ENABLE_BT[0], NULL};

// Map of name to internal device value. This map is used for setting the personality of the ESP32 co-processor
// according to the emulated device.
static const t_StringValuePair deviceTypeMap[] = {
    {TARGET_DEVICE_NAME_Z80, TARGET_DEVICE_Z80},
    {TARGET_DEVICE_NAME_6502, TARGET_DEVICE_6502},
    {TARGET_DEVICE_NAME_6512, TARGET_DEVICE_6512},
    {TARGET_DEVICE_NAME_6809, TARGET_DEVICE_6809},
    {TARGET_DEVICE_NAME_6309, TARGET_DEVICE_6309},
};
static const size_t deviceTypeMapSize = sizeof(deviceTypeMap) / sizeof(deviceTypeMap[0]);

// Method to check the efuse coding scheme is disabled. For this project it should be disabled.
bool checkEFUSE(void)
{
    // Locals.
    bool result = false;
    size_t secureVersion = 0;

    // Check the efuse coding scheme, should be NONE and the security version should be 0 for this project.
    esp_efuse_coding_scheme_t coding_scheme = esp_efuse_get_coding_scheme(EFUSE_BLK3);
    if (coding_scheme == EFUSE_CODING_SCHEME_NONE)
    {
        ESP_ERROR_CHECK(esp_efuse_read_field_cnt(ESP_EFUSE_SECURE_VERSION, &secureVersion));
        if (secureVersion == 0)
        {
            result = true;
        }
    }

    // True = efuse present and correct, false = not recognised.
    return (result);
}

// Method to read out the stored configuration from EFUSE into the configuration structure
// for later appraisal.
bool readEFUSE(t_EFUSE &tzpuPicoEfuses)
{
    // Locals.
    bool result = true;

    // Manually read each fuse value into the given structure, any failures treat as a complete failure.
    result = esp_efuse_read_field_blob(ESP_EFUSE_HARDWARE_REVISION, &tzpuPicoEfuses.hardwareRevision, 16) == ESP_OK ? result : false;
    tzpuPicoEfuses.hardwareRevision = __builtin_bswap16(tzpuPicoEfuses.hardwareRevision);
    result = esp_efuse_read_field_blob(ESP_EFUSE_SERIAL_NO, &tzpuPicoEfuses.serialNo, 16) == ESP_OK ? result : false;
    tzpuPicoEfuses.serialNo = __builtin_bswap16(tzpuPicoEfuses.serialNo);
    result = esp_efuse_read_field_blob(ESP_EFUSE_BUILD_DATE, &tzpuPicoEfuses.buildDate, 24) == ESP_OK ? result : false;
    result = esp_efuse_read_field_blob(ESP_EFUSE_DISABLE_RESTRICTIONS, &tzpuPicoEfuses.disableRestrictions, 1) == ESP_OK ? result : false;
    result = esp_efuse_read_field_blob(ESP_EFUSE_ENABLE_BT, &tzpuPicoEfuses.enableBluetooth, 1) == ESP_OK ? result : false;

    // Return true = successful read, false = failed to read efuse or values.
    return (result);
}

// Method to write the configuration to one-time programmable FlashRAM EFuses. This setting persists for the life of the tzpuPico
// and so minimal information is stored which cant be wiped, everything else uses reprogrammable FlashRAM via NVS.
bool writeEFUSE(t_EFUSE &tzpuPicoEfuses)
{
    // Locals.
    bool result = true;
#ifdef CONFIG_EFUSE_VIRTUAL

    // Write out the configuration structure member at a time.
    result = esp_efuse_write_field_blob(ESP_EFUSE_HARDWARE_REVISION, &tzpuPicoEfuses.hardwareRevision, 16) == ESP_OK ? result : false;
    result = esp_efuse_write_field_blob(ESP_EFUSE_SERIAL_NO, &tzpuPicoEfuses.serialNo, 16) == ESP_OK ? result : false;
    result = esp_efuse_write_field_blob(ESP_EFUSE_BUILD_DATE, &tzpuPicoEfuses.buildDate, 24) == ESP_OK ? result : false;
    result = esp_efuse_write_field_blob(ESP_EFUSE_DISABLE_RESTRICTIONS, &tzpuPicoEfuses.disableRestrictions, 1) == ESP_OK ? result : false;
    result = esp_efuse_write_field_blob(ESP_EFUSE_ENABLE_BT, &tzpuPicoEfuses.enableBluetooth, 1) == ESP_OK ? result : false;

#endif  // CONFIG_EFUSE_VIRTUAL
    // Return true for success, false for 1 or more failures.
    return (result);
}

// Method to return the application version number.
float version(void)
{
    esp_app_desc_t runningAppInfo;
    const esp_partition_t *runningApp;
    double runningVersion = 0.00;

    // Get details of the running application, specifically the version number.
    runningApp = esp_ota_get_running_partition();
    if (runningApp == NULL)
    {
        ESP_LOGE(MAINTAG, "Cannot obtain running application information.");
    }
    else
    {
        // Get information on the running application image.
        if (esp_ota_get_partition_description(runningApp, &runningAppInfo) == ESP_OK)
        {
            runningVersion = atof(runningAppInfo.version);
        }
        else
        {
            ESP_LOGE(MAINTAG, "Cannot obtain running application partition information.");
        }
    }

    return (runningVersion);
}

// Method to startup the WiFi interface.
// Starting the WiFi method requires no Bluetooth or running host interface threads. It is started after a fresh boot. This is necessary due to the ESP IDF
// and hardware antenna constraints.
//
// Split into two phases to allow the CommandProcessor (SPI slave) to start as early as
// possible, so RP2350 commands are serviced before WiFi version-list SD reads complete:
//
//   initWiFi()         — allocates an empty version list and creates the WiFi object.
//                        Fast (~50 ms: NVS read + JSON parse + temp-dir stat).
//                        Call this BEFORE CommandProcessor::start().
//
//   buildVersionList() — reads version files from SD card and populates the version list
//                        in-place.  WiFi already holds the pointer so it sees the update
//                        automatically; no setter call needed.
//                        Call this AFTER CommandProcessor::start() — SPI is live by then.
//
#if defined(CONFIG_IF_WIFI_ENABLED) || defined(CONFIG_IF_USB_NCM_ENABLED)

WiFi *initWiFi(NVS &nvs, SDCard &sdcard, cJSON *esp32Config, bool defaultMode, uint16_t device, WiFi::t_versionList **versionListOut)
{
    // Allocate an empty version list.  WiFi stores this pointer directly; when
    // buildVersionList() populates it in-place, WiFi sees the updated data automatically.
    WiFi::t_versionList *versionList = new WiFi::t_versionList;
    memset(versionList, 0, sizeof(WiFi::t_versionList));
    *versionListOut = versionList;

    return new WiFi(defaultMode, device, &nvs, &sdcard, esp32Config, SD_CARD_MOUNT_POINT, versionList);
}

void buildVersionList(WiFi::t_versionList *versionList, NVS &nvs, SDCard &sdcard)
{
    std::istringstream list(TZPUPICO_MODULES);
    std::vector<std::string> modules{std::istream_iterator<std::string>{list}, std::istream_iterator<std::string>{}};
    for (int idx = 0; idx < (int) modules.size() && idx < WiFi::OBJECT_VERSION_LIST_MAX; idx++, versionList->elements = idx)
    {
        versionList->item[idx] = new WiFi::t_versionItem;
        versionList->item[idx]->object = modules[idx];
        if (modules[idx].compare("esp32") == 0)
        {
            // Read the ESP32 firmware version.
            versionList->item[idx]->version = version();
        }
        else if (modules[idx].compare("tzpuPico") == 0)
        {
            // Look on the filesystem for the version file and read the first line contents as the tzpuPico project version number.
            std::string ver = "0.00";
            std::stringstream fqfn;
            fqfn << SD_CARD_MOUNT_POINT << "/" << TZPUPICO_VERSION_FILE;
            std::ifstream inFile;
            inFile.open(fqfn.str());
            if (inFile.is_open())
            {
                std::getline(inFile, ver);
            }
            inFile.close();
            versionList->item[idx]->version = std::stof(ver);
        }
        else if (modules[idx].compare("NVS") == 0)
        {
            versionList->item[idx]->version = nvs.version();
        }
        else if (modules[idx].compare("WiFi") == 0)
        {
            WiFi *wifiIf = new WiFi();
            versionList->item[idx]->version = wifiIf->version();
            std::destroy_at(wifiIf);
        }
        else if (modules[idx].compare("FilePack") == 0)
        {
            // Look on the filesystem for the filepack version file and read the first line contents as the version number.
            std::string ver = "0.00";
            std::stringstream fqfn;
            fqfn << SD_CARD_MOUNT_POINT << "/" << WiFi::FILEPACK_VERSION_FILE;
            std::ifstream inFile;
            inFile.open(fqfn.str());
            if (inFile.is_open())
            {
                std::getline(inFile, ver);
            }
            inFile.close();
            versionList->item[idx]->version = std::stof(ver);
        }
        else if (modules[idx].compare("WebFS") == 0)
        {
            // Look on the webfs filesystem for the version file and read the first line contents as the version number.
            std::string ver = "0.00";
            std::stringstream fqfn;
            fqfn << SD_CARD_MOUNT_POINT << WiFi::WIFI_WEBFS_PATH << "/" << WiFi::WEBFS_VERSION_FILE;
            std::ifstream inFile;
            inFile.open(fqfn.str());
            if (inFile.is_open())
            {
                std::getline(inFile, ver);
            }
            inFile.close();
            versionList->item[idx]->version = std::stof(ver);
        }
        else
        {
            ESP_LOGE(MAINTAG, "Unknown class name in module configuration list:%s", modules[idx].c_str());
        }
    }
}
#endif // CONFIG_IF_WIFI_ENABLED || CONFIG_IF_USB_NCM_ENABLED

// USB NCM network interface setup.
// Creates a USB Ethernet (CDC-NCM) adapter on the ESP32-S3 USB OTG port (GPIO 19/20).
// The host PC sees a network adapter and can browse to the configured IP for configuration.
// This provides the same browser-based interface as WiFi but over USB, without requiring
// FCC/RED certification as no intentional RF emission is involved.
#if defined(CONFIG_IF_USB_NCM_ENABLED)

static esp_netif_t *s_usb_ncm_netif = NULL;
static volatile bool g_usbReady = false;  // Set by USB task when setup completes.

// USB serial number string — derived from chip base MAC for uniqueness.
// Must persist for the entire USB device lifetime (tinyusb stores a pointer).
static char g_usbSerialStr[13];  // 6-byte MAC → 12 hex chars + NUL

// NCM connection parameters — read from JSON config "esp32.core" block.
// Defaults are used if the config doesn't specify them.
typedef struct {
    bool enabled;       // NCM enable/disable (default: true)
    int  maxRetries;    // Max connection cycles: 0=forever, 5-1000 (default: 0)
    int  retryPeriod;   // Delay between retries: 0=increasing backoff, 1-120s fixed (default: 0)
} t_ncmConfig;
static t_ncmConfig g_ncmConfig = { true, 0, 0 };
#endif

// WiFi enable flag — read from JSON config "esp32.core.wifi" (1=enable, 0=disable).
// Defaults to enabled if compiled in, disabled if not compiled in.
#if defined(CONFIG_IF_WIFI_ENABLED)
static bool g_wifiEnabled = true;
#else
static bool g_wifiEnabled = false;
#endif

#if defined(CONFIG_IF_USB_NCM_ENABLED)

static void usb_ncm_l2_free(void *h, void *buffer)
{
    free(buffer);
}

static esp_err_t usb_ncm_netif_transmit(void *h, void *buffer, size_t len)
{
    if (tinyusb_net_send_sync(buffer, len, NULL, pdMS_TO_TICKS(1000)) != ESP_OK) {
        ESP_LOGE(MAINTAG, "USB NCM: failed to send buffer");
    }
    return ESP_OK;
}

static esp_err_t usb_ncm_recv_callback(void *buffer, uint16_t len, void *ctx)
{
    if (s_usb_ncm_netif) {
        void *buf_copy = malloc(len);
        if (!buf_copy) {
            return ESP_ERR_NO_MEM;
        }
        memcpy(buf_copy, buffer, len);
        return esp_netif_receive(s_usb_ncm_netif, buf_copy, len, NULL);
    }
    return ESP_OK;
}

// Phase 0: Install TinyUSB composite device (CDC-ACM + CDC-NCM), create the
// lwIP network interface, and redirect console to the CDC-ACM serial port.
//
// CRITICAL: The lwIP netif MUST be created before the host finishes USB
// enumeration and starts probing the NCM link (ARP/NDP).  If the netif isn't
// ready, usb_ncm_recv_callback() drops all packets (s_usb_ncm_netif == NULL),
// the host gets no ARP replies, and marks the link as inactive.
//
// For this reason, esp_netif_init() and esp_event_loop_create_default() are
// called here (both are idempotent / tolerate double-init) so the netif can
// be created immediately after the TinyUSB NCM class is initialized.
// USB setup task — runs asynchronously so the main task can start the
// CommandProcessor (SPI slave) without waiting for USB delays.  The 2-second
// disconnect/reconnect cycle that macOS needs would otherwise block SPI
// slave init, causing the RP2350's first sector reads to fail.
// USB NCM connection timing parameters.
static constexpr int    USB_NCM_DISCONNECT_INIT_MS = 3000;   // Initial disconnect hold time.
static constexpr int    USB_NCM_DISCONNECT_MAX_MS  = 60000;  // Maximum disconnect hold (backoff cap).
static constexpr int    USB_NCM_BACKOFF_STEP_MS    = 1000;   // Increase disconnect by this much each retry.
static constexpr int    USB_NCM_CONNECT_SETTLE_MS  = 500;    // Post-connect settle before polling mount.
static constexpr int    USB_NCM_POLL_MS            = 100;    // Polling interval for mount/DHCP checks.
static constexpr int    USB_NCM_MOUNT_TIMEOUT_MS   = 5000;   // Max wait for tud_mounted() per attempt.
static constexpr int    USB_NCM_LINK_RETRIES       = 3;      // Link-state UP retries per mount cycle.
static constexpr int    USB_NCM_POST_MOUNT_MS      = 1500;   // Delay after mount for host NCM driver load.
static constexpr int    USB_NCM_DHCP_WAIT_MS       = 3000;   // DHCP wait per link-state attempt.
// Flag set when the DHCP server assigns a lease to the host.
static volatile bool    g_ncmDhcpLeased            = false;

// Event handler: fired when the DHCP server assigns an IP to the connected host.
static void ncm_dhcp_event_handler(void *arg, esp_event_base_t event_base,
                                   int32_t event_id, void *event_data)
{
    if (event_base == IP_EVENT && event_id == IP_EVENT_AP_STAIPASSIGNED) {
        ip_event_ap_staipassigned_t *evt = (ip_event_ap_staipassigned_t *)event_data;
        ESP_LOGI(MAINTAG, "USB NCM: DHCP lease assigned to host (IP " IPSTR ")", IP2STR(&evt->ip));
        g_ncmDhcpLeased = true;
    }
}

void setupUSBTask(void *pvParameters)
{
    bool cdcOk = false;
    bool ncmOk = false;

    // 0. Initialise the TCP/IP stack and event loop (idempotent / tolerates double-init).
    esp_netif_init();
    esp_event_loop_create_default();

    // Register for DHCP server lease events so we know when the host has an IP.
    esp_event_handler_register(IP_EVENT, IP_EVENT_AP_STAIPASSIGNED,
                               &ncm_dhcp_event_handler, NULL);

    // 1. Install TinyUSB driver on the OTG peripheral (GPIO 19/20).
    tinyusb_config_t tusb_cfg = {};
    tusb_cfg.external_phy = false;
    esp_err_t ret = tinyusb_driver_install(&tusb_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(MAINTAG, "USB: TinyUSB driver install failed");
        g_usbReady = true;
        vTaskDelete(NULL);
        return;
    }

    // 1b. Override the USB serial number and product name so each board is
    //     uniquely identified when multiple picoZ80s are connected to the
    //     same host.  Must be called after tinyusb_driver_install() (which
    //     initialises the descriptor array) and before the host finishes
    //     enumeration (host reads string descriptors on demand).
    //     Serial: derived from base MAC (always unique).
    //     Product: from NVS config (defaults to "picoZ80-XXXX", configurable
    //     via JSON "esp32.core.usbproduct").  macOS uses the product name
    //     for the NCM network interface label.
    {
        uint8_t mac[6];
        esp_efuse_mac_get_default(mac);
        snprintf(g_usbSerialStr, sizeof(g_usbSerialStr),
                 "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        tinyusb_set_str_descriptor(g_usbSerialStr, 3);  // index 3 = iSerialNumber
        tinyusb_set_str_descriptor(tzpuPicoConfig.params.usbProduct, 2);  // index 2 = iProduct
        ESP_LOGI(MAINTAG, "USB serial: %s  product: \"%s\"", g_usbSerialStr, tzpuPicoConfig.params.usbProduct);
    }

    // 2. Initialise CDC-ACM for serial logging (independent of NCM connection).
    {
        tinyusb_config_cdcacm_t acm_cfg = {};
        ret = tusb_cdc_acm_init(&acm_cfg);
        cdcOk = (ret == ESP_OK);
    }

    // 3. Initialise the NCM network class handler.
    //    Derive per-board unique MAC addresses from the chip's base MAC so
    //    multiple picoZ80s on the same host don't clash.
    //    NCM device MAC: 02:<base[1]>:<base[2]>:<base[3]>:<base[4]>:<base[5]>
    //    lwIP netif MAC: 02:<base[1]>:<base[2]>:<base[3]>:<base[4]>:<base[5]^1>
    //    Bit 1 of byte 0 = locally-administered, bit 0 clear = unicast.
    uint8_t baseMac[6];
    esp_efuse_mac_get_default(baseMac);
    {
        tinyusb_net_config_t net_config = {};
        net_config.mac_addr[0] = 0x02;
        net_config.mac_addr[1] = baseMac[1];
        net_config.mac_addr[2] = baseMac[2];
        net_config.mac_addr[3] = baseMac[3];
        net_config.mac_addr[4] = baseMac[4];
        net_config.mac_addr[5] = baseMac[5];
        net_config.on_recv_callback = usb_ncm_recv_callback;
        ret = tinyusb_net_init(TINYUSB_USBDEV_0, &net_config);
        ncmOk = (ret == ESP_OK);
        ESP_LOGI(MAINTAG, "USB NCM device MAC: %02X:%02X:%02X:%02X:%02X:%02X",
                 net_config.mac_addr[0], net_config.mac_addr[1], net_config.mac_addr[2],
                 net_config.mac_addr[3], net_config.mac_addr[4], net_config.mac_addr[5]);
    }

    // 4. Create the lwIP netif and DHCP server (persists across reconnect cycles).
    if (ncmOk) {
        esp_netif_ip_info_t ip_info = {};
        ip_info.ip.addr = ipaddr_addr(tzpuPicoConfig.params.ncmIp);
        ip_info.netmask.addr = ipaddr_addr(tzpuPicoConfig.params.ncmNetmask);
        ip_info.gw.addr = ip_info.ip.addr;
        ESP_LOGI(MAINTAG, "USB NCM: netif ip=%s netmask=%s", tzpuPicoConfig.params.ncmIp, tzpuPicoConfig.params.ncmNetmask);

        uint8_t lwip_mac[6] = {0x02, baseMac[1], baseMac[2], baseMac[3], baseMac[4], (uint8_t)(baseMac[5] ^ 0x01)};

        esp_netif_inherent_config_t base_cfg = {};
        base_cfg.flags = (esp_netif_flags_t)(ESP_NETIF_DHCP_SERVER | ESP_NETIF_FLAG_AUTOUP);
        base_cfg.ip_info = &ip_info;
        base_cfg.if_key = "usbncm";
        base_cfg.if_desc = "USB NCM network interface";
        base_cfg.route_prio = 10;

        esp_netif_driver_ifconfig_t driver_cfg = {};
        driver_cfg.handle = (void *)1;
        driver_cfg.transmit = usb_ncm_netif_transmit;
        driver_cfg.driver_free_rx_buffer = usb_ncm_l2_free;

        struct esp_netif_netstack_config lwip_netif_config = {};
        lwip_netif_config.lwip.init_fn = ethernetif_init;
        lwip_netif_config.lwip.input_fn = ethernetif_input;

        esp_netif_config_t cfg = {};
        cfg.base = &base_cfg;
        cfg.driver = &driver_cfg;
        cfg.stack = &lwip_netif_config;

        s_usb_ncm_netif = esp_netif_new(&cfg);
        if (s_usb_ncm_netif != NULL) {
            esp_netif_set_mac(s_usb_ncm_netif, lwip_mac);
            uint32_t lease_opt = 120;
            esp_netif_dhcps_option(s_usb_ncm_netif, ESP_NETIF_OP_SET,
                                   ESP_NETIF_IP_ADDRESS_LEASE_TIME, &lease_opt, sizeof(lease_opt));
            esp_netif_action_start(s_usb_ncm_netif, 0, 0, 0);
        }
    }

    // 5. Redirect console to TinyUSB CDC-ACM.
    if (cdcOk) {
        esp_tusb_init_console(TINYUSB_CDC_ACM_0);
    }

    // 6. Signal ready so the main loop can start WiFi and the webserver immediately.
    //    The NCM connection will continue retrying in the background below.
    ESP_LOGI(MAINTAG, "USB init complete (CDC:%s NCM:%s), starting NCM connection loop...",
             cdcOk ? "OK" : "FAIL", ncmOk ? "OK" : "FAIL");
    g_usbReady = true;

    if (!ncmOk || s_usb_ncm_netif == NULL) {
        ESP_LOGE(MAINTAG, "USB NCM: init failed, connection loop not started");
        vTaskDelete(NULL);
        return;
    }

    // 7. NCM connection loop.
    //    Reads config from g_ncmConfig (populated by JSON parser after g_usbReady is set).
    //    Allow a moment for the main loop to parse JSON config before we read g_ncmConfig.
    vTaskDelay(pdMS_TO_TICKS(500));

    if (!g_ncmConfig.enabled) {
        ESP_LOGI(MAINTAG, "USB NCM: disabled by config (ncm=0), connection loop not started");
        vTaskDelete(NULL);
        return;
    }

    int maxCycles  = g_ncmConfig.maxRetries;    // 0=forever, else limit
    int fixedDelay = g_ncmConfig.retryPeriod;   // 0=backoff, else fixed seconds
    ESP_LOGI(MAINTAG, "USB NCM: config retries=%d period=%ds", maxCycles, fixedDelay);

    vTaskDelay(pdMS_TO_TICKS(50));  // Let TinyUSB task initialise.
    bool warmBoot = tud_mounted();
    int disconnectMs = warmBoot ? (USB_NCM_DISCONNECT_INIT_MS + USB_NCM_BACKOFF_STEP_MS)
                                : USB_NCM_DISCONNECT_INIT_MS;
    int cycle = 0;

    while (!g_ncmDhcpLeased)
    {
        cycle++;

        // Check retry limit (0 = forever).
        if (maxCycles > 0 && cycle > maxCycles) {
            ESP_LOGW(MAINTAG, "USB NCM: retry limit reached (%d cycles), giving up", maxCycles);
            break;
        }

        ESP_LOGI(MAINTAG, "USB NCM: connection cycle %d%s (%s, disconnect=%d ms)",
                 cycle, maxCycles > 0 ? ("/" + std::to_string(maxCycles)).c_str() : "",
                 (cycle == 1 && warmBoot) ? "warm reboot" : "retry", disconnectMs);

        // --- Phase 1: Disconnect/reconnect ---
        tud_disconnect();
        vTaskDelay(pdMS_TO_TICKS(disconnectMs));

        tud_connect();
        vTaskDelay(pdMS_TO_TICKS(USB_NCM_CONNECT_SETTLE_MS));

        // --- Phase 2: Wait for host to enumerate ---
        bool mounted = false;
        int waited = 0;
        while (waited < USB_NCM_MOUNT_TIMEOUT_MS)
        {
            if (tud_mounted()) {
                mounted = true;
                ESP_LOGI(MAINTAG, "USB NCM: host enumerated (cycle %d, %d ms)", cycle, waited);
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(USB_NCM_POLL_MS));
            waited += USB_NCM_POLL_MS;
        }

        if (!mounted) {
            ESP_LOGW(MAINTAG, "USB NCM: mount timeout (cycle %d)", cycle);
            if (fixedDelay > 0) {
                disconnectMs = fixedDelay * 1000;
            } else {
                disconnectMs += USB_NCM_BACKOFF_STEP_MS;
                if (disconnectMs > USB_NCM_DISCONNECT_MAX_MS)
                    disconnectMs = USB_NCM_DISCONNECT_MAX_MS;
            }
            continue;
        }

        // --- Phase 3: Link-state UP with retry ---
        ESP_LOGI(MAINTAG, "USB NCM: waiting %d ms for host NCM driver...", USB_NCM_POST_MOUNT_MS);
        vTaskDelay(pdMS_TO_TICKS(USB_NCM_POST_MOUNT_MS));

        for (int linkAttempt = 1; linkAttempt <= USB_NCM_LINK_RETRIES && !g_ncmDhcpLeased; linkAttempt++)
        {
            if (linkAttempt > 1) {
                tud_network_link_state(0, false);
                vTaskDelay(pdMS_TO_TICKS(500));
            }

            tud_network_link_state(0, true);
            ESP_LOGI(MAINTAG, "USB NCM: link UP (cycle %d, link attempt %d/%d)",
                     cycle, linkAttempt, USB_NCM_LINK_RETRIES);

            waited = 0;
            while (waited < USB_NCM_DHCP_WAIT_MS && !g_ncmDhcpLeased) {
                vTaskDelay(pdMS_TO_TICKS(USB_NCM_POLL_MS));
                waited += USB_NCM_POLL_MS;
            }

            if (g_ncmDhcpLeased) {
                ESP_LOGI(MAINTAG, "USB NCM: DHCP confirmed (cycle %d, link attempt %d, %d ms)",
                         cycle, linkAttempt, waited);
            }
        }

        if (!g_ncmDhcpLeased) {
            ESP_LOGW(MAINTAG, "USB NCM: no DHCP after link-state retries (cycle %d), full reconnect...", cycle);
            if (fixedDelay > 0) {
                disconnectMs = fixedDelay * 1000;
            } else {
                disconnectMs += USB_NCM_BACKOFF_STEP_MS;
                if (disconnectMs > USB_NCM_DISCONNECT_MAX_MS)
                    disconnectMs = USB_NCM_DISCONNECT_MAX_MS;
            }
        }
    }

    if (g_ncmDhcpLeased) {
        ESP_LOGI(MAINTAG, "USB NCM: connection established after %d cycle(s)", cycle);
    }
    vTaskDelete(NULL);
}
#endif // CONFIG_IF_USB_NCM_ENABLED

// Setup phase 1 — fast path: eFUSE, NVS, SPI slave.
// Called before CommandProcessor::start() so the SPI slave is listening as
// early as possible (~60 ms after power-on).  The SD card is NOT initialised
// here — that happens in setupSDCard() after CommandProcessor has started.
//
// Why the split matters: the RP2350 RFS driver sends an automatic intercore
// sector-0 read during Z80 SD card initialisation (~500 ms after power-on).
// Core 0 waits up to ESP_HANDSHAKE_TIMEOUT (3 s) for the ESP32 HS signal.
// The Z80's own SD-command timeout is much shorter (~500 ms–1 s), so if the
// ESP32 is not yet listening when the first request arrives the Z80 times out,
// SD init fails, and the user must manually retry (IC).
// By starting the SPI slave before sdcard.init(), the ESP32 is ready to respond
// well before the Z80's first SD request.
//
// DBE override output to the 6502 interface sheet (ESP32 GPIO38 -> U13A pin 3).
// Defined locally rather than in Kconfig so this needs no sdkconfig change; promote it to a
// Kconfig entry alongside CONFIG_HS if the pin ever has to move.
#ifndef CONFIG_DBE_OVR
#define CONFIG_DBE_OVR 38
#endif

void setupEarly(NVS &nvs, FSPI &fspi)
{
    // Locals.
    bool eFuseInvalid = false;
    t_EFUSE tzpuPicoEfuses;

    // Check the efuse and retrieve configured values for later appraisal.
    if (checkEFUSE() == false)
    {
        eFuseInvalid = true;
    }
    memset((void *) &tzpuPicoEfuses, 0x00, sizeof(t_EFUSE));
    if (readEFUSE(tzpuPicoEfuses) == true)
    {
        // If the hw revision, build date and/or serial number havent been set, ie. an unconfigured ESP32 eFuse, obsfucate it.
        if (tzpuPicoEfuses.hardwareRevision == 0)
        {
            tzpuPicoEfuses.hardwareRevision = 1300;
        }
        if (tzpuPicoEfuses.buildDate[0] == 0)
        {
            tzpuPicoEfuses.buildDate[0] = 1;
            tzpuPicoEfuses.buildDate[1] = 6;
            tzpuPicoEfuses.buildDate[2] = 22;
        }
        if (tzpuPicoEfuses.serialNo == 0)
        {
            tzpuPicoEfuses.serialNo = (uint16_t) ((rand() * 65534) + 1);
        }
        // Bug in Efuse programming workaround.
        if (tzpuPicoEfuses.buildDate[0] == 31 && tzpuPicoEfuses.buildDate[1] == 6)
        {
            tzpuPicoEfuses.buildDate[0] = 1;
        }
        ESP_LOGW(MAINTAG,
                 "EFUSE:Hardware Rev=%f, Build Date:%d/%d/%d, Serial Number:%05d %s%s",
                 ((float) tzpuPicoEfuses.hardwareRevision) / 1000,
                 tzpuPicoEfuses.buildDate[0],
                 tzpuPicoEfuses.buildDate[1],
                 tzpuPicoEfuses.buildDate[2],
                 tzpuPicoEfuses.serialNo,
                 tzpuPicoEfuses.disableRestrictions == true ? "disableRestrictions" : " ",
                 tzpuPicoEfuses.enableBluetooth == true ? "enableBluetooth" : " ");
    }
    else
    {
        eFuseInvalid = true;
        ESP_LOGW(MAINTAG, "EFUSE not programmed/readable.");
    }
#if defined(CONFIG_DISABLE_FEATURE_SECURITY)
    tzpuPicoEfuses.disableRestrictions = true;
#endif

    // Initialize NVS — loads tzpuPicoConfig (bootMode, deviceMode) used by WiFi init.
    nvs.init();

    if (nvs.open(TZPUPICO_NAME) == false)
    {
        ESP_LOGW(MAINTAG, "Error opening NVS handle with key (%s)!\n", TZPUPICO_NAME);
    }

    if (nvs.retrieveData(TZPUPICO_NAME, &tzpuPicoConfig, sizeof(t_tzpuPicoConfig)) == false)
    {
        ESP_LOGW(MAINTAG, "tzpuPico configuration set to default, no valid config found in NVS.");
        tzpuPicoConfig.params.bootMode = 0;
        tzpuPicoConfig.params.deviceMode = 0;

        if (nvs.persistData(TZPUPICO_NAME, &tzpuPicoConfig, sizeof(t_tzpuPicoConfig)) == false)
        {
            ESP_LOGW(MAINTAG, "Persisting Default tzpuPico configuration data failed, check NVS setup.");
        }
        else if (nvs.commitData() == false)
        {
            ESP_LOGW(MAINTAG, "NVS Commit writes operation failed, some previous writes may not persist in future power cycles.");
        }
    }

    // Fill compile-time defaults for NCM IP/netmask/product if NVS had no values
    // (first boot, or NVS blob predates these fields — memset(0) leaves them empty).
#if defined(CONFIG_IF_USB_NCM_ENABLED)
    if (tzpuPicoConfig.params.ncmIp[0] == '\0')
        strncpy(tzpuPicoConfig.params.ncmIp, CONFIG_IF_USB_NCM_IP, sizeof(tzpuPicoConfig.params.ncmIp) - 1);
    if (tzpuPicoConfig.params.ncmNetmask[0] == '\0')
        strncpy(tzpuPicoConfig.params.ncmNetmask, CONFIG_IF_USB_NCM_NETMASK, sizeof(tzpuPicoConfig.params.ncmNetmask) - 1);
    if (tzpuPicoConfig.params.usbProduct[0] == '\0') {
        // Auto-generate a unique product name from the last 2 bytes of the base MAC.
        uint8_t mac[6];
        esp_efuse_mac_get_default(mac);
        snprintf(tzpuPicoConfig.params.usbProduct, sizeof(tzpuPicoConfig.params.usbProduct),
                 "picoZ80-%02X%02X", mac[4], mac[5]);
    }
    ESP_LOGI(MAINTAG, "NCM network: ip=%s netmask=%s product=\"%s\"",
             tzpuPicoConfig.params.ncmIp, tzpuPicoConfig.params.ncmNetmask,
             tzpuPicoConfig.params.usbProduct);
#endif

    // Drive HS (handshake) LOW now so RP2350 sees "not ready" and waits.
    // The SPI slave ISR is NOT registered here — that happens in
    // CommandProcessor::waitForCommand() after the startup delay, by which
    // time the RP2350 has finished its own FSPI_init() and is driving CS HIGH.
    // Registering the ISR early (before RP2350 drives CS) causes ISR starvation:
    // RP2350 GPIO 45 (CS) floats while PIO state-machine signals on the Z80 bus
    // capacitively couple noise into it, triggering the SPI ISR at MHz rates and
    // corrupting spihost[SPI2_HOST] in BSS memory.
    {
        gpio_config_t hsCfg = {};
        hsCfg.pin_bit_mask = (1ULL << CONFIG_HS);
        hsCfg.mode = GPIO_MODE_OUTPUT;
        hsCfg.pull_up_en = GPIO_PULLUP_ENABLE;
        hsCfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
        hsCfg.intr_type = GPIO_INTR_DISABLE;
        gpio_config(&hsCfg);
        gpio_set_level((gpio_num_t) CONFIG_HS, 0);
    }

    // DBE override -> U13A on the 6502 interface (PICO6502 v2.3 onwards).
    //
    // U13A gates every bus buffer with ~EN = NOR(DBE, DBE_OVR), so DBE_OVR high forces the drivers
    // on regardless of what the host does with DBE. It is a per-persona setting rather than a
    // runtime signal, which is why it lives here and not on the RP2350's much scarcer GPIO.
    //
    // Driven LOW at startup, matching R66's pull-down. That is the safe state: DBE stays in charge,
    // so a 6512 host holding DBE low to take the bus for DMA is obeyed. Asserting it by default
    // would instead make the board ignore the grant and contend with the host's DMA controller.
    // A 6502 host needs nothing here — its pin 36 is unconnected and R26 pulls DBE high.
    //
    // Then driven from the persona's "6502.dbeoverride" key: the RP2350 resolves that key (true for a
    // 6502 host, false for a 6512 unless configured) into t_M6502CPU.dbeOverride and reports it in
    // every INF payload; TP_setDbeOverride applies it here, so the two sides agree by construction.
    // A 6512 whose DBE is driven from PHI2 (the datasheet's "normal operation") needs it asserted or
    // the address bus tri-states every PHI1.
    {
        gpio_config_t ovrCfg = {};
        ovrCfg.pin_bit_mask = (1ULL << CONFIG_DBE_OVR);
        ovrCfg.mode = GPIO_MODE_OUTPUT;
        ovrCfg.pull_up_en = GPIO_PULLUP_DISABLE;
        ovrCfg.pull_down_en = GPIO_PULLDOWN_ENABLE;
        ovrCfg.intr_type = GPIO_INTR_DISABLE;
        gpio_config(&ovrCfg);
        gpio_set_level((gpio_num_t) CONFIG_DBE_OVR, 0);
    }
}

// DBE_OVR from the RP2350's INF payload (CommandProcessor::cmdReadInfo): 1 = assert, 0 = release,
// anything else = not reported, leave the pin alone (low since setup).
void TP_setDbeOverride(int level)
{
    static int s_last = -1;
    if (level != 0 && level != 1)
        return;
    gpio_set_level((gpio_num_t) CONFIG_DBE_OVR, level);
    if (level != s_last)
        ESP_LOGI(MAINTAG, "DBE_OVR %s (persona dbeoverride)", level ? "asserted - DBE ignored" : "released - host DBE honoured");
    s_last = level;
}

// ---------------------------------------------------------------------------------------------------------
// Host processor auto-detection.
//
// esp32.core.device in config.json says which processor the web interface is served for. It can be wrong
// (a card moved between boards, a persona for another CPU, a first flash) so the firmware family the
// RP2350 reports in its INF payload (1 = picoZ80, 2 = pico6502, 3 = pico6809) overrides it: if the
// configured device is not in that family, the device is taken from the active partition's cputype
// (6512 / 6309 variants) or the family default, applied to the web interface, persisted to NVS and written
// back to config.json. A device already in the family is left alone, so 6502/6512 and 6809/6309 stay the
// user's choice. When the RP2350 does not report (no or corrupt firmware) nothing changes and the
// configured device is used, which the user can correct by hand in the GUI (ESP32 -> device, save, reboot).
// ---------------------------------------------------------------------------------------------------------
static NVS     *s_autoNvs       = NULL;   // Set by app_main().
static int32_t  s_autoFamily    = 0;      // Last family reported by the RP2350, 0 = not yet.
static uint8_t  s_autoActiveApp = 0;      // Active partition at that report.
static bool     s_autoCfgRead   = false;  // setupJSON() has run: the card is mounted and config.json applied.
static bool     s_autoCfgDirty  = false;  // config.json still names the device the detection replaced.

// Is the device one the firmware family runs?
static bool deviceInFamily(uint16_t device, int32_t family)
{
    switch (family)
    {
    case 1:  return device == TARGET_DEVICE_Z80;
    case 2:  return device == TARGET_DEVICE_6502 || device == TARGET_DEVICE_6512;
    case 3:  return device == TARGET_DEVICE_6809 || device == TARGET_DEVICE_6309;
    default: return true;
    }
}

// Name of a device value, NULL if it is not in the map.
static const char *deviceName(uint16_t device)
{
    for (size_t i = 0; i < deviceTypeMapSize; i++)
    {
        if (deviceTypeMap[i].value == device)
            return deviceTypeMap[i].constant;
    }
    return NULL;
}

// The device for a firmware family: the variant named by the active partition's cputype in config.json
// ("6512", "6309"/"6309e"), else the family's base processor.
static uint16_t deviceForFamily(int32_t family, uint8_t activeApp)
{
    uint16_t    base    = (family == 1) ? TARGET_DEVICE_Z80 : (family == 2) ? TARGET_DEVICE_6502 : TARGET_DEVICE_6809;
    const char *key     = (family == 1) ? "z80" : (family == 2) ? "6502" : "6809";
    std::string cfgFile = std::string(SD_CARD_MOUNT_POINT) + "/" + TZPUPICO_CONFIG_FILE;
    std::string cputype;

    if (family == 1)
        return base;

    std::ifstream inFile(cfgFile);
    if (inFile.is_open())
    {
        std::stringstream buf;
        buf << inFile.rdbuf();
        inFile.close();
        cJSON *root = cJSON_Parse(buf.str().c_str());
        if (root)
        {
            // Entry n of the family array is partition n (0 = unused). An active partition that is not
            // known yet (no partition header) falls back to the first partition naming a cputype.
            cJSON *parts = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "rp2350"), key);
            int    count = cJSON_IsArray(parts) ? cJSON_GetArraySize(parts) : 0;
            int    first = (activeApp >= 1) ? activeApp : 1;
            int    last  = (activeApp >= 1) ? activeApp : count - 1;
            for (int idx = first; idx <= last && idx < count; idx++)
            {
                cJSON *type = cJSON_GetObjectItem(cJSON_GetArrayItem(parts, idx), "cputype");
                if (cJSON_IsString(type))
                {
                    cputype = type->valuestring;
                    break;
                }
            }
            cJSON_Delete(root);
        }
    }
    if (family == 2 && strcasecmp(cputype.c_str(), "6512") == 0)
        return TARGET_DEVICE_6512;
    if (family == 3 && strncasecmp(cputype.c_str(), "6309", 4) == 0)
        return TARGET_DEVICE_6309;
    return base;
}

// Skip whitespace and /* */ or // comments in JSON text, returning the next significant position.
static size_t jsonSkip(const std::string &s, size_t pos)
{
    while (pos < s.size())
    {
        if (isspace((unsigned char) s[pos]))
            pos++;
        else if (s.compare(pos, 2, "/*") == 0)
        {
            size_t e = s.find("*/", pos + 2);
            pos = (e == std::string::npos) ? s.size() : e + 2;
        }
        else if (s.compare(pos, 2, "//") == 0)
        {
            size_t e = s.find('\n', pos);
            pos = (e == std::string::npos) ? s.size() : e + 1;
        }
        else
            break;
    }
    return pos;
}

// End (one past the closing quote) of the JSON string starting at pos.
static size_t jsonStringEnd(const std::string &s, size_t pos)
{
    for (pos++; pos < s.size(); pos++)
    {
        if (s[pos] == '\\')
            pos++;
        else if (s[pos] == '"')
            return pos + 1;
    }
    return std::string::npos;
}

// Position of the value of key in the object whose '{' is at objOpen (top level of that object only),
// npos if the key is absent.
static size_t jsonFindKey(const std::string &s, size_t objOpen, const char *key)
{
    std::string quoted = std::string("\"") + key + "\"";
    int         depth  = 0;

    for (size_t pos = jsonSkip(s, objOpen + 1); pos < s.size(); pos = jsonSkip(s, pos))
    {
        char c = s[pos];
        if (c == '"')
        {
            size_t end = jsonStringEnd(s, pos);
            if (end == std::string::npos)
                return std::string::npos;
            size_t next = jsonSkip(s, end);
            if (depth == 0 && next < s.size() && s[next] == ':' && s.compare(pos, end - pos, quoted) == 0)
                return jsonSkip(s, next + 1);
            pos = end;
        }
        else if (c == '{' || c == '[')
            depth++, pos++;
        else if (c == '}' || c == ']')
        {
            if (--depth < 0)
                return std::string::npos;
            pos++;
        }
        else
            pos++;
    }
    return std::string::npos;
}

// Write the device into config.json's esp32.core.device as a text edit, so the file's comments and layout
// survive. The previous file is kept as config.json;<n>, as the web GUI does. False if the card is not
// ready or the file has no esp32.core object.
static bool writeConfigDevice(const char *name)
{
    std::string cfgFile = std::string(SD_CARD_MOUNT_POINT) + "/" + TZPUPICO_CONFIG_FILE;
    std::string tmpFile = cfgFile + ".tmp";
    std::string text;

    std::ifstream inFile(cfgFile);
    if (!inFile.is_open())
        return false;
    std::stringstream buf;
    buf << inFile.rdbuf();
    inFile.close();
    text = buf.str();

    size_t root = jsonSkip(text, 0);
    if (root >= text.size() || text[root] != '{')
        return false;
    size_t esp = jsonFindKey(text, root, "esp32");
    if (esp == std::string::npos || text[esp] != '{')
        return false;
    size_t core = jsonFindKey(text, esp, "core");
    if (core == std::string::npos || text[core] != '{')
        return false;
    size_t dev = jsonFindKey(text, core, "device");
    if (dev != std::string::npos && text[dev] == '"')
    {
        size_t end = jsonStringEnd(text, dev);
        if (end == std::string::npos)
            return false;
        text.replace(dev, end - dev, std::string("\"") + name + "\"");
    }
    else if (dev == std::string::npos)
    {
        size_t next = jsonSkip(text, core + 1);
        text.insert(core + 1, std::string(" \"device\": \"") + name + "\"" + (text[next] == '}' ? " " : ","));
    }
    else
        return false;

    SD_closeCachedFiles();                       // config.json is replaced below.
    FILE *wf = fopen(tmpFile.c_str(), "wb");
    if (!wf)
        return false;
    size_t written = fwrite(text.c_str(), 1, text.size(), wf);
    fclose(wf);
    if (written != text.size())
    {
        std::remove(tmpFile.c_str());
        return false;
    }

    struct stat st;
    std::string versioned;
    for (int counter = 1; counter <= 999; counter++)
    {
        versioned = cfgFile + ";" + std::to_string(counter);
        if (stat(versioned.c_str(), &st) != 0)
            break;
    }
    if (rename(cfgFile.c_str(), versioned.c_str()) != 0 || rename(tmpFile.c_str(), cfgFile.c_str()) != 0)
    {
        std::remove(tmpFile.c_str());
        return false;
    }
    return true;
}

// Apply the detection. Called from CommandProcessor::cmdReadInfo with each INF (family 0 = not reported)
// and with family -1 once setupJSON() has run: an INF that arrives earlier is undone by setupJSON() reading
// the old device from config.json, and config.json can only be written back once the card is mounted.
void TP_autoDetectDevice(WiFi *wifi, int32_t family, uint8_t activeApp)
{
    if (family > 0)
    {
        s_autoFamily    = family;
        s_autoActiveApp = activeApp;
    }
    else if (family < 0)
        s_autoCfgRead = true;
    if (s_autoFamily < 1 || s_autoFamily > 3)
        return;

    uint16_t device = tzpuPicoConfig.params.deviceMode;
    if (!deviceInFamily(device, s_autoFamily))
    {
        const char *oldName = deviceName(device);
        device = deviceForFamily(s_autoFamily, s_autoActiveApp);
        ESP_LOGW(MAINTAG, "Device '%s' does not match the RP2350 firmware (family %d), using '%s'.", oldName ? oldName : "none", (int) s_autoFamily,
                 deviceName(device));
        tzpuPicoConfig.params.deviceMode = device;
        if (s_autoNvs && (!s_autoNvs->persistData(TZPUPICO_NAME, &tzpuPicoConfig, sizeof(t_tzpuPicoConfig)) || !s_autoNvs->commitData()))
            ESP_LOGW(MAINTAG, "Persisting the detected device to NVS failed.");
        if (wifi)
            wifi->setHostDevice(device);
        s_autoCfgDirty = true;
    }

    // Make config.json agree, so the next boot starts with the right device. One attempt: a card without
    // an esp32.core object keeps the device in NVS only.
    if (s_autoCfgDirty && s_autoCfgRead)
    {
        s_autoCfgDirty = false;
        if (writeConfigDevice(deviceName(device)))
            ESP_LOGW(MAINTAG, "config.json esp32.core.device set to '%s' (previous file kept as config.json;<n>).", deviceName(device));
        else
            ESP_LOGW(MAINTAG, "Could not write esp32.core.device to config.json, the detected device is held in NVS only.");
    }
}

// Setup phase 2 — slow path: SD card.
// Called AFTER CommandProcessor::start() while the SPI slave is already
// listening.  If a sector read arrives before this completes it will return
// IPCF_STATUS_NOTFOUND (fopen fails on an unmounted fs), which the RP2350
// treats as "SD busy" and retries — well within the Z80's SD timeout.
//
void setupSDCard(SDCard &sdcard)
{
    sdcard.init();
    ESP_LOGW(MAINTAG, "Free Heap (%d)", xPortGetFreeHeapSize());
}

// Method to setup any internal options based on the JSON configuration.
void setupJSON(NVS &nvs, SDCard &sdcard, FSPI &fspi, cJSON *config)
{
    // Locals.
    //
    uint16_t deviceValue = 0xFFFF;

    // Get the core object.
    cJSON *coreObj = cJSON_GetObjectItem(config, "core");
    if (!cJSON_IsObject(coreObj))
    {
        ESP_LOGE(MAINTAG, "Error: 'core' is not an object\n");
        return;
    }

    // Extract fields
    cJSON *device = cJSON_GetObjectItem(coreObj, "device");
    cJSON *bootMode = cJSON_GetObjectItem(coreObj, "mode");

    // No values, then exit.
    if (!cJSON_IsString(device) && !cJSON_IsNumber(bootMode))
    {
        return;
    }

    // Validate device is a string.
    if (!cJSON_IsString(device))
    {
        ESP_LOGE(MAINTAG, "Error: 'core:device' is not a string\n");
        return;
    }
    else
    {
        // Iterate through the lookup table
        for (size_t i = 0; i < deviceTypeMapSize; i++)
        {
            const char *constant = deviceTypeMap[i].constant;
            size_t constantLen = strlen(constant);
            // Compare case-insensitively and ensure exact match
            if (strncasecmp(device->valuestring, constant, constantLen) == 0 && strlen(device->valuestring) == constantLen)
            {
                deviceValue = deviceTypeMap[i].value;
            }
        }

        // No match found, error.
        if (deviceValue == 0xFFFF)
        {
            ESP_LOGE(MAINTAG, "Error: 'core:device' value is not valid\n");
            return;
        }
    }

    // Check override flag, exit if not valid.
    if (!cJSON_IsNumber(bootMode) || bootMode->valueint < 0 || bootMode->valueint > 1)
    {
        ESP_LOGE(MAINTAG, "Error: 'core:mode' is not numeric, it should be 1 for AP, 0 for client.\n");
        return;
    }

    // If the parameters have changed, update run values and persist.
    if (deviceValue != tzpuPicoConfig.params.deviceMode || bootMode->valueint != tzpuPicoConfig.params.bootMode)
    {
        // Save to internal parameters.
        tzpuPicoConfig.params.deviceMode = deviceValue;
        tzpuPicoConfig.params.bootMode = bootMode->valueint;

        // Persist the data for next time.
        if (nvs.persistData(TZPUPICO_NAME, &tzpuPicoConfig, sizeof(t_tzpuPicoConfig)) == false)
        {
            ESP_LOGW(MAINTAG, "Persisting JSON configured tzpuPico configuration data failed, check NVS setup.");
        }
        // No other updates so make a commit here to ensure data is flushed and written.
        else if (nvs.commitData() == false)
        {
            ESP_LOGW(MAINTAG, "NVS Commit writes operation failed, some previous writes may not persist in future power cycles.");
        }
    }

    // WiFi enable/disable from "esp32.core.wifi" — only effective if WiFi is compiled in.
    {
        cJSON *wifiEnable = cJSON_GetObjectItem(coreObj, "wifi_enable");
        if (cJSON_IsNumber(wifiEnable)) {
#if defined(CONFIG_IF_WIFI_ENABLED)
            g_wifiEnabled = (wifiEnable->valueint != 0);
#else
            g_wifiEnabled = false;  // Not compiled in, always disabled.
#endif
        }
        ESP_LOGI(MAINTAG, "WiFi config: enabled=%d (compiled=%s)",
                 g_wifiEnabled,
#if defined(CONFIG_IF_WIFI_ENABLED)
                 "yes"
#else
                 "no"
#endif
                 );
    }

    // NCM connection parameters from "esp32.core" — only effective if NCM is compiled in.
#if defined(CONFIG_IF_USB_NCM_ENABLED)
    {
        cJSON *ncmEnable = cJSON_GetObjectItem(coreObj, "ncm");
        if (cJSON_IsNumber(ncmEnable))
            g_ncmConfig.enabled = (ncmEnable->valueint != 0);

        cJSON *ncmRetries = cJSON_GetObjectItem(coreObj, "ncmretries");
        if (cJSON_IsNumber(ncmRetries)) {
            int v = ncmRetries->valueint;
            if (v == 0 || (v >= 5 && v <= 1000))
                g_ncmConfig.maxRetries = v;
        }

        cJSON *ncmPeriod = cJSON_GetObjectItem(coreObj, "ncmperiod");
        if (cJSON_IsNumber(ncmPeriod)) {
            int v = ncmPeriod->valueint;
            if (v >= 0 && v <= 120)
                g_ncmConfig.retryPeriod = v;
        }

        // NCM IP/netmask from JSON — persisted to NVS, effective after reboot.
        bool ncmNetChanged = false;
        cJSON *ncmIp = cJSON_GetObjectItem(coreObj, "ncmip");
        if (cJSON_IsString(ncmIp) && ncmIp->valuestring[0] != '\0') {
            // Validate: ipaddr_addr returns IPADDR_NONE (0xFFFFFFFF) for bad input.
            if (ipaddr_addr(ncmIp->valuestring) != IPADDR_NONE
                && strncmp(tzpuPicoConfig.params.ncmIp, ncmIp->valuestring, sizeof(tzpuPicoConfig.params.ncmIp)) != 0) {
                strncpy(tzpuPicoConfig.params.ncmIp, ncmIp->valuestring, sizeof(tzpuPicoConfig.params.ncmIp) - 1);
                tzpuPicoConfig.params.ncmIp[sizeof(tzpuPicoConfig.params.ncmIp) - 1] = '\0';
                ncmNetChanged = true;
            }
        }
        cJSON *ncmNetmask = cJSON_GetObjectItem(coreObj, "ncmnetmask");
        if (cJSON_IsString(ncmNetmask) && ncmNetmask->valuestring[0] != '\0') {
            if (ipaddr_addr(ncmNetmask->valuestring) != IPADDR_NONE
                && strncmp(tzpuPicoConfig.params.ncmNetmask, ncmNetmask->valuestring, sizeof(tzpuPicoConfig.params.ncmNetmask)) != 0) {
                strncpy(tzpuPicoConfig.params.ncmNetmask, ncmNetmask->valuestring, sizeof(tzpuPicoConfig.params.ncmNetmask) - 1);
                tzpuPicoConfig.params.ncmNetmask[sizeof(tzpuPicoConfig.params.ncmNetmask) - 1] = '\0';
                ncmNetChanged = true;
            }
        }
        // USB product name from JSON — persisted to NVS, effective after reboot.
        cJSON *usbProduct = cJSON_GetObjectItem(coreObj, "usbproduct");
        if (cJSON_IsString(usbProduct) && usbProduct->valuestring[0] != '\0') {
            if (strncmp(tzpuPicoConfig.params.usbProduct, usbProduct->valuestring, sizeof(tzpuPicoConfig.params.usbProduct)) != 0) {
                strncpy(tzpuPicoConfig.params.usbProduct, usbProduct->valuestring, sizeof(tzpuPicoConfig.params.usbProduct) - 1);
                tzpuPicoConfig.params.usbProduct[sizeof(tzpuPicoConfig.params.usbProduct) - 1] = '\0';
                ncmNetChanged = true;
            }
        }

        if (ncmNetChanged) {
            ESP_LOGI(MAINTAG, "NCM config changed (effective after reboot): ip=%s netmask=%s product=\"%s\"",
                     tzpuPicoConfig.params.ncmIp, tzpuPicoConfig.params.ncmNetmask,
                     tzpuPicoConfig.params.usbProduct);
            if (nvs.persistData(TZPUPICO_NAME, &tzpuPicoConfig, sizeof(t_tzpuPicoConfig)) == false) {
                ESP_LOGW(MAINTAG, "Persisting NCM config failed, check NVS setup.");
            } else if (nvs.commitData() == false) {
                ESP_LOGW(MAINTAG, "NVS Commit failed for NCM config.");
            }
        }

        ESP_LOGI(MAINTAG, "NCM config: enabled=%d retries=%d period=%d ip=%s netmask=%s product=\"%s\"",
                 g_ncmConfig.enabled, g_ncmConfig.maxRetries, g_ncmConfig.retryPeriod,
                 tzpuPicoConfig.params.ncmIp, tzpuPicoConfig.params.ncmNetmask,
                 tzpuPicoConfig.params.usbProduct);
    }
#else
    // NCM not compiled in — if config says enabled, log a note.
    {
        cJSON *ncmEnable = cJSON_GetObjectItem(coreObj, "ncm");
        if (cJSON_IsNumber(ncmEnable) && ncmEnable->valueint != 0) {
            ESP_LOGW(MAINTAG, "NCM config: enabled in config but NCM not compiled in — ignored");
        }
    }
#endif

    return;
}

// Method to read the configuration parameters from the json config file. Parameters used to
// setup or override internal settings at user control.
// Read the JSON config file. (The original boot-time checksum check, which told the RP2350 to re-apply
// a config.json that had changed since the last boot, is gone: a save from the web interface applies the
// config at the time of the change, so the check only ever re-applied it - a full ROM re-read and a
// reboot on every power cycle after a save.)
cJSON *readJSONConfig(const char *filename)
{
    // Lcoals.
    char *buffer;
    std::string configFile = std::string(SD_CARD_MOUNT_POINT) + "/" + filename;

    ESP_LOGI(MAINTAG, "Config File: %s", configFile.c_str());

    // Open the JSON config file and store into buffer.
    std::ifstream inFile(configFile);
    if (inFile.is_open())
    {
        // Get size of file.
        inFile.seekg(0, std::ios::end);
        std::streamsize size = inFile.tellg();
        inFile.seekg(0, std::ios::beg);

        // Create a temporary buffer to store the JSON text.
        buffer = (char *) malloc(size + 1);
        if (!buffer)
        {
            ESP_LOGE(MAINTAG, "Failed to allocate buffer (of size %d) for JSON config.", size);
            return (NULL);
        }
        inFile.read(buffer, size);
        buffer[size] = 0x00;
        inFile.close();

        // Parse JSON, it contains config for both rp2350 and esp32. Free up text based JSON buffer once parsed.
        cJSON *root = cJSON_Parse(buffer);
        free(buffer);
        if (!root)
        {
            ESP_LOGE(MAINTAG, "Failed to parse JSON: %s", cJSON_GetErrorPtr());
            return (NULL);
        }

        // Detach the esp32 configuration as we dont want to waste memory holding the rp2350 config.
        cJSON *esp32 = cJSON_DetachItemFromObject(root, "esp32");
        if (!esp32)
        {
            ESP_LOGE(MAINTAG, "Failed to detach 'esp32' object from JSON config: %s", cJSON_GetErrorPtr());
            return (NULL);
        }

        // Remove the original root containing rp2350 config.
        cJSON_Delete(root);
        return (esp32);
    }
    else
    {
        ESP_LOGE(MAINTAG, "Failed to open JSON config file: %s", configFile.c_str());
        return (NULL);
    }
}

#ifdef __cplusplus
extern "C"
{
#endif

    // ESP-IDF Application entry point.
    //
    void app_main()
    {
        // Log the reset reason FIRST — critical for diagnosing unexpected reboots.
        esp_reset_reason_t rstReason = esp_reset_reason();
        const char *rstName;
        switch (rstReason)
        {
            case ESP_RST_POWERON:  rstName = "POWERON";  break;
            case ESP_RST_EXT:      rstName = "EXT_PIN";  break;
            case ESP_RST_SW:       rstName = "SW_RESET"; break;
            case ESP_RST_PANIC:    rstName = "PANIC";    break;
            case ESP_RST_INT_WDT:  rstName = "INT_WDT";  break;
            case ESP_RST_TASK_WDT: rstName = "TASK_WDT"; break;
            case ESP_RST_WDT:      rstName = "OTHER_WDT"; break;
            case ESP_RST_BROWNOUT: rstName = "BROWNOUT"; break;
            default:               rstName = "UNKNOWN";  break;
        }
        ESP_LOGW(MAINTAG, "=== ESP32 BOOT === reset reason: %d (%s)", (int) rstReason, rstName);

        // Locals.
        static NVS nvs;
        s_autoNvs = &nvs;
        static SDCard sdcard;
        static FSPI fspi;
        static cJSON *esp32Config;
#if defined(CONFIG_IF_WIFI_ENABLED) || defined(CONFIG_IF_USB_NCM_ENABLED)
        WiFi *wifi;
#endif
        // NOT static. These track progress through app_main()'s own service loop and must start
        // fresh every time app_main() runs. On the device a reset reinitialises .bss so static would
        // behave identically, but a software restart in the simulator re-enters app_main() in the
        // same process — where a latched "wifiStarted = true" meant the web server was never started
        // again, and the GUI died permanently after any reboot from within it.
        int loopCount = 0;
        bool wifiStarted = false;

        // This one IS deliberately preserved: RTC_NOINIT_ATTR memory survives a software reset on
        // the device, so the RP2350 is reset on a cold power-on only. Leave it alone.
        static RTC_NOINIT_ATTR int powerOn = 1;

        // On power on, reset the rp2350. Temp code as hardware sequencing via RC needs to be used.
        if (powerOn)
        {
            //        gpio_set_direction((gpio_num_t)CONFIG_RP2350_RUN, GPIO_MODE_OUTPUT);
            //        gpio_set_level((gpio_num_t)CONFIG_RP2350_RUN, 0);
            //        vTaskDelay(100);
            //        gpio_set_direction((gpio_num_t)CONFIG_RP2350_RUN, GPIO_MODE_INPUT);
            //        gpio_set_level((gpio_num_t)CONFIG_RP2350_RUN, 1);
            powerOn = 0;
        }

        // Initialise IO helpers and wrappers (not GPIO but C based IO such as stream, stdin, stdout etc).
        //
        ESP_LOGW(MAINTAG, "Initialising IO.");
#if defined(CONFIG_USE_ESP32_USB_OUTPUT)
        IO_init(LOGGING_NORMAL);
#elif defined(CONFIG_USE_RP2350_OUTPUT)
    IO_init(LOGGING_FRAMED);
#else
    IO_init(LOGGING_FRAMED);
#endif

        // Phase 1: fast setup — eFUSE, NVS, SPI slave (~60 ms).
        // NVS loads tzpuPicoConfig (bootMode, deviceMode, ncmIp, ncmNetmask)
        // needed by initWiFi() and setupUSBTask().
        // NVS MUST be loaded before the USB task starts so the NCM IP
        // configuration is available when the task creates the lwIP netif.
        ESP_LOGW(MAINTAG, "Initialising hardware (phase 1: NVS + SPI).");
        setupEarly(nvs, fspi);

        // Launch USB setup (TinyUSB + CDC + NCM + netif) as a background task.
        // The 2-second disconnect/reconnect cycle runs asynchronously so the main
        // task can proceed immediately to start the CommandProcessor (SPI slave).
#if defined(CONFIG_IF_USB_NCM_ENABLED)
        xTaskCreate(setupUSBTask, "usbSetup", 8192, NULL, 5, NULL);
#endif

        // Create WiFi/Web object immediately (NVS credentials, empty version list, ~10 ms).
#if defined(CONFIG_IF_WIFI_ENABLED) || defined(CONFIG_IF_USB_NCM_ENABLED)
        ESP_LOGW(MAINTAG, "Initialising Web interface object.");
        WiFi::t_versionList *versionList;
        wifi = initWiFi(nvs, sdcard, NULL, tzpuPicoConfig.params.bootMode, tzpuPicoConfig.params.deviceMode, &versionList);
#endif

        // Start CommandProcessor — SPI slave is NOW listening for RP2350 commands.
        // Total time from power-on to here: ~170 ms (60 ms setup + 10 ms WiFi + 100 ms task delay).
        // The RP2350 RFS driver sends an automatic sector-0 read during Z80 SD card init
        // (~500 ms after power-on).  With the SPI slave already up, the ESP32 will respond
        // in time — either with the sector (SD ready) or with an immediate NOTFOUND error
        // (SD still initialising), which the Z80 treats as "SD busy" and retries.
        // Previously ESP_HANDSHAKE_TIMEOUT (3 s) caused the RP2350 to hold the Z80 SD
        // command pending for 3 s while the Z80's own shorter timeout had already expired.
        ESP_LOGW(MAINTAG, "Starting Command Processor");
        CommandProcessor processor(*wifi, fspi, sdcard, esp32Config);  // esp32Config NULL, OK for sector ops
        processor.start();

        // Phase 2: slow setup — SD card (~400 ms), runs concurrently with CommandProcessor.
        // Any sector reads that arrive during sdcard.init() will fail immediately with
        // NOTFOUND (fopen on unmounted fs) and will be retried by the RP2350.
        ESP_LOGW(MAINTAG, "Initialising hardware (phase 2: SD card).");
        setupSDCard(sdcard);

        // JSON config and version list — SD is now mounted.
        esp32Config = readJSONConfig(TZPUPICO_CONFIG_FILE);
        setupJSON(nvs, sdcard, fspi, esp32Config);
#if defined(CONFIG_IF_WIFI_ENABLED) || defined(CONFIG_IF_USB_NCM_ENABLED)
        // The web object was created with the NVS device (the previous boot's); setupJSON() has now
        // applied config.json's esp32.core.device, so serve this boot's processor.
        if (wifi != NULL)
            wifi->setHostDevice(tzpuPicoConfig.params.deviceMode);
        // An INF that arrived during the SD set-up was undone by setupJSON(): apply the RP2350's family again.
        TP_autoDetectDevice(wifi, -1, 0);
#else
        TP_autoDetectDevice(NULL, -1, 0);
#endif

        // Change to logging into a file now that SD is online.
        //IO_setLogMode(LOGGING_FILE);

        // Populate the version list in-place — WiFi holds the pointer and sees it automatically.
#if defined(CONFIG_IF_WIFI_ENABLED) || defined(CONFIG_IF_USB_NCM_ENABLED)
        ESP_LOGW(MAINTAG, "Building version list.");
        buildVersionList(versionList, nvs, sdcard);
#endif

        // Loop waiting on callback events and action accordingly.
        while (true)
        {
            // Change in boot mode requires persisting and reboot.
            //
            if ((tzpuPicoConfig.params.bootMode & 0xff00) != 0)
            {
                // Set boot mode to wifi, save and restart.
                //
                ESP_LOGW(MAINTAG, "Persisting WiFi mode.");
                tzpuPicoConfig.params.bootMode &= 0x00ff;
                if (nvs.persistData(TZPUPICO_NAME, &tzpuPicoConfig, sizeof(t_tzpuPicoConfig)) == false)
                {
                    ESP_LOGW(MAINTAG, "Persisting tzpuPico configuration data failed, updates will not persist in future power cycles.");
                }
                else
                    // Few other updates so make a commit here to ensure data is flushed and written.
                    if (nvs.commitData() == false)
                    {
                        ESP_LOGW(MAINTAG, "NVS Commit writes operation failed, some previous writes may not persist in future power cycles.");
                    }

                // Restart and the tzpuPico will come up in Wifi mode.
                esp_restart();
            }

            // Piggy backing off the bootMode is a flag to indicate NVS flash erase and reboot.
            //
            if ((tzpuPicoConfig.params.bootMode & 0xff00) != 0 && (tzpuPicoConfig.params.bootMode & 0x00ff) == 255)
            {
                // Close out NVS and erase.
                nvs.eraseAll();

                // Need to reboot as the in-memory config still holds the old settings.
                esp_restart();
            }

            // Check to see if a reboot is requested by user via web interface.
#if defined(CONFIG_IF_WIFI_ENABLED) || defined(CONFIG_IF_USB_NCM_ENABLED)
            if (wifi->doReboot() == true)
            {
                ESP_LOGW(MAINTAG, "Web interface reboot requested..");
                esp_restart();
            }
#endif

            // Check to see if a reboot is requested by rp2350.
            if (IO_doReboot() == true)
            {
                ESP_LOGW(MAINTAG, "IO reboot requested..");
                esp_restart();
            }

            // INF command disabled: the D-cache coherency issue causes the 68-byte T3
            // response to arrive as zeros, and the exchange adds instability during
            // startup.  RP2350 version info for the web interface is non-critical.

            // Start network interfaces ~1 s after the main loop begins (loopCount > 100
            // at 10 ms/iter).  The short delay gives the SPI slave (initialized at the end
            // of the CommandProcessor startup delay) a moment to settle and handle the
            // RP2350's first sector reads before the network stack comes up.
            ++loopCount;
            if (!wifiStarted && loopCount > 100)
            {
#if defined(CONFIG_IF_USB_NCM_ENABLED)
                // Wait for the async USB setup task to complete before starting
                // the webserver.  This is non-blocking in the sense that the SPI
                // slave and SD card are already running while we wait here.
                if (!g_usbReady)
                {
                    // USB task still running — skip this iteration, try next loop.
                    ++loopCount;
                    vTaskDelay(10);
                    continue;
                }
                // USB NCM network + lwIP netif are now ready.
                ESP_LOGW(MAINTAG, "Starting webserver on USB NCM.");
                wifi->startWebserver();
#endif

#if defined(CONFIG_IF_WIFI_ENABLED)
                // Start WiFi (AP or Client mode). When USB NCM has already started
                // the webserver, the WiFi event handlers detect that server != NULL
                // and skip the redundant startWebserver() call.
                if (g_wifiEnabled) {
                    ESP_LOGW(MAINTAG, "Starting WiFi (loopCount=%d).", loopCount);
                    wifi->run();
                } else {
                    ESP_LOGW(MAINTAG, "WiFi disabled by config (wifi_enable=0).");
                }
#endif
                wifiStarted = true;
            }

            // Sleep, not much to be done other than look at event flags.
            vTaskDelay(10);
        }

        // Lost in space.... this thread is no longer required!
    }

#ifdef __cplusplus
}
#endif
