/*!
    \file    usbd_conf.h
    \brief   USB device configuration for the TC22 CDC ACM debug port

    Adapted from the GD32F10x USBFS CDC ACM example.
    Copyright (c) 2020, GigaDevice Semiconductor Inc.
    SPDX-License-Identifier: BSD-3-Clause
*/

#ifndef __USBD_CONF_H
#define __USBD_CONF_H

#include "usb_conf.h"

#define USBD_CFG_MAX_NUM                    1
#define USBD_ITF_MAX_NUM                    1

#define CDC_COM_INTERFACE                   0

#define USB_STR_DESC_MAX_SIZE               255

#define CDC_DATA_IN_EP                      EP1_IN  /* bulk IN  */
#define CDC_DATA_OUT_EP                     EP3_OUT /* bulk OUT */
#define CDC_CMD_EP                          EP2_IN  /* interrupt IN (unused) */

#define USB_STRING_COUNT                    4U

#define USB_CDC_CMD_PACKET_SIZE             8

/* The vendor reference keeps a 2048-byte application ring here; the TC22 does
 * not use the reference echo loop, so only the compile-time symbol remains. */
#define APP_RX_DATA_SIZE                    128

/* Bulk packet size is 32, not 64: the stock task set leaves no FreeRTOS heap
 * headroom and static RAM after .bss is only 380 bytes (plus a 120-byte
 * linker gap). 32-byte packets still enumerate as a normal CDC ACM port and
 * are sufficient for the Phase 1 banner/echo bring-up. */
#define USB_CDC_DATA_PACKET_SIZE            32
#define CDC_IN_FRAME_INTERVAL               5

#endif /* __USBD_CONF_H */
