/**
 * @file adc_power.c
 * @brief Decompiled 500-sample ADC DMA telemetry, RMS power, and tip resistance (v1.28).
 *
 * Addresses:
 *   - 0x08031B1E: ADC_ProcessDmaWindow
 *   - 0x08031D90: ADC_CalcAvgCurrent
 *   - 0x08031E4C: ADC_CalcRmsPower
 *   - 0x08032040: DMA_ADC_IRQHandler (IRQ 47)
 */

#include "tc22_hw.h"

#define DMA_ADC_CH_COUNT_REG  0x40020458U

/* Interleaved 500-sample (x2 channels) ADC DMA buffer & derived telemetry at 0x200005D0 */
typedef struct {
    uint16_t samples[500][2];          /* +0x000..0x7CF: [i][0]=current, [i][1]=voltage */
    uint16_t hist_vin_on[10];          /* +0x7D0 */
    uint16_t hist_pulse_i[10];         /* +0x7E4 */
    uint16_t hist_eff_pow[10];         /* +0x7F8 */
    uint8_t  pad_80c[0x1A];            /* +0x80C..0x825 */
    uint8_t  open_fault_cnt;           /* +0x826 */
    uint8_t  pad_827[5];               /* +0x827..0x82B */
    uint16_t vin_on_mv;                /* +0x82C (0x20000DFC) */
    uint16_t pulse_curr_ma;            /* +0x82E (0x20000DFE) */
    uint16_t raw_curr_adc;             /* +0x830 (0x20000E00) */
    uint16_t filt_curr_ma;             /* +0x832 (0x20000E02) */
    uint16_t avg_curr_ma;              /* +0x834 (0x20000E04); stock stores hist_eff_pow[5] */
    uint16_t inst_res_mohm;            /* +0x836 (0x20000E06) */
    uint16_t tip_res_mohm;             /* +0x838 (0x20000E08) */
    uint16_t res_ratio_83a;            /* +0x83A (0x20000E0A) */
    uint16_t rms_pow_w;                /* +0x83C (0x20000E0C) */
    uint16_t eff_pow_w;                /* +0x83E (0x20000E0E) */
    uint16_t est_pow_w;                /* +0x840 (0x20000E10) */
    uint16_t pad_842;                  /* +0x842 */
    uint16_t dma_start_idx;            /* +0x844 */
    uint16_t dma_end_idx;              /* +0x846 */
    uint16_t hist_idx;                 /* +0x848 */
    uint16_t pad_84a;                  /* +0x84A */
    uint16_t hist_res[10];             /* +0x84C */
    uint16_t hist_rms[10];             /* +0x860 */
} tc22_adc_dma_t;

#define g_adc_dma          (*(volatile tc22_adc_dma_t *)0x200005D0U)
#define g_power_limit_pct  (*(volatile uint16_t *)0x20000EA4U)
#define g_curr_scale_q     (*(volatile uint32_t *)0x20000EB4U)
#define g_heater_on_flag   (*(volatile uint8_t  *)0x20000573U)

extern uint16_t DMA_GetCurrDataCounter(uint32_t ch_base);           /* 0x08032A92 */
extern uint16_t ADC_ConvertCurrentMa(uint16_t raw_adc);             /* 0x08031938 */
extern void     Sort_U16(volatile uint16_t *arr, uint16_t len);     /* 0x080326D4 */
extern uint32_t Filter_U16(volatile uint16_t *arr, uint16_t len); /* 0x08032740 */

/**
 * @brief Sample off-time Vbus/current at PWM update and arm next DMA window.
 * Address: 0x08031D90
 */
