/**
 * @file ui_graph.c
 * @brief Decompiled Theme 1 (Graph Mode) UI rendering and key handling (v1.28).
 *
 * Parity targets against stock TC24_TC22_1.28_20260509.bin:
 *   - 0x08028B68: T1_DrawLeftPanel
 *   - 0x08028F34: T1_DrawStats
 *   - 0x08029434: UI_Theme1Draw
 *   - 0x08029E28: UI_Theme1KeyHandler
 *   - 0x08029FE0: UI_EnterTheme1
 */

#pragma GCC optimize("Os")

#include "tc22_hw.h"
#include "lcd.h"
#include "tip_ctrl.h"

/* External runtime functions */
extern int      tc22_sprintf(char *buf, const char *fmt, ...);
extern void    *tc22_memcpy(void *dst, const void *src, uint32_t n);
extern char    *tc22_strcpy_impl(char *dst, const char *src);
extern int32_t  tc22_abs(int32_t v);
extern void     Input_ReadKeyEvent(void *ev);
extern uint8_t  Tool_GetState(void);
extern float    TC_Interp(uint16_t raw, const uint16_t *cal_pts);

/* Screen / menu navigation callbacks implemented in ui_main.c & ui_menu.c */
extern void     UI_EnterTheme0(void);
extern void     UI_EnterTheme0_Reset(void);
extern void     UI_EnterSettingsMenu(void);
extern void     UI_EnterPinDialog(void);

/* Shared SRAM state matching stock v1.28 layout */
#define g_settings_base     ((volatile uint8_t  *)0x20000430U)
#define g_vin_mv            (*(volatile uint16_t *)0x20000DF8U)
#define g_vout_mv           (*(volatile uint16_t *)0x20000DFCU)
#define g_cur_ma            (*(volatile uint16_t *)0x20000DFEU)
#define g_avg_cur_ma        (*(volatile uint16_t *)0x20000E04U)
#define g_res_mohm          (*(volatile uint16_t *)0x20000E08U)
#define g_power_w           (*(volatile uint16_t *)0x20000E0EU)
#define g_error_flags       (*(volatile uint8_t  *)0x20000E9EU)
#define g_graph_idx         (*(volatile uint16_t *)0x20000EAAU)
#define g_live_temp_f       (*(volatile float    *)0x20000EBCU)
#define g_power_permille    (*(volatile uint32_t *)0x20000EC0U)
#define g_work_temp_f       (*(volatile float    *)0x20000EC8U)
#define g_pwr_history       ((volatile uint16_t  *)0x20001340U)
#define g_temp_history      ((volatile float     *)0x20000EE0U)
#define g_tool_type         (*(volatile uint8_t  *)0x200015C0U)
#define g_dtc_offset        (*(volatile uint16_t *)0x200015C4U)
#define g_active_tool_ptr   (*(volatile uint8_t **)0x200015D4U)
#define g_boot_flags        ((volatile uint16_t  *)0x20000560U)
#define g_fan_enabled       (*(volatile uint8_t  *)0x20000572U)
#define g_ambient_ddeg      (*(volatile int16_t  *)0x200005C8U)
#define g_mos_ddeg          (*(volatile int16_t  *)0x20001E1AU)
#define g_tc_adc_ch0        (*(volatile uint16_t *)0x2000375EU)
#define g_tc_adc_ch1        (*(volatile uint16_t *)0x20003760U)
#define g_tc_ch_sel         (*(volatile uint8_t  *)0x20003B02U)
#define g_leak_raw          (*(volatile int16_t  *)0x20003AF8U)

#define g_t1_col_buf        ((uint16_t           *)0x20003768U) /* [0..132] */
#define g_t1_first_draw     (*(volatile uint8_t  *)0x20003874U) /* +0x10C */
#define g_t1_banner_timer   (*(volatile uint8_t  *)0x20003875U) /* +0x10D */
#define g_t1_banner_drawn   (*(volatile uint8_t  *)0x20003876U) /* +0x10E */
#define g_t1_prev_set       (*(volatile uint16_t *)0x20003878U) /* +0x110 */
#define g_t1_prev_err       (*(volatile uint8_t  *)0x20003B00U)

