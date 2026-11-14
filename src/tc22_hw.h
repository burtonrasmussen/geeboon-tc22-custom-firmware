/**
 * @file tc22_hw.h
 * @brief Hardware definitions, memory map, and global RAM state for the Geeboon TC22/HC24.
 *
 * Verified against stock firmware v1.28 (TC24_TC22_1.28_20260509.bin):
 *   - Hardware: HardVER 3.00, BootVER 1.01
 *   - MCU: ARM Cortex-M Thumb-2 (GigaDevice GD32-class; RCC at 0x40021000)
 *   - Display: 320x240 RGB565 TFT (SPI big-endian pixel order)
 */

#ifndef TC22_HW_H
#define TC22_HW_H

#include <stdint.h>

/* ------------------------------------------------------------------------- */
/* Flash Memory Layout                                                       */
/* ------------------------------------------------------------------------- */

#define TC22_BOOTLOADER_BASE   0x08000000U  /* 48 KB GEEBOON-MSD USB bootloader */
#define TC22_APP_BASE          0x0800C000U  /* Application firmware base */
#define TC22_STYLE_COLOR_ADDR  0x08040900U  /* 5x uint16_t RGB565 theme colors */
#define TC22_BG_IMAGE_ADDR     0x08040A00U  /* 320x240 RGB565 background (153,600 B) */

/* ------------------------------------------------------------------------- */
/* Display Dimensions & RGB565 Colors                                        */
/* ------------------------------------------------------------------------- */

#define LCD_WIDTH              320U
#define LCD_HEIGHT             240U

#define COLOR_BLACK            0x0000U
#define COLOR_WHITE            0xFFFFU
#define COLOR_GREEN            0x07E0U
#define COLOR_RED              0xF800U
#define COLOR_YELLOW           0xFFE0U
#define COLOR_CYAN             0x07FFU
#define COLOR_ORANGE           0xFB20U
#define COLOR_DARK_GREY        0x630CU
#define COLOR_LIGHT_GREY       0xC618U
#define COLOR_AXIS_GREY        0xDEFBU

/* Byte-swapped RGB565 values used in the raw SPI column buffer (col_buf) */
#define RGB565_BSWAP(c)        ((uint16_t)(((c) >> 8) | ((c) << 8)))
#define COL_BLACK_BE           0x0000U
#define COL_GREEN_BE           0xE007U  /* RGB565_BSWAP(0x07E0) */
#define COL_RED_BE             0x00F8U  /* RGB565_BSWAP(0xF800) */
#define COL_GRID_GREY_BE       0x3084U  /* RGB565_BSWAP(0x8430) */
#define COL_AXIS_GREY_BE       0x18C6U  /* RGB565_BSWAP(0xC618) */

/* ------------------------------------------------------------------------- */
/* Global Settings & Runtime State (Verified RAM Addresses)                  */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint8_t  reserved0[0x0E];
    uint8_t  display_mode;     /* +0x0E: 0..2 (0 = Numeric, 1 = Classic, 2 = Graph) */
    uint8_t  reserved1;
    uint8_t  ui_theme_id;      /* +0x10: low nibble selects active theme in g_theme_table */
    uint8_t  language;         /* +0x11: 0 = Chinese, non-zero = English */
    uint8_t  reserved2[0x11B];
    uint8_t  flags_12d;        /* +0x12D: bit 0 controls extra N TMP / TMP MOD label */
} tc22_settings_t;

typedef struct {
    uint16_t col_buf[133];     /* +0x000: 1x133 RGB565 (big-endian) column buffer */
    uint16_t pad_10a;          /* +0x10A */
    uint8_t  init_pending;     /* +0x10C: 1 = redraw static graph frame & labels */
    uint8_t  set_popup_timer;  /* +0x10D: >0 = show setpoint adjustment overlay */
    uint8_t  set_popup_init;   /* +0x10E: 1 = setpoint overlay header drawn */
    uint8_t  pad_10f;          /* +0x10F */
    uint16_t last_preset_idx;  /* +0x110: cached preset index during popup */
} tc22_graph_state_t;

