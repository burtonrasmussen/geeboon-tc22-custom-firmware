/**
 * @file usb_protocol.c
 * @brief COBS-framed USB debug protocol (v1.32).
 */

#pragma GCC optimize("Os")
#include "usb_protocol.h"
#include "usb_debug.h"
#include "tc22_hw.h"
#include "tip_ctrl.h"

extern void Flash_MarkDirty(void);

#include <stddef.h>
#include <string.h>

extern uint8_t Tool_GetState(void);
extern void Tool_SetState(uint8_t state);
extern void BKP_WriteBootFlag(uint16_t val);
extern void Flash_MarkDirty(void);

#define BOOT_MAGIC 0xEEEEU
#define BENCH_EV_RING_SIZE 8U

_Static_assert(sizeof(usb_snapshot_t) == 36U, "snapshot wire size");
_Static_assert(sizeof(usb_exp_sample_t) == 38U, "experiment sample wire size");

typedef struct {
    uint32_t ms;
    char     label[16];
} bench_event_t;

typedef struct {
    volatile uint8_t  mode;
    volatile uint8_t  dock_override;
    volatile uint8_t  aborted;
    volatile uint8_t  set_saved;
    uint16_t          saved_set_temp;
    uint16_t          saved_prev_set_temp;
    uint32_t          dock_until_ms;
    uint32_t          step_until_ms;
    /* Thermal ping parameters (ISR-owned once mode enters PING_*) */
    uint16_t          ping_duty;
    uint16_t          ping_heat_ticks;
    uint16_t          ping_cool_ticks;
    uint16_t          ticks_rem;
    float             ping_max_c;
    /* PID step marker pending flag */
    volatile uint8_t  step_mark_pending;
    char              step_label[16];
    /* Relay parameters (ISR-owned once mode == PID_RELAY) */
    float             relay_target_c;
    float             relay_hyst_c;
    float             relay_max_c;
    uint16_t          relay_duty_high;
    uint8_t           relay_is_high;
    uint8_t           relay_saw_rise;
    uint8_t           relay_cycles_done;
    uint8_t           relay_cycles_target;
    uint8_t           overheat_cnt;
    uint8_t           gains_saved;
    uint32_t          relay_ticks_rem;
    float             saved_p;
    float             saved_i;
    float             saved_d;
    /* v1.33 Fast PID (no target ramp, derivative-on-measurement, clamping AW) */
    float             fast_set_c;
    float             fast_kp;
    float             fast_ki;
    float             fast_kd;
    float             fast_tau_d;
    float             fast_i_state;
    float             fast_prev_raw_c;
    float             fast_dTdt_filt;
    uint16_t          fast_last_duty;
    uint8_t           fast_inited;
    uint8_t           dob_p_idx;
    uint32_t          fast_until_ms;
    /* v1.33 2-state Luenberger DOB + Feedforward (T_hat, q_hat) */
    float             dob_set_c;
    float             dob_c_th;
    float             dob_r_th;
    float             dob_p_max;
    float             dob_g1;
    float             dob_g2;
    float             dob_kp;
    float             dob_t_hat;
    float             dob_q_hat;
    float             dob_p_hist[3];
    uint8_t           dob_inited;
    uint8_t           dob_pad[3];
    /* Lock-free SPSC ISR -> Task_Comm event ring */
    volatile uint8_t  ev_head;
    volatile uint8_t  ev_tail;
    bench_event_t     ev_ring[BENCH_EV_RING_SIZE];
} usb_bench_state_t;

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
static usb_bench_state_t    g_bench __attribute__((section(".usb_bss")));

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
    s->flags = (uint8_t)((g_bench.mode & USB_BENCH_FLAG_MODE_MASK) |
                         (g_bench.dock_override != 0U ? USB_BENCH_FLAG_DOCK_OVR : 0U) |
                         (g_bench.aborted != 0U ? USB_BENCH_FLAG_ABORTED : 0U));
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
    }
    cfg->pid_freq_hz = hz;
    g_proto.loop_override = 1U;
    g_proto.loop_override_hz = hz;
    if ((seconds == 0U) || (seconds > 300U)) {
        seconds = 300U;
    }
    g_proto.loop_until_ms = g_proto.ms + ((uint32_t)seconds * 1000U);
    return 1;
}

static void send_mark_at(uint32_t ms, const uint8_t *p, uint16_t len)
{
    uint8_t out[80];
    uint16_t n = 0U;
    uint16_t i;

    out[n++] = (uint8_t)(ms & 0xFFU);
    out[n++] = (uint8_t)(ms >> 8U);
    out[n++] = (uint8_t)(ms >> 16U);
    out[n++] = (uint8_t)(ms >> 24U);
    for (i = 0U; (i < len) && (n < sizeof(out)); i++) {
        out[n++] = p[i];
    }
    (void)proto_send(USB_MSG_MARK, out, n);
}

static void send_mark(const uint8_t *p, uint16_t len)
{
    send_mark_at(g_proto.ms, p, len);
}

static void send_mark_str(uint32_t ms, const char *label)
{
    uint16_t len = 0U;
    while ((label[len] != '\0') && (len < 16U)) {
        len++;
    }
    send_mark_at(ms, (const uint8_t *)label, len);
}

static void bench_push_event_isr(const char *label)
{
    uint8_t head = g_bench.ev_head;
    uint8_t next = (uint8_t)((head + 1U) & (BENCH_EV_RING_SIZE - 1U));
    uint8_t i;
    if (next == g_bench.ev_tail) {
        return;
    }
    g_bench.ev_ring[head].ms = g_proto.ms;
    for (i = 0U; i < 15U && label[i] != '\0'; i++) {
        g_bench.ev_ring[head].label[i] = label[i];
    }
    g_bench.ev_ring[head].label[i] = '\0';
    __asm volatile ("" ::: "memory");
    g_bench.ev_head = next;
}

static void bench_drain_events(void)
{
    while (g_bench.ev_tail != g_bench.ev_head) {
        uint8_t tail = g_bench.ev_tail;
        send_mark_str(g_bench.ev_ring[tail].ms, g_bench.ev_ring[tail].label);
        __asm volatile ("" ::: "memory");
        g_bench.ev_tail = (uint8_t)((tail + 1U) & (BENCH_EV_RING_SIZE - 1U));
    }
}

static void bench_restore_setpoint(void)
{
    tc22_preset_cfg_t *cfg = (tc22_preset_cfg_t *)*(&g_preset_cfg);
    if (g_bench.set_saved == 0U) {
        return;
    }
    if (cfg != NULL) {
        cfg->set_temp = g_bench.saved_set_temp;
    }
    *(volatile uint16_t *)0x200015CEU = g_bench.saved_prev_set_temp;
    g_bench.set_saved = 0U;
}

