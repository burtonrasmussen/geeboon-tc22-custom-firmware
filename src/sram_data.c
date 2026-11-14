/**
 * @file sram_data.c
 * @brief Named C initializers for the stock pre-relocation SRAM region (0x20000000..0x20003B07).
 *
 * Replaces the opaque compressed scatter-load blob (src/stock_scatter.bin) and runtime
 * scatter decompressor with explicit C structures, tables, and scalar defaults.
 */

#include <stdint.h>
#include "tc22_hw.h"
#include "rom_assets.h"

typedef struct {
    uint16_t res_max_mohm;
    uint16_t res_min_mohm;
    uint16_t max_power_w;
    uint16_t max_volts;
    uint16_t coeff_08;
    uint16_t reserved;
} tc22_tip_profile_t;

/* Ambient NTC ADC-to-0.1degC lookup table loaded at 0x20000000 (262 entries, 524 B) */
static const uint16_t s_ntc_lut_init[262] = {
    3996U, 3740U, 3720U, 3698U, 3676U, 3653U, 3629U, 3604U, 3578U, 3551U, 3524U, 3495U,
    3465U, 3435U, 3403U, 3371U, 3337U, 3303U, 3267U, 3231U, 3194U, 3156U, 3118U, 3078U,
    3038U, 2997U, 2955U, 2913U, 2870U, 2826U, 2782U, 2738U, 2693U, 2648U, 2602U, 2556U,
    2510U, 2464U, 2417U, 2371U, 2324U, 2278U, 2231U, 2185U, 2139U, 2093U, 2048U, 2002U,
    1957U, 1913U, 1868U, 1825U, 1781U, 1739U, 1697U, 1655U, 1614U, 1574U, 1534U, 1495U,
    1456U, 1419U, 1382U, 1346U, 1310U, 1275U, 1241U, 1208U, 1175U, 1143U, 1112U, 1081U,
    1052U, 1023U,  994U,  967U,  940U,  914U,  888U,  863U,  839U,  815U,  792U,  770U,
     748U,  727U,  707U,  687U,  668U,  649U,  631U,  613U,  596U,  579U,  563U,  547U,
     532U,  517U,  502U,  488U,  475U,  462U,  449U,  436U,  424U,  413U,  401U,  390U,
     380U,  369U,  359U,  350U,  340U,  331U,  322U,  314U,  305U,  297U,  289U,  282U,
     274U,  267U,  260U,  253U,  247U,  240U,  234U,  228U,  222U,  217U,  211U,  206U,
     201U,  196U,  191U,  186U,  181U,  177U,  173U,  168U,  164U,  160U,  156U,  153U,
     149U,  145U,  142U,  138U,  135U,  132U,  129U,  126U,  123U,  120U,  117U,  115U,
     112U,  110U,  107U,  105U,  102U,  100U,   98U,   96U,   93U,   91U,   89U,   87U,
      86U,   84U,   82U,   80U,   78U,   77U,   75U,   74U,   72U,   71U,   69U,   68U,
      66U,   65U,   64U,   62U,   61U,   60U,   59U,   57U,   56U,   55U,   54U,   53U,
      52U,   51U,   50U,   49U,   48U,   47U,   46U,   45U,   44U,   44U,   43U,   42U,
      41U,   40U,   40U,   39U,   38U,   38U,   37U,   36U,   36U,   35U,   34U,   34U,
      33U,   32U,   32U,   31U,   31U,   30U,   30U,   29U,   29U,   28U,   28U,   27U,
      27U,   26U,   26U,   25U,   25U,   25U,   24U,   24U,   23U,   23U,   23U,   22U,
      22U,   22U,   21U,   21U,   21U,   20U,   20U,   20U,   19U,   19U,   19U,   18U,
      18U,   18U,   18U,   17U,   17U,   17U,   17U,   16U,   16U,   16U
};