typedef struct {
    uint16_t set_temp; /* +0x00: selected temperature (degrees C) */
    uint16_t pad_02;
    uint16_t sleep_time_s;      /* +0x04: sleep timeout (seconds) */
    uint8_t  standby_time_m;    /* +0x06: standby timeout (minutes) */
    int8_t   c_offset;          /* +0x07: thermocouple temperature offset (degC) */
    uint8_t  pad_08[4];         /* +0x08..0x0B */
    float    pid_p;             /* +0x0C: PID proportional gain */
    float    pid_i;             /* +0x10: PID integral gain */
    float    pid_d;             /* +0x14: PID derivative gain */
    uint16_t pid_band;          /* +0x18: PID control band */
    uint16_t pad_1a;
    uint16_t pid_freq_hz;       /* +0x1C: PID & PWM frequency (Hz) */
    uint16_t reserved_1e;       /* +0x1E */
    uint16_t cal_pts[4];        /* +0x20..0x27: 4-pt TC ADC curve (150,250,350,450C) */
    uint16_t preset_temp[3];    /* +0x28, +0x2A, +0x2C: preset temperatures */
    uint8_t  reserved1[0x04];   /* +0x2E..0x31 */
    uint8_t  flags;             /* +0x32: bit 3 enables preset bar; bits 4..7 = sleep mode */
    uint8_t  wake_power_threshold; /* +0x33: effective-power threshold in sleep mode 2 */
} tc22_preset_cfg_t;

#define g_settings             (*(volatile tc22_settings_t *)0x20000430U)
#define g_graph_state          (*(volatile tc22_graph_state_t *)0x20003768U)
#define g_preset_cfg           (*(volatile tc22_preset_cfg_t * const *)0x200015D4U)

/* Telemetry & Control Loop Globals */
#define g_vin_off_mv           (*(volatile uint16_t *)0x20000DF8U)  /* mV (Vin OFF) */
#define g_vin_on_mv            (*(volatile uint16_t *)0x20000DFCU)  /* mV (Vin ON) */
#define g_pulse_curr_ma        (*(volatile uint16_t *)0x20000DFEU)  /* mA (PUL I) */
#define g_avg_curr_ma          (*(volatile uint16_t *)0x20000E04U)  /* historical name; stock stores hist_eff_pow[5] */
#define g_tip_res_mohm         (*(volatile uint16_t *)0x20000E08U)  /* mOhm (Tip RES) */
#define g_eff_power_watts      (*(volatile uint16_t *)0x20000E0EU)  /* Watts (EFF POW) */
#define g_error_flags          (*(volatile uint8_t  *)0x20000E9EU)  /* bitfield: 0=no tool, 1=V, 2=OC, 3=open, 4=prc */
#define g_live_temp_c          (*(volatile float    *)0x20000EBCU)  /* Live tip temperature (C) */
#define g_power_permille       (*(volatile uint32_t *)0x20000EC0U)  /* 0..1000 (0.0%..100.0% duty) */
#define g_set_temp_c           (*(volatile float    *)0x20000EC8U)  /* Target setpoint (C) */
#define g_amb_temp_dc          (*(volatile int16_t  *)0x200005C8U)  /* Ambient temp (0.1 C) */
#define g_mos_temp_dc          (*(volatile int16_t  *)0x20001E1AU)  /* MOSFET temp (0.1 C) */
#define g_tip_model_idx        (*(volatile uint8_t  *)0x200015C0U)  /* Tip cartridge index */

/* Rolling Graph Ring Buffers (280 samples = 28 seconds @ 10 Hz) */
#define GRAPH_SAMPLE_COUNT     280U  /* 0x118 */
#define GRAPH_PLOT_X_MIN       20U
#define GRAPH_PLOT_Y_MIN       97U   /* 0x61 */
#define GRAPH_PLOT_HEIGHT      133U  /* 0x85 */

#define g_graph_ring_idx       (*(volatile uint16_t *)0x20000EAAU)
#define g_graph_power_buf      ((volatile uint16_t *)0x20001340U)   /* 280x uint16_t (0..1000) */
#define g_graph_temp_buf       ((volatile float    *)0x20000EE0U)   /* 280x float (0x20000E4C + 0x94) */

