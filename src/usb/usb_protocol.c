/**
 * @file usb_protocol.c
 * @brief COBS-framed USB debug protocol (v1.32).
 */

#include "usb_protocol.h"
#include "usb_debug.h"
#include "tc22_hw.h"

#include <stddef.h>
#include <string.h>

extern uint8_t Tool_GetState(void);
extern void BKP_WriteBootFlag(uint16_t val);
extern void Flash_MarkDirty(void);

#define BOOT_MAGIC 0xEEEEU

_Static_assert(sizeof(usb_snapshot_t) == 36U, "snapshot wire size");
_Static_assert(sizeof(usb_exp_sample_t) == 38U, "experiment sample wire size");

typedef struct {
    uint16_t rx_enc_len;
    uint16_t tx_seq;
    uint16_t stream_rate;
    uint16_t stream_mask;
    uint32_t ms;
    uint32_t next_stream_ms;
    uint32_t boot_at_ms;
    uint8_t  boot_pending;
    uint8_t  pad[3];
    uint32_t rx_frames;
    uint32_t tx_frames;
    uint32_t bad_frames;
    uint16_t loop_saved_hz;
    uint16_t loop_saved_active;
    uint16_t loop_override_hz;
    uint32_t loop_until_ms;
    uint8_t  loop_override;
    uint8_t  loop_pad[3];
    uint8_t  rx_enc[USB_FRAME_MAX + 2U];
    uint8_t  rx_frame[USB_FRAME_MAX];
    uint8_t  tx_frame[USB_FRAME_MAX];
    uint8_t  tx_enc[USB_FRAME_MAX + 2U];
} usb_protocol_state_t;

static usb_protocol_state_t g_proto __attribute__((section(".usb_bss")));

static uint16_t crc16_ccitt(const uint8_t *data, uint16_t len)
{
    uint16_t crc = 0xFFFFU;
    uint16_t i;
    uint8_t b;

    for (i = 0U; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8U);
        for (b = 0U; b < 8U; b++) {
            if ((crc & 0x8000U) != 0U) {
                crc = (uint16_t)((crc << 1U) ^ 0x1021U);
            } else {
                crc = (uint16_t)(crc << 1U);
            }
        }
    }
    return crc;
}

static uint16_t cobs_encode(const uint8_t *in, uint16_t len, uint8_t *out)
{
    uint16_t read = 0U;
    uint16_t write = 1U;
    uint16_t code_idx = 0U;
    uint8_t code = 1U;

    while (read < len) {
        if (in[read] == 0U) {
            out[code_idx] = code;
            code = 1U;
            code_idx = write++;
            read++;
        } else {
            out[write++] = in[read++];
            code++;
            if (code == 0xFFU) {
                out[code_idx] = code;
                code = 1U;
                code_idx = write++;
            }
        }
    }
    out[code_idx] = code;
    return write;
}

static uint16_t cobs_decode(const uint8_t *in, uint16_t len, uint8_t *out)
{
    uint16_t i = 0U;
    uint16_t o = 0U;

    while (i < len) {
        uint8_t code = in[i++];
        uint8_t j;
        if (code == 0U) {
            return 0U;
        }
        for (j = 1U; j < code; j++) {
            if (i >= len || o >= USB_FRAME_MAX) {
                return 0U;
            }
            out[o++] = in[i++];
        }
        if ((code < 0xFFU) && (i < len)) {
            if (o >= USB_FRAME_MAX) {
                return 0U;
            }
            out[o++] = 0U;
        }
    }
    return o;
}

static int16_t clamp_i16(float v, float scale, int16_t lo, int16_t hi)
{
    float x = v * scale;
    if (x > (float)hi) {
        return hi;
    }
    if (x < (float)lo) {
        return lo;
    }
    return (int16_t)(x >= 0.0f ? (x + 0.5f) : (x - 0.5f));
}