/* Per-tool thermal control / compensation coefficient tables at 0x20000ED0 (16 B) */
static const uint8_t s_tool_slew_step[8] = { 5U, 10U, 20U, 8U, 30U, 10U, 10U, 10U };
static const uint8_t s_tool_temp_offset[8] = { 30U, 15U, 10U, 35U, 10U, 10U, 10U, 10U };

/* RCC AHB/APB prescaler shift lookup table at 0x20001960 (20 B) */
static const uint8_t s_rcc_presc_shifts[20] = {
    0U, 0U, 0U, 0U, 1U, 2U, 3U, 4U,
    1U, 2U, 3U, 4U, 6U, 7U, 8U, 9U,
    2U, 4U, 6U, 8U
};

/* Default per-cartridge hardware electrical profiles */
static const tc22_tip_profile_t s_tip_profile_0 = { 12000U, 5500U,  70U, 24U, 3U, 0U };
static const tc22_tip_profile_t s_tip_profile_1 = {  4500U, 1800U, 150U, 24U, 6U, 0U };
static const tc22_tip_profile_t s_tip_profile_2 = {  3500U, 1600U,  60U, 12U, 6U, 0U };
static const tc22_tip_profile_t s_tip_profile_3 = { 12000U, 4500U, 400U, 24U, 6U, 0U };

static void mem_zero8(volatile uint8_t *dst, uint32_t bytes)
{
    for (uint32_t i = 0U; i < bytes; i++) {
        dst[i] = 0U;
    }
}

static void mem_zero16(volatile uint16_t *dst, uint32_t halfwords)
{
    for (uint32_t i = 0U; i < halfwords; i++) {
        dst[i] = 0U;
    }
}

/**
 * @brief Zero stock BSS regions and populate named pre-relocation SRAM state.
 * Preserves the uninitialized 2-byte hole at 0x20001E22..0x20001E23 to match
 * stock scatter/ZI layout invariants.
 */
