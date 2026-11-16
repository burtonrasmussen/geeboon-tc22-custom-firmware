/**
 * @file thermocouple.c
 * @brief Decompiled thermocouple fault/PID step, tip cartridge auto-detection, and display temp filter (v1.28).
 *
 * Addresses:
 *   - 0x0802AD58: Tool_SetState
 *   - 0x0802AD76: Tool_GetState
 *   - 0x0802AD80: Control_Init (tail-calls TIM0_Init)
 *   - 0x0802AD84: Control_SyncPwmFreq
 *   - 0x0802ADBE: Thermocouple_And_PID_Step
 *   - 0x0802B07C: Temp_DisplaySnapFilter
 *   - 0x0802F5D2: Tip_SampleIdPin
 *   - 0x0802F65E: Tip_SampleResistance
 *   - 0x0802F6C4: Tip_DetectModel
 */

#include "tc22_hw.h"

/* Tip detection state block at 0x20001A30 */
typedef struct {
    uint16_t id_samples[10];   /* +0x00..0x13 */
    uint16_t res_samples[10];  /* +0x14..0x27 */
    uint8_t  pad_28[2];        /* +0x28..0x29 */
    uint16_t c210_res_min;     /* +0x2A */
    uint8_t  pad_2c[8];        /* +0x2C..0x33 */
    uint16_t c115_res_min;     /* +0x34 */
    uint16_t c115_res_max;     /* +0x36 */
    uint8_t  pad_38[8];        /* +0x38..0x3F */
    uint8_t  id_cnt;           /* +0x40 */
    uint8_t  res_cnt;          /* +0x41 */
    uint8_t  polarity_cnt;     /* +0x42 */
    uint8_t  pad_43;           /* +0x43 */
    uint16_t id_class;         /* +0x44: 0xFFFF=pending, 50, 373, 2038, 4000, or 0 */
    uint16_t res_median;       /* +0x46: 0xFFFF=pending */
    uint16_t c245_res_max;     /* +0x48 */
} tc22_tip_detect_t;

#define g_tip_detect       (*(volatile tc22_tip_detect_t *)0x20001A30U)
#define g_hdvalve_raw      (*(volatile uint16_t *)0x20001E18U)
#define g_tip_pol_pin      (*(volatile uint8_t  *)0x20001E20U)
#define g_tc_adc_ch0       (*(volatile uint16_t *)0x2000375EU)
#define g_tc_adc_ch1       (*(volatile uint16_t *)0x20003760U)
#define g_hw_ver_raw       (*(volatile uint16_t *)0x20000562U)
#define g_cached_pid_freq  (*(volatile uint16_t *)0x20003AFCU)
#define g_temp_scale_q     (*(volatile uint16_t *)0x200015C4U)
#define g_active_preset    (*(tc22_preset_cfg_t * volatile *)0x200015D4U)

extern void     TIM0_Init(void);                                    /* 0x0802E476 */
extern void     TIM0_SetFreq(uint16_t freq_hz);                     /* 0x0802E6FC */
extern void     TIM1_SetDuty(uint16_t duty_pct);                    /* 0x0802E63E */
extern void     PID_SetDt(float dt);                                /* 0x0802EF9C */
extern uint16_t PID_UpdateFromPreset(float setpoint, float raw_c);  /* 0x0802EF42 */
extern float    Graph_GetTempSample(uint16_t offset);               /* 0x0802B1A2 */
extern uint16_t Graph_GetDutySample(uint16_t offset);               /* 0x0802B1C2 */
extern void     ADC_SampleAndFilterSensors(void);                   /* 0x08030152 */
extern void     Sort_U16(volatile uint16_t *arr, uint16_t len);     /* 0x080326D4 */
extern void     PB15_AuxOn(void);                                   /* 0x0802F566 */
extern void     PB15_AuxOff(void);                                  /* 0x0802F57E */
extern void     Tool_DetectInit(void);                              /* 0x0802F5A0 */
extern uint8_t  Tool_IsInStand(void);                               /* 0x0802F9CC */
extern uint8_t  Tool_IsWakeTriggered(void);                         /* 0x0802FA1C */