static void bench_restore_gains(void)
{
    tc22_preset_cfg_t *cfg = (tc22_preset_cfg_t *)*(&g_preset_cfg);
    if (g_bench.gains_saved == 0U) {
        return;
    }
    if (cfg != NULL) {
        cfg->pid_p = g_bench.saved_p;
        cfg->pid_i = g_bench.saved_i;
        cfg->pid_d = g_bench.saved_d;
    }
    g_bench.gains_saved = 0U;
}

static int bench_set_gains(uint16_t p_x10, uint16_t i_x10, uint16_t d_x10)
{
    tc22_preset_cfg_t *cfg = (tc22_preset_cfg_t *)*(&g_preset_cfg);
    if (cfg == NULL) {
        send_error(5U, "no preset");
        return 0;
    }
    if ((p_x10 == 0U) && (i_x10 == 0U) && (d_x10 == 0U)) {
        bench_restore_gains();
        send_mark_str(g_proto.ms, "gains_restore");
        return 1;
    }
    if (p_x10 < 10U) p_x10 = 10U;
    if (p_x10 > 1000U) p_x10 = 1000U;
    if (i_x10 > 500U) i_x10 = 500U;
    if (d_x10 > 500U) d_x10 = 500U;
    if (g_bench.gains_saved == 0U) {
        g_bench.saved_p = cfg->pid_p;
        g_bench.saved_i = cfg->pid_i;
        g_bench.saved_d = cfg->pid_d;
        g_bench.gains_saved = 1U;
    }
    cfg->pid_p = (float)p_x10 * 0.1f;
    cfg->pid_i = (float)i_x10 * 0.1f;
    cfg->pid_d = (float)d_x10 * 0.1f;
    send_mark_str(g_proto.ms, "gains_set");
    return 1;
}

static int bench_start_fast_pid(uint16_t set_c, uint16_t kp_x10, uint16_t ki_x10,
                                uint16_t kd_x10, uint16_t tau_d_ms, uint16_t hold_s)
{
    uint8_t was_fast = (g_bench.mode == USB_BENCH_MODE_FAST_PID) ? 1U : 0U;
    uint16_t v;
    char lbl[16];
    uint8_t n = 0U;

    if (set_c == 0U) {
        g_bench.mode = USB_BENCH_MODE_IDLE;
        g_bench.fast_inited = 0U;
        g_bench.fast_i_state = 0.0f;
        send_mark_str(g_proto.ms, "fast_off");
        return 1;
    }
    if ((g_error_flags & 0x05U) != 0U) {
        send_error(5U, "fault active");
        return 0;
    }
    if (set_c < 50U) set_c = 50U;
    if (set_c > USB_BENCH_PID_HARD_CAP_C) set_c = USB_BENCH_PID_HARD_CAP_C;
    if (kp_x10 < 10U) kp_x10 = 10U;
    if (kp_x10 > 2000U) kp_x10 = 2000U;
    if (ki_x10 > 500U) ki_x10 = 500U;
    if (kd_x10 > 500U) kd_x10 = 500U;
    if (tau_d_ms < 20U) tau_d_ms = 20U;
    if (tau_d_ms > 500U) tau_d_ms = 500U;
    if ((hold_s == 0U) || (hold_s > 180U)) hold_s = 30U;

    lbl[n++] = 'f'; lbl[n++] = 'a'; lbl[n++] = 's'; lbl[n++] = 't'; lbl[n++] = '_';
    v = set_c;
    if (v >= 100U) {
        lbl[n++] = (char)('0' + (v / 100U));
        v = (uint16_t)(v % 100U);
        lbl[n++] = (char)('0' + (v / 10U));
        lbl[n++] = (char)('0' + (v % 10U));
    } else {
        lbl[n++] = (char)('0' + (v / 10U));
        lbl[n++] = (char)('0' + (v % 10U));
    }
    lbl[n] = '\0';

    if (was_fast == 0U) {
        g_bench.mode = USB_BENCH_MODE_HOLD_ZERO;
        __asm volatile ("" ::: "memory");
        g_bench.fast_i_state = 0.0f;
        g_bench.fast_dTdt_filt = 0.0f;
        g_bench.fast_last_duty = 0U;
        g_bench.fast_inited = 0U;
    }
    g_bench.aborted = 0U;
    g_bench.overheat_cnt = 0U;
    g_bench.fast_set_c = (float)set_c;
    g_bench.fast_kp = (float)kp_x10 * 0.1f;
    g_bench.fast_ki = (float)ki_x10 * 0.1f;
    g_bench.fast_kd = (float)kd_x10 * 0.1f;
    g_bench.fast_tau_d = (float)tau_d_ms * 0.001f;
    g_bench.fast_until_ms = g_proto.ms + ((uint32_t)hold_s * 1000U);
    memcpy(g_bench.step_label, lbl, sizeof(lbl));
    g_bench.step_mark_pending = 1U;
    __asm volatile ("" ::: "memory");
    g_bench.mode = USB_BENCH_MODE_FAST_PID;
    return 1;
}