static void snapshot_fill(usb_snapshot_t *s)
{
    const volatile tc22_preset_cfg_t *cfg = *(&g_preset_cfg);

    memset((void *)s, 0, sizeof(*s));
    s->ms = g_proto.ms;
    s->set_c_x10 = clamp_i16(g_master.set_temp_c, 10.0f, 0, 6000);
    s->live_c_x10 = clamp_i16(g_master.live_temp_c, 10.0f, -400, 6000);
    if (g_eff_power_watts > 6553U) {
        s->power_w_x10 = 65535U;
    } else {
        s->power_w_x10 = (uint16_t)(g_eff_power_watts * 10U);
    }
    s->duty_permille = (uint16_t)((g_master.power_permille > 1000U) ? 1000U : g_master.power_permille);
    s->current_ma = g_pulse_curr_ma;
    s->vin_mv = g_vin_off_mv;
    s->tip_mohm = g_tip_res_mohm;
    s->ambient_c_x10 = g_amb_temp_dc;
    s->mos_c_x10 = g_mos_temp_dc;
    s->pid_p_x1000 = clamp_i16(g_pid.kp, 1000.0f, -30000, 30000);
    s->pid_i_x1000 = clamp_i16(g_pid.ki, 1000.0f, -30000, 30000);
    s->pid_d_x1000 = clamp_i16(g_pid.kd, 1000.0f, -30000, 30000);
    s->pid_band_x10 = (uint16_t)clamp_i16(g_pid.pid_band, 10.0f, 0, 3000);
    s->pid_freq_hz = (cfg != NULL) ? cfg->pid_freq_hz : 0U;
    s->state = Tool_GetState();
    s->error = g_error_flags;
    s->tool = g_tip_model_idx;
    s->flags = 0U;
}

static void exp_sample_fill(usb_exp_sample_t *s)
{
    const volatile tc22_preset_cfg_t *cfg = *(&g_preset_cfg);

    memset((void *)s, 0, sizeof(*s));
    s->ms = g_proto.ms;
    s->set_c_x10 = clamp_i16(g_master.set_temp_c, 10.0f, 0, 6000);
    s->raw_c_x10 = clamp_i16(*(volatile float *)0x20000EC4U, 10.0f, -400, 6000);
    s->display_c_x10 = clamp_i16(g_master.live_temp_c, 10.0f, -400, 6000);
    s->ambient_c_x10 = g_amb_temp_dc;
    if (g_eff_power_watts > 6553U) {
        s->power_w_x10 = 65535U;
    } else {
        s->power_w_x10 = (uint16_t)(g_eff_power_watts * 10U);
    }
    s->duty_permille = (uint16_t)((g_master.power_permille > 1000U) ? 1000U : g_master.power_permille);
    s->current_ma = g_pulse_curr_ma;
    s->vin_mv = g_vin_off_mv;
    s->tip_mohm = g_tip_res_mohm;
    s->mos_c_x10 = g_mos_temp_dc;
    s->pid_freq_hz = (cfg != NULL) ? cfg->pid_freq_hz : 0U;
    s->state = Tool_GetState();
    s->error = g_error_flags;
    s->tool = g_tip_model_idx;
    s->flags = 0U;
    s->pid_p_x1000 = clamp_i16(g_pid.kp, 1000.0f, -30000, 30000);
    s->pid_i_x1000 = clamp_i16(g_pid.ki, 1000.0f, -30000, 30000);
    s->pid_d_x1000 = clamp_i16(g_pid.kd, 1000.0f, -30000, 30000);
    s->pid_band_x10 = (uint16_t)clamp_i16(g_pid.pid_band, 10.0f, 0, 3000);
}

static int proto_send(uint8_t type, const uint8_t *payload, uint16_t len)
{
    uint16_t frame_len;
    uint16_t enc_len;
    uint16_t crc;

    if (len > (USB_FRAME_MAX - 8U)) {
        return 0;
    }

    g_proto.tx_frame[0] = USB_PROTO_VERSION;
    g_proto.tx_frame[1] = type;
    g_proto.tx_frame[2] = (uint8_t)(g_proto.tx_seq & 0xFFU);
    g_proto.tx_frame[3] = (uint8_t)(g_proto.tx_seq >> 8U);
    g_proto.tx_frame[4] = (uint8_t)(len & 0xFFU);
    g_proto.tx_frame[5] = (uint8_t)(len >> 8U);
    if ((payload != NULL) && (len != 0U)) {
        memcpy(&g_proto.tx_frame[6], payload, len);
    }
    frame_len = (uint16_t)(6U + len);
    crc = crc16_ccitt(g_proto.tx_frame, frame_len);
    g_proto.tx_frame[frame_len++] = (uint8_t)(crc & 0xFFU);
    g_proto.tx_frame[frame_len++] = (uint8_t)(crc >> 8U);

    enc_len = cobs_encode(g_proto.tx_frame, frame_len, g_proto.tx_enc);
    g_proto.tx_enc[enc_len++] = 0U;
    if (usb_debug_write_bytes(g_proto.tx_enc, enc_len) == 0) {
        return 0;
    }
    g_proto.tx_seq++;
    g_proto.tx_frames++;
    return 1;
}