uint16_t Thermocouple_GetTargetTemp(void);
void     ADC_ResetTcFilter(void);
void     PID_ResetIntegrator(void);
void     Tip_ApplyCalibration(void);
extern void Thermocouple_And_PID_Step(void);

/**
 * @brief Atomically set tool operating state (0=Run, 1=Sleep, 2=Standby, 3=Off).
 * Address: 0x0802AD58
 */
void Tool_SetState(uint8_t state)
{
    __asm volatile ("msr basepri, %0\n\tdsb\n\tisb" :: "r"(0x0BU) : "memory");
    ((volatile uint8_t *)&g_master)[0x53] = state;
    __asm volatile ("msr basepri, %0" :: "r"(0U) : "memory");
}

/**
 * @brief Read current tool operating state.
 * Address: 0x0802AD76
 */
uint8_t Tool_GetState(void)
{
    return ((volatile uint8_t *)&g_master)[0x53];
}

/**
 * @brief Initialize heater control timer/ADC path.
 * Address: 0x0802AD80
 */
void Control_Init(void)
{
    /* Stock 0x0802AD80 is only a tail branch to TIM0_Init. */
    TIM0_Init();
}

/**
 * @brief Sync TIM0 PWM carrier frequency and PID dt if active preset frequency changed.
 * Address: 0x0802AD84
 */
void Control_SyncPwmFreq(void)
{
    const volatile tc22_preset_cfg_t *cfg = *(&g_preset_cfg);
    if (g_cached_pid_freq != cfg->pid_freq_hz) {
        TIM0_SetFreq(cfg->pid_freq_hz);
        PID_SetDt(1.0f / (float)cfg->pid_freq_hz);
        g_cached_pid_freq = cfg->pid_freq_hz;
    }
}

/**
 * @brief Sample tip ID ADC (HDVALVE) 10x, sort, and classify ID signature.
 * Address: 0x0802F5D2
 */
uint8_t Tip_SampleIdPin(void)
{
    volatile tc22_tip_detect_t *td = &g_tip_detect;
    td->id_samples[td->id_cnt++] = g_hdvalve_raw;
    if (td->id_cnt < 10U) {
        return 1U;
    }

    Sort_U16(td->id_samples, 10U);
    uint16_t lo = td->id_samples[0];
    uint16_t hi = td->id_samples[9];

    if (lo >= 0x0F29U && hi >= 0x0F29U) {
        td->id_class = 0x0FA0U; /* 4000 */
    } else if (lo < 0x00AAU && hi < 0x00AAU) {
        td->id_class = 50U;
    } else if ((uint16_t)(lo - 0x077FU) < 0x00EFU && (uint16_t)(hi - 0x077FU) < 0x00EFU) {
        td->id_class = 0x07F6U; /* 2038 */
    } else if (lo < 0x01EDU && hi < 0x01EDU) {
        td->id_class = 373U;
    } else {
        td->id_class = 0U;
    }
    return 0U;
}

/**
 * @brief Sample instantaneous tip resistance 10x, sort, and compute median.
 * Address: 0x0802F65E
 */
uint8_t Tip_SampleResistance(void)
{
    volatile tc22_tip_detect_t *td = &g_tip_detect;
    td->res_samples[td->res_cnt++] = *(volatile uint16_t *)0x20000E06U;

    if ((g_hw_ver_raw < 0x0136U && g_tip_pol_pin != 0U) ||
        (g_hw_ver_raw >= 0x0136U && g_tip_pol_pin == 0U)) {
        td->polarity_cnt++;
    }

    if (td->res_cnt < 10U) {
        return 0U;
    }
    Sort_U16(td->res_samples, 10U);
    td->res_median = (uint16_t)((td->res_samples[4] + td->res_samples[5]) / 2U);
    return 1U;
}

