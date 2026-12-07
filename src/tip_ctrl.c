/**
 * @file tip_ctrl.c
 * @brief v1.33 Per-tip Auto-ID (Cold Thermal Ping + Warm Cooling Watcher),
 *        Luenberger DOB + FF controller, Load-Proportional T2 Boost,
 *        and Docked Tip Characterization Wizard control engine.
 */

#pragma GCC optimize("Os")
#include "tip_ctrl.h"
#include "tc22_hw.h"
#include <string.h>

/* Stock firmware globals & functions */
#define GPIOB_IDR           (*(volatile uint32_t *)0x40010C08U)
#define g_stand_state_u8    (*(volatile uint8_t  *)0x20001E0CU)
#define g_stand_hist_u16    (*(volatile uint16_t *)0x20001E10U)
#define g_sleep_timer_u32   (*(volatile uint32_t *)0x200015DCU)
#define g_standby_timer_u32 (*(volatile uint32_t *)0x200015E0U)
#define g_dtc_offset_u16    (*(volatile uint16_t *)0x200015C4U)
#define g_cal_override_u16  (*(volatile uint16_t *)0x20000EA6U)
#define g_power_w_u16       (*(volatile uint16_t *)0x20000E0EU)
#define g_tip_mohm_u16      (*(volatile uint16_t *)0x20001A76U)
#define g_active_preset_ptr (*(volatile uint8_t * volatile *)0x200015D4U)
#define g_raw_temp_f32      (*(volatile float    *)0x20000EC4U)
#define g_target_temp_f32   (*(volatile float    *)0x20000EC8U)
#define g_sys_tick_ms       (*(volatile uint32_t *)0x20003ACCU)

extern uint8_t Tool_GetState(void);
extern void    Tool_SetState(uint8_t state);
extern void    Heater_EmergencyOff(uint8_t val);
extern void    Flash_Unlock(void);
extern void    Flash_Lock(void);
extern void    Flash_ErasePage(uint32_t page_addr);
extern void    Flash_ProgramHalfWord(uint32_t addr, uint16_t hw);
extern void    Buzzer_Beep(uint8_t ms);

/* Preset tip label table (kept in .rodata, zero RAM cost) */
static const char * const k_tip_names[] = {
    "Knife",
    "Chisel",
    "Conical",
    "HeatSet",
    "Bevel",
    "K-Mini",
    "Bent",
    "Hoof",
    "Blade",
    "Micro",
    "Custom 1",
    "Custom 2"
};
#define TIP_NAME_COUNT ((uint8_t)(sizeof(k_tip_names) / sizeof(k_tip_names[0])))

/* Luenberger DOB + FF runtime state */
typedef struct {
    uint8_t  inited;
    int8_t   last_profile_idx;
    float    t_hat;
    float    q_hat;
    float    prev_u_w;
    float    boost_filt;
    float    last_set_c;
} dob_state_t;

/* Shared 50 Hz Thermal Ping state (used by both Auto-ID and Wizard) */
typedef struct {
    uint8_t  active;
    uint8_t  phase;       /* 0=pre, 1=heat, 2=cool */
    uint16_t tick;
    uint16_t cool_tick;
    float    t0_sum;
    uint16_t t0_cnt;
    float    t0_c;
    float    a_sum;
    uint16_t a_cnt;
    float    b_sum;
    uint16_t b_cnt;
    float    c_sum;
    uint16_t c_cnt;
    uint32_t mohm_sum;
    uint16_t mohm_cnt;
} ping_state_t;

/* Warm passive cooling watcher state (3.0 s averaged-endpoint window for >45C Auto-ID) */
typedef struct {
    uint8_t  watching;
    uint16_t ticks;
    float    t0_sum;
    uint16_t t0_cnt;
    float    t1_sum;
    uint16_t t1_cnt;
    float    amb_c;
} warm_watch_t;

/* Wizard characterization control state */
typedef struct {
    uint8_t       state;        /* tip_wiz_ctrl_state_t */
    uint8_t       abort_reason;
    uint8_t       slot_idx;
    uint8_t       name_idx;
    uint8_t       overheat_cnt;
    uint8_t       undock_cnt;
    uint16_t      tick;
    uint16_t      ramp_t_lo;
    uint16_t      ramp_t_hi;
    float         ramp_temp_lo;
    float         ramp_temp_hi;
    float         pmax_sum;
    uint16_t      pmax_cnt;
    float         pidle_sum;
    uint16_t      pidle_cnt;
    float         cool_t0;
    float         cool_amb;
    tip_profile_t result;
    dob_state_t   wiz_dob;
} wiz_ctrl_t;

/* All persistent / runtime state in .v133_bss (NOLOAD, zeroed in tip_ctrl_init) */
typedef struct {
    uint8_t      inited;
    uint8_t      store_loaded;
    uint8_t      store_dirty;
    uint8_t      flash_page_idx;   /* 0..3 active page in wear-leveling ring, 0xFF=none */
    int8_t       detected_idx;     /* -1 = unknown, 0..31 = auto-ID'd */
    uint8_t      auto_ping_done;   /* 1 = already attempted cold ping for this tip */
    uint8_t      auto_ping_dock_override;
    uint8_t      prev_no_tip;
    uint8_t      insert_settle_ticks;
    uint8_t      dock_stable_ticks;
    uint8_t      base_offset_saved;
    int8_t       base_offset_c;
    uint16_t     base_presets[3];
    tip_store_t  store;
    dob_state_t  dob;
    ping_state_t ping;
    warm_watch_t warm;
    wiz_ctrl_t   wiz;
} tip_ctrl_ctx_t;

static tip_ctrl_ctx_t g_tip __attribute__((section(".v133_bss")));

/* -------------------------------------------------------------------------- */
/* Helpers                                                                    */
/* -------------------------------------------------------------------------- */