static void send_error(uint8_t code, const char *text)
{
    uint8_t buf[64];
    uint16_t n = 0U;
    if (text != NULL) {
        while ((text[n] != '\0') && (n < (sizeof(buf) - 1U))) {
            buf[n] = (uint8_t)text[n];
            n++;
        }
    }
    {
        uint8_t out[65];
        out[0] = code;
        if (n != 0U) {
            memcpy(&out[1], buf, n);
        }
        (void)proto_send(USB_MSG_ERROR, out, (uint16_t)(n + 1U));
    }
}

static void restore_loop(void)
{
    tc22_preset_cfg_t *cfg = (tc22_preset_cfg_t *)*(&g_preset_cfg);

    if (g_proto.loop_override == 0U) {
        return;
    }
    if (cfg != NULL) {
        cfg->pid_freq_hz = g_proto.loop_saved_hz;
    }
    *(volatile uint16_t *)0x20001A74U = g_proto.loop_saved_active;
    g_proto.loop_override = 0U;
    g_proto.stream_rate = 0U;
    g_proto.loop_override_hz = 0U;
}

static int apply_loop(uint16_t hz, uint16_t seconds)
{
    tc22_preset_cfg_t *cfg = (tc22_preset_cfg_t *)*(&g_preset_cfg);

    if (hz == 0U) {
        restore_loop();
        return 1;
    }
    if ((cfg == NULL) || (hz < USB_LOOP_MIN_HZ) || (hz > USB_LOOP_MAX_HZ)) {
        return 0;
    }
    if (g_proto.loop_override == 0U) {
        g_proto.loop_saved_hz = cfg->pid_freq_hz;
        g_proto.loop_saved_active = *(volatile uint16_t *)0x20001A74U;
    }
    cfg->pid_freq_hz = hz;
    *(volatile uint16_t *)0x20001A74U = hz;
    g_proto.loop_override = 1U;
    g_proto.loop_override_hz = hz;
    if ((seconds == 0U) || (seconds > 300U)) {
        seconds = 300U;
    }
    g_proto.loop_until_ms = g_proto.ms + ((uint32_t)seconds * 1000U);
    return 1;
}

static void send_mark(const uint8_t *p, uint16_t len)
{
    uint8_t out[80];
    uint16_t n = 0U;
    uint16_t i;

    out[n++] = (uint8_t)(g_proto.ms & 0xFFU);
    out[n++] = (uint8_t)(g_proto.ms >> 8U);
    out[n++] = (uint8_t)(g_proto.ms >> 16U);
    out[n++] = (uint8_t)(g_proto.ms >> 24U);
    for (i = 0U; (i < len) && (n < sizeof(out)); i++) {
        out[n++] = p[i];
    }
    (void)proto_send(USB_MSG_MARK, out, n);
}

static void send_hello_ack(void)
{
    uint8_t p[16];
    uint16_t n = 0U;
    uint32_t caps = USB_CAP_SNAPSHOT | USB_CAP_STREAM | USB_CAP_BOOT |
                    USB_CAP_SETTINGS | USB_CAP_EXPERIMENT;
    uint16_t v;

    v = 0x0132U; p[n++] = (uint8_t)v; p[n++] = (uint8_t)(v >> 8U);
    v = USB_PROTO_VERSION; p[n++] = (uint8_t)v; p[n++] = (uint8_t)(v >> 8U);
    v = USB_FRAME_MAX; p[n++] = (uint8_t)v; p[n++] = (uint8_t)(v >> 8U);
    p[n++] = (uint8_t)caps; p[n++] = (uint8_t)(caps >> 8U);
    p[n++] = (uint8_t)(caps >> 16U); p[n++] = (uint8_t)(caps >> 24U);
    v = USB_TX_RING_SIZE; p[n++] = (uint8_t)v; p[n++] = (uint8_t)(v >> 8U);
    v = USB_RX_RING_SIZE; p[n++] = (uint8_t)v; p[n++] = (uint8_t)(v >> 8U);
    (void)proto_send(USB_MSG_HELLO_ACK, p, n);
}