static int bench_start_dob(uint16_t set_c, uint16_t c_th_x100, uint16_t r_th_x10,
                           uint16_t p_max_w, uint16_t wn_x10, uint16_t kp_x10,
                           uint16_t hold_s)
{
    uint8_t was_dob = (g_bench.mode == USB_BENCH_MODE_DOB_FF) ? 1U : 0U;
    uint16_t v;
    char lbl[16];
    uint8_t n = 0U;
    float wn, c_th;

    if (set_c == 0U) {
        g_bench.mode = USB_BENCH_MODE_IDLE;
        g_bench.dob_inited = 0U;
        g_bench.dob_q_hat = 0.0f;
        send_mark_str(g_proto.ms, "dob_off");
        return 1;
    }
    if ((g_error_flags & 0x05U) != 0U) {
        send_error(5U, "fault active");
        return 0;
    }
    if (set_c < 50U) set_c = 50U;
    if (set_c > USB_BENCH_PID_HARD_CAP_C) set_c = USB_BENCH_PID_HARD_CAP_C;
    if (c_th_x100 < 50U) c_th_x100 = 50U;
    if (c_th_x100 > 1000U) c_th_x100 = 1000U;
    if (r_th_x10 < 50U) r_th_x10 = 50U;
    if (r_th_x10 > 2000U) r_th_x10 = 2000U;
    if (p_max_w < 50U) p_max_w = 50U;
    if (p_max_w > 300U) p_max_w = 300U;
    if (wn_x10 < 20U) wn_x10 = 20U;
    if (wn_x10 > 200U) wn_x10 = 200U;
    if (kp_x10 < 10U) kp_x10 = 10U;
    if (kp_x10 > 2000U) kp_x10 = 2000U;
    if ((hold_s == 0U) || (hold_s > 180U)) hold_s = 30U;

    lbl[n++] = 'd'; lbl[n++] = 'o'; lbl[n++] = 'b'; lbl[n++] = '_';
    v = set_c;
    if (v >= 100U) {
        lbl[n++] = (char)('0' + (v / 100U));
        v = (uint16_t)(v % 100U);
        lbl[n++] = (char)('0' + (v / 10U));
        lbl[n++] = (char)('0' + (v % 10U));
    } else {
        lbl[n++] = (char)('0' + (v / 10U));
        lbl[n++] = (char)('0' + (v % 10U));
    }
    lbl[n] = '\0';

    if (was_dob == 0U) {
        g_bench.mode = USB_BENCH_MODE_HOLD_ZERO;
        __asm volatile ("" ::: "memory");
        g_bench.dob_inited = 0U;
        g_bench.dob_q_hat = 0.0f;
        g_bench.dob_p_hist[0] = 0.0f;
        g_bench.dob_p_hist[1] = 0.0f;
        g_bench.dob_p_hist[2] = 0.0f;
        g_bench.dob_p_idx = 0U;
        g_bench.fast_last_duty = 0U;
    }
    c_th = (float)c_th_x100 * 0.01f;
    wn = (float)wn_x10 * 0.1f;
    g_bench.aborted = 0U;
    g_bench.overheat_cnt = 0U;
    g_bench.dob_set_c = (float)set_c;
    g_bench.dob_c_th = c_th;
    g_bench.dob_r_th = (float)r_th_x10 * 0.1f;
    g_bench.dob_p_max = (float)p_max_w;
    g_bench.dob_g1 = 2.0f * 0.85f * wn;
    g_bench.dob_g2 = c_th * wn * wn;
    g_bench.dob_kp = (float)kp_x10 * 0.1f;
    g_bench.fast_until_ms = g_proto.ms + ((uint32_t)hold_s * 1000U);
    memcpy(g_bench.step_label, lbl, sizeof(lbl));
    g_bench.step_mark_pending = 1U;
    __asm volatile ("" ::: "memory");
    g_bench.mode = USB_BENCH_MODE_DOB_FF;
    return 1;
}

static void bench_abort_all(uint8_t emit_mark)
{
    g_bench.mode = USB_BENCH_MODE_IDLE;
    __asm volatile ("" ::: "memory");
    g_bench.dock_override = 0U;
    g_bench.step_mark_pending = 0U;
    g_bench.aborted = 0U;
    bench_restore_setpoint();
    bench_restore_gains();
    if (emit_mark != 0U) {
        send_mark_str(g_proto.ms, "bench_abort");
    }
}

static uint16_t bench_ms_to_ticks(uint16_t ms, uint16_t hz)
{
    uint32_t t;
    if (hz == 0U) {
        hz = 50U;
    }
    t = (((uint32_t)ms * (uint32_t)hz) + 500U) / 1000U;
    if (t == 0U) {
        t = 1U;
    }
    if (t > 65000U) {
        t = 65000U;
    }
    return (uint16_t)t;
}

static uint16_t bench_active_hz(void)
{
    const volatile tc22_preset_cfg_t *cfg = *(&g_preset_cfg);
    if ((cfg != NULL) && (cfg->pid_freq_hz >= USB_LOOP_MIN_HZ) &&
        (cfg->pid_freq_hz <= USB_LOOP_MAX_HZ)) {
        return cfg->pid_freq_hz;
    }
    return 50U;
}

static void bench_set_dock(uint8_t enable, uint16_t timeout_s)
{
    if (enable == 0U) {
        g_bench.dock_override = 0U;
        return;
    }
    if ((timeout_s == 0U) || (timeout_s > USB_BENCH_MAX_TIMEOUT_S)) {
        timeout_s = 180U;
    }
    g_bench.dock_until_ms = g_proto.ms + ((uint32_t)timeout_s * 1000U);
    __asm volatile ("" ::: "memory");
    g_bench.dock_override = 1U;
}

static int bench_start_ping(uint16_t duty, uint16_t pulse_ms, uint16_t cool_ms,
                            uint16_t max_c_x10, uint16_t pre_ms)
{
    float raw_c = *(volatile float *)0x20000EC4U;
    uint16_t hz;
    uint16_t total_s;

    if (g_error_flags != 0U) {
        send_error(5U, "fault active");
        return 0;
    }
    if (raw_c > ((float)USB_BENCH_PING_MAX_START_C_X10 * 0.1f)) {
        send_error(5U, "tip too hot for ping");
        return 0;
    }
    if (duty < 100U) {
        duty = 100U;
    } else if (duty > 1000U) {
        duty = 1000U;
    }
    if (pulse_ms < 10U) {
        pulse_ms = 10U;
    } else if (pulse_ms > 500U) {
        pulse_ms = 500U;
    }
    if (cool_ms < 200U) {
        cool_ms = 200U;
    } else if (cool_ms > 5000U) {
        cool_ms = 5000U;
    }
    if (max_c_x10 < 300U) {
        max_c_x10 = 300U;
    } else if (max_c_x10 > USB_BENCH_PING_HARD_CAP_C_X10) {
        max_c_x10 = USB_BENCH_PING_HARD_CAP_C_X10;
    }
    if (pre_ms < 50U) {
        pre_ms = 50U;
    } else if (pre_ms > 1000U) {
        pre_ms = 1000U;
    }

    hz = bench_active_hz();
    total_s = (uint16_t)(((uint32_t)pre_ms + (uint32_t)pulse_ms + (uint32_t)cool_ms) / 1000U + 15U);

    g_bench.mode = USB_BENCH_MODE_HOLD_ZERO;
    __asm volatile ("" ::: "memory");
    g_bench.aborted = 0U;
    g_bench.overheat_cnt = 0U;
    g_bench.ping_duty = duty;
    g_bench.ping_heat_ticks = bench_ms_to_ticks(pulse_ms, hz);
    g_bench.ping_cool_ticks = bench_ms_to_ticks(cool_ms, hz);
    g_bench.ticks_rem = bench_ms_to_ticks(pre_ms, hz);
    g_bench.ping_max_c = (float)max_c_x10 * 0.1f;
    bench_set_dock(1U, total_s);
    __asm volatile ("" ::: "memory");
    g_bench.mode = USB_BENCH_MODE_PING_PRE;
    send_mark_str(g_proto.ms, "ping_pre");
    return 1;
}