#define g_ui_draw_cb        (*(volatile uint32_t *)0x20003AE0U)
#define g_ui_key_cb         (*(volatile uint32_t *)0x20003AE4U)

/* Key event structure returned by Input_ReadKeyEvent */
typedef struct {
    uint8_t long_press;
    uint8_t flags;
} UI_KeyEvent_t;

/* -------------------------------------------------------------------------- */
/* v1.31 Theme 1 decluttered header (Temp C + Power W)                        */
/* -------------------------------------------------------------------------- */

/* Right-header content selector. Normal = Temp + Power; Scald = protection
 * prompt card; Fault = 0x10 | g_error_flags error card. The card is drawn only
 * when this value changes so frame redraws never flicker. */
#define T1_MODE_NORMAL      0U
#define T1_MODE_SCALD       1U
#define T1_MODE_FAULT_BASE  0x10U

/* .bss on purpose: the application FLASH image is exactly full (stock data
 * load address follows the 153,600-byte background asset), so an initialized
 * .data byte would overflow the linker region. UI_EnterTheme1() seeds it. */
static uint8_t s_t1_prev_mode;

/* Left-block (live temperature) and power render caches. The 80 px no-tip
 * dashes are drawn as blank 80 px glyph cells followed by 54 px dash glyphs;
 * repainting that ~15k-pixel erase/redraw every frame made the "---" blink.
 * Draw each state only when it changes, and only redraw a numeric value when
 * the displayed degree changes. All three live in .bss (the FLASH image is
 * exactly full). */
#define T1_LEFT_UNKNOWN  0xFFU
#define T1_LEFT_NUMERIC  0U
#define T1_LEFT_DASH     1U
static uint8_t  s_t1_left_mode;
static int16_t  s_t1_left_value;
static uint16_t s_t1_prev_power;
static const char *s_t1_prev_tip;
static uint16_t s_t1_prev_tip_col;

/** @brief Clear the right-header quadrant above the waveform (x = 150..319, y = 0..95). */
static void T1_ClearRightHeader(void)
{
    LCD_Fill(150U, 0U, 319U, 95U, 0x0000U);
}

/**
 * @brief Draw the 80 px live-temperature block once per state/value change.
 * Keeps the unit "C" static and avoids the per-frame blank+dash erase cycle.
 */
static void T1_DrawLeftBlock(uint8_t err, uint8_t state)
{
    char buf[8];
    float live = g_live_temp_f;
    uint8_t dash = ((err & 0x01U) != 0U || (state == 2U && live < 60.0f))
                 ? T1_LEFT_DASH : T1_LEFT_NUMERIC;

    if (dash == T1_LEFT_DASH) {
        if (s_t1_left_mode == T1_LEFT_DASH) {
            return;
        }
        s_t1_left_mode = T1_LEFT_DASH;
        s_t1_left_value = -1;
        /* Clear the whole left header once; the 54 px dash tail reaches x=133,
         * slightly beyond the 80 px blank glyph cells. */
        LCD_Fill(0U, 0U, 147U, 95U, 0x0000U);
        tc22_memcpy(buf, "---", 4U);
        LCD_ShowString_big(buf, 6U, 8U, 240U, 80U, 80U, 0xFFFFU, 0x0000U, 0);
        tc22_memcpy(buf, "///", 4U);
        LCD_ShowString_big(buf, 26U, 21U, 240U, 54U, 54U, 0xFFFFU, 0x0000U, 0);
    } else {
        uint16_t shown = (live >= 999.0f)
                       ? 999U
                       : (uint16_t)(int32_t)((double)live + 0.5);
        if (s_t1_left_mode != T1_LEFT_NUMERIC) {
            s_t1_left_mode = T1_LEFT_NUMERIC;
            s_t1_left_value = -1;
            LCD_Fill(0U, 0U, 147U, 95U, 0x0000U);
        }
        if ((int16_t)shown == s_t1_left_value) {
            return;
        }
        s_t1_left_value = (int16_t)shown;
        if (shown >= 999U) {
            tc22_sprintf(buf, "999");
        } else {
            tc22_sprintf(buf, "%3d", (int)shown);
        }
        LCD_ShowString_big(buf, 6U, 8U, 240U, 80U, 80U, 0xFFFFU, 0x0000U, 0);
    }

    LCD_ShowString_big("C", 128U, 52U, 32U, 32U, 32U, 0xFFFFU, 0x0000U, 0);
}