/* PID Controller State & Parameters (Simulink / Embedded Coder layout at 0x200002E0) */
typedef struct {
    uint8_t  sat_hi_prev;      /* +0x00 */
    uint8_t  sat_lo_prev;      /* +0x01 */
    uint8_t  pad_02;           /* +0x02 */
    uint8_t  err_sign_pos;     /* +0x03 */
    uint8_t  err_sign_neg;     /* +0x04 */
    uint8_t  pad_05[2];        /* +0x05 */
    uint8_t  reset_req;        /* +0x07 */
    uint8_t  hold_flag;        /* +0x08 */
    uint8_t  band_mode;        /* +0x09 */
    uint8_t  flag_0a;          /* +0x0A */
    uint8_t  clamped_prev;     /* +0x0B */
    uint8_t  flag_0c;          /* +0x0C */
    uint8_t  pad_0d;           /* +0x0D */
    uint8_t  clamped_curr;     /* +0x0E */
    uint8_t  pad_0f;           /* +0x0F */
    float    raw_temp;         /* +0x10: feedback temperature */
    float    bias_14;          /* +0x14 */
    float    filt_18;          /* +0x18 */
    float    output;           /* +0x1C: scaled PID output */
    int32_t  output_q;         /* +0x20: quantized output */
    float    dt;               /* +0x24: 1.0f / PID_Freq */
    float    setpoint;         /* +0x28: target temperature */
    float    sat_output;       /* +0x2C */
    float    deadband_30;      /* +0x30 */
    float    init_i_34;        /* +0x34 */
    float    max_out;          /* +0x38: 1000.0f */
    float    scale_3c;         /* +0x3C */
    float    scale_40;         /* +0x40 */
    float    bias_44;          /* +0x44 */
    float    err_48;           /* +0x48 */
    float    p_term;           /* +0x4C */
    float    i_state;          /* +0x50 */
    float    d_term;           /* +0x54 */
    float    pad_58;           /* +0x58 */
    float    ramp_5c;          /* +0x5C */
    float    kp;               /* +0x60 */
    float    ki;               /* +0x64 */
    float    kd;               /* +0x68 */
    float    d_filt_tau;       /* +0x6C */
    float    pid_band;         /* +0x70 */
    float    gain_74;          /* +0x74 */
    float    prev_setpoint;    /* +0x78 */
    uint32_t pad_7c;           /* +0x7C */
    float    prev_p_term;      /* +0x80 */
    float    prev_i_state;     /* +0x84 */
    float    d_filt_state;     /* +0x88 */
    float    prev_err_8c;      /* +0x8C */
    float    prev_p_90;        /* +0x90 */
    float    sat_err_94;       /* +0x94 */
    uint8_t  pad_98[8];        /* +0x98 */
    float    diag_a0;          /* +0xA0 */
    uint32_t pad_a4;           /* +0xA4 */
    float    prev_max_out;     /* +0xA8 */
    float    prev_min_out;     /* +0xAC */
    float    antiwindup_b0;    /* +0xB0 */
    int32_t  mode_b4;          /* +0xB4 */
    float    num_b8;           /* +0xB8 */
    uint8_t  pad_bc[0x64];     /* +0xBC..0x11F */
    float    dbg_120;          /* +0x120 */
    float    dbg_124;          /* +0x124 */
    float    dbg_128;          /* +0x128 */
    float    dbg_12c;          /* +0x12C */
    float    dbg_130;          /* +0x130 */
    float    dbg_134;          /* +0x134 */
    float    dbg_138;          /* +0x138 */
    float    dbg_13c;          /* +0x13C */
    float    dbg_140;          /* +0x140 */
    float    dbg_144;          /* +0x144 */
    float    dbg_148;          /* +0x148 */
    float    dbg_14c;          /* +0x14C */
} tc22_pid_ctrl_t;

/* Master Control & Graph Telemetry Struct at 0x20000E4C */
typedef struct {
    uint8_t  pad_00[0x52];             /* +0x00..0x51 */
    uint8_t  error_flags;              /* +0x52 (0x20000E9E) */
    uint8_t  pad_53[0x0B];             /* +0x53..0x5D */
    int16_t  ring_idx;                 /* +0x5E (0x20000EAA) */
    uint8_t  pad_60[0x10];             /* +0x60..0x6F */
    float    live_temp_c;              /* +0x70 (0x20000EBC) */
    uint32_t power_permille;           /* +0x74 (0x20000EC0) */
    uint32_t pad_78;                   /* +0x78 */
    float    set_temp_c;               /* +0x7C (0x20000EC8) */
    uint8_t  pad_80[0x14];             /* +0x80..0x93 */
    float    temp_ring[280];           /* +0x94 (0x20000EE0) */
    uint16_t duty_ring[280];           /* +0x4F4 (0x20001340) */
} tc22_master_ctrl_t;

#define g_pid                  (*(volatile tc22_pid_ctrl_t *)0x200002E0U)
#define g_master               (*(volatile tc22_master_ctrl_t *)0x20000E4CU)

/* Active Screen Callbacks */
typedef void (*tc22_screen_fn_t)(void);
#define g_screen_draw_cb       (*(volatile tc22_screen_fn_t *)0x20003AE0U)
#define g_screen_key_cb        (*(volatile tc22_screen_fn_t *)0x20003AE4U)

#endif /* TC22_HW_H */
