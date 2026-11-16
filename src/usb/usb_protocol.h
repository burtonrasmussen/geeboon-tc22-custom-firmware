/**
 * @file usb_protocol.h
 * @brief Versioned TC22 USB debug protocol over CDC ACM.
 *
 * Transport: COBS-framed binary messages, 0x00 delimiter. Frame payload:
 *   [version=1][type][seq:u16][len:u16][payload...][crc16-CCITT]
 * CRC covers the six header bytes plus payload. Little-endian integers.
 *
 * The transport is deliberately independent of the current command set:
 * new CMD IDs and message types can be added without changing framing.
 */

#ifndef TC22_USB_PROTOCOL_H
#define TC22_USB_PROTOCOL_H

#include <stdint.h>

#define USB_PROTO_VERSION       1U
#define USB_FRAME_MAX           512U
#define USB_TX_RING_SIZE        4096U
#define USB_RX_RING_SIZE        1024U

/* Message types. Responses use bit 7. */
enum {
    USB_MSG_HELLO       = 0x01,
    USB_MSG_HELLO_ACK   = 0x81,
    USB_MSG_GET_INFO    = 0x02,
    USB_MSG_INFO        = 0x82,
    USB_MSG_GET_SNAPSHOT= 0x03,
    USB_MSG_SNAPSHOT    = 0x83,
    USB_MSG_SET_STREAM  = 0x04,
    USB_MSG_STREAM_ACK  = 0x84,
    USB_MSG_STREAM      = 0x85,
    USB_MSG_CMD         = 0x06,
    USB_MSG_CMD_ACK     = 0x86,
    USB_MSG_PING        = 0x07,
    USB_MSG_PONG        = 0x87,
    USB_MSG_BOOT        = 0x08,
    USB_MSG_BOOT_ACK    = 0x88,
    USB_MSG_EXP_SAMPLE  = 0x8A,
    USB_MSG_LOG         = 0x09,
    USB_MSG_MARK        = 0x0A,
    USB_MSG_ERROR       = 0xFF
};

/* Capability bits reported in HELLO_ACK/INFO. PID/tip bits are reserved for
 * the next layers; the transport does not need to change to use them. */
#define USB_CAP_SNAPSHOT        (1UL << 0)
#define USB_CAP_STREAM          (1UL << 1)
#define USB_CAP_BOOT            (1UL << 2)
#define USB_CAP_SETTINGS        (1UL << 3)
#define USB_CAP_PID             (1UL << 4)
#define USB_CAP_TIP_ID          (1UL << 5)
#define USB_CAP_EXPERIMENT      (1UL << 6)

/* Reserved CMD IDs. */
#define USB_CMD_BOOT            0x01U
#define USB_CMD_SAVE_SETTINGS   0x02U
#define USB_CMD_PID_BASE        0x10U
#define USB_CMD_TIP_BASE        0x20U
#define USB_CMD_SET_LOOP        0x30U
#define USB_CMD_MARK            0x31U

#define USB_STREAM_MAX_HZ      373U
#define USB_STREAM_MASK_EXP    0x0001U
#define USB_LOOP_MAX_HZ        373U
#define USB_LOOP_MIN_HZ        50U

typedef struct __attribute__((packed)) {
    uint32_t ms;
    int16_t  set_c_x10;
    int16_t  live_c_x10;
    uint16_t power_w_x10;
    uint16_t duty_permille;
    uint16_t current_ma;
    uint16_t vin_mv;
    uint16_t tip_mohm;
    int16_t  ambient_c_x10;
    int16_t  mos_c_x10;
    int16_t  pid_p_x1000;
    int16_t  pid_i_x1000;
    int16_t  pid_d_x1000;
    uint16_t pid_band_x10;
    uint16_t pid_freq_hz;
    uint8_t  state;
    uint8_t  error;
    uint8_t  tool;
    uint8_t  flags;
} usb_snapshot_t;

typedef struct __attribute__((packed)) {
    uint32_t ms;
    int16_t  set_c_x10;
    int16_t  raw_c_x10;       /* PID feedback (unfiltered combined TC) */
    int16_t  display_c_x10;   /* filtered UI/graph temperature */
    int16_t  ambient_c_x10;   /* cold-junction NTC */
    uint16_t power_w_x10;     /* filtered effective power */
    uint16_t duty_permille;
    uint16_t current_ma;
    uint16_t vin_mv;
    uint16_t tip_mohm;
    int16_t  mos_c_x10;
    uint16_t pid_freq_hz;
    uint8_t  state;
    uint8_t  error;
    uint8_t  tool;
    uint8_t  flags;
    int16_t  pid_p_x1000;
    int16_t  pid_i_x1000;
    int16_t  pid_d_x1000;
    uint16_t pid_band_x10;
} usb_exp_sample_t;

void usb_protocol_init(void);
void usb_protocol_poll(void);

/* Optional application log line (type LOG). Not used by the base transport. */
void usb_protocol_log(uint8_t level, const char *text);

#endif /* TC22_USB_PROTOCOL_H */
