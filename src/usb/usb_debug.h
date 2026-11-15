/**
 * @file usb_debug.h
 * @brief Polled USBFS CDC ACM debug channel (TC22 v1.32 Phase 1).
 *
 * The USBFS interrupt is deliberately never enabled in the NVIC: the vendor
 * device stack runs from usb_debug_poll() in the 1 ms communication task.
 * No VTOR change, no vector-table change and no bootloader interaction.
 */

#ifndef TC22_USB_DEBUG_H
#define TC22_USB_DEBUG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One-time USBFS clock/reset/pin/device initialisation. Must be called from
 *  task context after Clock_Init(); it yields while the PHY settles. */
void usb_debug_init(void);

/** Service USBFS. Call exactly once per 1 ms from the communication task. */
void usb_debug_poll(void);

/** Enqueue a NUL-terminated string for the CDC bulk IN endpoint.
 *  Non-blocking; bytes are dropped (and counted) if the ring is full.
 *  Single-producer: call from the communication task only. */
void usb_debug_write(const char *text);

/** Bytes dropped because the TX ring was full. */
uint32_t usb_debug_tx_dropped(void);

/** Received bytes dropped because the echo path found the TX ring full. */
uint32_t usb_debug_rx_dropped(void);

/** Non-zero once the host has selected the CDC configuration. */
int usb_debug_is_configured(void);

#ifdef __cplusplus
}
#endif

#endif /* TC22_USB_DEBUG_H */