void Data_InitNamedSram(void)
{
    /* 1. Zero Region 1 (0x20000000..0x20001E21, 7,714 B) first, populate the
     * Region 1 RW state below, then zero Region 2 (ZI/RTOS heap at 0x20001E24..0x20003B07,
     * 0x1CE4 B). Preserves stock's two-region RW-then-ZI order and leaves the
     * uninitialized 2-byte hole at 0x20001E22..0x20001E23 untouched. */
    mem_zero16((volatile uint16_t *)0x20000000U, 0x1E22U / 2U);

    /* 2. NTC thermistor lookup table (0x20000000) */
    volatile uint16_t *ntc_dst = (volatile uint16_t *)0x20000000U;
    for (uint32_t i = 0U; i < 262U; i++) {
        ntc_dst[i] = s_ntc_lut_init[i];
    }

    /* 3. PID controller defaults (0x200002E0..0x2000038B) */
    g_pid.err_sign_neg = 0x00U;
    *(volatile uint8_t *)0x200002E5U = 1U;
    g_pid.dt = 0.02f;
    g_pid.max_out = 1000.0f;
    g_pid.scale_3c = 1.0f;
    g_pid.bias_44 = 0.25f;
    g_pid.ramp_5c = 1.0f;
    g_pid.kp = 10.0f;
    g_pid.ki = 50.0f;
    g_pid.kd = 10.0f;
    g_pid.d_filt_tau = 1.0f;
    g_pid.pid_band = 50.0f;
    g_pid.prev_max_out = 100.0f;

    /* 4. Hardware capability, thermal, and control loop defaults */
    *(volatile uint8_t *)0x20000571U = 1U;
    *(volatile uint8_t *)0x20000573U = 0x10U;
    g_amb_temp_dc = 250;
    g_vin_off_mv = 2400U;
    g_vin_on_mv = 240U;
    *(volatile uint16_t *)0x20000E12U = 0x07FFU;
    g_error_flags = 1U;
    *(volatile uint16_t *)0x20000EA0U = 30U;
    *(volatile uint16_t *)0x20000EA4U = 900U;
    *(volatile uint16_t *)0x20000EA8U = 100U;
    volatile uint8_t *coeff_dst = (volatile uint8_t *)0x20000ED0U;
    for (uint32_t i = 0U; i < 8U; i++) {
        coeff_dst[i] = s_tool_slew_step[i];
        coeff_dst[8U + i] = s_tool_temp_offset[i];
    }

    /* 5. Tool state machine, fallback preset (0x200015E8), and Theme 0 state */
    g_tip_model_idx = 5U;
    *(volatile uint8_t *)0x200015C1U = 1U;
    *(volatile tc22_preset_cfg_t * volatile *)0x200015D4U = (volatile tc22_preset_cfg_t *)0x200015E8U;
    volatile tc22_preset_cfg_t *def_preset = (volatile tc22_preset_cfg_t *)0x200015E8U;
    def_preset->pid_p = 18.0f;
    def_preset->pid_i = 1.0f;
    def_preset->pid_d = 5.0f;
    def_preset->pid_band = 40U;
    def_preset->pad_1a = 970U;
    def_preset->pid_freq_hz = 50U;
    def_preset->cal_pts[0] = 1390U;
    def_preset->cal_pts[1] = 2100U;
    def_preset->cal_pts[2] = 2875U;
    def_preset->cal_pts[3] = 3655U;

    *(volatile uint8_t  *)0x20001621U = 7U;      /* g_t0.prev_tool */
    *(volatile uint8_t  *)0x20001624U = 4U;      /* g_t0.prev_state */
    *(volatile uint16_t *)0x20001628U = 0xFFFFU; /* g_t0.cur_fg_color */
    *(const uint16_t * volatile *)0x2000162CU = g_stock_style_colors;

    /* 6. FreeRTOS critical nesting sentinel and RCC prescaler shift table */
    *(volatile uint32_t *)0x20001718U = 0xAAAAAAAAU;
    volatile uint8_t *rcc_dst = (volatile uint8_t *)0x20001960U;
    for (uint32_t i = 0U; i < 20U; i++) {
        rcc_dst[i] = s_rcc_presc_shifts[i];
    }

    /* 7. Tip electrical profiles and detection initial state */
    *(volatile tc22_tip_profile_t *)0x20001A24U = s_tip_profile_0;
    *(volatile tc22_tip_profile_t *)0x20001A58U = s_tip_profile_1;
    *(volatile tc22_tip_profile_t *)0x20001A64U = s_tip_profile_3;
    *(volatile uint32_t *)0x20001A74U = 0xFFFFFFFFU;
    *(volatile tc22_tip_profile_t *)0x20001A78U = s_tip_profile_2;
    volatile uint32_t *prof_ptrs = (volatile uint32_t *)0x20001A84U;
    prof_ptrs[0] = 0x20001A24U;
    prof_ptrs[1] = 0x20001A58U;
    prof_ptrs[2] = 0x20001A78U;
    prof_ptrs[3] = 0x20001A64U;

    /* 8. Trailing stand/sensor/LCD state defaults (0x20001E0E..0x20001E21) */
    *(volatile uint16_t *)0x20001E0EU = 0xFFFFU; /* g_stand_mask */
    *(volatile uint16_t *)0x20001E12U = 1U;      /* g_tilt_state */
    *(volatile uint16_t *)0x20001E18U = 240U;    /* g_hdvalve_raw */
    *(volatile uint16_t *)0x20001E1AU = 240U;    /* g_mos_temp_dc */
    *(volatile uint16_t *)0x20001E1CU = 0xFFFFU; /* g_lcd_fg_color */
    *(volatile uint16_t *)0x20001E1EU = 0xFFFFU;
    *(volatile uint8_t  *)0x20001E20U = 1U;      /* g_tip_pol_pin */
    *(volatile uint8_t  *)0x20001E21U = 3U;

    /* 9. Zero Region 2 (ZI/RTOS heap at 0x20001E24..0x20003B07, 0x1CE4 B) */
    mem_zero8((volatile uint8_t *)0x20001E24U, 0x1CE4U);
}