static void send_info(void)
{
    uint8_t p[40];
    uint16_t n = 0U;
    uint16_t v;
    const uint8_t *uid = (const uint8_t *)0x1FFFF7E8U;
    uint8_t i;

    v = 0x0132U; p[n++] = (uint8_t)v; p[n++] = (uint8_t)(v >> 8U);
    v = *(volatile uint16_t *)0x20000560U; p[n++] = (uint8_t)v; p[n++] = (uint8_t)(v >> 8U);
    v = *(volatile uint16_t *)0x20000562U; p[n++] = (uint8_t)v; p[n++] = (uint8_t)(v >> 8U);
    v = USB_PROTO_VERSION; p[n++] = (uint8_t)v; p[n++] = (uint8_t)(v >> 8U);
    p[n++] = (uint8_t)(USB_FRAME_MAX & 0xFFU);
    p[n++] = (uint8_t)(USB_FRAME_MAX >> 8U);
    p[n++] = (uint8_t)(USB_TX_RING_SIZE & 0xFFU);
    p[n++] = (uint8_t)(USB_TX_RING_SIZE >> 8U);
    p[n++] = (uint8_t)(USB_RX_RING_SIZE & 0xFFU);
    p[n++] = (uint8_t)(USB_RX_RING_SIZE >> 8U);
    for (i = 0U; i < 12U; i++) {
        p[n++] = uid[i];
    }
    (void)proto_send(USB_MSG_INFO, p, n);
}

static void send_snapshot(uint8_t type)
{
    usb_snapshot_t s;
    snapshot_fill(&s);
    (void)proto_send(type, (const uint8_t *)&s, (uint16_t)sizeof(s));
}

static void send_exp_sample(void)
{
    usb_exp_sample_t s;
    exp_sample_fill(&s);
    (void)proto_send(USB_MSG_EXP_SAMPLE, (const uint8_t *)&s,
                     (uint16_t)sizeof(s));
}

static void do_boot(uint8_t reply)
{
    if (reply != 0U) {
        (void)proto_send(USB_MSG_BOOT_ACK, NULL, 0U);
    }
    g_proto.boot_pending = 1U;
    g_proto.boot_at_ms = g_proto.ms + 50U;
}

static void handle_frame(uint8_t type, const uint8_t *p, uint16_t len)
{
    switch (type) {
    case USB_MSG_HELLO:
        send_hello_ack();
        break;
    case USB_MSG_GET_INFO:
        send_info();
        break;
    case USB_MSG_GET_SNAPSHOT:
        send_snapshot(USB_MSG_SNAPSHOT);
        break;
    case USB_MSG_SET_STREAM:
        if (len >= 2U) {
            uint16_t rate = (uint16_t)(p[0] | ((uint16_t)p[1] << 8U));
            if (rate > USB_STREAM_MAX_HZ) {
                rate = USB_STREAM_MAX_HZ;
            }
            g_proto.stream_rate = rate;
            if (len >= 4U) {
                g_proto.stream_mask = (uint16_t)(p[2] | ((uint16_t)p[3] << 8U));
            }
            g_proto.next_stream_ms = g_proto.ms;
            {
                uint8_t ack[2];
                ack[0] = (uint8_t)(rate & 0xFFU);
                ack[1] = (uint8_t)(rate >> 8U);
                (void)proto_send(USB_MSG_STREAM_ACK, ack, 2U);
            }
        } else {
            send_error(1U, "SET_STREAM length");
        }
        break;
    case USB_MSG_CMD:
        if (len == 0U) {
            send_error(1U, "CMD length");
        } else if (p[0] == USB_CMD_BOOT) {
            do_boot(1U);
        } else if (p[0] == USB_CMD_SAVE_SETTINGS) {
            Flash_MarkDirty();
            (void)proto_send(USB_MSG_CMD_ACK, &p[0], 1U);
        } else if (p[0] == USB_CMD_SET_LOOP) {
            if (len < 2U) {
                send_error(1U, "SET_LOOP length");
            } else {
                uint16_t hz = (uint16_t)(p[1] | ((uint16_t)p[2] << 8U));
                uint16_t sec = (len >= 5U) ? (uint16_t)(p[3] | ((uint16_t)p[4] << 8U)) : 300U;
                if (apply_loop(hz, sec) != 0) {
                    uint8_t ack[3];
                    ack[0] = USB_CMD_SET_LOOP;
                    ack[1] = (uint8_t)(hz & 0xFFU);
                    ack[2] = (uint8_t)(hz >> 8U);
                    (void)proto_send(USB_MSG_CMD_ACK, ack, 3U);
                } else {
                    send_error(4U, "loop rate unsupported");
                }
            }
        } else if (p[0] == USB_CMD_MARK) {
            send_mark(&p[1], (uint16_t)(len - 1U));
        } else {
            send_error(2U, "CMD unsupported");
        }
        break;
    case USB_MSG_BOOT:
        do_boot(1U);
        break;
    case USB_MSG_PING:
        (void)proto_send(USB_MSG_PONG, p, len);
        break;
    default:
        send_error(3U, "message unsupported");
        break;
    }
}

