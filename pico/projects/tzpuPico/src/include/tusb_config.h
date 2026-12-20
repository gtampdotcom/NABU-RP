#ifndef _TUSB_CONFIG_H_
#define _TUSB_CONFIG_H_

#ifdef __cplusplus
extern "C"
{
#endif

#define CFG_TUD_ENABLED (1)

// Legacy RHPORT configuration
#define CFG_TUSB_RHPORT0_MODE (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)
#ifndef BOARD_TUD_RHPORT
#define BOARD_TUD_RHPORT (0)
#endif
// end legacy RHPORT

//------------------------
// DEVICE CONFIGURATION //
//------------------------

// Enable 4 CDC classes: 0 = debug/UART0, 1 = ESP32/dbgsh, 2 = virtual RS-232C card channel A,
// 3 = virtual RS-232C card channel B (MZ-8BIO3 / MZ-1E24).
#define CFG_TUD_CDC (5)
// Set CDC FIFO buffer sizes
#define CFG_TUD_CDC_RX_BUFSIZE (64)
#define CFG_TUD_CDC_TX_BUFSIZE (64)
#define CFG_TUD_CDC_EP_BUFSIZE (64)

#ifndef CFG_TUD_ENDPOINT0_SIZE
#define CFG_TUD_ENDPOINT0_SIZE (64)
#endif

    void usbdSerialInit(void);

#ifdef __cplusplus
}
#endif

#endif /* _TUSB_CONFIG_H_ */
