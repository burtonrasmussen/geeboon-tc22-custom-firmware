/**
 * @file tool_state.c
 * @brief Decompiled Tool Run/Sleep/Standby state machine and PB15 control (v1.28).
 *
 * Addresses:
 *   - 0x0802F1FE: Tool_StateMachine
 *   - 0x0802F518: PB15_AuxInit
 *   - 0x0802F566: PB15_AuxOn
 *   - 0x0802F57E: PB15_AuxOff
 *   - 0x0802F5A0: Tool_DetectInit
 */

#include "tc22_hw.h"
#include <stddef.h>

/* Stock state block at 0x200015C0. */
typedef struct {
    uint8_t  tool_model;       /* +0x00 */
    uint8_t  motion_lock;      /* +0x01 */
    uint8_t  pad_02[4];        /* +0x02..0x05 */
    uint16_t idle_hold_ticks;  /* +0x06 */
    uint8_t  pad_08[6];        /* +0x08..0x0D */
    uint16_t prev_set_temp;    /* +0x0E */
    uint16_t poll_subticks;    /* +0x10 */
    uint16_t guard_subticks;   /* +0x12 */
    volatile tc22_preset_cfg_t *settings; /* +0x14 */
    uint32_t pad_18;           /* +0x18 */
    uint32_t sleep_timer;      /* +0x1C */
    uint32_t standby_timer;    /* +0x20 */
    uint32_t wake_timer;       /* +0x24 */
} tc22_tool_sm_t;

_Static_assert(offsetof(tc22_tool_sm_t, settings) == 0x14U, "tool settings pointer offset");
_Static_assert(offsetof(tc22_tool_sm_t, sleep_timer) == 0x1CU, "tool timer offset");
_Static_assert(sizeof(tc22_tool_sm_t) == 0x28U, "tool state block size");
_Static_assert(offsetof(tc22_preset_cfg_t, wake_power_threshold) == 0x33U, "preset wake threshold offset");

#define g_tool_sm          (*(volatile tc22_tool_sm_t *)0x200015C0U) /* base per literal pool */
#define g_hw_ver_raw       (*(volatile uint16_t *)0x20000562U)

extern void     Tool_SetState(uint8_t state);       /* 0x0802AD58 */
extern uint8_t  Tool_GetState(void);                /* 0x0802AD76 */
extern void     Tool_StandResetWindow(void);        /* 0x0802F992 */
extern uint8_t  Tool_IsInStand(void);               /* 0x0802F9CC */
extern uint8_t  Tool_IsWakeTriggered(void);         /* 0x0802FA1C */
extern void     Buzzer_Beep(uint8_t ms);            /* 0x080309F0 */

extern uint8_t Input_ConsumePressFlag(uint8_t clear_key);
extern void Tip_ThermalGuardCheck(void);
extern void Tip_PowerLimitRamp(void);
extern void GPIO_WriteBit(uint32_t gpio_base, uint16_t pin, uint8_t value);
extern void ADC_ResetTcFilter(void);
extern float Graph_GetTempSample(int16_t age);
extern void Flash_MarkDirty(void);

/**
 * @brief Periodic tool Run -> Sleep -> Standby -> Off state machine.
 * Address: 0x0802F1FE
 */