static int bench_start_step(uint16_t set_c, uint16_t hold_s)
{
    tc22_preset_cfg_t *cfg = (tc22_preset_cfg_t *)*(&g_preset_cfg);
    uint16_t v;
    char lbl[16];
    uint8_t n = 0U;

    if (cfg == NULL) {
        send_error(5U, "no preset");
        return 0;
    }
    if (set_c == 0U) {
        g_bench.mode = USB_BENCH_MODE_IDLE;
        g_bench.step_mark_pending = 0U;
        bench_restore_setpoint();
        send_mark_str(g_proto.ms, "step_restore");
        return 1;
    }
    if (g_error_flags != 0U) {
        send_error(5U, "fault active");
        return 0;
    }
    if (set_c < 50U) {
        set_c = 50U;
    } else if (set_c > USB_BENCH_PID_HARD_CAP_C) {
        set_c = USB_BENCH_PID_HARD_CAP_C;
    }
    if ((hold_s == 0U) || (hold_s > 120U)) {
        hold_s = 30U;
    }

    if (g_bench.set_saved == 0U) {
        g_bench.saved_set_temp = cfg->set_temp;
        g_bench.saved_prev_set_temp = *(volatile uint16_t *)0x200015CEU;
        g_bench.set_saved = 1U;
    }

    lbl[n++] = 's'; lbl[n++] = 't'; lbl[n++] = 'e'; lbl[n++] = 'p'; lbl[n++] = '_';
    v = set_c;
    if (v >= 100U) {
        lbl[n++] = (char)('0' + (v / 100U));
        v = (uint16_t)(v % 100U);
        lbl[n++] = (char)('0' + (v / 10U));
        lbl[n++] = (char)('0' + (v % 10U));
    } else {
        lbl[n++] = (char)('0' + (v / 10U));
        lbl[n++] = (char)('0' + (v % 10U));
    }
    lbl[n] = '\0';

    g_bench.mode = USB_BENCH_MODE_IDLE;
    __asm volatile ("" ::: "memory");
    g_bench.aborted = 0U;
    g_bench.overheat_cnt = 0U;
    memcpy(g_bench.step_label, lbl, sizeof(lbl));
    g_bench.step_mark_pending = 1U;
    g_bench.step_until_ms = g_proto.ms + ((uint32_t)hold_s * 1000U);
    /* Write both preset->set_temp and tool_sm.prev_set_temp so Tool_StateMachine
     * does not mark flash dirty for a temporary bench step. */
    cfg->set_temp = set_c;
    *(volatile uint16_t *)0x200015CEU = set_c;
    __asm volatile ("" ::: "memory");
    g_bench.mode = USB_BENCH_MODE_PID_STEP;
    return 1;
}

static int bench_start_relay(uint16_t target_c, uint16_t hyst_c_x10,
                             uint16_t duty_high, uint8_t cycles, uint16_t max_c)
{
    float raw_c = *(volatile float *)0x20000EC4U;
    uint16_t hz;

    if (g_error_flags != 0U) {
        send_error(5U, "fault active");
        return 0;
    }
    if (target_c < 80U) {
        target_c = 80U;
    } else if (target_c > 300U) {
        target_c = 300U;
    }
    if (hyst_c_x10 < 5U) {
        hyst_c_x10 = 5U;
    } else if (hyst_c_x10 > 100U) {
        hyst_c_x10 = 100U;
    }
    if (duty_high < 100U) {
        duty_high = 100U;
    } else if (duty_high > 1000U) {
        duty_high = 1000U;
    }
    if (cycles < 2U) {
        cycles = 2U;
    } else if (cycles > 10U) {
        cycles = 10U;
    }
    if (max_c < (uint16_t)(target_c + 20U)) {
        max_c = (uint16_t)(target_c + 20U);
    }
    if (max_c > USB_BENCH_PID_HARD_CAP_C) {
        max_c = USB_BENCH_PID_HARD_CAP_C;
    }

    hz = bench_active_hz();
    g_bench.mode = USB_BENCH_MODE_HOLD_ZERO;
    __asm volatile ("" ::: "memory");
    g_bench.aborted = 0U;
    g_bench.overheat_cnt = 0U;
    g_bench.relay_target_c = (float)target_c;
    g_bench.relay_hyst_c = (float)hyst_c_x10 * 0.1f;
    g_bench.relay_max_c = (float)max_c;
    g_bench.relay_duty_high = duty_high;
    g_bench.relay_is_high = (raw_c < g_bench.relay_target_c) ? 1U : 0U;
    g_bench.relay_saw_rise = 0U;
    g_bench.relay_cycles_done = 0U;
    g_bench.relay_cycles_target = cycles;
    g_bench.relay_ticks_rem = (uint32_t)hz * 120U; /* 120 s max */
    __asm volatile ("" ::: "memory");
    g_bench.mode = USB_BENCH_MODE_PID_RELAY;
    send_mark_str(g_proto.ms, g_bench.relay_is_high != 0U ? "relay_hi" : "relay_lo");
    return 1;
}

void usb_bench_pre_state_machine(void)
{
    if (usb_debug_is_initialized() == 0) {
        return;
    }
    if (g_bench.dock_override == 0U) {
        return;
    }
    if ((usb_debug_is_configured() == 0) || (g_error_flags != 0U)) {
        return;
    }
    /* Force debounced stand sensor to "out of stand" (g_stand_state=1). */
    *(volatile uint8_t *)0x20001E0CU = 1U;
    *(volatile uint16_t *)0x20001E10U = 0xFFFFU;
    if (Tool_GetState() != 0U) {
        Tool_SetState(0U);
        *(volatile uint32_t *)0x200015DCU = 0U; /* sleep_timer */
        *(volatile uint32_t *)0x200015E0U = 0U; /* standby_timer */
    }
}