static uint32_t crc32_calc(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFU;
    for (uint32_t i = 0U; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (uint8_t b = 0U; b < 8U; b++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

static float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static float fast_absf(float v)
{
    return (v < 0.0f) ? -v : v;
}

/* Pure-C ln(x) for x > 0 (avoids libm/newlib errno .data bloat); <0.02% error */
static float fast_logf(float x)
{
    if (x <= 0.0f) return 0.0f;
    int e = 0;
    while (x >= 2.0f) { x *= 0.5f; e++; }
    while (x < 0.5f)  { x *= 2.0f; e--; }
    float y  = (x - 1.0f) / (x + 1.0f);
    float y2 = y * y;
    float ln_m = 2.0f * y * (1.0f + y2 * (0.3333333f + y2 * 0.2f));
    return ln_m + (float)e * 0.6931472f;
}

uint8_t tip_ctrl_phys_in_stand(void)
{
    /* PB7 == 0 means iron is physically seated in the stand. */
    return ((GPIOB_IDR & 0x0080U) == 0U) ? 1U : 0U;
}

const char *tip_ctrl_name_by_idx(uint8_t name_idx)
{
    if (name_idx >= TIP_NAME_COUNT) {
        return "Custom";
    }
    return k_tip_names[name_idx];
}

const char *tip_ctrl_profile_name(const tip_profile_t *p)
{
    if (p != 0 && p->custom_name[0] != '\0') {
        return p->custom_name;
    }
    return tip_ctrl_name_by_idx((p != 0) ? p->name_idx : 0U);
}

const char *tip_ctrl_badge_text(uint16_t *color_out)
{
    if (g_tip.inited == 0U || (g_error_flags & 0x01U) != 0U ||
        g_tip_model_idx >= 5U || tip_ctrl_valid_count() == 0U) {
        if (color_out != 0) *color_out = 0x9492U;
        return "";
    }
    int8_t act = tip_ctrl_active_idx();
    if (act >= 0) {
        const tip_profile_t *p = &g_tip.store.profiles[act];
        if (color_out != 0) *color_out = (p->boost_en != 0U) ? 0xFD20U : 0x07FFU;
        return tip_ctrl_profile_name(p);
    }
    if (color_out != 0) *color_out = 0x9492U;
    return "Unknown";
}

uint8_t tip_ctrl_name_count(void)
{
    return TIP_NAME_COUNT;
}

static void tip_store_set_defaults(void)
{
    memset(&g_tip.store, 0, sizeof(g_tip.store));
    g_tip.store.magic      = TIP_STORE_MAGIC;
    g_tip.store.version    = TIP_STORE_VERSION;
    g_tip.store.auto_id_en = 1U;
    g_tip.store.manual_idx = TIP_SEL_AUTO; /* Stock PID until a tip is positively ID'd */
    g_tip.store.crc32      = crc32_calc((const uint8_t *)&g_tip.store,
                                        (uint32_t)(sizeof(tip_store_t) - sizeof(uint32_t)));
}

static uint32_t tip_page_addr(uint8_t page_idx)
{
    return TIP_STORE_BASE_ADDR + ((uint32_t)page_idx * TIP_STORE_PAGE_SIZE);
}

static void tip_store_load(void)
{
    uint8_t  best_page = 0xFFU;
    uint32_t best_seq  = 0U;

    for (uint8_t i = 0U; i < TIP_STORE_PAGES; i++) {
        const tip_store_t *fs = (const tip_store_t *)(uintptr_t)tip_page_addr(i);
        if (fs->magic == TIP_STORE_MAGIC && fs->version == TIP_STORE_VERSION) {
            uint32_t calc = crc32_calc((const uint8_t *)fs,
                                       (uint32_t)(sizeof(tip_store_t) - sizeof(uint32_t)));
            if (calc == fs->crc32 && (best_page == 0xFFU || fs->seq > best_seq)) {
                best_page = i;
                best_seq  = fs->seq;
            }
        }
    }

    if (best_page != 0xFFU) {
        memcpy(&g_tip.store, (const void *)(uintptr_t)tip_page_addr(best_page), sizeof(tip_store_t));
        for (uint8_t k = 0U; k < TIP_MAX_PROFILES; k++) {
            g_tip.store.profiles[k].custom_name[TIP_CUSTOM_NAME_MAX] = '\0';
        }
        g_tip.flash_page_idx = best_page;
        g_tip.store_loaded = 1U;
        return;
    }

    /* Auto-migrate v4 (36 B) or v5 (48 B) -> v6 (60 B with custom_name[12]) in RAM */
    tip_store_set_defaults();
    uint32_t best_old_seq = 0U;
    uint8_t  found_old    = 0U;
    for (uint8_t i = 0U; i < TIP_STORE_PAGES; i++) {
        const uint8_t *raw = (const uint8_t *)(uintptr_t)tip_page_addr(i);
        uint32_t magic, seq, stored_crc;
        uint16_t ver;
        memcpy(&magic, raw, 4U);
        memcpy(&ver, raw + 4U, 2U);
        if (magic == TIP_STORE_MAGIC && (ver == 4U || ver == 5U)) {
            uint32_t prof_sz = (ver == 4U) ? 36U : 48U;
            uint32_t old_sz = 8U + (prof_sz * TIP_MAX_PROFILES) + 4U; /* without crc32 */
            memcpy(&seq, raw + old_sz - 4U, 4U);
            memcpy(&stored_crc, raw + old_sz, 4U);
            if (crc32_calc(raw, old_sz) == stored_crc && (found_old == 0U || seq > best_old_seq)) {
                found_old    = 1U;
                best_old_seq = seq;
                g_tip.store.auto_id_en = raw[6U];
                g_tip.store.manual_idx = raw[7U];
                for (uint8_t k = 0U; k < TIP_MAX_PROFILES; k++) {
                    memset(&g_tip.store.profiles[k], 0, sizeof(tip_profile_t));
                    memcpy(&g_tip.store.profiles[k], raw + 8U + (prof_sz * k), prof_sz);
                }
                g_tip.store_dirty = 1U;
            }
        }
    }
    g_tip.flash_page_idx = 0xFFU;
    g_tip.store_loaded = 1U;
}

void tip_ctrl_init(void)
{
    memset(&g_tip, 0, sizeof(g_tip));
    g_tip.inited = 1U;
    g_tip.detected_idx = -1;
    g_tip.dob.last_profile_idx = -1;
    g_tip.flash_page_idx = 0xFFU;
    tip_store_load();
}

static void ensure_inited(void)
{
    if (g_tip.inited == 0U) {
        tip_ctrl_init();
    }
}

void tip_ctrl_mark_dirty(void)
{
    ensure_inited();
    g_tip.store_dirty = 1U;
}

void tip_ctrl_flush_if_dirty(void)
{
#ifdef TC22_DRY_RUN_HEATER_DISABLED
    g_tip.store_dirty = 0U;
    return;
#else
    if (g_tip.inited == 0U || g_tip.store_dirty == 0U) {
        return;
    }

    /* No-op diff guard: skip flash erase/write if payload is unchanged */
    if (g_tip.flash_page_idx < TIP_STORE_PAGES) {
        const tip_store_t *cur = (const tip_store_t *)(uintptr_t)tip_page_addr(g_tip.flash_page_idx);
        uint32_t payload_len = (uint32_t)((const uint8_t *)&g_tip.store.seq - (const uint8_t *)&g_tip.store);
        if (memcmp(cur, &g_tip.store, payload_len) == 0) {
            g_tip.store_dirty = 0U;
            return;
        }
    }

    /* Wear-leveled 4-page ring: write to next page so previous page stays
     * intact if power is lost during erase/program. */
    uint8_t next_page = (g_tip.flash_page_idx < TIP_STORE_PAGES)
                      ? (uint8_t)((g_tip.flash_page_idx + 1U) % TIP_STORE_PAGES)
                      : 0U;
    uint32_t dst_addr = tip_page_addr(next_page);

    g_tip.store.magic   = TIP_STORE_MAGIC;
    g_tip.store.version = TIP_STORE_VERSION;
    g_tip.store.seq++;
    g_tip.store.crc32   = crc32_calc((const uint8_t *)&g_tip.store,
                                     (uint32_t)(sizeof(tip_store_t) - sizeof(uint32_t)));

    __asm volatile ("cpsid i");
    Heater_EmergencyOff(0U);
    Flash_Unlock();
    Flash_ErasePage(dst_addr);

    const uint16_t *src = (const uint16_t *)(const void *)&g_tip.store;
    uint32_t hw_count   = (uint32_t)((sizeof(tip_store_t) + 1U) / 2U);
    uint32_t dst        = dst_addr;
    for (uint32_t i = 0U; i < hw_count; i++) {
        Flash_ProgramHalfWord(dst, src[i]);
        dst += 2U;
    }
    Flash_Lock();
    g_tip.flash_page_idx = next_page;
    g_tip.store_dirty = 0U;
    __asm volatile ("cpsie i");
#endif
}

tip_store_t *tip_ctrl_store(void)
{
    ensure_inited();
    return &g_tip.store;
}

uint8_t tip_ctrl_valid_count(void)
{
    ensure_inited();
    uint8_t n = 0U;
    for (uint8_t i = 0U; i < TIP_MAX_PROFILES; i++) {
        if (g_tip.store.profiles[i].valid != 0U) {
            n++;
        }
    }
    return n;
}

int8_t tip_ctrl_detected_idx(void)
{
    ensure_inited();
    return g_tip.detected_idx;
}

int8_t tip_ctrl_active_idx(void)
{
    ensure_inited();
    uint8_t m = g_tip.store.manual_idx;
    if (m == TIP_SEL_STOCK_PID) {
        return -1;
    }
    if (m < TIP_MAX_PROFILES) {
        return (g_tip.store.profiles[m].valid != 0U) ? (int8_t)m : -1;
    }
    /* TIP_SEL_AUTO: Stock PID unless a valid profile is positively ID'd */
    if (g_tip.detected_idx >= 0 && g_tip.detected_idx < (int8_t)TIP_MAX_PROFILES &&
        g_tip.store.profiles[g_tip.detected_idx].valid != 0U) {
        return g_tip.detected_idx;
    }
    return -1;
}

float tip_ctrl_last_qhat(void)
{
    return g_tip.dob.q_hat;
}

float tip_ctrl_last_boost(void)
{
    return g_tip.dob.boost_filt;
}

void tip_ctrl_save_profile(uint8_t slot, const tip_profile_t *p)
{
    ensure_inited();
    if (p == 0) {
        return;
    }
    uint8_t n = tip_ctrl_valid_count();
    if (slot > n) {
        slot = n; /* Keep array dense (no gaps) */
    }
    if (slot >= TIP_MAX_PROFILES) {
        slot = TIP_MAX_PROFILES - 1U;
    }
    g_tip.store.profiles[slot] = *p;
    g_tip.store.profiles[slot].valid = 1U;
    g_tip.detected_idx = (int8_t)slot;
    g_tip.auto_ping_done = 1U;
    tip_ctrl_mark_dirty();
}

void tip_ctrl_delete_profile(uint8_t slot)
{
    ensure_inited();
    uint8_t n = tip_ctrl_valid_count();
    if (slot >= n) {
        return;
    }
    /* Shift all higher slots down by 1 so no empty gaps remain */
    for (uint8_t i = slot; i + 1U < TIP_MAX_PROFILES; i++) {
        g_tip.store.profiles[i] = g_tip.store.profiles[i + 1U];
    }
    memset(&g_tip.store.profiles[TIP_MAX_PROFILES - 1U], 0, sizeof(tip_profile_t));

    /* Keep detected_idx and manual_idx consistent with compacted indices */
    if (g_tip.detected_idx == (int8_t)slot) {
        g_tip.detected_idx = -1;
        g_tip.auto_ping_done = 0U;
    } else if (g_tip.detected_idx > (int8_t)slot) {
        g_tip.detected_idx--;
    }

    if (g_tip.store.manual_idx == slot) {
        g_tip.store.manual_idx = TIP_SEL_AUTO;
    } else if (g_tip.store.manual_idx < TIP_MAX_PROFILES && g_tip.store.manual_idx > slot) {
        g_tip.store.manual_idx--;
    }

    tip_ctrl_mark_dirty();
}

void tip_ctrl_clear_profiles(void)
{
    ensure_inited();
    tip_store_set_defaults();
    g_tip.detected_idx = -1;
    g_tip.auto_ping_done = 0U;
    tip_ctrl_mark_dirty();
}

/* -------------------------------------------------------------------------- */
/* Unified 50 Hz Luenberger DOB + FF Core                                     */
/* -------------------------------------------------------------------------- */

static uint16_t dob_compute_step(dob_state_t *st, const tip_profile_t *p,
                                 float setpoint_c, float raw_c, float amb_c,
                                 uint8_t enable_t2_boost, uint8_t tool_state)
{
    const float dt = 0.02f; /* 50 Hz control loop */
    float c_th  = (p->c_th > 0.5f) ? p->c_th : 2.3f;
    float r_th  = (p->r_th > 5.0f) ? p->r_th : 38.0f;
    float p_max = (p->p_max_w >= 50U) ? (float)p->p_max_w : 165.0f;
    float kp    = (p->kp > 5.0f) ? p->kp : 36.0f;
    const float wn   = 8.0f;
    const float zeta = 0.85f;

    if (st->inited == 0U) {
        st->inited     = 1U;
        st->t_hat      = raw_c;
        st->q_hat      = 0.0f;
        st->prev_u_w   = 0.0f;
        st->boost_filt = 0.0f;
        st->last_set_c = setpoint_c;
    }

    /* 1. Luenberger 2-state observer update (T_hat, q_hat) */
    float g1 = 2.0f * zeta * wn;
    float g2 = c_th * wn * wn;
    float innov = raw_c - st->t_hat;
    float dt_hat = (st->prev_u_w - (st->t_hat - amb_c) / r_th - st->q_hat) / c_th + g1 * innov;
    float dq_hat = -g2 * innov;

    st->t_hat += dt_hat * dt;
    st->q_hat  = clampf(st->q_hat + dq_hat * dt, -30.0f, p_max * 0.95f);

    /* 2. Load-Proportional T2 Boost (per-tip boost_en + Dynamic Boost Trigger/Min/Max/Ratio) */
    float eff_set = setpoint_c;
    if (enable_t2_boost != 0U) {
        volatile uint8_t *preset = g_active_preset_ptr;
        uint8_t cfg_b = (preset != 0) ? preset[0x2EU] : 0U;
        if (p->boost_en != 0U && preset != 0 && tool_state == 0U &&
            setpoint_c < 380.0f && fast_absf(raw_c - setpoint_c) < 40.0f) {
            float trig_w    = (float)preset[0x2FU];
            float min_b     = (float)preset[0x30U];
            float max_b     = (float)preset[0x31U];
            float ratio_cpw = (p->r_tip_cpw > 0.01f) ? p->r_tip_cpw : ((float)(cfg_b >> 1) * 0.1f);
            float boost_tgt = 0.0f;
            if (st->q_hat > trig_w) {
                boost_tgt = clampf((st->q_hat - trig_w) * ratio_cpw, min_b, max_b);
            }
            /* Fast attack (0.25s) on joint contact, immediate release (0.20s) on lift-off */
            float tau = (boost_tgt > st->boost_filt) ? 0.25f : 0.20f;
            float alpha = dt / (tau + dt);
            st->boost_filt += alpha * (boost_tgt - st->boost_filt);
            if (st->boost_filt < 0.2f && boost_tgt == 0.0f) {
                st->boost_filt = 0.0f;
            }
            g_dtc_offset_u16 = (uint16_t)(st->boost_filt + 0.5f);
            eff_set = setpoint_c + st->boost_filt;
        } else {
            st->boost_filt = 0.0f;
            g_dtc_offset_u16 = 0U;
        }
    }

    /* 3. 60 ms coast-ahead prediction + feedforward + proportional feedback */
    float dt_rate = (st->prev_u_w - (st->t_hat - amb_c) / r_th - st->q_hat) / c_th;
    float t_pred  = st->t_hat + 0.06f * dt_rate;
    float err     = eff_set - t_pred;

    float u_ff_w  = (eff_set - amb_c) / r_th + st->q_hat;
    float duty_ff = (u_ff_w / p_max) * 1000.0f;
    float duty_f  = duty_ff + kp * err;

    /* Clamp and update prev_u_w for next observer tick */
    uint16_t duty;
    if (duty_f <= 0.0f) {
        duty = 0U;
    } else if (duty_f >= 1000.0f) {
        duty = 1000U;
    } else {
        duty = (uint16_t)(duty_f + 0.5f);
    }

    /* Anti-windup: prevent q_hat from winding further away from 0 while saturated,
     * but ALWAYS allow q_hat to unwind back toward 0 (e.g. on joint lift-off!). */
    if ((duty == 1000U && dq_hat > 0.0f && st->q_hat > 0.0f) ||
        (duty == 0U    && dq_hat < 0.0f && st->q_hat < 0.0f)) {
        st->q_hat -= dq_hat * dt;
    }

    st->prev_u_w   = ((float)duty / 1000.0f) * p_max;
    st->last_set_c = setpoint_c;
    return duty;
}

/* -------------------------------------------------------------------------- */
/* 50 Hz Thermal Ping Engine (100 ms @ 90%, 65 C hard cap, 1.7 s cool)        */
/* -------------------------------------------------------------------------- */

static void ping_start(void)
{
    memset(&g_tip.ping, 0, sizeof(g_tip.ping));
    g_tip.ping.active = 1U;
    g_tip.ping.phase  = 0U; /* Pre-baseline */
}

static uint16_t normalize_mohm_25c(uint16_t r_meas, int32_t temp_c);

/* Returns: 0 = running, 1 = finished (out_rba/rca/mohm valid), -1 = invalid */
static int ping_step(float raw_c, uint16_t *duty_out,
                     float *out_rba, float *out_rca, uint16_t *out_mohm)
{
    ping_state_t *pg = &g_tip.ping;
    uint8_t valid_t = (raw_c > 5.0f && raw_c < 450.0f) ? 1U : 0U;

    if (pg->phase == 0U) {
        /* 200 ms baseline (10 ticks @ 50 Hz) */
        *duty_out = 0U;
        if (valid_t != 0U) {
            pg->t0_sum += raw_c;
            pg->t0_cnt++;
        }
        pg->tick++;
        if (pg->tick >= 10U) {
            pg->t0_c  = (pg->t0_cnt > 0U) ? (pg->t0_sum / (float)pg->t0_cnt) : raw_c;
            pg->phase = 1U;
            pg->tick  = 0U;
        }
        return 0;
    }

    if (pg->phase == 1U) {
        /* 100 ms heat pulse (5 ticks @ 50 Hz), hard 65 C cap */
        if (valid_t != 0U && raw_c >= 65.0f) {
            *duty_out = 0U;
            pg->phase = 2U;
            pg->cool_tick = 0U;
            return 0;
        }
        *duty_out = 900U;
        if (g_tip_mohm_u16 > 500U && g_tip_mohm_u16 < 10000U) {
            pg->mohm_sum += g_tip_mohm_u16;
            pg->mohm_cnt++;
        }
        pg->tick++;
        if (pg->tick >= 5U) {
            pg->phase = 2U;
            pg->cool_tick = 0U;
        }
        return 0;
    }

    /* Phase 2: 1700 ms passive decay (85 ticks @ 50 Hz) */
    *duty_out = 0U;
    pg->cool_tick++;
    if (valid_t != 0U) {
        float dt_c = raw_c - pg->t0_c;
        /* Window A: 100..250 ms (ticks 5..13) */
        if (pg->cool_tick >= 5U && pg->cool_tick <= 13U) {
            pg->a_sum += dt_c;
            pg->a_cnt++;
        }
        /* Window B: 600..900 ms (ticks 30..45) */
        if (pg->cool_tick >= 30U && pg->cool_tick <= 45U) {
            pg->b_sum += dt_c;
            pg->b_cnt++;
        }
        /* Window C: 1200..1600 ms (ticks 60..80) */
        if (pg->cool_tick >= 60U && pg->cool_tick <= 80U) {
            pg->c_sum += dt_c;
            pg->c_cnt++;
        }
    }

    if (pg->cool_tick >= 85U) {
        pg->active = 0U;
        if (pg->a_cnt == 0U || pg->b_cnt == 0U || pg->c_cnt == 0U) {
            return -1;
        }
        float ma = pg->a_sum / (float)pg->a_cnt;
        float mb = pg->b_sum / (float)pg->b_cnt;
        float mc = pg->c_sum / (float)pg->c_cnt;
        if (ma < 0.5f) {
            return -1;
        }
        *out_rba  = mb / ma;
        *out_rca  = mc / ma;
        uint16_t raw_mohm = (pg->mohm_cnt > 0U) ? (uint16_t)(pg->mohm_sum / pg->mohm_cnt) : g_tip_mohm_u16;
        *out_mohm = normalize_mohm_25c(raw_mohm, (int32_t)pg->t0_c);
        return 1;
    }
    return 0;
}

/* Normalize measured cartridge resistance back to 25 C reference using empirically
 * measured C245 TCR (~+18 mOhm / 100 C) so hot-swaps align with cold Wizard baselines. */
static uint16_t normalize_mohm_25c(uint16_t r_meas, int32_t temp_c)
{
    if (r_meas < 500U || r_meas > 10000U || temp_c <= 25) {
        return r_meas;
    }
    int32_t dt = temp_c - 25;
    if (dt > 425) dt = 425;
    int32_t corr = (int32_t)r_meas - ((dt * 18 + 50) / 100);
    return (corr < 500) ? 500U : (uint16_t)corr;
}

/* Refine stored tip_mohm over time via 80/20 EMA on high-confidence COLD ID.
 * Only marks flash dirty if the mean shifts by >= 8 mOhm (flash-wear friendly). */
static void refine_tip_mohm(int8_t idx, uint16_t r_meas)
{
    if (idx < 0 || idx >= (int8_t)TIP_MAX_PROFILES || r_meas < 500U || r_meas > 10000U) {
        return;
    }
    tip_profile_t *p = &g_tip.store.profiles[idx];
    if (p->valid == 0U) {
        return;
    }
    if (p->tip_mohm < 500U) {
        p->tip_mohm = r_meas;
        tip_ctrl_mark_dirty();
        return;
    }
    int32_t diff = (int32_t)r_meas - (int32_t)p->tip_mohm;
    if (diff < -120 || diff > 120) {
        return; /* Outlier / bad contact — ignore */
    }
    uint16_t updated = (uint16_t)(((uint32_t)p->tip_mohm * 4U + (uint32_t)r_meas + 2U) / 5U);
    int32_t delta = (int32_t)updated - (int32_t)p->tip_mohm;
    if (delta < 0) delta = -delta;
    p->tip_mohm = updated;
    if (delta >= 8) {
        tip_ctrl_mark_dirty();
    }
}

/* Helper: is profile i compatible with measured electrical resistance r_mohm? */
static uint8_t mohm_compatible(const tip_profile_t *p, uint16_t r_mohm)
{
    if (r_mohm < 500U || r_mohm > 10000U || p->tip_mohm < 500U) {
        return 1U; /* Resistance unavailable -> don't exclude */
    }
    int32_t diff = (int32_t)r_mohm - (int32_t)p->tip_mohm;
    if (diff < 0) diff = -diff;
    return (diff <= 120) ? 1U : 0U;
}

/* Stage 1: Instant electrical resistance Auto-ID (works at ANY temp, <0.3 s, zero pulse).
 * Returns 0..31 ONLY if uniquely matched (<= 45 mOhm) with >= 110 mOhm margin to runner-up. */
static int8_t match_mohm_profile(uint16_t r_mohm)
{
    if (r_mohm < 500U || r_mohm > 10000U) {
        return -1;
    }
    int8_t  best_i = -1;
    int32_t best_d = 100000;
    int32_t sec_d  = 100000;
    uint8_t valid_n = 0U;

    for (uint8_t i = 0U; i < TIP_MAX_PROFILES; i++) {
        const tip_profile_t *p = &g_tip.store.profiles[i];
        if (p->valid == 0U || p->tip_mohm < 500U) continue;
        valid_n++;
        int32_t d = (int32_t)r_mohm - (int32_t)p->tip_mohm;
        if (d < 0) d = -d;
        if (d < best_d) {
            sec_d  = best_d;
            best_d = d;
            best_i = (int8_t)i;
        } else if (d < sec_d) {
            sec_d = d;
        }
    }
    if (best_i >= 0 && best_d <= 45) {
        if (valid_n == 1U || (sec_d >= 110 && sec_d >= best_d * 2)) {
            return best_i;
        }
    }
    return -1;
}

/* Stage 3: Match (r_ba, r_ca) among R_mohm-compatible profiles; returns 0..31 or -1 */
static int8_t match_ping_profile(float r_ba, float r_ca, uint16_t r_mohm)
{
    int8_t best_i = -1;
    float  best_d2 = 1e9f;
    for (uint8_t i = 0U; i < TIP_MAX_PROFILES; i++) {
        const tip_profile_t *p = &g_tip.store.profiles[i];
        if (p->valid == 0U || mohm_compatible(p, r_mohm) == 0U) continue;
        float dba = r_ba - p->r_ba;
        float dca = r_ca - p->r_ca;
        float d2  = dba * dba + dca * dca;
        if (d2 < best_d2) {
            best_d2 = d2;
            best_i  = (int8_t)i;
        }
    }
    /* Threshold: Euclidean distance < 0.16 (d^2 < 0.0256) */
    if (best_i >= 0 && best_d2 < 0.0256f) {
        return best_i;
    }
    return -1;
}

/* Stage 2: Match passive cooling tau_s among R_mohm-compatible profiles */
static int8_t match_tau_profile(float tau_s, uint16_t r_mohm)
{
    int8_t best_i = -1;
    float  best_err = 1e9f;
    float  second_err = 1e9f;
    uint8_t valid_n = 0U;

    for (uint8_t i = 0U; i < TIP_MAX_PROFILES; i++) {
        const tip_profile_t *p = &g_tip.store.profiles[i];
        if (p->valid == 0U || p->tau_cool_s < 10.0f || mohm_compatible(p, r_mohm) == 0U) continue;
        valid_n++;
        float err = fast_absf(tau_s - p->tau_cool_s) / p->tau_cool_s;
        if (err < best_err) {
            second_err = best_err;
            best_err = err;
            best_i = (int8_t)i;
        } else if (err < second_err) {
            second_err = err;
        }
    }
    if (best_i >= 0 && best_err < 0.12f) {
        if (valid_n == 1U || second_err > best_err * 1.4f) {
            return best_i;
        }
    }
    return -1;
}

/* -------------------------------------------------------------------------- */
/* Wizard Control Engine (runs inside 50 Hz control hook)                     */
/* -------------------------------------------------------------------------- */

void tip_wiz_ctrl_start(uint8_t slot_idx, uint8_t name_idx)
{
    ensure_inited();
    memset(&g_tip.wiz, 0, sizeof(g_tip.wiz));
    g_tip.wiz.slot_idx = (slot_idx < TIP_MAX_PROFILES) ? slot_idx : 0U;
    g_tip.wiz.name_idx = (name_idx < TIP_NAME_COUNT) ? name_idx : 0U;
    g_tip.wiz.result.name_idx = g_tip.wiz.name_idx;
    g_tip.wiz.state = TIP_WIZ_CTRL_PING;
    ping_start();
}

void tip_wiz_ctrl_abort(uint8_t reason)
{
    ensure_inited();
    if (g_tip.wiz.state >= TIP_WIZ_CTRL_PING && g_tip.wiz.state <= TIP_WIZ_CTRL_COOL) {
        g_tip.wiz.state = TIP_WIZ_CTRL_ABORTED;
        g_tip.wiz.abort_reason = reason;
        g_tip.ping.active = 0U;
    }
}

void tip_wiz_ctrl_reset(void)
{
    ensure_inited();
    g_tip.wiz.state = TIP_WIZ_CTRL_IDLE;
    g_tip.wiz.abort_reason = 0U;
    g_tip.ping.active = 0U;
}

void tip_wiz_ctrl_get_status(tip_wiz_status_t *out)
{
    ensure_inited();
    if (out == 0) return;
    out->state        = g_tip.wiz.state;
    out->abort_reason = g_tip.wiz.abort_reason;
    out->slot_idx     = g_tip.wiz.slot_idx;
    out->result       = g_tip.wiz.result;

    uint8_t pct = 0U;
    if (g_tip.wiz.state == TIP_WIZ_CTRL_PING) {
        uint32_t t = (g_tip.ping.phase == 0U) ? g_tip.ping.tick
                   : (g_tip.ping.phase == 1U) ? (10U + g_tip.ping.tick)
                   : (15U + g_tip.ping.cool_tick);
        pct = (uint8_t)((t * 100U) / 100U);
    } else if (g_tip.wiz.state == TIP_WIZ_CTRL_HEATUP) {
        float raw_c = g_raw_temp_f32;
        pct = (uint8_t)clampf(((raw_c - 40.0f) / 270.0f) * 100.0f, 0.0f, 100.0f);
    } else if (g_tip.wiz.state == TIP_WIZ_CTRL_SOAK) {
        pct = (uint8_t)((g_tip.wiz.tick * 100U) / 900U);
    } else if (g_tip.wiz.state == TIP_WIZ_CTRL_COOL) {
        pct = (uint8_t)((g_tip.wiz.tick * 100U) / 300U);
    } else if (g_tip.wiz.state == TIP_WIZ_CTRL_DONE) {
        pct = 100U;
    }
    if (pct > 100U) pct = 100U;
    out->progress_pct = pct;
}

static int wizard_control_step(float raw_c, float amb_c, uint16_t *duty_out)
{
    wiz_ctrl_t *w = &g_tip.wiz;
    if (w->state < TIP_WIZ_CTRL_PING || w->state > TIP_WIZ_CTRL_COOL) {
        return 0;
    }

    /* Continuous safety checks: physical stand dock, fatal fault, 3-cycle overheat */
    if (tip_ctrl_phys_in_stand() == 0U) {
        w->undock_cnt++;
        if (w->undock_cnt >= 3U) {
            tip_wiz_ctrl_abort(1U); /* undocked */
            *duty_out = 0U;
            return 1;
        }
    } else {
        w->undock_cnt = 0U;
    }

    if ((g_error_flags & 0x05U) != 0U) {
        tip_wiz_ctrl_abort(3U); /* fatal fault / no tip */
        *duty_out = 0U;
        return 1;
    }

    if (raw_c < 450.0f && raw_c >= 335.0f) {
        w->overheat_cnt++;
        if (w->overheat_cnt >= 3U) {
            tip_wiz_ctrl_abort(2U); /* overheat */
            *duty_out = 0U;
            return 1;
        }
    } else if (raw_c < 335.0f) {
        w->overheat_cnt = 0U;
    }

    /* Step 1: Thermal Ping */
    if (w->state == TIP_WIZ_CTRL_PING) {
        float r_ba = 0.0f, r_ca = 0.0f;
        uint16_t mohm = 0U;
        int rc = ping_step(raw_c, duty_out, &r_ba, &r_ca, &mohm);
        if (rc == 1) {
            w->result.r_ba     = r_ba;
            w->result.r_ca     = r_ca;
            w->result.tip_mohm = mohm;
            w->state           = TIP_WIZ_CTRL_HEATUP;
            w->tick            = 0U;
            memset(&w->wiz_dob, 0, sizeof(w->wiz_dob));
        } else if (rc < 0) {
            tip_wiz_ctrl_abort(3U);
            *duty_out = 0U;
        }
        return 1;
    }

    /* Step 2: Cold Heat-Up to 310 C -> measure P_max, C_th, Kp */
    if (w->state == TIP_WIZ_CTRL_HEATUP) {
        w->tick++;
        if (w->tick > 750U) { /* 15 s safety timeout */
            tip_wiz_ctrl_abort(5U);
            *duty_out = 0U;
            return 1;
        }

        if (raw_c < 450.0f) {
            if (w->ramp_t_lo == 0U && raw_c >= 80.0f) {
                w->ramp_t_lo    = w->tick;
                w->ramp_temp_lo = raw_c;
            }
            if (w->ramp_t_lo != 0U && w->ramp_t_hi == 0U) {
                if (g_power_w_u16 > 40U) {
                    w->pmax_sum += (float)g_power_w_u16;
                    w->pmax_cnt++;
                }
                if (raw_c >= 220.0f) {
                    w->ramp_t_hi    = w->tick;
                    w->ramp_temp_hi = raw_c;
                }
            }
        }

        /* Full power up to 270 C, then conservative DOB+FF braking to 310 C */
        if (raw_c < 270.0f || raw_c >= 450.0f) {
            *duty_out = 1000U;
            w->wiz_dob.inited = 0U;
        } else {
            tip_profile_t tmp;
            tmp.c_th    = 2.3f;
            tmp.r_th    = 38.0f;
            tmp.p_max_w = 165U;
            tmp.kp      = 36.0f;
            *duty_out = dob_compute_step(&w->wiz_dob, &tmp, 310.0f, raw_c, amb_c, 0U, 0U);
        }

        if (raw_c < 450.0f && raw_c >= 305.0f) {
            float pmax = (w->pmax_cnt > 0U) ? (w->pmax_sum / (float)w->pmax_cnt) : 165.0f;
            pmax = clampf(pmax, 80.0f, 250.0f);
            float dt_s = (w->ramp_t_hi > w->ramp_t_lo)
                       ? ((float)(w->ramp_t_hi - w->ramp_t_lo) * 0.02f) : 2.0f;
            float slope = (w->ramp_t_hi > w->ramp_t_lo)
                        ? ((w->ramp_temp_hi - w->ramp_temp_lo) / dt_s) : 70.0f;
            if (slope < 10.0f) slope = 70.0f;
            float c_th = clampf(pmax / slope, 0.8f, 8.0f);
            float kp   = clampf((2.6f * c_th / pmax) * 1000.0f, 15.0f, 90.0f);

            w->result.p_max_w = (uint16_t)(pmax + 0.5f);
            w->result.c_th    = c_th;
            w->result.r_th    = 38.0f; /* refined in soak step */
            w->result.kp      = kp;
            w->state          = TIP_WIZ_CTRL_SOAK;
            w->tick           = 0U;
        }
        return 1;
    }

    /* Step 3: 18 s Thermal Soak at 310 C -> measure P_idle & R_th */
    if (w->state == TIP_WIZ_CTRL_SOAK) {
        w->tick++;
        *duty_out = dob_compute_step(&w->wiz_dob, &w->result, 310.0f, raw_c, amb_c, 0U, 0U);
        if (w->tick >= 650U && w->tick <= 900U) {
            /* Final 5 s average idle power */
            w->pidle_sum += (float)g_power_w_u16;
            w->pidle_cnt++;
        }
        if (w->tick >= 900U) {
            float p_idle = (w->pidle_cnt > 0U) ? (w->pidle_sum / (float)w->pidle_cnt) : 7.5f;
            p_idle = clampf(p_idle, 2.0f, 40.0f);
            float r_th = clampf((310.0f - amb_c) / p_idle, 12.0f, 120.0f);
            w->result.r_th = r_th;
            w->state = TIP_WIZ_CTRL_COOL;
            w->tick  = 0U;
            *duty_out = 0U;
        }
        return 1;
    }

    /* Step 4: 6 s Passive Cool (heater OFF) -> measure tau_cool_s for warm Auto-ID */
    if (w->state == TIP_WIZ_CTRL_COOL) {
        *duty_out = 0U;
        w->tick++;
        if (w->tick == 25U && raw_c < 450.0f) {
            w->cool_t0  = raw_c;
            w->cool_amb = amb_c;
        }
        if (w->tick >= 300U) {
            float tau = w->result.r_th * w->result.c_th;
            if (raw_c < 450.0f && w->cool_t0 > w->cool_amb + 30.0f && (w->cool_t0 - raw_c) >= 2.0f) {
                float ratio = (w->cool_t0 - w->cool_amb) / (raw_c - w->cool_amb);
                if (ratio > 1.01f) {
                    tau = clampf(5.5f / fast_logf(ratio), 20.0f, 300.0f);
                }
            }
            w->result.tau_cool_s = tau;
            w->result.valid = 1U;
            w->state = TIP_WIZ_CTRL_DONE;
            Buzzer_Beep(60U);
        }
        return 1;
    }

    return 0;
}

/* -------------------------------------------------------------------------- */
/* Task_ControlLoop & Heater_SetPWM Hooks                                     */
/* -------------------------------------------------------------------------- */

void tip_ctrl_pre_state_machine(void)
{
    ensure_inited();

    /* NEVER override Scalding Protection Lock (state == 3) for Auto-ID ping! */
    if (Tool_GetState() == 3U && g_tip.wiz.state == TIP_WIZ_CTRL_IDLE) {
        g_tip.auto_ping_dock_override = 0U;
        g_tip.ping.active = 0U;
        return;
    }

    /* Override stand sensor while Wizard is heating (steps PING..SOAK)
     * or while Auto-ID cold thermal ping is actively running. */
    uint8_t need_override = 0U;
    if (g_tip.wiz.state >= TIP_WIZ_CTRL_PING && g_tip.wiz.state <= TIP_WIZ_CTRL_SOAK) {
        need_override = 1U;
    } else if (g_tip.auto_ping_dock_override != 0U) {
        need_override = 1U;
    }

    if (need_override != 0U && (g_error_flags & 0x05U) == 0U) {
        g_stand_state_u8  = 1U;
        g_stand_hist_u16  = 0xFFFFU;
        if (Tool_GetState() != 0U) {
            Tool_SetState(0U);
            g_sleep_timer_u32   = 0U;
            g_standby_timer_u32 = 0U;
        }
    }
}

int tip_ctrl_dob_active(void)
{
    ensure_inited();
    if (g_tip.wiz.state >= TIP_WIZ_CTRL_PING && g_tip.wiz.state <= TIP_WIZ_CTRL_COOL) {
        return 1;
    }
    return (tip_ctrl_active_idx() >= 0) ? 1 : 0;
}

int tip_ctrl_control_hook(uint16_t *duty_out)
{
    if (g_tip.inited == 0U) {
        return 0;
    }

    float raw_c = g_raw_temp_f32;
    float amb_c = (float)g_amb_temp_dc * 0.1f;
    if (amb_c < 5.0f || amb_c > 60.0f) amb_c = 25.0f;

    /* 1. Wizard takes priority over normal operation (and holds heater OFF on DONE/ABORTED) */
    if (g_tip.wiz.state != TIP_WIZ_CTRL_IDLE) {
        g_tip.auto_ping_dock_override = 0U;
        if (g_tip.wiz.state <= TIP_WIZ_CTRL_COOL) {
            return wizard_control_step(raw_c, amb_c, duty_out);
        }
        *duty_out = 0U;
        return 1;
    }

    /* 2. Track tip removal / insertion */
    uint8_t no_tip = ((g_error_flags & 0x01U) != 0U || g_tip_model_idx == 6U) ? 1U : 0U;
    if (no_tip != 0U) {
        g_tip.prev_no_tip = 1U;
        g_tip.detected_idx = -1;
        g_tip.auto_ping_done = 0U;
        g_tip.auto_ping_dock_override = 0U;
        g_tip.ping.active = 0U;
        g_tip.warm.watching = 0U;
        g_tip.dob.inited = 0U;
        g_tip.insert_settle_ticks = 0U;
        return 0;
    }
    if (g_tip.prev_no_tip != 0U) {
        /* Fresh tip inserted: let stock Tip_DetectModel settle for 0.5 s */
        g_tip.insert_settle_ticks++;
        if (g_tip.insert_settle_ticks < 25U) {
            return 0;
        }
        g_tip.prev_no_tip = 0U;
    }

    /* 3. Auto-ID (only in Auto mode, enabled, with >=1 saved profile, not in calibration) */
    uint8_t phys_docked = tip_ctrl_phys_in_stand();
    uint8_t st_now      = Tool_GetState();
    if (phys_docked != 0U && g_stand_state_u8 == 0U) {
        if (g_tip.dock_stable_ticks < 25U) g_tip.dock_stable_ticks++;
    } else if (g_tip.auto_ping_dock_override == 0U) {
        g_tip.dock_stable_ticks = 0U;
    }

    if (g_tip.store.manual_idx == TIP_SEL_AUTO &&
        g_tip.store.auto_id_en != 0U &&
        g_cal_override_u16 == 0U &&
        tip_ctrl_valid_count() > 0U &&
        g_tip.detected_idx < 0) {

        uint16_t r_mohm = normalize_mohm_25c(g_tip_mohm_u16, (int32_t)raw_c);

        /* Stage 1: Instant Electrical Resistance ID (works at ANY temp, <0.3 s, zero pulse) */
        if (g_tip.ping.active == 0U) {
            int8_t r_match = match_mohm_profile(r_mohm);
            if (r_match >= 0) {
                g_tip.detected_idx = r_match;
                g_tip.auto_ping_done = 1U;
                g_tip.dob.inited = 0U;
                g_tip.warm.watching = 0U;
                if (raw_c <= 60.0f) {
                    refine_tip_mohm(r_match, r_mohm);
                }
            }
        }

        /* Stage 3 (active): Cold Thermal Ping */
        if (g_tip.detected_idx < 0 && g_tip.ping.active != 0U) {
            if (phys_docked == 0U || (g_error_flags & 0x05U) != 0U || st_now == 3U) {
                /* User lifted iron, fault occurred, or Scald Lock active -> abort immediately */
                g_tip.ping.active = 0U;
                g_tip.auto_ping_dock_override = 0U;
                *duty_out = 0U;
                return (st_now == 3U) ? 1 : 0;
            }
            float r_ba = 0.0f, r_ca = 0.0f;
            uint16_t mohm = 0U;
            int rc = ping_step(raw_c, duty_out, &r_ba, &r_ca, &mohm);
            if (rc != 0) {
                g_tip.auto_ping_dock_override = 0U;
                g_tip.auto_ping_done = 1U;
                /* Return cleanly to Sleep in stand so iron doesn't heat up after ping */
                g_stand_state_u8 = 0U;
                g_stand_hist_u16 = 0U;
                Tool_SetState(1U);
                if (rc == 1) {
                    int8_t matched = match_ping_profile(r_ba, r_ca, mohm);
                    if (matched >= 0) {
                        g_tip.detected_idx = matched;
                        g_tip.dob.inited = 0U;
                        refine_tip_mohm(matched, mohm);
                        Buzzer_Beep(30U);
                    }
                }
            }
            return 1;
        }

        /* Start Cold Thermal Ping ONLY if:
         * - NOT yet ID'd by Stage 1 resistance
         * - NOT in Scald Lock (state != 3) and NOT in Run (state != 0) -> Sleep/Standby (1 or 2)
         * - Confirmed docked (stock debounced + PB7 stable >= 300 ms)
         * - Cold (<= 45 C) and no fatal fault */
        if (g_tip.detected_idx < 0 && (st_now == 1U || st_now == 2U) &&
            g_tip.dock_stable_ticks >= 15U && g_tip.auto_ping_done == 0U &&
            raw_c > 5.0f && raw_c <= 45.0f && (g_error_flags & 0x05U) == 0U) {
            g_tip.auto_ping_dock_override = 1U;
            ping_start();
            *duty_out = 0U;
            return 1;
        }

        /* Stage 2: Fast 3.0 s Averaged Passive Cooling-Curve ID (ANY temp > 45 C, heater OFF —
         * 0.5 s start avg + 2.0 s wait + 0.5 s end avg -> dt = 2.5 s; safe in Sleep/Standby/Scald!) */
        if (g_tip.detected_idx < 0 && *duty_out == 0U &&
            raw_c < 450.0f && raw_c > 45.0f && raw_c > amb_c + 10.0f) {
            if (g_tip.warm.watching == 0U) {
                memset(&g_tip.warm, 0, sizeof(g_tip.warm));
                g_tip.warm.watching = 1U;
                g_tip.warm.amb_c    = amb_c;
            }
            g_tip.warm.ticks++;
            if (g_tip.warm.ticks <= 25U) {
                g_tip.warm.t0_sum += raw_c;
                g_tip.warm.t0_cnt++;
            } else if (g_tip.warm.ticks > 125U && g_tip.warm.ticks <= 150U) {
                g_tip.warm.t1_sum += raw_c;
                g_tip.warm.t1_cnt++;
            }
            if (g_tip.warm.ticks >= 150U) { /* 3.0 s total window, 2.5 s center-to-center */
                if (g_tip.warm.t0_cnt > 0U && g_tip.warm.t1_cnt > 0U) {
                    float t0_avg = g_tip.warm.t0_sum / (float)g_tip.warm.t0_cnt;
                    float t1_avg = g_tip.warm.t1_sum / (float)g_tip.warm.t1_cnt;
                    float dt_drop = t0_avg - t1_avg;
                    if (dt_drop >= 0.8f && t1_avg > g_tip.warm.amb_c + 5.0f) {
                        float ratio = (t0_avg - g_tip.warm.amb_c) / (t1_avg - g_tip.warm.amb_c);
                        if (ratio > 1.008f) {
                            float tau = 2.5f / fast_logf(ratio);
                            int8_t matched = match_tau_profile(tau, r_mohm);
                            if (matched >= 0) {
                                g_tip.detected_idx = matched;
                                g_tip.dob.inited = 0U;
                            }
                        }
                    }
                }
                g_tip.warm.watching = 0U;
            }
        } else {
            g_tip.warm.watching = 0U;
        }
    } else {
        g_tip.auto_ping_dock_override = 0U;
        g_tip.warm.watching = 0U;
    }

    /* 4. Apply per-tip temp_offset_c linearly scaled above ambient (gain calibration):
     *    At room temp (T_uncorr == amb_c), eff_offset = 0 so cold tips never read 65 C!
     *    At 310 C, eff_offset == temp_offset_c so display & tip face both match 310 C. */
    int8_t active = tip_ctrl_active_idx();
    volatile uint8_t *preset8 = g_active_preset_ptr;
    if (preset8 != 0 && g_cal_override_u16 == 0U) {
        volatile uint16_t *p16 = (volatile uint16_t *)preset8;
        if (g_tip.base_offset_saved == 0U) {
            g_tip.base_offset_c     = 0; /* Stock base offset is 0 for un-ID'd tips */
            g_tip.base_presets[0]   = p16[0x14U];
            g_tip.base_presets[1]   = p16[0x15U];
            g_tip.base_presets[2]   = p16[0x16U];
            g_tip.base_offset_saved = 1U;
        }
        /* Sync per-tip Quick Presets 1..3 (or handle defaults if presets[0]==0) */
        const uint16_t *want_p = (active >= 0 && g_tip.store.profiles[active].presets[0] != 0U)
                               ? g_tip.store.profiles[active].presets
                               : g_tip.base_presets;
        for (uint32_t i = 0U; i < 3U; i++) {
            if (p16[0x14U + i] != want_p[i]) {
                p16[0x14U + i] = want_p[i];
            }
        }
        int8_t cur_off = (int8_t)preset8[7U];
        int8_t want_off = 0;
        if (active >= 0 && raw_c < 450.0f) {
            float t_uncorr = raw_c + (float)cur_off;
            float span = 310.0f - amb_c;
            float frac = (span > 20.0f) ? clampf((t_uncorr - amb_c) / span, 0.0f, 1.5f) : 0.0f;
            float scaled = (float)g_tip.store.profiles[active].temp_offset_c * frac;
            want_off = (scaled >= 0.0f) ? (int8_t)(scaled + 0.5f) : (int8_t)(scaled - 0.5f);
        }
        if (cur_off != want_off) {
            preset8[7U] = (uint8_t)want_off;
        }
    }

    if (active < 0 || g_cal_override_u16 != 0U) {
        g_tip.dob.inited = 0U;
        return 0; /* Run unmodified stock v1.28 PID */
    }

    uint8_t state = Tool_GetState();
    if (state == 2U || state == 3U || (g_error_flags & 0x05U) != 0U) {
        g_tip.dob.inited = 0U;
        g_tip.dob.boost_filt = 0.0f;
        g_dtc_offset_u16 = 0U;
        *duty_out = 0U;
        return 1;
    }

    volatile uint16_t *preset16 = (volatile uint16_t *)g_active_preset_ptr;
    if (preset16 == 0) {
        return 0;
    }
    uint16_t set_u16 = preset16[0]; /* set_temp */
    if (state == 1U && preset16[1] < set_u16) {
        set_u16 = preset16[1]; /* sleep_temp */
    }
    if (set_u16 == 0U) {
        g_tip.dob.inited = 0U;
        g_dtc_offset_u16 = 0U;
        *duty_out = 0U;
        return 1;
    }

    /* Ignore single-sample TC rail glitches (>=450 C) by holding safe 0 duty */
    if (raw_c >= 450.0f || raw_c < 0.0f) {
        *duty_out = 0U;
        return 1;
    }

    if (g_tip.dob.last_profile_idx != active) {
        g_tip.dob.inited = 0U;
        g_tip.dob.last_profile_idx = active;
    }

    *duty_out = dob_compute_step(&g_tip.dob, &g_tip.store.profiles[active],
                                 (float)set_u16, raw_c, amb_c, 1U, state);
    return 1;
}