void Tool_StateMachine(void)
{
    volatile tc22_tool_sm_t *sm = &g_tool_sm;
    uint8_t temp_delta = (sm->tool_model == 2U || sm->tool_model == 4U) ? 30U : 8U;
    uint8_t key = Input_ConsumePressFlag(0U);

    /* Stock truncates the reciprocal multiply to eight bits before clamping.
     * 0xAAAB >> 18 divides by SIX, despite the old handoff's /3 annotation.
     * 0x0802C914 finally truncates the mask to a byte before its halfword store.
     */
    uint8_t count = (uint8_t)(((uint32_t)sm->settings->pid_freq_hz * 0xAAABU) >> 18);
    if (count < 2U) count = 2U;
    if (count > 16U) count = 16U;
    *(volatile uint16_t *)0x20001E1EU = (uint8_t)((1U << count) - 1U);

    sm->guard_subticks = (uint16_t)(sm->guard_subticks + 2U);
    if (sm->guard_subticks >= 500U) {
        sm->guard_subticks = 0U;
        Tip_ThermalGuardCheck();
    }
    GPIO_WriteBit(0x40011000U, 0x100U,
                  (g_error_flags != 0U || Tool_GetState() != 0U) ? 1U : 0U);
    Tip_PowerLimitRamp();

    if (*(volatile uint16_t *)0x20000EA6U != 0U || g_error_flags != 0U) {
        Tool_SetState(0U);
        sm->sleep_timer = 0U;
        sm->standby_timer = 0U;
        sm->motion_lock = 1U;
        return;
    }
    if (Tool_IsWakeTriggered() != 0U && Tool_GetState() != 2U) {
        Tool_SetState(2U);
        return;
    }

    uint8_t st = Tool_GetState();
    uint8_t mode = (uint8_t)(sm->settings->flags >> 4);
    uint8_t power_threshold = sm->settings->wake_power_threshold;
    if (st == 0U) {
        if (sm->prev_set_temp != sm->settings->set_temp && sm->motion_lock == 0U) {
            sm->motion_lock = 2U;
        }
        uint8_t reset_idle = 0U;
        if (mode == 0U) {
            reset_idle = (key != 0U);
        } else if (mode == 2U) {
            reset_idle = (power_threshold < g_eff_power_watts || key == 2U);
        } else if (mode == 1U) {
            if (Tool_IsInStand() == 0U) {
                reset_idle = 1U;
            } else {
                Tool_StandResetWindow();
                if (sm->settings->sleep_time_s == 0U) {
                    Tool_SetState(1U);
                    Buzzer_Beep(50U);
                }
            }
        }
        if (reset_idle != 0U) {
            Tool_SetState(0U);
            sm->sleep_timer = 0U;
            sm->standby_timer = 0U;
        }
        if (sm->motion_lock != 0U) {
            /* Stock treats unordered (NaN) temperature as not yet at setpoint. */
            if (!(*(volatile float *)0x20000EC4U >= (float)sm->settings->set_temp)) {
                sm->idle_hold_ticks = 0U;
            } else {
                Buzzer_Beep(50U);
                if (sm->motion_lock == 2U && sm->prev_set_temp != sm->settings->set_temp) {
                    sm->prev_set_temp = sm->settings->set_temp;
                    Flash_MarkDirty();
                }
                sm->motion_lock = 0U;
            }
        }
    } else {
        if (st == 1U) {
            sm->motion_lock = 1U;
            uint8_t wake = 0U;
            if (mode == 0U) {
                wake = (key != 0U);
            } else if (mode == 2U) {
                wake = (power_threshold < g_eff_power_watts || key == 2U);
                if (wake == 0U) {
                    wake = ((float)temp_delta + Graph_GetTempSample(0) < Graph_GetTempSample(3));
                }
            } else if (mode == 1U) {
                wake = (Tool_IsInStand() == 0U);
            }
            if (wake != 0U) {
                /* The stand-mode branch beeps before resetting the filter. */
                if (mode == 1U) Buzzer_Beep(50U);
                ADC_ResetTcFilter();
                if (mode != 1U) Buzzer_Beep(50U);
                Tool_SetState(0U);
                sm->sleep_timer = 0U;
                sm->standby_timer = 0U;
            }
        } else if (st == 2U && Tool_IsWakeTriggered() == 0U) {
            uint8_t wake = (key == 2U);
            if (mode == 1U && (g_settings.ui_theme_id & 0x20U) != 0U) {
                if (Tool_IsInStand() == 0U || key == 1U) wake = 1U;
            }
            if (wake != 0U) {
                Buzzer_Beep(50U);
                Tool_SetState(0U);
                sm->sleep_timer = 0U;
                sm->standby_timer = 0U;
            }
        } else if (st == 3U) {
            Tool_StandResetWindow();
            if (Tool_IsInStand() != 0U) {
                Tool_SetState(1U);
            } else if (Tool_IsWakeTriggered() != 0U) {
                Tool_SetState(2U);
            }
        }
        if (sm->motion_lock != 0U) sm->idle_hold_ticks = 0U;
    }

    /* Stock tests the old value: the one-second counters advance on call 501. */
    if (sm->poll_subticks < 1000U) {
        sm->poll_subticks = (uint16_t)(sm->poll_subticks + 2U);
        return;
    }
    if (sm->motion_lock == 0U && sm->idle_hold_ticks < 1000U) sm->idle_hold_ticks++;
    sm->poll_subticks = 0U;

    st = Tool_GetState();
    if (st == 0U) {
        uint16_t limit = sm->settings->sleep_time_s;
        if ((sm->settings->flags >> 4) == 1U) {
            if (Tool_IsInStand() == 0U) return;
        } else if (sm->sleep_timer >= limit && limit == 0U) {
            return;
        }
        if (sm->sleep_timer >= limit) {
            Tool_SetState(1U);
            Buzzer_Beep(50U);
        } else {
            sm->sleep_timer++;
        }
    } else if (st == 1U) {
        uint32_t limit = (uint32_t)sm->settings->standby_time_m * 60U;
        if (sm->standby_timer < limit) {
            sm->standby_timer++;
        } else if (limit != 0U) {
            Buzzer_Beep(50U);
            Tool_SetState(2U);
        }
    } else if (st == 2U && sm->wake_timer < 10U) {
        sm->wake_timer++;
    }
}