/**
 * @brief Auto-detect tip cartridge model (0=T12, 1=C210, 2=C245, 3=C115, 4=C470, 5=Manual).
 * Address: 0x0802F6C4
 */
uint8_t Tip_DetectModel(void)
{
    uint8_t s_tip = ((volatile uint8_t *)&g_settings)[0x12CU];
#ifdef TC22_DRY_RUN_HEATER_DISABLED
    if (s_tip < 5U) {
        /* Manual tip selection: clear E:01 once thermocouple channel settles below open-circuit */
        if (*(volatile uint16_t *)0x2000375EU < 0x0FF0U ||
            *(volatile uint16_t *)0x20003760U < 0x0FF0U) {
            g_tip_model_idx = s_tip;
            return 0U;
        }
        return 1U;
    }
#endif
    if (s_tip != 5U) {
        return 1U;
    }

    volatile tc22_tip_detect_t *td = &g_tip_detect;
    if (td->id_class == 0xFFFFU) {
        Tip_SampleIdPin();
        return 1U;
    }
    if (td->res_median == 0xFFFFU) {
        Tip_SampleResistance();
        return 2U;
    }

    uint16_t id = td->id_class;
    uint16_t res = td->res_median;
#ifdef TC22_DRY_RUN_HEATER_DISABLED
    uint8_t tc_present = (*(volatile uint16_t *)0x2000375EU < 0x0FF0U ||
                          *(volatile uint16_t *)0x20003760U < 0x0FF0U) ? 1U : 0U;
#endif
    if (id == 0x0FA0U) {
        if (td->polarity_cnt < 8U) {
#ifdef TC22_DRY_RUN_HEATER_DISABLED
            if (tc_present != 0U) {
                g_tip_model_idx = 1U; /* C210/C115 dry-run cold readout fallback */
                return 0U;
            }
#endif
            g_tip_model_idx = 6U;
            return 0xFFU;
        }
        if (res > td->c115_res_max && res < td->c115_res_min) {
            g_tip_model_idx = 3U; /* C115 */
            PB15_AuxOff();
            return 0U;
        }
        if (res > td->c210_res_min) {
            g_tip_model_idx = 1U; /* C210 */
            return 0U;
        }
#ifdef TC22_DRY_RUN_HEATER_DISABLED
        if (res < 100U && tc_present != 0U) {
            g_tip_model_idx = 1U; /* C210 fallback when heater pulse disabled */
            return 0U;
        }
#endif
    } else if (id == 50U && td->polarity_cnt == 0U) {
        g_tip_model_idx = (res <= td->c245_res_max) ? 2U : 4U; /* C245 / C470 */
        return 0U;
#ifdef TC22_DRY_RUN_HEATER_DISABLED
    } else if (id == 50U && tc_present != 0U) {
        g_tip_model_idx = (res <= td->c245_res_max) ? 2U : 4U; /* C245/C470 dry-run fallback */
        return 0U;
#endif
    } else if (id == 373U && td->polarity_cnt == 0U) {
        g_tip_model_idx = 4U;
        return 0U;
#ifdef TC22_DRY_RUN_HEATER_DISABLED
    } else if (id == 373U && tc_present != 0U) {
        g_tip_model_idx = 4U; /* C470 dry-run fallback */
        return 0U;
#endif
    } else if (id == 0x07F6U) {
        g_tip_model_idx = 0U; /* T12 */
        return 0U;
    }

    g_tip_model_idx = 6U;
    return 0xFFU;
}

/**
 * @brief Snap displayed temperature to setpoint within deadband to hide +/-1C jitter.
 * Address: 0x0802B07C
 */
