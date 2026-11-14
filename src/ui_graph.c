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

#include "tc22_hw.h"
#include "lcd.h"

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

/**
 * @brief Draw Theme 1 upper-left panel: power bar, % power, error/state, SET/TMP & 54px temp.
 * Matches stock 0x08028B68.
 */
static void T1_DrawLeftPanel(void)
{
    char buf[32];
    uint32_t pwr = g_power_permille;

    LCD_DrawProgressBar(114, 0, 30, 56, 0xF800U, 0x8430U, (uint16_t)pwr);

    tc22_sprintf(buf, "%3d%%", (int)((int32_t)pwr / 10));
    LCD_ShowString_big(buf, 108, 56, 240, 24, 16, 0xFFFFU, 0x0000U, 0);

    uint8_t err = g_error_flags;
    if (err != g_t1_prev_err) {
        g_t1_prev_err = err;
        LCD_Fill(0, 72, 150, 96, 0x0000U);
    }

    if (err != 0U) {
        const char *err_str = "";
        if (err & 0x02U) {
            err_str = GetLangString("\xb5\xe7\xd1\xb9\xb1\xa3\xbb\xa4", "VOLTAGE ERR");
        } else if (err & 0x04U) {
            err_str = GetLangString("\xb9\xfd\xc1\xf7\xb1\xa3\xbb\xa4", "OVER CURRENT");
        } else if (err & 0x08U) {
            err_str = GetLangString("\xb9\xa4\xbe\xdf\xbf\xaa\xc2\xb7", "Open Circuit");
        } else if (err & 0x01U) {
            if (g_tool_type != 6U) {
                err_str = GetLangString("\xce\xde\xb9\xa4\xbe\xdf  ", "NO TOOL ");
            } else {
                err_str = GetLangString("\xb9\xa4\xbe\xdf\xb4\xed\xce\xf3", "TOOL ERR");
            }
        } else if (err & 0x10U) {
            err_str = GetLangString("\xb9\xa4\xbe\xdf\xb1\xa3\xbb\xa4", "TOOL PRC.");
        }
        LCD_ShowString_big(err_str, 0, 72, 240, 24, 24, 0xF800U, 0x0000U, 0);
    } else {
        static const char *const k_state_cn[4] = {
            "\xbc\xd3\xc8\xc8", /* 加热 */
            "\xd0\xdd\xc3\xdf", /* 休眠 */
            "\xcd\xa3\xbb\xfa", /* 停机 */
            "\xb1\xa3\xbb\xa4", /* 保护 */
        };
        static const char *const k_state_en[4] = {
            "Work", "SLP ", "SHUT", "SCPT",
        };
        static const uint16_t k_state_col[4] = {
            0xFFFFU, 0xFFE0U, 0x07E0U, 0x07E0U,
        };

        uint8_t state = Tool_GetState();
        uint16_t scol = k_state_col[state & 3U];
        const char *sstr = GetLangString(k_state_cn[state & 3U], k_state_en[state & 3U]);
        LCD_ShowString_big(sstr, 101, 72, 240, 24, 24, scol, 0x0000U, 0);

        uint16_t dtc = g_dtc_offset;
        if (dtc != 0U) {
            uint16_t set_t = *(volatile uint16_t *)g_active_tool_ptr;
            tc22_sprintf(buf, "%3d\xa1\xe6", set_t);
            LCD_ShowString_big(buf, 0, 72, 240, 24, 24, 0xF800U, 0x0000U, 0);

            tc22_sprintf(buf, "+%2d\xa1\xe6", dtc);
            LCD_ShowString_big(buf, 60, 80, 240, 16, 16, 0xF800U, 0x0000U, 0);

            LCD_Fill(60, 72, 100, 80, 0x0000U);
        } else {
            LCD_Fill(18, 72, 19, 84, 0x0000U);
            LCD_ShowString_big("SET", 0, 72, 240, 12, 12, scol, 0x0000U, 0);
            LCD_ShowString_big("TMP", 0, 84, 240, 12, 12, scol, 0x0000U, 0);

            if (state == 2U || state == 3U) {
                tc22_memcpy(buf, "---", 4U);
            } else {
                uint16_t wt = (uint16_t)(int32_t)g_work_temp_f;
                tc22_sprintf(buf, "%3d\xa1\xe6 ", wt);
            }
            LCD_ShowString_std(buf, 19, 72, 81, 24, 24, 0xFFFFU, 0x0000U, 0, 1);
        }
    }

    float live = g_live_temp_f;
    if ((err & 0x01U) || (Tool_GetState() == 2U && live < 60.0f)) {
        tc22_memcpy(buf, "///", 4U);
    } else if (live >= 999.0f) {
        tc22_sprintf(buf, "999");
    } else {
        uint16_t lt = (uint16_t)(int32_t)((double)live + 0.5);
        tc22_sprintf(buf, "%3d", lt);
    }
    LCD_ShowString_big(buf, 0, 9, 240, 54, 54, 0xFFFFU, 0x0000U, 0);
}

