/*!
    \file    usb_conf.h
    \brief   Minimal, SPL-free USB core configuration for the TC22 USB debug port

    Adapted from the GD32F10x USBFS library example
    (Firmware/GD32F10x_usbfs_library, V2.2.2, BSD-3-Clause).
    The original file pulled in gd32f10x.h and gd32f10x_eval.h; this build uses
    direct register accesses (see src/usb/usb_debug.c) and therefore keeps the
    vendor driver independent of the GD32 standard peripheral library.

    Copyright (c) 2020, GigaDevice Semiconductor Inc.
    SPDX-License-Identifier: BSD-3-Clause
*/

#ifndef __USB_CONF_H
#define __USB_CONF_H

#include <stdint.h>
#include <stddef.h>

/* Compiler abstractions normally provided by core_cm3.h / gd32f10x.h. */
#ifndef __IO
#define __IO volatile
#endif
#ifndef __STATIC_INLINE
#define __STATIC_INLINE static inline
#endif
#ifndef __packed
#define __packed __attribute__((__packed__))
#endif
#ifndef __ALIGN_BEGIN
#define __ALIGN_BEGIN
#endif
#ifndef __ALIGN_END
#define __ALIGN_END
#endif
#ifndef NULL
#define NULL ((void *)0)
#endif

/* Bit helpers normally supplied by gd32f10x.h. */
#ifndef BIT
#define BIT(x)                      ((uint32_t)1U << (x))
#endif
#ifndef BITS
#define BITS(start, end)            ((0xFFFFFFFFUL << (start)) & (0xFFFFFFFFUL >> (31U - (end))))
#endif

/* USB FS core, embedded PHY, device mode only. */
#define USE_USB_FS
#ifdef USE_USB_FS
#define USB_FS_CORE
#endif

#define USE_DEVICE_MODE

/* USB Core and PHY interface configuration. */
#define USB_SOF_OUTPUT              1
#define USB_LOW_POWER               0

/* VBUS sensing is not wired on the TC22; attach unconditionally. */
/* #define VBUS_SENSING_ENABLED */

/* FIFO sizes (words). RX 128 + TX0 64 + TX1 128 = 320, the USBFS maximum.
 * TX2/TX3 stay at zero because the CDC command endpoint is never used for data
 * and the bulk OUT endpoint uses the shared RX FIFO. */
#ifdef USB_FS_CORE
#define RX_FIFO_FS_SIZE             128
#define TX0_FIFO_FS_SIZE            64
#define TX1_FIFO_FS_SIZE            128
#define TX2_FIFO_FS_SIZE            0
#define TX3_FIFO_FS_SIZE            0
#endif /* USB_FS_CORE */

#endif /* __USB_CONF_H */