float Temp_DisplaySnapFilter(float temp_c)
{
    uint8_t dm = g_settings.display_mode;
    uint8_t lo_band, hi_band;

    if (dm == 1U) {
        lo_band = 2U;
        hi_band = 10U;
    } else if (dm == 2U) {
        lo_band = 10U;
        hi_band = 30U;
    } else {
        return temp_c;
    }

    uint16_t target_u = (uint16_t)((float)g_temp_scale_q + g_master.set_temp_c);
    uint8_t st = Tool_GetState();
    if ((st == 0U && *(volatile uint8_t *)0x200015C1U == 0U) || st == 1U) {
        float t_lo = (float)(int32_t)(target_u - 5);
        float t_hi = (float)(int32_t)(target_u + lo_band);
        if (temp_c > t_lo && temp_c < t_hi) {
            return (float)target_u;
        }
        if (temp_c < t_lo && temp_c > (float)(int32_t)(target_u - 10)) {
            return ((((temp_c + 10.0f) - (float)target_u) * 10.0f) / 5.0f) +
                   (float)(int32_t)(target_u - 10);
        }
        if (temp_c > t_hi && temp_c < (float)(int32_t)(target_u + hi_band)) {
            float t_max = (float)(int32_t)(target_u + hi_band);
            return t_max - (((float)hi_band * (t_max - temp_c)) /
                            (float)(int32_t)(hi_band - lo_band));
        }
    }
    return temp_c;
}

/**
 * @brief Main 2ms/PWM-synced thermocouple fault check, tip insertion, and PID step.
 * Address: 0x0802ADBE
 */
/* Implemented in reconstruction/control128.c. */

/**
 * @brief Select thermocouple ADC channel (ch1 for C210/C245/T12, ch0 otherwise) and return raw sample.
 * Address: 0x0802AD28
 */
uint16_t Thermocouple_GetTargetTemp(void)
{
    uint8_t tip = *(volatile uint8_t *)0x200015C0U;
    if (tip == 0U || tip == 2U || tip == 4U) {
        *(volatile uint8_t *)0x20003B02U = 1U;
        return g_tc_adc_ch1;
    }
    *(volatile uint8_t *)0x20003B02U = 0U;
    return g_tc_adc_ch0;
}

/**
 * @brief Median-filter thermocouple temperature window, average duty window, and push to 280-point graph.
 * Address: 0x0802B1E4
 */