/** @brief Right-header card shown while Scalding Protection holds heating (state 3). */
static void T1_DrawScaldCard(void)
{
    T1_ClearRightHeader();
    UI_DrawRoundRect(152U, 4U, 164U, 88U, 6U, 0U, 0xFD20U);
    UI_DrawRoundRect(152U, 4U, 164U, 28U, 6U, 1U, 0xFD20U);
    LCD_ShowString_std(GetLangString("\xB7\xC0\xCC\xCC\xB1\xA3\xBB\xA4", "SCALD LOCK"),
                       152U, 6U, 164U, 24U, 24U, 0x0000U, 0xFD20U, 0U, 0U);
    LCD_ShowString_std(GetLangString("\xC7\xEB\xBD\xAB\xC0\xD3\xCC\xFA\xB7\xC5\xC8\xEB\xD0\xDD\xC3\xDF\xD7\xF9",
                                     "Dock iron on stand"),
                       152U, 38U, 164U, 18U, 16U, 0xFD20U, 0x0000U, 0U, 0U);
    LCD_ShowString_std(GetLangString("\xB9\xA4\xBE\xDF\xBD\xE2\xB3\xFD\xBA\xF3\xBF\xAA\xCA\xBC\xBC\xD3\xC8\xC8",
                                     "to start heating"),
                       152U, 62U, 164U, 18U, 16U, 0xFFFFU, 0x0000U, 0U, 0U);
}

/** @brief Right-header card shown for any active fault (red border). */
static void T1_DrawFaultCard(uint8_t err)
{
    const char *msg;

    if ((err & 0x02U) != 0U) {
        msg = GetLangString("\xB5\xE7\xD1\xB9\xB1\xA3\xBB\xA4", "VOLTAGE ERR");
    } else if ((err & 0x04U) != 0U) {
        msg = GetLangString("\xB9\xFD\xC1\xF7\xB1\xA3\xBB\xA4", "OVER CURRENT");
    } else if ((err & 0x08U) != 0U) {
        msg = GetLangString("\xB9\xA4\xBE\xDF\xBF\xAA\xC2\xB7", "Open Circuit");
    } else if ((err & 0x01U) != 0U) {
        msg = (g_tool_type != 6U)
            ? GetLangString("\xCE\xDE\xB9\xA4\xBE\xDF  ", "NO TOOL ")
            : GetLangString("\xB9\xA4\xBE\xDF\xB4\xED\xCE\xF3", "TOOL ERR");
    } else {
        msg = GetLangString("\xB9\xA4\xBE\xDF\xB1\xA3\xBB\xA4", "TOOL PRC.");
    }

    T1_ClearRightHeader();
    UI_DrawRoundRect(152U, 4U, 164U, 88U, 6U, 0U, 0xF800U);
    LCD_ShowString_std(msg, 152U, 4U, 164U, 88U, 24U, 0xF800U, 0x0000U, 0U, 0U);
}