void ADC_CalcAvgCurrent(void)
{
    uint16_t idx = (uint16_t)((1000U - DMA_GetCurrDataCounter(DMA_ADC_CH_COUNT_REG)) >> 1);
    idx = (idx <= 2U) ? (uint16_t)(idx + 497U) : (uint16_t)(idx - 3U);

    uint16_t raw_v = g_adc_dma.samples[idx][0];
    uint16_t raw_i = g_adc_dma.samples[idx][1];
    uint8_t  v_scale = *(const volatile uint8_t *)0x20000573U;

    int32_t v_prod = (int32_t)((uint32_t)raw_v * (uint32_t)v_scale * 0x0CD2U);
    int32_t v_div = (int32_t)(((int64_t)v_prod * (int64_t)(int32_t)0x80080081U) >> 32) + v_prod;
    int32_t v_mv = (v_div >> 11) + (int32_t)((uint32_t)v_div >> 31);

    uint32_t v_acc = *(volatile uint32_t *)(0x200005D0U + 0x874U) + (uint32_t)v_mv;
    uint32_t i_acc = *(volatile uint32_t *)(0x200005D0U + 0x878U) + (uint32_t)raw_i;
    uint16_t cnt   = (uint16_t)(*(volatile uint16_t *)(0x200005D0U + 0x84AU) + 1U);

    if (cnt >= 10U) {
        g_vin_off_mv = (uint16_t)(v_acc / 10U);
        v_acc = 0U;
        i_acc = 0U;
        cnt   = 0U;
    }
    *(volatile uint32_t *)(0x200005D0U + 0x878U) = i_acc;
    *(volatile uint16_t *)(0x200005D0U + 0x84AU) = cnt;
    *(volatile uint32_t *)(0x200005D0U + 0x874U) = v_acc;

    int32_t i_scaled = (int32_t)((raw_i * 100U) / 11U) * 0x0CD2;
    int32_t i_div = (int32_t)(((int64_t)i_scaled * (int64_t)(int32_t)0x80080081U) >> 32) + i_scaled;
    *(volatile uint16_t *)(0x200005D0U + 0x82AU) =
        (uint16_t)((i_div >> 11) + (int32_t)((uint32_t)i_div >> 31));

    g_adc_dma.dma_start_idx = (uint16_t)((1000U - DMA_GetCurrDataCounter(DMA_ADC_CH_COUNT_REG)) >> 1);
    *(volatile uint8_t *)0x20000DF4U = 0U;
}

/**
 * @brief Compute RMS power across [start_idx .. end_idx] of the 500-sample DMA buffer.
 * Address: 0x08031E4C
 */
uint16_t ADC_CalcRmsPower(uint16_t start_idx, uint16_t end_idx)
{
    uint32_t acc = 0U;
    uint16_t zero_off = *(const volatile uint16_t *)(0x200005D0U + 0x842U);
    uint8_t  v_scale  = *(const volatile uint8_t  *)0x20000573U;
    uint8_t  bi_dir   = *(const volatile uint8_t  *)(0x20000560U + 8U);
    uint16_t i_scale  = *(const volatile uint16_t *)(0x20000560U + 6U);

    uint16_t i = start_idx;
    while (i != end_idx) {
        uint16_t raw_v = g_adc_dma.samples[i][0];
        uint16_t raw_i = g_adc_dma.samples[i][1];

        uint32_t curr_ma;
        if (bi_dir != 0U) {
            uint32_t diff = (raw_i < 0x7FFU) ? (uint32_t)(zero_off - raw_i) : (uint32_t)(raw_i - zero_off);
            /* 0x08031E9A/0x08031EAC: UMLAL with the magic preloaded. */
            curr_ma = (uint16_t)((((uint64_t)(diff * i_scale) * 0x80100200ULL)
                                  + 0x80100200ULL) >> 42);
        } else {
            /* 0x08031EBE: UMLAL with the magic preloaded, then >>11 of high. */
            curr_ma = (uint16_t)((((uint64_t)((uint32_t)raw_i * i_scale) * 0x80080080ULL)
                                  + 0x80080080ULL) >> 43);
        }

        int32_t v_prod = (int32_t)((uint32_t)raw_v * (uint32_t)v_scale * 0x0CD2U);
        int32_t v_div = (int32_t)(((int64_t)v_prod * (int64_t)(int32_t)0x80080081U) >> 32) + v_prod;
        uint16_t v_mv = (uint16_t)((v_div >> 11) + ((uint32_t)v_div >> 31));

        int32_t p_prod = (int32_t)v_mv * (int32_t)curr_ma;
        int32_t p_mw = (int32_t)(((int64_t)p_prod * (int64_t)0x10624DD3LL) >> 38);
        p_mw += (int32_t)((uint32_t)p_mw >> 31);
        acc += (uint32_t)p_mw;

        i++;
        if (i >= 500U) {
            if (end_idx >= 500U) {
                break;
            }
            i = 0U;
        }
    }

    const volatile tc22_preset_cfg_t *cfg = *(&g_preset_cfg);
    uint16_t freq = cfg->pid_freq_hz;
    uint32_t denom = 10000000U / (uint32_t)freq;
    return (uint16_t)(acc / denom);
}

/**
 * @brief Process DMA capture window: compute Vin ON, pulse/avg current, tip resistance, and RMS power.
 * Address: 0x08031B1E
 */