void Graph_SampleAndFilter(void)
{
    uint8_t *m = (uint8_t *)&g_master;
    uint16_t freq = g_active_preset->pid_freq_hz;
    int32_t win_n = (freq <= 10U) ? 1 : (int32_t)(uint8_t)(freq / 10U);
    /* Stock temp window at g_master+0x00 is only 0x52 bytes (20 floats).
     * At 373 Hz freq/10 is 37; clamp it instead of overflowing into the
     * error flags / live-temperature fields. */
    if (win_n > 20) {
        win_n = 20;
    }
    if (win_n == 0) {
        *(volatile float *)(m + 0x70) = *(volatile float *)(m + 0x78);
        return;
    }

    volatile float *t_win = (volatile float *)(m + 0x00);
    volatile uint32_t *d_win = (volatile uint32_t *)(m + 0x724);
    uint16_t w_idx = *(volatile uint16_t *)(m + 0x62);

    if ((int32_t)w_idx >= win_n) {
        /* Bubble-sort temp window descending (stock parity: t_win[j] < t_win[j + 1]) */
        for (int32_t i = win_n - 1; i > 0; i--) {
            for (int32_t j = 0; j < i; j++) {
                if (t_win[j] < t_win[j + 1]) {
                    float tmp = t_win[j];
                    t_win[j] = t_win[j + 1];
                    t_win[j + 1] = tmp;
                }
            }
        }
        float median = t_win[win_n / 2];

        uint32_t d_sum = 0U;
        for (int32_t i = 0; i < win_n; i++) {
            d_sum += d_win[i];
        }
        *(volatile uint32_t *)(m + 0x74) = d_sum / (uint32_t)win_n;

        uint16_t g_idx = *(volatile uint16_t *)(m + 0x64);
        volatile float *g_temp = (volatile float *)(m + 0x94);
        volatile uint16_t *g_duty = (volatile uint16_t *)(m + 0x4F4);

        g_temp[g_idx] = median;
        g_duty[g_idx] = (uint16_t)*(volatile uint32_t *)(m + 0x74);
        *(volatile uint16_t *)(m + 0x5E) = g_idx;

        if ((int32_t)g_idx < 0x117) {
            *(volatile uint16_t *)(m + 0x64) = (uint16_t)(g_idx + 1U);
        } else {
            *(volatile uint16_t *)(m + 0x64) = 0U;
            *(volatile uint8_t  *)(m + 0x56) = 1U;
        }

        int32_t avg_n = 1;
        if (freq <= 10U) {
            avg_n = 3;
        } else if (freq < 51U) {
            avg_n = 5;
        } else if (freq <= 100U) {
            avg_n = 10;
        }

        *(volatile float *)(m + 0x6C) = median;
        if (*(volatile uint8_t *)(m + 0x56) != 0U || (int32_t)g_idx >= avg_n) {
            float sum = 0.0f;
            for (int32_t k = 0; k < avg_n; k++) {
                int16_t idx = (int16_t)(g_idx - k);
                if (idx < 0) {
                    idx = (int16_t)(idx + 0x118);
                }
                sum += g_temp[idx];
            }
            median = sum / (float)avg_n;
        }
        *(volatile float *)(m + 0x70) = (float)Temp_DisplaySnapFilter(median);
        *(volatile uint16_t *)(m + 0x62) = 0U;
        w_idx = 0U;
    }

    t_win[w_idx] = *(volatile float *)(m + 0x78);
    d_win[w_idx] = *(volatile uint32_t *)(m + 0x68);
    *(volatile uint16_t *)(m + 0x62) = (uint16_t)(w_idx + 1U);
}

/**
 * @brief Compute TIM1 PWM duty cycle based on Vbus and tip type, then update TIM1.
 * Address: 0x0802B3E0
 */
void Heater_ComputePwmDuty(void)
{
    uint8_t *m = (uint8_t *)&g_master;
    uint16_t vbus_raw = *(volatile uint16_t *)0x20000DF8U;
    uint16_t max_w = *(volatile uint16_t *)((uint8_t *)&g_settings + 0x0AU);
    uint8_t tip = *(volatile uint8_t *)0x200015C0U;
    uint16_t duty = 100U;

    if (((((uint32_t)vbus_raw + 1U) * 0x8312U) >> 25) < max_w) {
        *(volatile uint8_t *)(m + 0x52) |= 0x02U;
        duty = *(volatile uint16_t *)(m + 0x5C);
    } else {
        if (tip == 2U || tip == 4U) {
            if (vbus_raw >= 0x6591U) {
                *(volatile uint8_t *)(m + 0x52) |= 0x02U;
                duty = 20U;
                *(volatile uint8_t *)(m + 0x52) &= (uint8_t)~0x02U;
                *(volatile uint16_t *)(m + 0x5C) = duty;
                TIM1_SetDuty((duty == 100U) ? 101U : duty);
                return;
            }
            if (vbus_raw >= 0x36B1U) {
                duty = 20U;
            }
        } else if (tip == 0U || tip == 1U) {
            duty = (vbus_raw >= 0x7D01U) ? 50U : 100U;
        }
        *(volatile uint8_t *)(m + 0x52) &= (uint8_t)~0x02U;
        *(volatile uint16_t *)(m + 0x5C) = duty;
    }

    uint16_t out = *(volatile uint16_t *)(m + 0x5C);
    TIM1_SetDuty((out == 100U) ? 101U : out);
}

/**
 * @brief Calculate instantaneous heater power, apply voltage/power limits, and clamp duty permille.
 * Address: 0x0802B476
 */
