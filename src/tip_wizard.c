/**
 * @file tip_wizard.c
 * @brief v1.33 Full-screen Docked Tip Characterization & Model-Tuning Wizard UI.
 *
 * Uses large 24 px text for effortless readability and dense slot indexing
 * (New Tip + existing saved slots, no empty gaps).
 */

#pragma GCC optimize("Os")
#include "tip_wizard.h"
#include "tip_ctrl.h"
#include "tc22_hw.h"
#include "lcd.h"

#define g_menu_key_cb   (*(void (**)(void))0x20003AE8U)
#define g_menu_draw_cb  (*(void (**)(uint32_t))0x20003AECU)
#define g_raw_temp_f32  (*(volatile float    *)0x20000EC4U)
#define g_power_w_u16   (*(volatile uint16_t *)0x20000E0EU)

extern void Input_ReadKeyEvent(void *ev);
extern void Buzzer_Beep(uint8_t ms);

/* RGB565 palette matching TC22 menu theme */
#define COL_BG          0x5516U
#define COL_CARD        0xFFFFU
#define COL_TEXT        0x2104U
#define COL_MUTED       0x630CU
#define COL_WHITE       0xFFFFU
#define COL_GREEN       0x0540U
#define COL_AMBER       0xD340U
#define COL_RED         0xD800U
#define COL_BAR_BG      0xDEFBU
#define COL_BAR_FG      0x04BFU

typedef struct {
    uint8_t pressed;
    uint8_t flags;
} wiz_key_ev_t;

typedef enum {
    WIZ_UI_SLOT = 0,
    WIZ_UI_NAME,
    WIZ_UI_PRECHECK,
    WIZ_UI_RUNNING,
    WIZ_UI_SUMMARY,
    WIZ_UI_ABORTED
} wiz_ui_step_t;

typedef struct {
    uint8_t  step;
    uint8_t  last_drawn_step;
    uint8_t  last_ctrl_state;
    uint8_t  dirty;
    uint8_t  slot_idx;
    uint8_t  name_idx;
    uint32_t last_tick;
    void   (*on_exit)(void);
} wiz_ui_ctx_t;

static wiz_ui_ctx_t g_wiz_ui __attribute__((section(".v133_bss")));

static void wiz_exit(void)
{
    tip_wiz_ctrl_abort(4U);
    tip_wiz_ctrl_reset();
    if (g_wiz_ui.on_exit != 0) {
        g_wiz_ui.on_exit();
    }
}

static void draw_frame(const char *title, const char *footer)
{
    LCD_Fill(0U, 0U, 320U, 240U, COL_BG);
    LCD_ShowString_std(title, 10U, 4U, 300U, 28U, 24U, COL_WHITE, COL_BG, 0U, 0U);
    UI_DrawRoundRect(8U, 34U, 304U, 174U, 8U, 1U, COL_CARD);
    LCD_ShowString_std(footer, 10U, 214U, 300U, 20U, 16U, COL_WHITE, COL_BG, 0U, 0U);
}

/* 24 px opaque padded line (up to 23 chars in 284 px, zero flicker) */
static void draw_big(uint16_t y, const char *s, uint16_t fg)
{
    char padded[24];
    uint32_t i = 0U;
    while (i < 22U && s[i] != '\0') {
        padded[i] = s[i];
        i++;
    }
    while (i < 22U) {
        padded[i++] = ' ';
    }
    padded[22U] = '\0';
    LCD_ShowString_big(padded, 18U, y, 284U, 24U, 24U, fg, COL_CARD, 0U);
}

/* 16 px secondary line */
static void draw_small(uint16_t y, const char *s, uint16_t fg)
{
    char padded[36];
    uint32_t i = 0U;
    while (i < 34U && s[i] != '\0') {
        padded[i] = s[i];
        i++;
    }
    while (i < 34U) {
        padded[i++] = ' ';
    }
    padded[34U] = '\0';
    LCD_ShowString_std(padded, 18U, y, 284U, 18U, 16U, fg, COL_CARD, 0U, 0U);
}

static uint8_t slot_choice_count(void)
{
    uint8_t n = tip_ctrl_valid_count();
    return (n < TIP_MAX_PROFILES) ? (uint8_t)(n + 1U) : TIP_MAX_PROFILES;
}