int usb_bench_control_hook(uint16_t *duty_out)
{
    uint8_t mode;
    float raw_c;

    if (usb_debug_is_initialized() == 0) {
        return 0;
    }
    mode = g_bench.mode;
    if (mode == USB_BENCH_MODE_IDLE) {
        return 0;
    }
    if (mode == USB_BENCH_MODE_HOLD_ZERO) {
        *duty_out = 0U;
        return 1;
    }

    raw_c = *(volatile float *)0x20000EC4U;

    if ((mode == USB_BENCH_MODE_PING_PRE) ||
        (mode == USB_BENCH_MODE_PING_HEAT) ||
        (mode == USB_BENCH_MODE_PING_COOL)) {
        if ((g_error_flags & 0x05U) != 0U) {
            g_bench.aborted = 1U;
            g_bench.mode = USB_BENCH_MODE_HOLD_ZERO;
            bench_push_event_isr("ping_err");
            *duty_out = 0U;
            return 1;
        }
        if (mode == USB_BENCH_MODE_PING_PRE) {
            *duty_out = 0U;
            if (g_bench.ticks_rem > 0U) {
                g_bench.ticks_rem--;
            }
            if (g_bench.ticks_rem == 0U) {
                g_bench.mode = USB_BENCH_MODE_PING_HEAT;
                g_bench.ticks_rem = g_bench.ping_heat_ticks;
                bench_push_event_isr("ping_heat");
                *duty_out = g_bench.ping_duty;
            }
            return 1;
        }
        if (mode == USB_BENCH_MODE_PING_HEAT) {
            if (raw_c >= g_bench.ping_max_c) {
                if (g_bench.overheat_cnt < 255U) {
                    g_bench.overheat_cnt++;
                }
                if (g_bench.overheat_cnt >= 3U) {
                    g_bench.mode = USB_BENCH_MODE_PING_COOL;
                    g_bench.ticks_rem = g_bench.ping_cool_ticks;
                    bench_push_event_isr("ping_cap");
                    *duty_out = 0U;
                    return 1;
                }
            } else {
                g_bench.overheat_cnt = 0U;
            }
            *duty_out = g_bench.ping_duty;
            if (g_bench.ticks_rem > 0U) {
                g_bench.ticks_rem--;
            }
            if (g_bench.ticks_rem == 0U) {
                g_bench.mode = USB_BENCH_MODE_PING_COOL;
                g_bench.ticks_rem = g_bench.ping_cool_ticks;
                bench_push_event_isr("ping_cool");
                *duty_out = 0U;
            }
            return 1;
        }
        /* USB_BENCH_MODE_PING_COOL */
        *duty_out = 0U;
        if (g_bench.ticks_rem > 0U) {
            g_bench.ticks_rem--;
        }
        if (g_bench.ticks_rem == 0U) {
            g_bench.mode = USB_BENCH_MODE_HOLD_ZERO;
            bench_push_event_isr("ping_done");
        }
        return 1;
    }

    if (mode == USB_BENCH_MODE_PID_STEP) {
        if (g_bench.step_mark_pending != 0U) {
            g_bench.step_mark_pending = 0U;
            bench_push_event_isr(g_bench.step_label);
        }
        if (raw_c >= USB_BENCH_PID_OVERHEAT_C) {
            if (g_bench.overheat_cnt < 255U) {
                g_bench.overheat_cnt++;
            }
        } else {
            g_bench.overheat_cnt = 0U;
        }
        if (((g_error_flags & 0x05U) != 0U) || (g_bench.overheat_cnt >= 3U)) {
            g_bench.aborted = 1U;
            g_bench.mode = USB_BENCH_MODE_HOLD_ZERO;
            bench_push_event_isr("step_abort");
            *duty_out = 0U;
            return 1;
        }
        return 0; /* Stock PID remains active */
    }

    if (mode == USB_BENCH_MODE_PID_RELAY) {
        if (raw_c >= g_bench.relay_max_c) {
            if (g_bench.overheat_cnt < 255U) {
                g_bench.overheat_cnt++;
            }
        } else {
            g_bench.overheat_cnt = 0U;
        }
        if (((g_error_flags & 0x05U) != 0U) || (g_bench.overheat_cnt >= 3U) ||
            (g_bench.relay_ticks_rem == 0U)) {
            g_bench.aborted = (g_bench.relay_ticks_rem == 0U) ? 0U : 1U;
            g_bench.mode = USB_BENCH_MODE_HOLD_ZERO;
            bench_push_event_isr(((g_error_flags & 0x05U) != 0U) ? "relay_err" :
                                 (g_bench.overheat_cnt >= 3U) ? "relay_cap" : "relay_timeout");
            *duty_out = 0U;
            return 1;
        }
        g_bench.relay_ticks_rem--;
        /* Ignore 1-cycle TC op-amp rail glitches (>450 C) on switching logic */
        if (raw_c < 450.0f) {
            if (g_bench.relay_is_high != 0U) {
                if (raw_c >= (g_bench.relay_target_c + g_bench.relay_hyst_c)) {
                    g_bench.relay_is_high = 0U;
                    bench_push_event_isr("relay_lo");
                    if (g_bench.relay_saw_rise != 0U) {
                        g_bench.relay_cycles_done++;
                        if (g_bench.relay_cycles_done >= g_bench.relay_cycles_target) {
                            g_bench.mode = USB_BENCH_MODE_HOLD_ZERO;
                            bench_push_event_isr("relay_done");
                            *duty_out = 0U;
                            return 1;
                        }
                    }
                }
            } else {
                if (raw_c <= (g_bench.relay_target_c - g_bench.relay_hyst_c)) {
                    g_bench.relay_is_high = 1U;
                    g_bench.relay_saw_rise = 1U;
                    bench_push_event_isr("relay_hi");
                }
            }
        }
        *duty_out = (g_bench.relay_is_high != 0U) ? g_bench.relay_duty_high : 0U;
        return 1;
    }

    if (mode == USB_BENCH_MODE_FAST_PID) {
        if (g_bench.step_mark_pending != 0U) {
            g_bench.step_mark_pending = 0U;
            bench_push_event_isr(g_bench.step_label);
        }
        if ((g_bench.dock_override == 0U) && (Tool_GetState() != 0U)) {
            /* Handheld test: iron returned to stand/sleep -> hold 0 duty safely. */
            g_bench.fast_i_state = 0.0f;
            g_bench.fast_dTdt_filt = 0.0f;
            g_bench.fast_inited = 0U;
            g_bench.fast_last_duty = 0U;
            *duty_out = 0U;
            return 1;
        }
        if (raw_c >= USB_BENCH_PID_OVERHEAT_C) {
            if (g_bench.overheat_cnt < 255U) {
                g_bench.overheat_cnt++;
            }
        } else {
            g_bench.overheat_cnt = 0U;
        }
        if (((g_error_flags & 0x05U) != 0U) || (g_bench.overheat_cnt >= 3U)) {
            g_bench.aborted = 1U;
            g_bench.mode = USB_BENCH_MODE_HOLD_ZERO;
            bench_push_event_isr("fast_abort");
            *duty_out = 0U;
            return 1;
        }
        /* Report active fast-PID setpoint in telemetry */
        *(volatile float *)0x20000EC8U = g_bench.fast_set_c;
        /* Ignore 1-cycle TC rail glitch (>450 C) without corrupting derivative state */
        if (raw_c >= 450.0f) {
            *duty_out = g_bench.fast_last_duty;
            return 1;
        }
        {
            float dt = 1.0f / (float)bench_active_hz();
            float err = g_bench.fast_set_c - raw_c;
            float dTdt_raw = (g_bench.fast_inited != 0U)
                             ? ((raw_c - g_bench.fast_prev_raw_c) / dt) : 0.0f;
            float alpha = dt / (g_bench.fast_tau_d + dt);
            float p_term, d_term, u_unsat, u_sat;
            uint16_t duty_u;

            g_bench.fast_dTdt_filt += alpha * (dTdt_raw - g_bench.fast_dTdt_filt);
            g_bench.fast_prev_raw_c = raw_c;
            g_bench.fast_inited = 1U;

            p_term = g_bench.fast_kp * err;
            d_term = -g_bench.fast_kd * g_bench.fast_dTdt_filt;
            u_unsat = p_term + g_bench.fast_i_state + d_term;

            u_sat = u_unsat;
            if (u_sat > 1000.0f) {
                u_sat = 1000.0f;
            } else if (u_sat < 0.0f) {
                u_sat = 0.0f;
            }

            /* Clamping anti-windup: only integrate when not saturated into error */
            if (!((u_unsat > 1000.0f && err > 0.0f) ||
                  (u_unsat < 0.0f && err < 0.0f))) {
                g_bench.fast_i_state += g_bench.fast_ki * err * dt;
                if (g_bench.fast_i_state > 600.0f) {
                    g_bench.fast_i_state = 600.0f;
                } else if (g_bench.fast_i_state < 0.0f) {
                    g_bench.fast_i_state = 0.0f;
                }
            }

            duty_u = (uint16_t)(u_sat + 0.5f);
            g_bench.fast_last_duty = duty_u;
            *duty_out = duty_u;
            return 1;
        }
    }

    if (mode == USB_BENCH_MODE_DOB_FF) {
        if (g_bench.step_mark_pending != 0U) {
            g_bench.step_mark_pending = 0U;
            bench_push_event_isr(g_bench.step_label);
        }
        if ((g_bench.dock_override == 0U) && (Tool_GetState() != 0U)) {
            g_bench.dob_inited = 0U;
            g_bench.dob_q_hat = 0.0f;
            g_bench.fast_last_duty = 0U;
            *duty_out = 0U;
            return 1;
        }
        if (raw_c >= USB_BENCH_PID_OVERHEAT_C) {
            if (g_bench.overheat_cnt < 255U) {
                g_bench.overheat_cnt++;
            }
        } else {
            g_bench.overheat_cnt = 0U;
        }
        if (((g_error_flags & 0x05U) != 0U) || (g_bench.overheat_cnt >= 3U)) {
            g_bench.aborted = 1U;
            g_bench.mode = USB_BENCH_MODE_HOLD_ZERO;
            bench_push_event_isr("dob_abort");
            *duty_out = 0U;
            return 1;
        }
        *(volatile float *)0x20000EC8U = g_bench.dob_set_c;
        if (raw_c >= 450.0f) {
            *duty_out = g_bench.fast_last_duty;
            return 1;
        }
        {
            float dt = 1.0f / (float)bench_active_hz();
            float amb_c = (float)g_amb_temp_dc * 0.1f;
            float p_applied, p_loss, e_obs, t_hat_dot, err_hat;
            float t_pred, err_pred, p_ff, u;
            uint16_t duty_u;

            if (g_bench.dob_inited == 0U) {
                float p_init = (raw_c - amb_c) / g_bench.dob_r_th;
                if (p_init < 0.0f) p_init = 0.0f;
                g_bench.dob_t_hat = raw_c;
                g_bench.dob_q_hat = 0.0f;
                g_bench.dob_p_hist[0] = p_init;
                g_bench.dob_p_hist[1] = p_init;
                g_bench.dob_p_hist[2] = p_init;
                g_bench.dob_p_idx = 0U;
                g_bench.dob_inited = 1U;
            }

            p_applied = g_bench.dob_p_hist[g_bench.dob_p_idx];
            p_loss = (g_bench.dob_t_hat - amb_c) / g_bench.dob_r_th;
            if (p_loss < 0.0f) p_loss = 0.0f;
            e_obs = raw_c - g_bench.dob_t_hat;
            t_hat_dot = (p_applied - p_loss - g_bench.dob_q_hat) / g_bench.dob_c_th;
            g_bench.dob_t_hat += (t_hat_dot + g_bench.dob_g1 * e_obs) * dt;

            err_hat = g_bench.dob_set_c - g_bench.dob_t_hat;
            if ((err_hat > -35.0f) && (err_hat < 35.0f)) {
                g_bench.dob_q_hat -= g_bench.dob_g2 * e_obs * dt;
                if (g_bench.dob_q_hat > 145.0f) g_bench.dob_q_hat = 145.0f;
                else if (g_bench.dob_q_hat < -15.0f) g_bench.dob_q_hat = -15.0f;
            } else {
                g_bench.dob_q_hat *= 0.92f;
            }

            t_pred = g_bench.dob_t_hat + ((t_hat_dot > 0.0f) ? (0.06f * t_hat_dot) : 0.0f);
            err_pred = g_bench.dob_set_c - t_pred;

            p_ff = (g_bench.dob_set_c - amb_c) / g_bench.dob_r_th;
            if (p_ff < 0.0f) p_ff = 0.0f;
            if (g_bench.dob_q_hat > 0.0f) p_ff += g_bench.dob_q_hat;

            u = ((p_ff / g_bench.dob_p_max) * 1000.0f) +
                (g_bench.dob_kp * err_pred) - (4.0f * t_hat_dot);
            if (u > 1000.0f) u = 1000.0f;
            else if (u < 0.0f) u = 0.0f;

            duty_u = (uint16_t)(u + 0.5f);
            g_bench.dob_p_hist[g_bench.dob_p_idx] = ((float)duty_u * 0.001f) * g_bench.dob_p_max;
            g_bench.dob_p_idx = (uint8_t)((g_bench.dob_p_idx + 1U) % 3U);
            g_bench.fast_last_duty = duty_u;
            *duty_out = duty_u;
            return 1;
        }
    }

    return 0;
}