/**
 * @brief v1.31 Theme 1 header: 80 px live temperature + 80 px live power, with
 * a temporary right-header card for Scalding Protection (state 3) and faults.
 * Replaces stock T1_DrawLeftPanel (0x08028B68) and T1_DrawStats (0x08028F34).
 */
static void T1_DrawHeaderV131(void)
{
    char buf[32];
    uint8_t err = g_error_flags;
    uint8_t state = Tool_GetState();
    uint8_t mode;

    if (err != 0U) {
        mode = (uint8_t)(T1_MODE_FAULT_BASE | err);
    } else if (state == 3U) {
        mode = T1_MODE_SCALD;
    } else {
        mode = T1_MODE_NORMAL;
    }

    /* Left block: always show the live tip temperature, including while
     * Scalding Protection or a fault is holding the heater off. Cached so the
     * no-tip dashes do not erase/repaint themselves every frame. */
    T1_DrawLeftBlock(err, state);

    /* Right block: live power in normal operation, otherwise an entry-drawn card. */
    if (mode == T1_MODE_NORMAL) {
        if (s_t1_prev_mode != T1_MODE_NORMAL) {
            T1_ClearRightHeader();
            LCD_ShowString_big("W", 294U, 52U, 32U, 32U, 32U, 0x07E0U, 0x0000U, 0);
            s_t1_prev_power = 0xFFFFU;
        }
        if (g_power_w != s_t1_prev_power) {
            s_t1_prev_power = g_power_w;
            tc22_sprintf(buf, "%3d", (int)g_power_w);
            LCD_ShowString_big(buf, 172U, 8U, 240U, 80U, 80U, 0x07E0U, 0x0000U, 0);
        }
    } else if (mode == T1_MODE_SCALD) {
        if (s_t1_prev_mode != mode) {
            T1_DrawScaldCard();
        }
    } else {
        if (s_t1_prev_mode != mode) {
            T1_DrawFaultCard(err);
        }
    }

    s_t1_prev_mode = mode;
}

/**
 * @brief Draw Theme 1 screen: setpoint banner, static telemetry layout, and dual waveform.
 * Matches stock 0x08029434.
 */