void ADC_ProcessDmaWindow(void)
{
    uint16_t rem = DMA_GetCurrDataCounter(DMA_ADC_CH_COUNT_REG);
    uint16_t end_idx = (uint16_t)(1000U - rem) >> 1;
    g_adc_dma.dma_end_idx = end_idx;

    uint16_t prev_v_idx = (end_idx <= 0U) ? (uint16_t)(end_idx + 499U) : (uint16_t)(end_idx - 1U);
    uint16_t prev_i_idx = (end_idx < 2U)  ? (uint16_t)(end_idx + 498U) : (uint16_t)(end_idx - 2U);

    uint16_t raw_i_sample = g_adc_dma.samples[prev_v_idx][1];
    uint16_t raw_v_sample = g_adc_dma.samples[prev_i_idx][0];

    uint16_t duty_cap = g_power_limit_pct;
    int32_t scaled_duty = ((int32_t)duty_cap * (int32_t)g_curr_scale_q) / 1000;

    uint32_t vi_prod = (uint32_t)g_adc_dma.vin_on_mv * (uint32_t)g_adc_dma.pulse_curr_ma;
    uint16_t est_pow = (uint16_t)(((vi_prod / 1000000U) * (uint32_t)(scaled_duty + 10)) / 1000U);
    g_adc_dma.est_pow_w = est_pow;

    const volatile tc22_preset_cfg_t *cfg = *(&g_preset_cfg);
    uint16_t rms_pow;
    if (cfg->pid_freq_hz < 20U) {
        rms_pow = est_pow;
    } else {
        uint16_t rms_raw = ADC_CalcRmsPower(g_adc_dma.dma_start_idx, end_idx);
        uint32_t quot = (scaled_duty == 0)
                            ? 0U
                            : (((uint32_t)rms_raw * (uint32_t)(scaled_duty + 11)) / (uint32_t)scaled_duty);
        rms_pow = (uint16_t)((quot * 1020U) / 1000U);
    }
    g_adc_dma.rms_pow_w = rms_pow;

    uint16_t curr_ma = ADC_ConvertCurrentMa(raw_i_sample);
    int32_t v_mv = (int32_t)(((int64_t)(raw_v_sample * (uint32_t)g_heater_on_flag * 3282U) * (int64_t)0x80080081LL) >> 43);
    v_mv += (v_mv < 0) ? 1 : 0; /* round toward zero */
    v_mv += 50;

    /* Stock 0x08031C22..0x08031C56 computes eff_pow before the resistance guard:
     *   ((duty_cap * ((curr_ma * g_curr_scale_q) / 1000)) / 1000) * 15 * 8 / 100
     * It does not use v_mv here. Keeping the intermediate divisions is
     * observable because each one truncates. */
    uint32_t eff = ((uint32_t)curr_ma * (uint32_t)g_curr_scale_q) / 1000U;
    eff = ((uint32_t)duty_cap * eff) / 1000U;
    uint16_t eff_pow = (uint16_t)((eff * 15U * 8U) / 100U);

    /* Open-circuit / missing tip fault detection */
    if ((int32_t)((uint32_t)duty_cap * (uint32_t)g_curr_scale_q) >= 10001) {
        if (curr_ma < 1000U) {
            g_adc_dma.open_fault_cnt++;
            g_adc_dma.tip_res_mohm = 0U;
            if (g_adc_dma.open_fault_cnt > 2U) {
                g_error_flags |= 0x08U;
            } else {
                g_error_flags &= (uint8_t)~0x08U;
            }
        } else {
            g_adc_dma.open_fault_cnt = 0U;
            g_error_flags &= (uint8_t)~0x08U;
        }
    }

    uint16_t inst_res = 0U;
    if (eff_pow != 0U) {
        if (curr_ma != 0U) {
            inst_res = (uint16_t)(((int32_t)((uint32_t)(uint16_t)v_mv * 1000U)) / (int32_t)curr_ma);
        }
        g_adc_dma.res_ratio_83a = inst_res;
        g_adc_dma.filt_curr_ma = curr_ma;
    }
    g_adc_dma.inst_res_mohm = inst_res;

    /* Push into 10-sample median/average history buffers */
    uint16_t h = g_adc_dma.hist_idx;
    g_adc_dma.hist_rms[h]     = rms_pow;
    g_adc_dma.hist_vin_on[h]  = (uint16_t)v_mv;
    g_adc_dma.hist_pulse_i[h] = curr_ma;
    g_adc_dma.hist_res[h]     = inst_res;
    g_adc_dma.hist_eff_pow[h] = eff_pow;
    g_adc_dma.hist_idx = (uint16_t)(h + 1U);

    if (g_adc_dma.hist_idx >= 10U) {
        Sort_U16(g_adc_dma.hist_vin_on, 10U);
        Sort_U16(g_adc_dma.hist_eff_pow, 10U);
        Sort_U16(g_adc_dma.hist_pulse_i, 10U);
        Sort_U16(g_adc_dma.hist_res, 10U);

        g_adc_dma.vin_on_mv     = g_adc_dma.hist_vin_on[5];
        /* Stock 0x08031D1A stores hist_eff_pow[5] at +0x834 (0x20000E04),
         * not at +0x83E. The latter is the filtered sum/10 below. The field
         * name g_avg_curr_ma is historical; stock value is an effective-power
         * median. */
        g_adc_dma.avg_curr_ma   = g_adc_dma.hist_eff_pow[5];
        g_adc_dma.pulse_curr_ma = g_adc_dma.hist_pulse_i[5];
        if (g_adc_dma.hist_pulse_i[5] != 0U) {
            g_adc_dma.raw_curr_adc = curr_ma;
        }

        uint32_t res_sum = 0U;
        uint8_t  res_cnt = 0U;
        for (uint8_t k = 0U; k < 9U; k++) {
            if (g_adc_dma.hist_res[k] != 0U) {
                res_sum += g_adc_dma.hist_res[k];
                res_cnt++;
            }
        }
        g_adc_dma.tip_res_mohm = (res_cnt != 0U) ? (uint16_t)(res_sum / res_cnt) : 0U;
        /* Stock 0x08032740 returns the sum (it does not average). The caller
         * at 0x08031D72..0x08031D7E then applies magic 0xCCCCCCCD >> 3,
         * i.e. sum/10, and stores it in eff_pow_w. rms_pow_w keeps the
         * instantaneous value written earlier at 0x08031C04. */
        uint32_t rms_sum = Filter_U16(g_adc_dma.hist_rms, 10U);
        g_adc_dma.eff_pow_w = (uint16_t)(((uint64_t)rms_sum * 0xCCCCCCCDULL) >> 35);
        g_adc_dma.hist_idx = 0U;
    }
}