/**
 * @brief Draw Theme 1 upper-right telemetry grid (3 columns x 4 rows).
 * Matches stock 0x08028F34.
 */
static void T1_DrawStats(void)
{
    char buf[32];

    static const char *const k_tool_names[7] = {
        "T12", "C245", "C210", "C470", "C115", " NC ", "ERR ",
    };

    uint16_t vin = g_vin_mv;
    tc22_sprintf(buf, "%2d.%dV", (int)(vin / 1000U), (int)((vin % 1000U) / 100U));
    LCD_ShowString_big(buf, 168, 4, 240, 16, 16, 0xFFFFU, 0x0000U, 0);

    uint16_t vout = g_vout_mv;
    if (vout != 0U) {
        tc22_sprintf(buf, "%2d.%dV", (int)(vout / 1000U), (int)((vout % 1000U) / 100U));
    } else {
        tc22_memcpy(buf, "-----", 6U);
    }
    LCD_ShowString_big(buf, 168, 28, 240, 18, 16, 0xFFFFU, 0x630CU, 0);

    uint16_t cur = g_cur_ma;
    tc22_sprintf(buf, "%2d.%dA", (int)(cur / 1000U), (int)((cur % 1000U) / 100U));
    LCD_ShowString_big(buf, 168, 52, 240, 16, 16, 0xFFFFU, 0x0000U, 0);

    uint16_t avg = g_avg_cur_ma;
    tc22_sprintf(buf, "%2d.%dA", (int)(avg / 1000U), (int)((avg % 1000U) / 100U));
    LCD_ShowString_big(buf, 168, 76, 240, 16, 16, 0xFFFFU, 0x630CU, 0);

    uint8_t ttype = g_tool_type;
    LCD_ShowString_big(k_tool_names[ttype < 7U ? ttype : 5U],
                       228, 4, 80, 16, 16, 0xFFFFU, 0x0000U, 0);

    uint16_t res = g_res_mohm;
    if (res == 0U) {
        tc22_memcpy(buf, "-----", 6U);
    } else if (res < 10000U) {
        tc22_sprintf(buf, "%d.%02dR", (int)(res / 1000U), (int)((res % 1000U) / 10U));
    } else {
        tc22_sprintf(buf, "%d.%dR", (int)(res / 1000U), (int)((res % 1000U) / 100U));
    }
    LCD_ShowString_big(buf, 228, 28, 240, 16, 16, 0xFFFFU, 0x630CU, 0);

    tc22_sprintf(buf, "%3dW", (int)g_power_w);
    LCD_ShowString_big(buf, 228, 50, 240, 16, 16, 0xFFFFU, 0x0000U, 0);

    uint16_t leak_fg = 0xFFFFU;
    if (g_boot_flags[1] < 0x131U) {
        tc22_memcpy(buf, "----", 5U);
    } else {
        int16_t leak = g_leak_raw;
        if (leak < -499) {
            leak_fg = 0x07FFU;
        } else if (leak >= 500) {
            leak_fg = 0xFFE0U;
        }
        uint16_t aleak = (uint16_t)tc22_abs(leak);
        int32_t ma_i = (int32_t)aleak / 1000;
        int32_t ma_f = ((int32_t)(aleak % 1000U) / 100) % 10;
        tc22_sprintf(buf, "%d.%01dmA", (int)ma_i, (int)ma_f);
    }
    LCD_ShowString_big(buf, 228, 76, 240, 16, 16, leak_fg, 0x630CU, 0);

    tc22_sprintf(buf, "%2d\xa1\xe6", (int16_t)(g_ambient_ddeg / 10));
    LCD_ShowString_big(buf, 288, 4, 240, 16, 16, 0xFFFFU, 0x0000U, 0);

    tc22_sprintf(buf, "%2d\xa1\xe6", (int16_t)(g_mos_ddeg / 10));
    LCD_ShowString_big(buf, 288, 28, 240, 16, 16, 0xFFFFU, 0x630CU, 0);

    uint16_t raw_sel = g_tc_ch_sel ? g_tc_adc_ch0 : g_tc_adc_ch1;
    const uint16_t *cal_pts = (const uint16_t *)(g_active_tool_ptr + 0x20U);
    float tc_f = TC_Interp(raw_sel, cal_pts) + (float)(int16_t)(g_ambient_ddeg / 10);
    uint16_t tc_int = (uint16_t)(int32_t)tc_f;
    if (g_tc_adc_ch1 >= 0x0FFBU || tc_int >= 1000U) {
        tc22_memcpy(buf, "-----", 6U);
    } else {
        tc22_sprintf(buf, "%3d ", tc_int);
    }
    LCD_ShowString_big(buf, 288, 52, 240, 16, 16, 0xFFFFU, 0x0000U, 0);

    if (g_error_flags & 0x01U) {
        tc22_memcpy(buf, "----", 5U);
    } else {
        tc22_strcpy_impl(buf, g_tc_ch_sel ? " RB " : " RG ");
    }
    LCD_ShowString_big(buf, 288, 76, 240, 16, 16, 0xFFFFU, 0x630CU, 0);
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
                ? GetLangString("\xce\xc2\xb6\xc8\xcb\xf8\xb6\xa8", "Lock Temp.")
                : GetLangString("\xc9\xe8\xd6\xc3\xb9\xa4\xd7\xf7\xce\xc2\xb6\xc8", "Set work temp");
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
        LCD_Fill(0, 0, 320, 240, 0x0000U);
        LCD_FillRectWH(150, 24, 170, 24, 0x630CU);
        LCD_FillRectWH(150, 72, 170, 24, 0x630CU);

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

        LCD_ShowString_big("Vin", 150,  0, 240, 12, 12, 0x07E0U, 0x0000U, 0);
        LCD_ShowString_big("OFF", 150, 12, 240, 12, 12, 0x07E0U, 0x0000U, 0);
        LCD_ShowString_big("Vin", 150, 24, 240, 12, 12, 0x07E0U, 0x630CU, 0);
        LCD_ShowString_big("ON ", 150, 36, 240, 12, 12, 0x07E0U, 0x630CU, 0);
        LCD_ShowString_big("PUL", 150, 48, 240, 12, 12, 0x07E0U, 0x0000U, 0);
        LCD_ShowString_big(" I ", 150, 60, 240, 12, 12, 0x07E0U, 0x0000U, 0);
        LCD_ShowString_big("AVE", 150, 72, 240, 12, 12, 0x07E0U, 0x630CU, 0);
        LCD_ShowString_big(" I ", 150, 84, 240, 12, 12, 0x07E0U, 0x630CU, 0);

        LCD_ShowString_big("Tip", 210,  0, 240, 12, 12, 0x07E0U, 0x0000U, 0);
        LCD_ShowString_big("MOD", 210, 12, 240, 12, 12, 0x07E0U, 0x0000U, 0);
        LCD_ShowString_big("Tip", 210, 24, 240, 12, 12, 0x07E0U, 0x630CU, 0);
        LCD_ShowString_big("RES", 210, 36, 240, 12, 12, 0x07E0U, 0x630CU, 0);
        LCD_ShowString_big("EFF", 210, 48, 240, 12, 12, 0x07E0U, 0x0000U, 0);
        LCD_ShowString_big("POW", 210, 60, 240, 12, 12, 0x07E0U, 0x0000U, 0);
        LCD_ShowString_big("LEK", 210, 72, 240, 12, 12, 0x07E0U, 0x630CU, 0);
        LCD_ShowString_big(" I ", 210, 84, 240, 12, 12, 0x07E0U, 0x630CU, 0);

        LCD_ShowString_big("AMB", 270,  0, 240, 12, 12, 0x07E0U, 0x0000U, 0);
        LCD_ShowString_big("TMP", 270, 12, 240, 12, 12, 0x07E0U, 0x0000U, 0);
        LCD_ShowString_big("MOS", 270, 24, 240, 12, 12, 0x07E0U, 0x630CU, 0);
        LCD_ShowString_big("TMP", 270, 36, 240, 12, 12, 0x07E0U, 0x630CU, 0);
        LCD_ShowString_big(" N ", 270, 48, 240, 12, 12, 0x07E0U, 0x0000U, 0);
        LCD_ShowString_big("TMP", 270, 60, 240, 12, 12, 0x07E0U, 0x0000U, 0);
        LCD_ShowString_big("TMP", 270, 72, 240, 12, 12, 0x07E0U, 0x630CU, 0);
        LCD_ShowString_big("MOD", 270, 84, 240, 12, 12, 0x07E0U, 0x630CU, 0);

        if ((g_settings_base[0x12DU] & 1U) != 0U) {
            LCD_ShowString_big("TMP", 270, 72, 240, 12, 12, 0x07E0U, 0x630CU, 0);
            LCD_ShowString_big("MOD", 270, 84, 240, 12, 12, 0x07E0U, 0x630CU, 0);
        }

        g_t1_first_draw = 0U;
    }

    T1_DrawLeftPanel();
    T1_DrawStats();

    /* Draw 280 columns right-to-left using big-endian RGB565 column buffer */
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

        LCD_DrawRGB565Bitmap((uint16_t)(299 - col), 97, 1, 133, (const uint8_t *)g_t1_col_buf);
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
}