void UI_Theme1Draw(void)
{
    char buf[32];

    if (g_t1_banner_timer != 0U) {
        g_t1_first_draw = 1U;
        if (g_t1_banner_drawn == 0U) {
            LCD_Fill(0, 0, 320, 240, 0x0000U);
            g_t1_banner_drawn = 1U;
            const char *hdr = g_settings_base[0x11]
                ? GetLangString("\xce\xc2\xb6\xc8\xcb\xf8\xb6\xa8", "Temp Locked!")
                : GetLangString("\xc9\xe8\xd6\xc3\xb9\xa4\xd7\xf7\xce\xc2\xb6\xc8", "Set Work Temp");
            LCD_ShowString_std(hdr, 0, 60, 320, 24, 24, 0xFFFFU, 0x0000U, 0, 0);
            LCD_ShowString_big("\xa1\xe6", 214, 98, 48, 24, 24, 0xFFFFU, 0x0000U, 0);
        }

        uint16_t set_t = *(volatile uint16_t *)g_active_tool_ptr;
        tc22_sprintf(buf, "%3d", set_t);
        LCD_ShowString_big(buf, 106, 110, 320, 54, 54, 0xFFFFU, 0x0000U, 0);

        if ((g_active_tool_ptr[0x32] & 0x08U) && g_t1_prev_set != set_t) {
            static const uint16_t px[3] = { 60U, 135U, 210U };
            for (int i = 0; i < 3; i++) {
                uint16_t pt = ((volatile uint16_t *)g_active_tool_ptr)[0x14U + (uint32_t)i];
                uint16_t cur = *(volatile uint16_t *)g_active_tool_ptr;
                g_t1_prev_set = cur;
                uint16_t box = (pt == cur) ? 0xFB20U : 0xDEFBU;
                uint16_t fg  = (pt == cur) ? 0xFFFFU : 0x630CU;
                tc22_sprintf(buf, "%3d", pt);
                UI_DrawRoundRect(px[i], 190, 50, 26, 5, 1, box);
                LCD_ShowString_std(buf, px[i], 191, 50, 26, 24, fg, box, 0, 0);
            }
        }
        g_t1_banner_timer--;
        return;
    }

    if (g_t1_first_draw != 0U) {
        g_t1_prev_set = 0U;
        g_t1_banner_drawn = 0U;
        s_t1_prev_mode = 0xFFU;
        s_t1_left_mode = T1_LEFT_UNKNOWN;
        s_t1_left_value = -1;
        s_t1_prev_power = 0xFFFFU;
        s_t1_prev_tip   = (const char *)1;
        s_t1_prev_tip_col = 0xFFFFU;
        LCD_Fill(0, 0, 320, 240, 0x0000U);

        for (int32_t i = 0; i <= 5; i++) {
            uint16_t y = (uint16_t)(((5 - i) * 15 * 8) / 5 + 97);
            if (i == 0) {
                tc22_sprintf(buf, "%2d%%", 0);
            } else {
                tc22_sprintf(buf, "%3d", (int)((100 * i) / 5));
            }
            LCD_ShowString_big(buf, 0, y, 36, 12, 12, 0x07E0U, 0x0000U, 1);

            tc22_sprintf(buf, "%d", (int)((500 * i) / 5));
            LCD_ShowString_big(buf, 301, y, 36, 12, 12, 0xF800U, 0x0000U, 1);
        }

        tc22_sprintf(buf, "0S");
        LCD_ShowString_big(buf, 17, 229, 36, 12, 12, 0xFFFFU, 0x0000U, 1);
        static const uint16_t tx[7] = { 57U, 97U, 137U, 177U, 217U, 257U, 297U };
        for (int i = 0; i < 7; i++) {
            tc22_sprintf(buf, "%d", (i + 1) * 4);
            LCD_ShowString_big(buf, tx[i], 229, 36, 12, 12, 0xFFFFU, 0x0000U, 1);
        }

        LCD_DrawVLine(19, 97, 132, 0xC618U);

        g_t1_first_draw = 0U;
    }

    T1_DrawHeaderV131();

    /* Draw 280 columns with the newest sample on the right; each frame the
     * strip-chart scrolls right-to-left (v1.29/v1.30 behavior). */
    uint16_t prev_pwr_y = 0U;
    uint16_t prev_tmp_y = 0U;
    for (int32_t col = 0; col < 280; col++) {
        if ((col % 40) == 0) {
            for (int32_t y = 0; y < 132; y++) {
                g_t1_col_buf[y] = ((y % 4) <= 1) ? 0x0000U : 0x3084U;
            }
        } else {
            for (int32_t y = 0; y < 132; y++) {
                g_t1_col_buf[y] = 0x0000U;
            }
        }
        if ((col % 4) <= 1) {
            g_t1_col_buf[0]   = 0x3084U;
            g_t1_col_buf[26]  = 0x3084U;
            g_t1_col_buf[52]  = 0x3084U;
            g_t1_col_buf[79]  = 0x3084U;
            g_t1_col_buf[105] = 0x3084U;
        }
        g_t1_col_buf[132] = 0x18C6U;

        uint16_t idx = (uint16_t)(g_graph_idx + col + 1);
        if (idx >= 280U) {
            idx -= 280U;
        }

        uint16_t pwr_raw = g_pwr_history[idx];
        uint32_t py = 132U - ((uint32_t)pwr_raw * 132U) / 1000U;
        if (py > 132U) {
            py = 132U;
        }
        uint16_t pwr_y = (uint16_t)py;

        if (col == 0 || col == 1) {
            g_t1_col_buf[pwr_y]      = 0xE007U;
            g_t1_col_buf[pwr_y + 1U] = 0xE007U;
        } else {
            int32_t y_hi = (int32_t)((prev_pwr_y < pwr_y) ? pwr_y : prev_pwr_y);
            int32_t y_cur = (int32_t)((prev_pwr_y < pwr_y) ? prev_pwr_y : pwr_y);
            y_hi += 1;
            while (y_cur <= y_hi && y_cur < 161) {
                g_t1_col_buf[y_cur++] = 0xE007U;
            }
        }

        int32_t tmp_i = (int32_t)g_temp_history[idx];
        uint32_t ty = 132U - ((uint32_t)(uint16_t)tmp_i * 132U) / 500U;
        if (ty > 132U) {
            ty = 132U;
        }
        uint16_t tmp_y = (uint16_t)ty;

        if (col == 0 || col == 1) {
            g_t1_col_buf[tmp_y]      = 0x00F8U;
            g_t1_col_buf[tmp_y + 1U] = 0x00F8U;
        } else {
            int32_t y_hi = (int32_t)((prev_tmp_y < tmp_y) ? tmp_y : prev_tmp_y);
            int32_t y_cur = (int32_t)((prev_tmp_y < tmp_y) ? prev_tmp_y : tmp_y);
            y_hi += 1;
            while (y_cur <= y_hi && y_cur < 161) {
                g_t1_col_buf[y_cur++] = 0x00F8U;
            }
        }

        prev_pwr_y = pwr_y;
        prev_tmp_y = tmp_y;

        if (col < 136) {
            /* Leave y=97..115 untouched for the static Tip ID badge (zero flicker). */
            LCD_DrawRGB565Bitmap((uint16_t)(20 + col), 116, 1, 114, (const uint8_t *)&g_t1_col_buf[19]);
        } else {
            LCD_DrawRGB565Bitmap((uint16_t)(20 + col), 97, 1, 133, (const uint8_t *)g_t1_col_buf);
        }
    }

    /* v1.33 Tip ID badge (drawn ONLY when tip or color changes -> zero flicker) */
    {
        uint16_t col_fg = 0x9492U;
        const char *tip = tip_ctrl_badge_text(&col_fg);
        if (tip != s_t1_prev_tip || col_fg != s_t1_prev_tip_col) {
            s_t1_prev_tip     = tip;
            s_t1_prev_tip_col = col_fg;
            LCD_Fill(22U, 97U, 156U, 115U, 0x0000U);
            if (tip[0] != '\0') {
                tc22_sprintf(buf, "Tip:%s", tip);
                LCD_ShowString_std(buf, 24U, 99U, 130U, 16U, 16U, col_fg, 0x0000U, 0U, 0U);
            }
        }
    }
}

