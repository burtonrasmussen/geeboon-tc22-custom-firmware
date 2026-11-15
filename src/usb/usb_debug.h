/**
 * @file usb_debug.h
 * @brief Interrupt-driven USBD CDC ACM debug channel (TC22 v1.32).
 *
 * GD32F303RET6 classic USBD at 0x40005C00, IRQ 20 (vector 36). The control
 * and enumeration path runs in USB_LP_CAN1_RX0_IRQHandler(); usb_debug_poll()
 * moves bulk data from the 1 ms communication task. No VTOR change and no
 * bootloader interaction.
 */

#ifndef TC22_USB_DEBUG_H
#define TC22_USB_DEBUG_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One-time USBD clock/reset/pin/device initialisation. Must be called from
 *  task context after Clock_Init(); it yields while the PHY settles. */
void usb_debug_init(void);

/** Service the CDC bulk data path. Call exactly once per 1 ms from the
 *  communication task; enumeration itself is interrupt-driven. */
void usb_debug_poll(void);

/** Enqueue a NUL-terminated string for the CDC bulk IN endpoint.
 *  Non-blocking; bytes are dropped (and counted) if the ring is full.
 *  Single-producer: call from the communication task only. */
void usb_debug_write(const char *text);

/** Enqueue raw bytes. Returns 1 if the whole block fit, 0 if dropped.
 *  Non-blocking; single-producer (communication task). */
int usb_debug_write_bytes(const uint8_t *data, uint16_t len);

/** Free bytes in the TX ring. */
uint16_t usb_debug_tx_free(void);

/** Copy received bulk-OUT bytes out of the RX ring. Returns the count copied.
 *  Single-consumer (communication task). */
uint16_t usb_debug_read_bytes(uint8_t *dst, uint16_t max);

/** Bytes dropped because the TX/RX ring was full. */
uint32_t usb_debug_tx_dropped(void);
uint32_t usb_debug_rx_dropped(void);

/** Non-zero once usb_debug_init() has completed. */
int usb_debug_is_initialized(void);

/** Non-zero once the host has selected the CDC configuration. */
int usb_debug_is_configured(void);

#ifdef __cplusplus
}
#endif

#endif /* TC22_USB_DEBUG_H */