static void feed_rx(uint8_t byte)
{
    if (byte == 0U) {
        if (g_proto.rx_enc_len != 0U) {
            uint16_t n = cobs_decode(g_proto.rx_enc, g_proto.rx_enc_len,
                                     g_proto.rx_frame);
            g_proto.rx_enc_len = 0U;
            if ((n >= 8U) && (g_proto.rx_frame[0] == USB_PROTO_VERSION)) {
                uint16_t len = (uint16_t)(g_proto.rx_frame[4] |
                                          ((uint16_t)g_proto.rx_frame[5] << 8U));
                if ((len <= (USB_FRAME_MAX - 8U)) &&
                    (n == (uint16_t)(len + 8U))) {
                    uint16_t crc = (uint16_t)(g_proto.rx_frame[6U + len] |
                                              ((uint16_t)g_proto.rx_frame[7U + len] << 8U));
                    if (crc == crc16_ccitt(g_proto.rx_frame, (uint16_t)(6U + len))) {
                        g_proto.rx_frames++;
                        handle_frame(g_proto.rx_frame[1], &g_proto.rx_frame[6], len);
                    } else {
                        g_proto.bad_frames++;
                    }
                } else {
                    g_proto.bad_frames++;
                }
            } else {
                g_proto.bad_frames++;
            }
        }
    } else if (g_proto.rx_enc_len < sizeof(g_proto.rx_enc)) {
        g_proto.rx_enc[g_proto.rx_enc_len++] = byte;
    } else {
        g_proto.rx_enc_len = 0U;
        g_proto.bad_frames++;
    }
}

void usb_protocol_init(void)
{
    memset(&g_proto, 0, sizeof(g_proto));
}

void usb_protocol_poll(void)
{
    uint8_t buf[64];
    uint16_t n;
    uint16_t i;

    /* Before USB init, .usb_bss contains dirty SRAM. Never inspect the
     * override state until usb_protocol_init() has cleared it. */
    if (usb_debug_is_initialized() == 0) {
        return;
    }
    if (usb_debug_is_configured() == 0) {
        if (g_proto.loop_override != 0U) {
            restore_loop();
        }
        return;
    }

    g_proto.ms++;

    if ((g_proto.loop_override != 0U) && (g_proto.ms >= g_proto.loop_until_ms)) {
        restore_loop();
    }

    n = usb_debug_read_bytes(buf, sizeof(buf));
    for (i = 0U; i < n; i++) {
        feed_rx(buf[i]);
    }

    if (g_proto.boot_pending != 0U) {
        if (g_proto.ms >= g_proto.boot_at_ms) {
            BKP_WriteBootFlag(BOOT_MAGIC);
            __asm volatile ("dsb sy");
            *(volatile uint32_t *)0xE000ED0CU =
                (*(volatile uint32_t *)0xE000ED0CU & 0x700U) | 0x05FA0004U;
            __asm volatile ("dsb sy");
            for (;;) {
            }
        }
        return;
    }

    if ((g_proto.stream_rate != 0U) &&
        (g_proto.ms >= g_proto.next_stream_ms)) {
        if ((g_proto.stream_mask & USB_STREAM_MASK_EXP) != 0U) {
            send_exp_sample();
        } else {
            send_snapshot(USB_MSG_STREAM);
        }
        g_proto.next_stream_ms = g_proto.ms + (1000U / g_proto.stream_rate);
        if (g_proto.next_stream_ms <= g_proto.ms) {
            g_proto.next_stream_ms = g_proto.ms + 1U;
        }
    }
}

void usb_protocol_log(uint8_t level, const char *text)
{
    uint8_t p[96];
    uint16_t n = 1U;

    if (text == NULL) {
        return;
    }
    p[0] = level;
    while ((text[n - 1U] != '\0') && (n < (sizeof(p) - 1U))) {
        p[n] = (uint8_t)text[n - 1U];
        n++;
    }
    (void)proto_send(USB_MSG_LOG, p, n);
}
