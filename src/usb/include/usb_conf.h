/*!
    \file    usb_conf.h
    \brief   Minimal, SPL-free USBD configuration for the TC22 USB debug port

    Adapted from the GD32F30x USBD library and the
    Examples/USBD/cdc_acm example (GD32F30x Firmware Library V2.1.2,
    usbd_lld V3.0.0, BSD-3-Clause).
    The original usbd_conf.h pulled in gd32f30x.h and gd32f303e_eval.h; this
    build uses direct register accesses (see src/usb/usb_debug.c) and keeps the
    vendor driver independent of the GD32 standard peripheral library.

    Copyright (c) 2020, GigaDevice Semiconductor Inc.
    SPDX-License-Identifier: BSD-3-Clause
*/

#ifndef __USB_CONF_H
#define __USB_CONF_H

#include <stdint.h>
#include <stddef.h>

/* Compiler abstractions normally provided by core_cm3.h / gd32f30x.h. */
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

/* Bit helpers normally supplied by gd32f30x.h. */
#ifndef BIT
#define BIT(x)                      ((uint32_t)1U << (x))
#endif
#ifndef BITS
#define BITS(start, end)            ((0xFFFFFFFFUL << (start)) & (0xFFFFFFFFUL >> (31U - (end))))
#endif
#ifndef REG32
#define REG32(addr)                 (*(volatile uint32_t *)(uintptr_t)(addr))
#endif

/* GD32F30x HD (GD32F303RET6) classic USB device controller.
 * USBD is a full-speed *device* peripheral at 0x40005C00 with IRQ 20.
 * The GD32F30x_CL-only USBFS OTG core at 0x50000000 / IRQ 67 is NOT used. */
#define USBD_BASE                   0x40005C00U
#define USBD_RAM_BASE               0x40006000U  /* 512-byte packet memory (PMA) */

/* Minimal SPL types used by the vendor low-level driver. */
typedef enum { RESET = 0, SET = 1 } FlagStatus;
typedef enum { ERROR = 0, SUCCESS = 1 } ErrStatus;

#endif /* __USB_CONF_H */