static void wiz_draw(uint32_t tick)
{
    tip_wiz_status_t st;
    tip_wiz_ctrl_get_status(&st);

    if (g_wiz_ui.step == WIZ_UI_RUNNING) {
        if (st.state == TIP_WIZ_CTRL_DONE) {
            g_wiz_ui.step  = WIZ_UI_SUMMARY;
            g_wiz_ui.dirty = 2U;
        } else if (st.state == TIP_WIZ_CTRL_ABORTED) {
            g_wiz_ui.step  = WIZ_UI_ABORTED;
            g_wiz_ui.dirty = 2U;
        } else if (st.state != g_wiz_ui.last_ctrl_state) {
            g_wiz_ui.last_ctrl_state = st.state;
            g_wiz_ui.dirty = 1U;
        }
    }

    uint8_t is_live = (g_wiz_ui.step == WIZ_UI_PRECHECK || g_wiz_ui.step == WIZ_UI_RUNNING) ? 1U : 0U;
    if (g_wiz_ui.dirty == 0U) {
        if (is_live == 0U || (tick - g_wiz_ui.last_tick) < 200U) {
            return;
        }
    }
    g_wiz_ui.last_tick = tick;

    uint8_t full = (g_wiz_ui.dirty >= 2U || g_wiz_ui.step != g_wiz_ui.last_drawn_step) ? 1U : 0U;
    g_wiz_ui.last_drawn_step = g_wiz_ui.step;
    g_wiz_ui.dirty = 0U;

    char buf[40];

    /* Step 0: Select New Tip or Re-tune existing */
    if (g_wiz_ui.step == WIZ_UI_SLOT) {
        if (full != 0U) {
            draw_frame("Tip Wizard: Slot", "Turn:Pick  OK:Next  Hold:Exit");
        }
        uint8_t n = tip_ctrl_valid_count();
        if (g_wiz_ui.slot_idx >= n) {
            tc22_sprintf(buf, "New Tip (#%u)", (unsigned)(n + 1U));
            draw_big(50U, buf, COL_GREEN);
            draw_big(92U, "Add new tip type", COL_TEXT);
            tc22_sprintf(buf, "%u / %u slots used", (unsigned)n, (unsigned)TIP_MAX_PROFILES);
            draw_small(144U, buf, COL_MUTED);
        } else {
            const tip_profile_t *p = &tip_ctrl_store()->profiles[g_wiz_ui.slot_idx];
            tc22_sprintf(buf, "Re-tune #%u", (unsigned)(g_wiz_ui.slot_idx + 1U));
            draw_big(50U, buf, COL_AMBER);
            draw_big(92U, tip_ctrl_name_by_idx(p->name_idx), COL_TEXT);
            int ci = (int)p->c_th, cd = (int)((p->c_th - (float)ci) * 100.0f + 0.5f);
            if (cd < 0) cd = 0;
            tc22_sprintf(buf, "C=%d.%02d  R=%d  P=%uW  Kp=%d",
                         ci, cd, (int)(p->r_th + 0.5f), (unsigned)p->p_max_w, (int)(p->kp + 0.5f));
            draw_small(144U, buf, COL_MUTED);
        }
        return;
    }

    /* Step 1: Select Name */
    if (g_wiz_ui.step == WIZ_UI_NAME) {
        if (full != 0U) {
            draw_frame("Tip Wizard: Name", "Turn:Pick  OK:Next  Hold:Back");
        }
        draw_big(50U, "Tip Label:", COL_MUTED);
        tc22_sprintf(buf, "> %s <", tip_ctrl_name_by_idx(g_wiz_ui.name_idx));
        draw_big(92U, buf, COL_TEXT);
        tc22_sprintf(buf, "Slot #%u (docked tuning)", (unsigned)(g_wiz_ui.slot_idx + 1U));
        draw_small(144U, buf, COL_MUTED);
        return;
    }

    /* Step 2: Safety Precheck */
    if (g_wiz_ui.step == WIZ_UI_PRECHECK) {
        if (full != 0U) {
            draw_frame("Safety Check", "OK:Start (310C!)   Hold:Back");
        }
        uint8_t docked = tip_ctrl_phys_in_stand();
        uint8_t no_flt = ((g_error_flags & 0x05U) == 0U && g_tip_model_idx != 6U) ? 1U : 0U;
        float   raw_c  = g_raw_temp_f32;
        uint8_t cold   = (raw_c > 5.0f && raw_c <= 45.0f) ? 1U : 0U;

        draw_big(42U, no_flt ? "Tip:   OK" : "Tip:   NO TIP!", no_flt ? COL_GREEN : COL_RED);
        draw_big(76U, docked ? "Stand: OK" : "Dock Iron!",     docked ? COL_GREEN : COL_AMBER);
        if (cold != 0U) {
            tc22_sprintf(buf, "Temp:  %dC OK", (int)(raw_c + 0.5f));
            draw_big(110U, buf, COL_GREEN);
        } else {
            tc22_sprintf(buf, "Cool:  %d->45C", (int)(raw_c + 0.5f));
            draw_big(110U, buf, COL_AMBER);
        }

        if (docked && no_flt && cold) {
            draw_big(152U, "READY - Press OK", COL_GREEN);
        } else {
            draw_big(152U, "Waiting...", COL_MUTED);
        }
        return;
    }

    /* Step 3: Running Characterization */
    if (g_wiz_ui.step == WIZ_UI_RUNNING) {
        if (full != 0U) {
            draw_frame("Tuning Tip...", "Press/Hold or Lift to ABORT");
        }
        const char *phase_str = "Starting...";
        if (st.state == TIP_WIZ_CTRL_PING)   phase_str = "1/4 Thermal Ping";
        if (st.state == TIP_WIZ_CTRL_HEATUP) phase_str = "2/4 Heat-Up";
        if (st.state == TIP_WIZ_CTRL_SOAK)   phase_str = "3/4 310C Soak";
        if (st.state == TIP_WIZ_CTRL_COOL)   phase_str = "4/4 Cool Curve";

        draw_big(42U, phase_str, COL_TEXT);
        LCD_DrawProgressBar(18U, 78U, 284U, 24U, COL_BAR_FG, COL_BAR_BG, (int32_t)st.progress_pct * 10);

        float raw_c = g_raw_temp_f32;
        tc22_sprintf(buf, "%3dC   %3uW",
                     (raw_c < 450.0f) ? (int)(raw_c + 0.5f) : 0,
                     (unsigned)g_power_w_u16);
        draw_big(116U, buf, COL_TEXT);
        draw_big(156U, "HOT! DO NOT LIFT", COL_RED);
        return;
    }

    /* Step 4: Summary */
    if (g_wiz_ui.step == WIZ_UI_SUMMARY) {
        if (full != 0U) {
            draw_frame("Tuning Done!", "OK:Save Profile  Hold:Discard");
            const tip_profile_t *r = &st.result;
            tc22_sprintf(buf, "#%u %s", (unsigned)(g_wiz_ui.slot_idx + 1U),
                         tip_ctrl_name_by_idx(g_wiz_ui.name_idx));
            draw_big(42U, buf, COL_GREEN);

            int ci = (int)r->c_th, cd = (int)((r->c_th - (float)ci) * 100.0f + 0.5f);
            if (cd < 0) cd = 0;
            tc22_sprintf(buf, "C=%d.%02d  R=%d", ci, cd, (int)(r->r_th + 0.5f));
            draw_big(80U, buf, COL_TEXT);

            tc22_sprintf(buf, "P=%uW  Kp=%d", (unsigned)r->p_max_w, (int)(r->kp + 0.5f));
            draw_big(116U, buf, COL_TEXT);

            draw_big(156U, "OK:Save  Hold:No", COL_GREEN);
        }
        return;
    }

    /* Step 5: Aborted */
    if (g_wiz_ui.step == WIZ_UI_ABORTED) {
        if (full != 0U) {
            draw_frame("Wizard Aborted", "Press OK or Hold to exit");
            const char *why = "Cancelled";
            if (st.abort_reason == 1U) why = "Iron Lifted!";
            if (st.abort_reason == 2U) why = "Overheat Cutoff!";
            if (st.abort_reason == 3U) why = "Tip Fault!";
            if (st.abort_reason == 5U) why = "Timeout!";
            draw_big(54U, "ABORTED", COL_RED);
            draw_big(98U, why, COL_TEXT);
            draw_big(146U, "Heater is OFF", COL_MUTED);
        }
    }
}