static void send_hello_ack(void)
{
    uint8_t p[16];
    uint16_t n = 0U;
    uint32_t caps = USB_CAP_SNAPSHOT | USB_CAP_STREAM | USB_CAP_BOOT |
                    USB_CAP_SETTINGS | USB_CAP_PID | USB_CAP_TIP_ID |
                    USB_CAP_EXPERIMENT;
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
        } else if (p[0] == USB_CMD_SAVE_SETTINGS) {
            Flash_MarkDirty();
            tip_ctrl_mark_dirty();
            (void)proto_send(USB_MSG_CMD_ACK, &p[0], 1U);
        } else if (p[0] == USB_CMD_CFG_READ) {
            /* Payload: [cmd=0x03, domain:u8, off_lo, off_hi, nbytes:u8] */
            if (len < 5U) {
                send_error(1U, "CFG_READ length");
            } else {
                uint8_t  dom = p[1];
                uint16_t off = (uint16_t)(p[2] | ((uint16_t)p[3] << 8U));
                uint8_t  cnt = p[4];
                uint8_t  ack[2U + 64U];
                uint8_t *base = 0;
                uint16_t max_sz = 0U;
                uint8_t  tip_hdr[5];
                if (dom == 0U) {
                    base = (uint8_t *)0x20000430U;
                    max_sz = 304U;
                } else if (dom == 1U) {
                    base = *(uint8_t * volatile *)0x200015D4U;
                    max_sz = 52U;
                } else if (dom == 2U) {
                    tip_store_t *ts = tip_ctrl_store();
                    tip_hdr[0] = ts->auto_id_en;
                    tip_hdr[1] = ts->manual_idx;
                    tip_hdr[2] = tip_ctrl_valid_count();
                    tip_hdr[3] = (uint8_t)tip_ctrl_active_idx();
                    tip_hdr[4] = (uint8_t)tip_ctrl_detected_idx();
                    base = tip_hdr;
                    max_sz = 5U;
                } else if (dom == 3U) {
                    uint8_t slot = (uint8_t)(off >> 8U);
                    off &= 0xFFU;
                    if (slot < TIP_MAX_PROFILES) {
                        base = (uint8_t *)&tip_ctrl_store()->profiles[slot];
                        max_sz = (uint16_t)sizeof(tip_profile_t);
                    }
                }
                if (base == 0 || cnt == 0U || cnt > 64U || (uint32_t)off + cnt > max_sz) {
                    send_error(2U, "CFG_READ range");
                } else {
                    ack[0] = USB_CMD_CFG_READ;
                    ack[1] = dom;
                    for (uint8_t i = 0U; i < cnt; i++) {
                        ack[2U + i] = base[off + i];
                    }
                    (void)proto_send(USB_MSG_CMD_ACK, ack, (uint16_t)(2U + cnt));
                }
            }
        } else if (p[0] == USB_CMD_CFG_WRITE) {
            /* Payload: [cmd=0x04, domain:u8, off_lo, off_hi, flags:u8 (bit0=save), data...] */
            if (len < 6U) {
                send_error(1U, "CFG_WRITE length");
            } else {
                uint8_t  dom   = p[1];
                uint16_t off   = (uint16_t)(p[2] | ((uint16_t)p[3] << 8U));
                uint8_t  flags = p[4];
                uint16_t cnt   = (uint16_t)(len - 5U);
                uint8_t *base  = 0;
                uint16_t max_sz = 0U;
                if (dom == 0U) {
                    base = (uint8_t *)0x20000430U;
                    max_sz = 304U;
                } else if (dom == 1U) {
                    base = *(uint8_t * volatile *)0x200015D4U;
                    max_sz = 52U;
                } else if (dom == 2U) {
                    tip_store_t *ts = tip_ctrl_store();
                    if (off == 0U && cnt >= 1U) ts->auto_id_en = p[5] & 1U;
                    if (off <= 1U && (off + cnt) >= 2U) ts->manual_idx = p[5U + (1U - off)];
                    if (off >= 0x10U && off < (0x10U + TIP_MAX_PROFILES)) {
                        ts->profiles[off - 0x10U].boost_en = p[5] & 1U;
                    }
                    if ((flags & 1U) != 0U) tip_ctrl_mark_dirty();
                    uint8_t ack[2] = { USB_CMD_CFG_WRITE, dom };
                    (void)proto_send(USB_MSG_CMD_ACK, ack, 2U);
                    return;
                } else if (dom == 3U) {
                    uint8_t slot = (uint8_t)(off >> 8U);
                    uint8_t foff = (uint8_t)(off & 0xFFU);
                    if (slot < TIP_MAX_PROFILES && cnt > 0U &&
                        (uint32_t)foff + cnt <= sizeof(tip_profile_t)) {
                        uint8_t *dst = (uint8_t *)&tip_ctrl_store()->profiles[slot];
                        for (uint16_t i = 0U; i < cnt; i++) {
                            dst[foff + i] = p[5U + i];
                        }
                        tip_ctrl_store()->profiles[slot].custom_name[TIP_CUSTOM_NAME_MAX] = '\0';
                        if ((flags & 1U) != 0U) tip_ctrl_mark_dirty();
                        uint8_t ack[2] = { USB_CMD_CFG_WRITE, dom };
                        (void)proto_send(USB_MSG_CMD_ACK, ack, 2U);
                    } else {
                        send_error(2U, "CFG_WRITE range");
                    }
                    return;
                }
                if (base == 0 || cnt == 0U || cnt > 64U || (uint32_t)off + cnt > max_sz) {
                    send_error(2U, "CFG_WRITE range");
                } else {
                    for (uint16_t i = 0U; i < cnt; i++) {
                        base[off + i] = p[5U + i];
                    }
                    if ((flags & 1U) != 0U) {
                        Flash_MarkDirty();
                    }
                    uint8_t ack[2] = { USB_CMD_CFG_WRITE, dom };
                    (void)proto_send(USB_MSG_CMD_ACK, ack, 2U);
                }
            }
        } else if (p[0] == USB_CMD_BENCH_ABORT) {
            bench_abort_all(1U);
            restore_loop();
            (void)proto_send(USB_MSG_CMD_ACK, &p[0], 1U);
        } else if (p[0] == USB_CMD_BENCH_DOCK) {
            if (len < 2U) {
                send_error(1U, "BENCH_DOCK length");
            } else {
                uint8_t en = p[1];
                uint16_t sec = (len >= 4U) ? (uint16_t)(p[2] | ((uint16_t)p[3] << 8U)) : 180U;
                bench_set_dock(en, sec);
                send_mark_str(g_proto.ms, en != 0U ? "dock_ovr_on" : "dock_ovr_off");
                {
                    uint8_t ack[2] = { USB_CMD_BENCH_DOCK, en != 0U ? 1U : 0U };
                    (void)proto_send(USB_MSG_CMD_ACK, ack, 2U);
                }
            }
        } else if (p[0] == USB_CMD_TIP_PING) {
            uint16_t duty     = (len >= 3U) ? (uint16_t)(p[1] | ((uint16_t)p[2] << 8U)) : 900U;
            uint16_t pulse_ms = (len >= 5U) ? (uint16_t)(p[3] | ((uint16_t)p[4] << 8U)) : 100U;
            uint16_t cool_ms  = (len >= 7U) ? (uint16_t)(p[5] | ((uint16_t)p[6] << 8U)) : 2000U;
            uint16_t max_c10  = (len >= 9U) ? (uint16_t)(p[7] | ((uint16_t)p[8] << 8U)) : 650U;
            uint16_t pre_ms   = (len >= 11U) ? (uint16_t)(p[9] | ((uint16_t)p[10] << 8U)) : 300U;
            if (bench_start_ping(duty, pulse_ms, cool_ms, max_c10, pre_ms) != 0) {
                (void)proto_send(USB_MSG_CMD_ACK, &p[0], 1U);
            }
        } else if (p[0] == USB_CMD_PID_STEP) {
            if (len < 3U) {
                send_error(1U, "PID_STEP length");
            } else {
                uint16_t set_c  = (uint16_t)(p[1] | ((uint16_t)p[2] << 8U));
                uint16_t hold_s = (len >= 5U) ? (uint16_t)(p[3] | ((uint16_t)p[4] << 8U)) : 30U;
                if (bench_start_step(set_c, hold_s) != 0) {
                    uint8_t ack[3] = {
                        USB_CMD_PID_STEP,
                        (uint8_t)(set_c & 0xFFU),
                        (uint8_t)(set_c >> 8U)
                    };
                    (void)proto_send(USB_MSG_CMD_ACK, ack, 3U);
                }
            }
        } else if (p[0] == USB_CMD_PID_RELAY) {
            uint16_t target_c  = (len >= 3U) ? (uint16_t)(p[1] | ((uint16_t)p[2] << 8U)) : 250U;
            uint16_t hyst_c10  = (len >= 5U) ? (uint16_t)(p[3] | ((uint16_t)p[4] << 8U)) : 30U;
            uint16_t duty_high = (len >= 7U) ? (uint16_t)(p[5] | ((uint16_t)p[6] << 8U)) : 500U;
            uint8_t  cycles    = (len >= 8U) ? p[7] : 5U;
            uint16_t max_c     = (len >= 10U) ? (uint16_t)(p[8] | ((uint16_t)p[9] << 8U)) : 320U;
            if (bench_start_relay(target_c, hyst_c10, duty_high, cycles, max_c) != 0) {
                (void)proto_send(USB_MSG_CMD_ACK, &p[0], 1U);
            }
        } else if (p[0] == USB_CMD_PID_GAINS) {
            if (len < 7U) {
                send_error(1U, "PID_GAINS length");
            } else {
                uint16_t px10 = (uint16_t)(p[1] | ((uint16_t)p[2] << 8U));
                uint16_t ix10 = (uint16_t)(p[3] | ((uint16_t)p[4] << 8U));
                uint16_t dx10 = (uint16_t)(p[5] | ((uint16_t)p[6] << 8U));
                if (bench_set_gains(px10, ix10, dx10) != 0) {
                    (void)proto_send(USB_MSG_CMD_ACK, &p[0], 1U);
                }
            }
        } else if (p[0] == USB_CMD_PID_FAST) {
            if (len < 3U) {
                send_error(1U, "PID_FAST length");
            } else {
                uint16_t set_c    = (uint16_t)(p[1] | ((uint16_t)p[2] << 8U));
                uint16_t kp_x10   = (len >= 5U) ? (uint16_t)(p[3] | ((uint16_t)p[4] << 8U)) : 300U;
                uint16_t ki_x10   = (len >= 7U) ? (uint16_t)(p[5] | ((uint16_t)p[6] << 8U)) : 50U;
                uint16_t kd_x10   = (len >= 9U) ? (uint16_t)(p[7] | ((uint16_t)p[8] << 8U)) : 60U;
                uint16_t tau_d_ms = (len >= 11U) ? (uint16_t)(p[9] | ((uint16_t)p[10] << 8U)) : 80U;
                uint16_t hold_s   = (len >= 13U) ? (uint16_t)(p[11] | ((uint16_t)p[12] << 8U)) : 30U;
                if (bench_start_fast_pid(set_c, kp_x10, ki_x10, kd_x10, tau_d_ms, hold_s) != 0) {
                    (void)proto_send(USB_MSG_CMD_ACK, &p[0], 1U);
                }
            }
        } else if (p[0] == USB_CMD_PID_DOB) {
            if (len < 3U) {
                send_error(1U, "PID_DOB length");
            } else {
                uint16_t set_c     = (uint16_t)(p[1] | ((uint16_t)p[2] << 8U));
                uint16_t c_th_x100 = (len >= 5U) ? (uint16_t)(p[3] | ((uint16_t)p[4] << 8U)) : 260U;
                uint16_t r_th_x10  = (len >= 7U) ? (uint16_t)(p[5] | ((uint16_t)p[6] << 8U)) : 400U;
                uint16_t p_max_w   = (len >= 9U) ? (uint16_t)(p[7] | ((uint16_t)p[8] << 8U)) : 166U;
                uint16_t wn_x10    = (len >= 11U) ? (uint16_t)(p[9] | ((uint16_t)p[10] << 8U)) : 80U;
                uint16_t kp_x10    = (len >= 13U) ? (uint16_t)(p[11] | ((uint16_t)p[12] << 8U)) : 420U;
                uint16_t hold_s    = (len >= 15U) ? (uint16_t)(p[13] | ((uint16_t)p[14] << 8U)) : 30U;
                if (bench_start_dob(set_c, c_th_x100, r_th_x10, p_max_w, wn_x10, kp_x10, hold_s) != 0) {
                    (void)proto_send(USB_MSG_CMD_ACK, &p[0], 1U);
                }
            }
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
    memset(&g_bench, 0, sizeof(g_bench));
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
        if ((g_bench.mode != USB_BENCH_MODE_IDLE) || (g_bench.dock_override != 0U) ||
            (g_bench.set_saved != 0U) || (g_bench.gains_saved != 0U)) {
            bench_abort_all(0U);
        }
        if (g_proto.loop_override != 0U) {
            restore_loop();
        }
        return;
    }

    g_proto.ms++;

    if ((g_bench.dock_override != 0U) && (g_proto.ms >= g_bench.dock_until_ms)) {
        bench_abort_all(1U);
    }
    if ((g_bench.mode == USB_BENCH_MODE_PID_STEP) && (g_proto.ms >= g_bench.step_until_ms)) {
        g_bench.mode = USB_BENCH_MODE_IDLE;
        bench_restore_setpoint();
        send_mark_str(g_proto.ms, "step_timeout");
    }
    if (((g_bench.mode == USB_BENCH_MODE_FAST_PID) || (g_bench.mode == USB_BENCH_MODE_DOB_FF)) &&
        (g_proto.ms >= g_bench.fast_until_ms)) {
        g_bench.mode = USB_BENCH_MODE_HOLD_ZERO;
        send_mark_str(g_proto.ms, "fast_timeout");
    }
    if ((g_proto.loop_override != 0U) && (g_proto.ms >= g_proto.loop_until_ms)) {
        restore_loop();
    }

    n = usb_debug_read_bytes(buf, sizeof(buf));
    for (i = 0U; i < n; i++) {
        feed_rx(buf[i]);
    }

    bench_drain_events();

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

__attribute__((used)) void usb_protocol_log(uint8_t level, const char *text)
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