/**
 * @brief ADC Analog Watchdog / Over-current IRQ handler (IRQ 47).
 * Address: 0x08032040
 */
void DMA_ADC_IRQHandler(void)
{
    extern void Heater_EmergencyOff(uint8_t val);
    volatile uint32_t *adc3_sr  = (volatile uint32_t *)0x40013C00U;
    volatile uint32_t *adc3_cr1 = (volatile uint32_t *)0x40013C04U;
    if ((*adc3_sr & 0x0001U) != 0U && (*adc3_cr1 & 0x0040U) != 0U) { /* AWD flag + AWDIE */
        *(volatile uint8_t *)0x20000DF4U = 1U;
        Heater_EmergencyOff(0U);
        *adc3_sr = ~0x0001U;
    }
}

uint16_t ADC_ConvertCurrentMa(uint16_t raw_adc)
{
    uint16_t i_scale = *(const volatile uint16_t *)(0x20000560U + 6U);
    uint8_t bi_dir = *(const volatile uint8_t *)(0x20000560U + 8U);

    if (bi_dir != 0U) {
        uint16_t zero = *(const volatile uint16_t *)(0x200005D0U + 0x842U);
        uint32_t diff = (raw_adc < 0x07FFU)
            ? (uint32_t)(zero - raw_adc)
            : (uint32_t)(raw_adc - zero);
        /* Stock 0x08031956..0x08031960 uses UMLAL with the magic constant
         * preloaded, so the 64-bit product has +magic before the >>42. */
        return (uint16_t)((((uint64_t)(diff * (uint32_t)i_scale) * 0x80100200ULL)
                           + 0x80100200ULL) >> 42);
    }

    /* 0x0803197C..0x08031984: UMLAL preloads 0x80080080, then >>43. */
    return (uint16_t)((((uint64_t)((uint32_t)raw_adc * (uint32_t)i_scale) * 0x80080080ULL)
                       + 0x80080080ULL) >> 43);
}

uint32_t Filter_U16(volatile uint16_t *arr, uint16_t len)
{
    uint32_t sum = 0U;
    for (uint16_t i = 0U; i < len; i++) {
        sum += arr[i];
    }
    return sum;
}