static void wiz_key(void)
{
    wiz_key_ev_t ev = { 0U, 0U };
    Input_ReadKeyEvent(&ev);
    if (ev.flags == 0U) {
        return;
    }

    uint8_t cw    = (ev.flags & 0x10U) ? 1U : 0U;
    uint8_t ccw   = (ev.flags & 0x20U) ? 1U : 0U;
    uint8_t click = ((ev.flags & 0x01U) != 0U && ev.pressed == 0U) ? 1U : 0U;
    uint8_t hold  = ((ev.flags & 0x01U) != 0U && ev.pressed != 0U) ? 1U : 0U;

    if (g_wiz_ui.step == WIZ_UI_SLOT) {
        uint8_t cnt = slot_choice_count();
        if (cw)  { g_wiz_ui.slot_idx = (uint8_t)((g_wiz_ui.slot_idx + 1U) % cnt); g_wiz_ui.dirty = 1U; }
        if (ccw) { g_wiz_ui.slot_idx = (uint8_t)((g_wiz_ui.slot_idx + cnt - 1U) % cnt); g_wiz_ui.dirty = 1U; }
        if (click) {
            uint8_t n = tip_ctrl_valid_count();
            if (g_wiz_ui.slot_idx < n) {
                g_wiz_ui.name_idx = tip_ctrl_store()->profiles[g_wiz_ui.slot_idx].name_idx;
            } else {
                g_wiz_ui.name_idx = (uint8_t)(n % tip_ctrl_name_count());
            }
            g_wiz_ui.step  = WIZ_UI_NAME;
            g_wiz_ui.dirty = 2U;
        } else if (hold) {
            wiz_exit();
        }
        return;
    }

    if (g_wiz_ui.step == WIZ_UI_NAME) {
        uint8_t n = tip_ctrl_name_count();
        if (cw)  { g_wiz_ui.name_idx = (uint8_t)((g_wiz_ui.name_idx + 1U) % n); g_wiz_ui.dirty = 1U; }
        if (ccw) { g_wiz_ui.name_idx = (uint8_t)((g_wiz_ui.name_idx + n - 1U) % n); g_wiz_ui.dirty = 1U; }
        if (click) {
            g_wiz_ui.step  = WIZ_UI_PRECHECK;
            g_wiz_ui.dirty = 2U;
        } else if (hold) {
            g_wiz_ui.step  = WIZ_UI_SLOT;
            g_wiz_ui.dirty = 2U;
        }
        return;
    }

    if (g_wiz_ui.step == WIZ_UI_PRECHECK) {
        if (click) {
            float raw_c = g_raw_temp_f32;
            if (tip_ctrl_phys_in_stand() != 0U &&
                (g_error_flags & 0x05U) == 0U && g_tip_model_idx != 6U &&
                raw_c > 5.0f && raw_c <= 45.0f) {
                tip_wiz_ctrl_start(g_wiz_ui.slot_idx, g_wiz_ui.name_idx);
                g_wiz_ui.last_ctrl_state = TIP_WIZ_CTRL_PING;
                g_wiz_ui.step  = WIZ_UI_RUNNING;
                g_wiz_ui.dirty = 2U;
                Buzzer_Beep(30U);
            } else {
                Buzzer_Beep(80U);
            }
        } else if (hold) {
            g_wiz_ui.step  = WIZ_UI_NAME;
            g_wiz_ui.dirty = 2U;
        }
        return;
    }

    if (g_wiz_ui.step == WIZ_UI_RUNNING) {
        if (click || hold) {
            tip_wiz_ctrl_abort(4U);
            g_wiz_ui.step  = WIZ_UI_ABORTED;
            g_wiz_ui.dirty = 2U;
        }
        return;
    }

    if (g_wiz_ui.step == WIZ_UI_SUMMARY) {
        if (click) {
            tip_wiz_status_t st;
            tip_wiz_ctrl_get_status(&st);
            tip_ctrl_save_profile(g_wiz_ui.slot_idx, &st.result);
            Buzzer_Beep(40U);
            wiz_exit();
        } else if (hold) {
            wiz_exit();
        }
        return;
    }

    if (g_wiz_ui.step == WIZ_UI_ABORTED) {
        if (click || hold) {
            wiz_exit();
        }
    }
}

void tip_wizard_enter(void (*on_exit)(void))
{
    tip_wiz_ctrl_reset();
    uint8_t n = tip_ctrl_valid_count();
    g_wiz_ui.step            = WIZ_UI_SLOT;
    g_wiz_ui.last_drawn_step = 0xFFU;
    g_wiz_ui.last_ctrl_state = TIP_WIZ_CTRL_IDLE;
    g_wiz_ui.dirty           = 2U;
    /* Default to "New Tip (#n+1)" if space remains, else slot 0 */
    g_wiz_ui.slot_idx        = (n < TIP_MAX_PROFILES) ? n : 0U;
    g_wiz_ui.name_idx        = 0U;
    g_wiz_ui.last_tick       = 0U;
    g_wiz_ui.on_exit         = on_exit;

    g_menu_key_cb  = wiz_key;
    g_menu_draw_cb = wiz_draw;
}