/**
 * @brief Handle rotary encoder, button, and preset keys on Theme 1.
 * Matches stock 0x08029E28.
 */
void UI_Theme1KeyHandler(void)
{
    UI_KeyEvent_t ev;
    Input_ReadKeyEvent(&ev);

    if (Tool_GetState() != 0U && (g_active_tool_ptr[0x32] >> 4) != 1U) {
        return;
    }

    uint16_t step = *(volatile uint16_t *)(g_settings_base + 8U);
    uint16_t max_t = *(volatile uint16_t *)(g_settings_base + 4U);
    uint16_t min_t = *(volatile uint16_t *)(g_settings_base + 6U);

    if ((ev.flags >> 4) & 1U) {
        if (g_error_flags == 0U) {
            if (!g_settings_base[0x11]) {
                uint16_t cur = *(volatile uint16_t *)g_active_tool_ptr;
                uint16_t nxt = (uint16_t)(cur + step);
                if (max_t < nxt) {
                    nxt = max_t;
                }
                *(volatile uint16_t *)g_active_tool_ptr = nxt;
            }
            g_t1_banner_timer = 20U;
            return;
        }
    }

    if ((ev.flags >> 5) & 1U) {
        if (g_error_flags == 0U) {
            if (!g_settings_base[0x11]) {
                uint16_t cur = *(volatile uint16_t *)g_active_tool_ptr;
                uint16_t nxt = (uint16_t)(cur - step);
                if (nxt < min_t) {
                    nxt = min_t;
                }
                uint16_t sleep_t = ((volatile uint16_t *)g_active_tool_ptr)[1];
                if (nxt < sleep_t) {
                    nxt = sleep_t;
                }
                *(volatile uint16_t *)g_active_tool_ptr = nxt;
            }
            g_t1_banner_timer = 20U;
            return;
        }
    }

    if (ev.flags & 0x01U) {
        if (ev.long_press) {
            if ((g_settings_base[0x10] >> 6) & 1U) {
                UI_EnterPinDialog();
            } else {
                UI_EnterSettingsMenu();
            }
            return;
        }

        if (g_tool_type <= 4U) {
            uint8_t flags = g_active_tool_ptr[0x32];
            if (((flags >> 3) & 1U) && !g_settings_base[0x11] && !g_fan_enabled) {
                uint8_t idx = (uint8_t)((flags & 0x07U) + 1U);
                if (idx > 2U) {
                    idx = 0U;
                }
                uint16_t pval = ((volatile uint16_t *)g_active_tool_ptr)[0x14U + idx];
                if (pval >= min_t && pval <= max_t) {
                    g_active_tool_ptr[0x32] = (uint8_t)((flags & ~0x07U) | (idx & 0x07U));
                    *(volatile uint16_t *)g_active_tool_ptr = pval;
                }
                g_t1_banner_timer = 20U;
                return;
            }
            if (g_t1_banner_timer != 0U) {
                return;
            }
            UI_EnterTheme0_Reset();
            return;
        } else {
            if (g_fan_enabled != 0U) {
                UI_EnterTheme0_Reset();
            }
            return;
        }
    }

    if ((ev.flags >> 1) & 1U) {
        if (!g_settings_base[0x11] && g_tool_type <= 4U) {
            uint16_t p0 = ((volatile uint16_t *)g_active_tool_ptr)[0x14U];
            if (p0 >= min_t && p0 <= max_t) {
                *(volatile uint16_t *)g_active_tool_ptr = p0;
            }
            g_t1_banner_timer = 20U;
            return;
        }
    }

    if ((ev.flags >> 2) & 1U) {
        if (!g_settings_base[0x11] && g_tool_type <= 4U) {
            uint16_t p0 = ((volatile uint16_t *)g_active_tool_ptr)[0x14U];
            if (p0 >= min_t && p0 <= max_t) {
                *(volatile uint16_t *)g_active_tool_ptr = ((volatile uint16_t *)g_active_tool_ptr)[0x15U];
            }
            g_t1_banner_timer = 20U;
            return;
        }
    }

    if ((ev.flags >> 3) & 1U) {
        if (!g_settings_base[0x11] && g_tool_type <= 4U) {
            uint16_t p0 = ((volatile uint16_t *)g_active_tool_ptr)[0x14U];
            if (p0 >= min_t && p0 <= max_t) {
                *(volatile uint16_t *)g_active_tool_ptr = ((volatile uint16_t *)g_active_tool_ptr)[0x16U];
            }
            g_t1_banner_timer = 20U;
            return;
        }
    }
}

/**
 * @brief Activate Theme 1 screen callbacks and force full initial redraw.
 * Matches stock 0x08029FE0.
 */
void UI_EnterTheme1(void)
{
    g_ui_key_cb  = (uint32_t)UI_Theme1KeyHandler;
    g_ui_draw_cb = (uint32_t)UI_Theme1Draw;
    g_t1_first_draw = 1U;
    s_t1_prev_mode = 0xFFU;
    s_t1_left_mode = T1_LEFT_UNKNOWN;
    s_t1_left_value = -1;
    s_t1_prev_power = 0xFFFFU;
}
