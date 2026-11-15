/*!
    \file    usbd_conf.h
    \brief   USB device configuration for the TC22 CDC ACM debug port

    Adapted from the GD32F30x USBD CDC ACM example (V2.1.2, BSD-3-Clause).
    Copyright (c) 2020, GigaDevice Semiconductor Inc.
    SPDX-License-Identifier: BSD-3-Clause
*/

#ifndef __USBD_CONF_H
#define __USBD_CONF_H

#include "usb_conf.h"

#define USBD_CFG_MAX_NUM                    1U
#define USBD_ITF_MAX_NUM                    1U

#define CDC_COM_INTERFACE                   0U

/* Endpoint map used by the TC22 debug port. */
#define CDC_CMD_EP                          EP_IN(2U)   /* interrupt IN (unused) */
#define CDC_IN_EP                           EP_IN(1U)   /* bulk IN  */
#define CDC_OUT_EP                          EP_OUT(3U)  /* bulk OUT */

/* PMA offsets in bytes. 64-byte bulk endpoints; the command endpoint only
 * needs 8 bytes but reserves one 64-byte block to keep the layout simple.
 * 0x40..0x180 = 384 bytes of the 512-byte PMA. */
#define EP0_RX_ADDR                         (0x40U)
#define EP0_TX_ADDR                         (0x80U)
#define INT_TX_ADDR                         (0xC0U)
#define BULK_RX_ADDR                        (0x100U)
#define BULK_TX_ADDR                        (0x140U)

#define CDC_ACM_CMD_PACKET_SIZE             8U
#define CDC_ACM_DATA_PACKET_SIZE            64U

/* Endpoint count: EP1 IN, EP2 IN, EP3 OUT plus control EP0. */
#define EP_COUNT                            4U

#define USB_STRING_COUNT                    4U

/* Buffer descriptor table at the start of the PMA. */
#define BTABLE_OFFSET                       (0x0000U)

/* Compatibility aliases used by the debug transport. */
#define CDC_DATA_IN_EP                      CDC_IN_EP
#define CDC_DATA_OUT_EP                     CDC_OUT_EP
#define USB_CDC_DATA_PACKET_SIZE            CDC_ACM_DATA_PACKET_SIZE

#endif /* __USBD_CONF_H */
