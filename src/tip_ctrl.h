/**
 * @file tip_ctrl.h
 * @brief v1.33 Per-tip Auto-ID, Luenberger DOB + FF controller, and Load-Proportional T2 Boost.
 */
#ifndef TC22_TIP_CTRL_H
#define TC22_TIP_CTRL_H

#include <stdint.h>

/* 4-page wear-leveled ring at top of 512 KB flash (0x0807E000..0x0807FFFF,
 * 4 x 2 KB = 8 KB; 4x endurance = ~400,000 cycles + power-loss atomic). */
#define TIP_STORE_BASE_ADDR   0x0807E000U
#define TIP_STORE_PAGE_SIZE   0x00000800U
#define TIP_STORE_PAGES       4U
#define TIP_STORE_MAGIC       0x54495033U /* "TIP3" */
#define TIP_STORE_VERSION     6U
#define TIP_MAX_PROFILES      32U
#define TIP_CUSTOM_NAME_MAX   11U

#define TIP_SEL_AUTO          0xFFU       /* Stock PID unless positively ID'd */
#define TIP_SEL_STOCK_PID     0xFEU       /* Always force Stock PID */

typedef struct {
    uint8_t  valid;         /* 1 = characterized & saved */
    uint8_t  name_idx;      /* Preset label index (see tip_profile_name) */
    uint8_t  boost_en;      /* 0 = T2 Boost Off (default), 1 = T2 Boost On */
    int8_t   temp_offset_c; /* Per-tip static temp offset (-80..+80 C, subtracted from core T1) */
    float    r_ba;          /* Thermal ping ratio B/A (600-900ms / 100-250ms) */
    float    r_ca;          /* Thermal ping ratio C/A (1200-1600ms / 100-250ms) */
    uint16_t tip_mohm;      /* Secondary sanity-check resistance (mOhm) */
    uint16_t p_max_w;       /* Measured peak heater power (W) */
    float    c_th;          /* Thermal capacitance (J/K) */
    float    r_th;          /* Thermal resistance to ambient (K/W) */
    float    kp;            /* Auto-derived proportional gain (permille/C) */
    float    tau_cool_s;    /* Passive cooling time constant (s) for warm ID */
    float    r_tip_cpw;     /* Per-tip core->tip thermal resistance (C/W); 0 = use global Boost Ratio */
    uint16_t presets[3];    /* Per-tip Quick Presets 1..3 (C); presets[0]==0 -> inherit handle defaults */
    uint16_t pad_end;       /* 4-byte alignment */
    char     custom_name[12]; /* Optional custom ASCII name (max 11 chars + NUL; empty = use name_idx) */
} tip_profile_t;

typedef struct {
    uint32_t      magic;
    uint16_t      version;
    uint8_t       auto_id_en;  /* 1 = auto-ping cold & watch warm cooling */
    uint8_t       manual_idx;  /* TIP_SEL_AUTO, TIP_SEL_STOCK_PID, or 0..31 */
    tip_profile_t profiles[TIP_MAX_PROFILES];
    uint32_t      seq;         /* Monotonic wear-leveling sequence counter */
    uint32_t      crc32;
} tip_store_t;

/* Wizard characterization phases driven inside the 50 Hz control hook */
typedef enum {
    TIP_WIZ_CTRL_IDLE = 0,
    TIP_WIZ_CTRL_PING,      /* 2.0s thermal ping (100ms @ 90%, <=65C cap) */
    TIP_WIZ_CTRL_HEATUP,    /* Cold ramp to 310C, measure P_max & C_th */
    TIP_WIZ_CTRL_SOAK,      /* 18s hold at 310C, measure P_idle & R_th */
    TIP_WIZ_CTRL_COOL,      /* 6s passive cool, measure tau_cool_s */
    TIP_WIZ_CTRL_DONE,      /* Completed cleanly; result ready */
    TIP_WIZ_CTRL_ABORTED    /* Aborted (undocked / overheat / fault / user) */
} tip_wiz_ctrl_state_t;

typedef struct {
    uint8_t       state;        /* tip_wiz_ctrl_state_t */
    uint8_t       abort_reason; /* 0=none, 1=undocked, 2=overheat, 3=fault, 4=user, 5=timeout */
    uint8_t       progress_pct; /* 0..100 for current step */
    uint8_t       slot_idx;
    tip_profile_t result;
} tip_wiz_status_t;

/* Lifecycle & hooks */
void    tip_ctrl_init(void);
void    tip_ctrl_pre_state_machine(void);
void    tip_ctrl_flush_if_dirty(void);
void    tip_ctrl_mark_dirty(void);
int     tip_ctrl_control_hook(uint16_t *duty_out);
int     tip_ctrl_dob_active(void);

/* Profile store & status API (for UI menu & wizard) */
tip_store_t *tip_ctrl_store(void);
int8_t       tip_ctrl_active_idx(void);    /* -1 = Stock PID, 0..7 = DOB+FF profile */
int8_t       tip_ctrl_detected_idx(void);  /* -1 = unknown, 0..7 = auto-ID'd */
const char  *tip_ctrl_name_by_idx(uint8_t name_idx);
const char  *tip_ctrl_profile_name(const tip_profile_t *p);
const char  *tip_ctrl_badge_text(uint16_t *color_out);
uint8_t      tip_ctrl_name_count(void);
uint8_t      tip_ctrl_phys_in_stand(void); /* Direct PB7 hardware check (1=docked) */
float        tip_ctrl_last_qhat(void);     /* Latest Luenberger load estimate (W) */
float        tip_ctrl_last_boost(void);    /* Latest T2 boost offset (C) */
uint8_t      tip_ctrl_valid_count(void);

void         tip_ctrl_save_profile(uint8_t slot, const tip_profile_t *p);
void         tip_ctrl_delete_profile(uint8_t slot);
void         tip_ctrl_clear_profiles(void);

/* Wizard control engine API */
void         tip_wiz_ctrl_start(uint8_t slot_idx, uint8_t name_idx);
void         tip_wiz_ctrl_abort(uint8_t reason);
void         tip_wiz_ctrl_reset(void);
void         tip_wiz_ctrl_get_status(tip_wiz_status_t *out);

#endif /* TC22_TIP_CTRL_H */