/**
 * @brief Initialize tip cartridge detection state.
 * Address: 0x0802F5A0
 */
void Tool_DetectInit(void)
{
    extern void GPIO_SetBits(uint32_t gpio_base, uint16_t pin);

    /* Power handle ID divider on PB0 so Tip_SampleIdPin() can identify tips */
    GPIO_SetBits(0x40010C00U, 0x0001U);

    g_tip_model_idx = 5U; /* default un-identified / NO TIP */

    /* Stock 0x0802F5A0..0x0802F5D0 only resets +0x44, +0x46, and +0x40..0x42
     * in g_tip_detect (0x20001A30); static thresholds are scatter-loaded. */
    *(volatile uint16_t *)0x20001A74U = 0xFFFFU;
    *(volatile uint16_t *)0x20001A76U = 0xFFFFU;
    *(volatile uint8_t  *)0x20001A70U = 0U;
    *(volatile uint8_t  *)0x20001A71U = 0U;
    *(volatile uint8_t  *)0x20001A72U = 0U;
}

/**
 * @brief Initialize PB15 auxiliary/power-enable output (hw_ver < 0x136 active-high, else OD active-low).
 * Address: 0x0802F518
 */
void PB15_AuxInit(void)
{
    extern void RCC_APB2PeriphClockCmd(uint32_t periph, uint8_t enable);
    extern void GPIO_Init(uint32_t gpio_base, const void *cfg);
    extern void GPIO_SetBits(uint32_t gpio_base, uint16_t pin);
    extern void GPIO_ResetBits(uint32_t gpio_base, uint16_t pin);

    uint16_t hw_ver = *(volatile uint16_t *)0x20000562U;
    struct {
        uint16_t pin;
        uint8_t  speed;
        uint8_t  mode;
    } cfg = { 0x8000U, 3U, (hw_ver < 0x136U) ? 0x10U : 0x14U };

    RCC_APB2PeriphClockCmd(0x0008U, 1U); /* GPIOB */
    if (hw_ver < 0x136U) {
        GPIO_ResetBits(0x40010C00U, 0x8000U);
    } else {
        GPIO_SetBits(0x40010C00U, 0x8000U);
    }
    GPIO_Init(0x40010C00U, &cfg);
}

/**
 * @brief Enable PB15 auxiliary output.
 * Address: 0x0802F566
 */
void PB15_AuxOn(void)
{
    extern void GPIO_SetBits(uint32_t gpio_base, uint16_t pin);
    extern void GPIO_ResetBits(uint32_t gpio_base, uint16_t pin);
    uint16_t hw_ver = *(volatile uint16_t *)0x20000562U;
    if (hw_ver < 0x136U) {
        GPIO_ResetBits(0x40010C00U, 0x8000U);
    } else {
        GPIO_SetBits(0x40010C00U, 0x8000U);
    }
}

/**
 * @brief Disable PB15 auxiliary output.
 * Address: 0x0802F57E
 */
void PB15_AuxOff(void)
{
    extern void GPIO_SetBits(uint32_t gpio_base, uint16_t pin);
    extern void GPIO_ResetBits(uint32_t gpio_base, uint16_t pin);
    uint16_t hw_ver = *(volatile uint16_t *)0x20000562U;
    if (hw_ver < 0x136U) {
        GPIO_SetBits(0x40010C00U, 0x8000U);
    } else {
        GPIO_ResetBits(0x40010C00U, 0x8000U);
    }
}