void Heater_CalcPowerAndLimit(void)
{
    uint8_t *m = (uint8_t *)&g_master;
    uint8_t flags = *(volatile uint8_t *)(m + 0x52);
    if ((flags & 0x06U) != 0U) {
        *(volatile uint32_t *)(m + 0x68) = 0U;
        return;
    }

    uint16_t v_hi = *(volatile uint16_t *)0x20000E02U;
    if (v_hi < 900U) {
        *(volatile uint8_t *)(m + 0x50) = 0U;
        return;
    }

    uint16_t v_lo = *(volatile uint16_t *)0x20000E00U;
    uint16_t v_use = (v_hi >= v_lo) ? v_hi : v_lo;
    uint16_t i_raw = *(volatile uint16_t *)0x20000DFCU;
    uint8_t tip_factor = *(const volatile uint8_t *)((const volatile uint8_t *)g_active_preset + 0x34U);
    uint16_t p_lim = *(volatile uint16_t *)(m + 0x58);
    /* Stock divisors at 0x0802B4B4..0x0802B4C4 are /1,000,000
     * (magic 0x431BDE83 >> 18) then /1,000 (magic 0x10624DD3 >> 6),
     * not /1000 and /100. The two errors do not cancel: with a zero
     * denominator stock keeps p_lim, while the former pair scaled the
     * recomputed limit by ten. */
    int32_t denom = (((int32_t)(v_use * i_raw) / 1000000) * (int32_t)p_lim) / 1000;
    uint32_t max_duty = (denom == 0) ? 1000U : ((uint32_t)(5000U * (uint32_t)tip_factor) / (uint32_t)denom);

    uint16_t prev_d = *(volatile uint16_t *)(m + 0x66);
    if (prev_d > 900U) {
        max_duty = (uint32_t)(((int32_t)(prev_d * (uint32_t)tip_factor) * 5) /
                              (int32_t)*(volatile uint16_t *)0x20000E0CU);
    }

    if ((flags & 0x01U) == 0U) {
        if ((int32_t)(uint16_t)max_duty < (int32_t)*(volatile uint32_t *)(m + 0x68) ||
            *(volatile int32_t *)(m + 0x68) >= 1000) {
            *(volatile uint8_t *)(m + 0x50) = (flags == 0U) ? 1U : 0U;
            *(volatile uint32_t *)(m + 0x68) = 1000U;
            /* 0x0802B530..0x0802B536: magic 0x10624DD3 >> 6, i.e. /1000. */
            uint16_t new_lim = (uint16_t)(((int32_t)((uint16_t)max_duty * p_lim)) / 1000);
            uint16_t max_p = *(volatile uint16_t *)((uint8_t *)g_active_preset + 0x1AU);
            if (new_lim > max_p) new_lim = max_p;
            if (new_lim < 50U)   new_lim = 50U;
            *(volatile uint16_t *)(m + 0x58) = new_lim;
        } else {
            *(volatile uint8_t *)(m + 0x50) = 0U;
        }
    }

    if ((flags & 0x10U) != 0U && *(volatile int32_t *)(m + 0x68) > 300) {
        *(volatile uint32_t *)(m + 0x68) = 300U;
    }
    *(volatile uint16_t *)(m + 0x66) = (uint16_t)*(volatile uint32_t *)(m + 0x68);
}

/**
 * @brief 4-point piecewise linear thermocouple ADC -> degrees C conversion.
 * Address: 0x0802B9D8
 */
