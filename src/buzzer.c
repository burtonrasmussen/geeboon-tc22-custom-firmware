/**
 * @file buzzer.c
 * @brief Decompiled buzzer PWM tone & duration driver (v1.28).
 *
 * Addresses:
 *   - 0x080309E0: Buzzer_Init
 *   - 0x080309F0: Buzzer_Beep
 *   - 0x08030A30: Buzzer_Tick
 */

#include "tc22_hw.h"

#define TIM_BUZZER_BASE     0x40013400U /* TIM8 */
#define g_buzzer_timer_ms   (*(volatile uint16_t *)0x20003762U)
#define g_buzzer_arr        (*(volatile uint16_t *)0x20003764U)
#define g_buzzer_active_ms  (*(volatile uint16_t *)0x20003766U)

extern void TIM_SetARR(uint32_t tim, uint16_t arr);   /* 0x080318C8 */
extern void TIM_SetCCR4(uint32_t tim, uint16_t ccr4); /* 0x080318D0 */
extern void Buzzer_GpioInit(void);                    /* 0x08030924 */
extern void Buzzer_TimInit(void);                     /* 0x08030950 */

/**
 * @brief Initialize buzzer GPIO and PWM timer.
 * Address: 0x080309E0
 */
void Buzzer_Init(void)
{
    Buzzer_TimInit();
    Buzzer_GpioInit();
}

/**
 * @brief Sound buzzer for `ms` milliseconds at configured volume (`g_settings + 0x0F`).
 * Address: 0x080309F0
 */
void Buzzer_Beep(uint8_t ms)
{
    uint8_t vol = (uint8_t)(((const volatile uint8_t *)&g_settings)[0x0FU] & 0x0FU);
    uint16_t arr_m1 = (uint16_t)(g_buzzer_arr - 1U);
    uint16_t ccr = (uint16_t)(((int32_t)vol * 5 * (int32_t)arr_m1) / 100);

    TIM_SetARR(TIM_BUZZER_BASE, arr_m1);
    TIM_SetCCR4(TIM_BUZZER_BASE, ccr);
    g_buzzer_timer_ms = ms;
}

/**
 * @brief 10ms periodic tick to silence buzzer when duration expires.
 * Address: 0x08030A30
 */
void Buzzer_Tick(uint32_t elapsed_ms)
{
    uint16_t rem = g_buzzer_timer_ms;
    if (rem != 0U) {
        rem = (elapsed_ms < rem) ? (uint16_t)(rem - elapsed_ms) : 0U;
        g_buzzer_timer_ms = rem;
    }
    if (g_buzzer_timer_ms == 0U && g_buzzer_active_ms != 0U) {
        TIM_SetCCR4(TIM_BUZZER_BASE, 0U);
    }
    g_buzzer_active_ms = g_buzzer_timer_ms;
}

/**
 * @brief Configure GPIOB PB11 (50MHz AF_PP) for buzzer PWM output.
 * Address: 0x08036770
 */
void Buzzer_TimerInit(void)
{
    struct {
        uint16_t pin;
        uint8_t  speed;
        uint8_t  mode;
    } cfg = { 0x0800U, 3U, 0x18U };
    extern void RCC_APB2PeriphClockCmd(uint32_t periph, uint8_t en);
    extern void GPIO_Init(uint32_t port, const void *cfg_ptr);

    RCC_APB2PeriphClockCmd(0x08U, 1U);
    GPIO_Init(0x40010C00U, &cfg);
}

/**
 * @brief Initialize buzzer GPIO PC9 (TIM8_CH4) as AF push-pull.
 * Address: 0x08030924
 */
void Buzzer_GpioInit(void)
{
    extern void RCC_APB2PeriphClockCmd(uint32_t periph, uint8_t enable);
    extern void GPIO_Init(uint32_t port, const void *cfg_ptr);
    struct {
        uint16_t pin;
        uint8_t  speed;
        uint8_t  mode;
    } cfg = { 0x0200U, 3U, 0x18U }; /* PC9 AF_PP 50 MHz */

    RCC_APB2PeriphClockCmd(0x0010U, 1U); /* GPIOC */
    GPIO_Init(0x40011000U, &cfg);
}

/**
 * @brief Initialize TIM8 CH4 for buzzer PWM output.
 * Address: 0x08030950
 */
void Buzzer_TimInit(void)
{
    extern void RCC_APB2PeriphClockCmd(uint32_t periph, uint8_t enable);
    extern void TIM_TimeBaseInit(uint32_t tim_base, const void *cfg);
    extern void TIM_ARRPreloadConfig(uint32_t tim_base, uint8_t enable);
    extern void TIM_OC4Init(uint32_t tim_base, const void *cfg);
    extern void TIM_Cmd(uint32_t tim_base, uint8_t enable);
    extern void TIM_CtrlPWMOutputs(uint32_t tim_base, uint8_t enable);

    g_buzzer_arr = 32U;

    struct {
        uint16_t prescaler;
        uint16_t counter_mode;
        uint16_t period;
        uint16_t clock_div;
        uint8_t  rep_counter;
    } tb = { 1200U, 0U, 32U, 0U, 0U };

    struct {
        uint16_t mode;
        uint16_t out_state;
        uint16_t out_n_state;
        uint16_t pulse;
        uint16_t polarity;
        uint16_t n_polarity;
        uint16_t idle_state;
        uint16_t n_idle_state;
    } oc = { 0x0060U, 1U, 4U, 0U, 0U, 8U, 0x0100U, 0U };

    RCC_APB2PeriphClockCmd(0x2000U, 1U); /* TIM8 */
    TIM_TimeBaseInit(TIM_BUZZER_BASE, &tb);
    TIM_ARRPreloadConfig(TIM_BUZZER_BASE, 1U);
    TIM_OC4Init(TIM_BUZZER_BASE, &oc);
    TIM_Cmd(TIM_BUZZER_BASE, 1U);
    TIM_CtrlPWMOutputs(TIM_BUZZER_BASE, 1U);
}
