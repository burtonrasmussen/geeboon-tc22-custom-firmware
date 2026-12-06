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
#define USB_CMD_CFG_READ        0x03U
#define USB_CMD_CFG_WRITE       0x04U
#define USB_CMD_PID_BASE        0x10U
#define USB_CMD_PID_STEP        0x10U
#define USB_CMD_PID_RELAY       0x11U
#define USB_CMD_PID_GAINS       0x12U
#define USB_CMD_PID_FAST        0x13U
#define USB_CMD_PID_DOB         0x14U
#define USB_CMD_TIP_BASE        0x20U
#define USB_CMD_TIP_PING        0x20U
#define USB_CMD_SET_LOOP        0x30U
#define USB_CMD_MARK            0x31U
#define USB_CMD_BENCH_ABORT     0x32U
#define USB_CMD_BENCH_DOCK      0x33U

/* Experiment sample flags byte (usb_exp_sample_t.flags). */
#define USB_BENCH_FLAG_MODE_MASK  0x0FU
#define USB_BENCH_MODE_IDLE       0U
#define USB_BENCH_MODE_HOLD_ZERO  1U
#define USB_BENCH_MODE_PING_PRE   2U
#define USB_BENCH_MODE_PING_HEAT  3U
#define USB_BENCH_MODE_PING_COOL  4U
#define USB_BENCH_MODE_PID_STEP   5U
#define USB_BENCH_MODE_PID_RELAY  6U
#define USB_BENCH_MODE_FAST_PID   7U
#define USB_BENCH_MODE_DOB_FF     8U
#define USB_BENCH_FLAG_DOCK_OVR   (1U << 4)
#define USB_BENCH_FLAG_ABORTED    (1U << 7)

/* Hard firmware safety limits for USB bench routines. */
#define USB_BENCH_PING_MAX_START_C_X10  450   /* 45.0 C max starting temp */
#define USB_BENCH_PING_HARD_CAP_C_X10   650   /* 65.0 C hard cutoff during ping */
#define USB_BENCH_PID_HARD_CAP_C        320U  /* 320 C max bench setpoint / relay cap */
#define USB_BENCH_PID_OVERHEAT_C        335.0f
#define USB_BENCH_MAX_TIMEOUT_S         300U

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

/* Called from Task_ControlLoop immediately before Tool_StateMachine(). */
void usb_bench_pre_state_machine(void);

/* Called from TIM1 CC3 ISR (Heater_SetPWM). Returns non-zero if *duty_out
 * was overridden by an active bench routine. */
int usb_bench_control_hook(uint16_t *duty_out);

/* Optional application log line (type LOG). Not used by the base transport. */
void usb_protocol_log(uint8_t level, const char *text);

#endif /* TC22_USB_PROTOCOL_H */