float TC_Interp(uint16_t raw, const uint16_t *cal_pts)
{
    uint8_t lo = 0U;
    uint8_t hi = 3U;
    uint8_t iter = 0U;
    uint32_t seg = 0U;

    if (raw <= cal_pts[0]) {
        seg = 0U;
    } else if (raw >= cal_pts[3]) {
        seg = 3U;
    } else {
        while (iter < 5U && lo < hi) {
            uint8_t mid = (uint8_t)(((uint32_t)lo + (uint32_t)hi) >> 1);
            uint16_t v = cal_pts[mid];
            if (raw == v || (v < raw && raw < cal_pts[mid + 1U])) {
                seg = mid;
                break;
            }
            if (raw < v) {
                hi = mid;
            } else {
                lo = mid;
            }
            seg = mid;
            iter++;
        }
    }

    if (raw < cal_pts[0]) {
        return ((float)(int32_t)raw * 150.0f) / (float)(int32_t)cal_pts[0];
    }
    if (raw >= cal_pts[3]) {
        return (((float)((int32_t)raw - (int32_t)cal_pts[3]) * 100.0f) /
                (float)((int32_t)cal_pts[3] - (int32_t)cal_pts[2])) + 450.0f;
    }
    {
        double frac = (double)(((float)((int32_t)raw - (int32_t)cal_pts[seg]) * 100.0f) /
                               (float)((int32_t)cal_pts[seg + 1U] - (int32_t)cal_pts[seg]));
        double base = (double)(((float)(int32_t)seg * 100.0f) + 150.0f);
        return (float)(base + frac);
    }
}

/**
 * @brief Main control-loop ADC sample, thermocouple conversion, PID step, and PWM/power update.
 * Address: 0x0802B584
 */
void ADC_SampleSwitch(void)
{
    uint8_t *m = (uint8_t *)&g_master;
    Control_SyncPwmFreq();
    ADC_SampleAndFilterSensors();
    uint16_t tc_raw = Thermocouple_GetTargetTemp();

    tc22_preset_cfg_t *preset = *(tc22_preset_cfg_t **)0x200015D4U;

    /* Convert raw ADC to temperature using 4-point piecewise-linear curve + cold junction */
    float tc_f = TC_Interp(tc_raw, preset->cal_pts);
    extern float r128_temperature_combine(float, int32_t, int32_t, uint32_t);
    *(volatile float *)(m + 0x78) = r128_temperature_combine(
        tc_f, *(volatile int16_t *)0x200005C8U, preset->c_offset,
        *(volatile uint8_t *)(m + 0x52));

    Thermocouple_And_PID_Step();
    Heater_ComputePwmDuty();
    Heater_CalcPowerAndLimit();
}

/**
 * @brief Reset PID controller internal state and 32-element history buffers at 0x200002E0.
 * Address: 0x0802E8A4
 */
void ADC_ResetTcFilter(void)
{
    volatile uint32_t *p = (volatile uint32_t *)0x200002E0U;
    volatile uint8_t *pb = (volatile uint8_t *)0x200002E0U;
    p[0x18 / 4] = 0U;
    p[0x4C / 4] = 0U;
    p[0x54 / 4] = 0U;
    p[0x20 / 4] = 0U;
    pb[3] = 0U;
    p[0x48 / 4] = 0U;
    p[0x50 / 4] = 0U;
    p[0x1C / 4] = 0U;
    p[0x58 / 4] = 0U;
    pb[4] = 0U;
    pb[2] = 0U;
    pb[5] = 1U;
    p[0x80 / 4] = 0U;
    p[0x84 / 4] = p[0x34 / 4];
    for (uint32_t off = 0x88U; off <= 0xA0U; off += 4U) {
        p[off / 4] = 0U;
    }
    pb[0x0BU] = 0U;
    pb[0x0DU] = 0U;
    for (uint32_t off = 0xB0U; off <= 0x11CU; off += 4U) {
        p[off / 4] = 0U;
    }
    pb[6] = 0U;
}

/* PID_ResetIntegrator (stock preset selection) is in reconstruction/preset128.c. */

/**
 * @brief Check thermal guard (high duty for extended window without reaching setpoint).
 * Address: 0x0802F03C
 */
void Tip_ThermalGuardCheck(void)
{
    uint8_t *tc = (uint8_t *)0x200015C0U;
    volatile uint8_t *guard_flags = (volatile uint8_t *)0x20000E9EU;
    if (tc[0] != 1U) {
        *guard_flags &= (uint8_t)~0x10U;
        return;
    }
    uint32_t d_sum = 0U;
    for (uint16_t i = 0U; i < 8U; i++) {
        d_sum += Graph_GetDutySample((uint16_t)(i * 10U));
    }
    if ((*guard_flags & 0x10U) != 0U) {
        if (*(volatile float *)0x20000EB8U > *(volatile float *)0x20000EC8U) {
            *guard_flags &= (uint8_t)~0x10U;
            return;
        }
        if (Graph_GetTempSample(3U) < *(volatile float *)0x20000EB8U) {
            tc[2]++;
            if (tc[2] >= 6U) {
                *guard_flags &= (uint8_t)~0x10U;
            }
        }
    } else if (d_sum >= 0x1C21U && *(volatile float *)0x20000EB8U < Graph_GetTempSample(5U)) {
        *guard_flags |= 0x10U;
        tc[2] = 0U;
    }
}

/**
 * @brief Ramp tool power limit based on preset boost/ramp parameters and measured Vbus.
 * Address: 0x0802F112
 */
void Tip_PowerLimitRamp(void)
{
    uint8_t *tc = (uint8_t *)0x200015C0U;
    uint8_t *preset = *(uint8_t **)(tc + 0x14);
    uint8_t cfg_b = preset[0x2EU];
    if ((cfg_b & 0x01U) != 0U && Tool_GetState() == 0U &&
        *(volatile uint16_t *)(tc + 6) >= 4U &&
        *(volatile float *)0x20000EC8U < 380.0f) {
        uint8_t v_min = preset[0x2FU];
        uint16_t vbus = *(volatile uint16_t *)0x20000E0EU;
        if (v_min < vbus &&
            *(volatile uint16_t *)0x20000EA6U == 0U &&
            *(volatile uint8_t *)0x20000E9EU == 0U) {
            uint16_t cnt = *(volatile uint16_t *)(tc + 8);
            if (cnt <= 49U) {
                *(volatile uint16_t *)(tc + 8) = (uint16_t)(cnt + 1U);
                return;
            }
            *(volatile uint16_t *)(tc + 10) = 0x30U;
            *(volatile uint16_t *)(tc + 8) = 0U;
            uint16_t val = *(volatile uint16_t *)(tc + 4);
            if ((int32_t)*(volatile uint16_t *)(tc + 12) < ((int32_t)vbus - 5) ||
                (int32_t)val < (((int32_t)(vbus - v_min) * (int32_t)(cfg_b >> 1)) / 10)) {
                val++;
            } else if (val > preset[0x30U]) {
                val--;
            }
            *(volatile uint16_t *)(tc + 12) = vbus;
            uint8_t lo = preset[0x30U];
            uint8_t hi = preset[0x31U];
            if (val < lo) {
                *(volatile uint16_t *)(tc + 4) = lo;
                return;
            }
            if (val > hi) {
                val = hi;
            }
            *(volatile uint16_t *)(tc + 4) = val;
            return;
        }
    }
    *(volatile uint16_t *)(tc + 8) = 0U;
    uint16_t off_cnt = (uint16_t)(*(volatile uint16_t *)(tc + 10) + 1U);
    *(volatile uint16_t *)(tc + 10) = off_cnt;
    if (off_cnt >= 501U) {
        *(volatile uint16_t *)(tc + 4) = 0U;
    }
}

/**
 * @brief Apply active preset calibration setpoint and mark tip calibration dirty.
 * Address: 0x0802F1F0
 */
void Tip_ApplyCalibration(void)
{
    uint8_t *tc = (uint8_t *)0x200015C0U;
    uint16_t *preset = *(uint16_t **)(tc + 0x14);
    *(volatile uint16_t *)(tc + 0x0E) = preset[0];
    tc[1] = 1U;
}
