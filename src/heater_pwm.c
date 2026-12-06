/**
 * @file heater_pwm.c
 * @brief Decompiled TIM0 heater PWM driver, ISRs, and frequency/duty control (v1.28).
 *
 * Addresses:
 *   - 0x0802E3A4: TIM0_UP_IRQHandler
 *   - 0x0802E3DE: TIM0_CC_IRQHandler
 *   - 0x0802E476: TIM0_Init
 *   - 0x0802E63E: TIM1_SetDuty
 *   - 0x0802E660: Heater_SetPWM
 *   - 0x0802E6FC: TIM0_SetFreq
 */

#include "tc22_hw.h"

/* Hardware peripherals (GD32 / STM32F1-style registers) */
#define TIM0_BASE       0x40012C00U
#define TIM1_BASE       0x40000400U
#define GPIOB_BASE      0x40010C00U

/* Heater PWM state globals */
#define g_tim0_arr          (*(volatile uint16_t *)0x20003AD0U)
#define g_tim1_arr          (*(volatile uint16_t *)0x20003AD2U)
#define g_power_limit_pct   (*(volatile uint16_t *)0x20000EA4U) /* 0..100% power cap */
#define g_active_pid_freq   (*(volatile uint16_t *)0x20001A74U) /* 50 or 373 Hz etc. */
#define g_heater_on_flag    (*(volatile uint8_t  *)0x20000573U)

/* External HAL/SPL timer & GPIO helpers */
extern void TIM_SetARR(uint32_t tim_base, uint16_t arr);         /* 0x080318C8 */
extern void TIM_SetCCR3(uint32_t tim_base, uint16_t ccr3);       /* 0x080318CC */
extern void TIM_SetCCR4(uint32_t tim_base, uint16_t ccr4);       /* 0x080318D0 */
extern void TIM_Cmd(uint32_t tim_base, uint8_t enable);          /* 0x08031832 */
extern void NVIC_Init(const void *nvic_struct);                  /* 0x0803210E */
extern int  usb_bench_control_hook(uint16_t *duty_out) __attribute__((weak));
extern int  tip_ctrl_control_hook(uint16_t *duty_out)  __attribute__((weak));
void Heater_SetPWM(uint16_t duty_permille);                      /* 0x0802E660 */

/* Interrupt dispatch is recovered in reconstruction/heater_irq128.c. */

/**
 * @brief Set TIM1 (fan/aux) duty cycle scaled by g_tim1_arr.
 * Address: 0x0802E63E
 */
void TIM1_SetDuty(uint16_t duty_pct)
{
    int32_t prod = (int32_t)((uint32_t)g_tim1_arr * (uint32_t)duty_pct);
    uint16_t ccr = (uint16_t)(prod / 100);
    TIM_SetCCR4(TIM1_BASE, ccr);
}

/**
 * @brief Set heater PWM duty (0..1000 permille), clamped by g_power_limit_pct and freq.
 * Address: 0x0802E660
 */
void Heater_SetPWM(uint16_t duty_permille)
{
    if (usb_bench_control_hook != 0 && usb_bench_control_hook(&duty_permille) != 0) {
        *(volatile uint32_t *)0x20000EB4U = duty_permille;
    } else if (tip_ctrl_control_hook != 0 && tip_ctrl_control_hook(&duty_permille) != 0) {
        *(volatile uint32_t *)0x20000EB4U = duty_permille;
    }
    uint16_t lim = g_power_limit_pct;
    uint32_t arr_minus_1 = (uint32_t)g_tim0_arr - 1U;
    if (duty_permille > 1000U) {
        duty_permille = 0U;
    }

    /* Scale requested duty by configured power limit permille (0..1000) via wrapping 32-bit muls + signed /1000 */
    int32_t prod = (int32_t)((uint32_t)lim * (uint32_t)duty_permille);
    uint16_t scaled = (uint16_t)(prod / 1000);
    uint16_t freq = g_active_pid_freq;
    uint16_t ccr1;

    if (freq == 50U || freq == 373U) {
        if (scaled >= 901U) {
            scaled = 900U;
        }
        ccr1 = (uint16_t)((arr_minus_1 * 900U) / 1000U);
    } else {
        if (scaled < 950U) {
            ccr1 = (uint16_t)((arr_minus_1 * 980U) / 1000U);
        } else {
            ccr1 = (uint16_t)((arr_minus_1 * 990U) / 1000U);
        }
    }

    uint16_t ccr4 = (uint16_t)((arr_minus_1 * (uint32_t)scaled) / 1000U);
#ifdef TC22_DRY_RUN_HEATER_DISABLED
    ccr4 = 0U;
    *(volatile uint32_t *)(GPIOB_BASE + 0x14U) = (1U << 1); /* Dry-run: PB1 BRR reset */
#endif
    TIM_SetCCR3(TIM0_BASE, ccr1);
    TIM_SetCCR4(TIM0_BASE, ccr4);
}

/**
 * @brief Reconfigure TIM0 PWM carrier frequency (100 kHz base clock).
 * Address: 0x0802E6FC
 */
void TIM0_SetFreq(uint16_t freq_hz)
{
    int32_t div = (freq_hz != 0U) ? (100000 / (int32_t)freq_hz) : 0;
    uint16_t arr = (uint16_t)((uint32_t)div - 1U);
    g_tim0_arr = arr;
    TIM_SetARR(TIM0_BASE, arr);

    uint16_t freq = g_active_pid_freq;
    uint32_t sample_pct = (freq == 50U || freq == 373U) ? 900U : 980U;
    uint32_t cur_arr_minus_1 = (uint32_t)g_tim0_arr - 1U;
    uint16_t ccr3 = (uint16_t)((cur_arr_minus_1 * sample_pct) / 1000U);

    TIM_SetCCR3(TIM0_BASE, ccr3);
    TIM_SetCCR4(TIM0_BASE, 0U);
}

/**
 * @brief Emergency heater gate control on PB1.
 * Address: 0x0802E390
 */
void Heater_EmergencyOff(uint8_t val)
{
    extern void GPIO_WriteBit(uint32_t gpio_base, uint16_t pin, uint8_t val);
#ifdef TC22_DRY_RUN_HEATER_DISABLED
    (void)val;
    *(volatile uint32_t *)(GPIOB_BASE + 0x14U) = (1U << 1); /* Dry-run: force PB1 LOW */
#else
    GPIO_WriteBit(GPIOB_BASE, 0x0002U, (val != 0U) ? 1U : 0U);
#endif
}

/* Stock 0x080320E8: read-modify-write DBGMCU_CR at 0xE0042004. */
static void dbgmcu_config(uint32_t mask, uint8_t en)
{
    volatile uint32_t *cr = (volatile uint32_t *)0xE0042004U;
    if (en != 0U) *cr |= mask;
    else *cr &= ~mask;
}

/* Stock 0x08031898 / 0x080318A6: OC3PE/OC4PE preload control in CCMR2. */
static void tim_oc3_preload(uint32_t tim_base, uint8_t en)
{
    volatile uint16_t *ccmr2 = (volatile uint16_t *)(uintptr_t)(tim_base + 0x1CU);
    if (en != 0U) *ccmr2 |= 0x0008U;
    else *ccmr2 &= (uint16_t)~0x0008U;
}
static void tim_oc4_preload(uint32_t tim_base, uint8_t en)
{
    volatile uint16_t *ccmr2 = (volatile uint16_t *)(uintptr_t)(tim_base + 0x1CU);
    if (en != 0U) *ccmr2 |= 0x0800U;
    else *ccmr2 &= (uint16_t)~0x0800U;
}

/**
 * @brief Initialize TIM0 heater PWM, PB1 gate output, and CC1 ADC trigger.
 * Address: 0x0802E476
 */
void TIM0_Init(void)
{
    extern void RCC_APB2PeriphClockCmd(uint32_t periph, uint8_t enable);
    extern void RCC_APB1PeriphClockCmd(uint32_t periph, uint8_t enable);
    extern void GPIO_Init(uint32_t gpio_base, const void *cfg);
    extern void GPIO_WriteBit(uint32_t gpio_base, uint16_t pin, uint8_t val);
    extern void TIM_DeInit(uint32_t tim_base);
    extern void TIM_TimeBaseInit(uint32_t tim_base, const void *cfg);
    extern void TIM_OC1Init(uint32_t tim_base, const void *cfg);
    extern void TIM_OC3Init(uint32_t tim_base, const void *cfg);
    extern void TIM_OC4Init(uint32_t tim_base, const void *cfg);
    extern void TIM_ARRPreloadConfig(uint32_t tim_base, uint8_t enable);
    extern void TIM_SelectOutputTrigger(uint32_t tim_base, uint16_t trgo_source);
    extern void TIM_ITConfig(uint32_t tim_base, uint16_t it, uint8_t enable);
    extern void TIM_CtrlPWMOutputs(uint32_t tim_base, uint8_t enable);
    extern void PB15_AuxOff(void);
    extern void PB15_AuxOn(void);

    struct {
        uint16_t pin;
        uint8_t  speed;
        uint8_t  mode;
    } gpio_cfg = { 0x0002U, 3U, 0x10U }; /* PB1 push-pull 50 MHz */

    struct {
        uint16_t prescaler;
        uint16_t counter_mode;
        uint16_t period;
        uint16_t clock_div;
        uint8_t  rep_counter;
    } tb_cfg;

    struct {
        uint16_t oc_mode;
        uint16_t out_state;
        uint16_t out_nstate;
        uint16_t pulse;
        uint16_t oc_polarity;
        uint16_t oc_npolarity;
        uint16_t oc_idle;
        uint16_t oc_nidle;
    } oc_cfg;

    RCC_APB2PeriphClockCmd(0x0008U, 1U); /* GPIOB */
#ifdef TC22_DRY_RUN_HEATER_DISABLED
    /* Deliberate deviation: the heater-disabled build must not raise the gate. */
    GPIO_WriteBit(GPIOB_BASE, 0x0002U, 0U);
#else
    GPIO_WriteBit(GPIOB_BASE, 0x0002U, 1U); /* PB1 high, as stock 0x0802E494 */
#endif
    GPIO_Init(GPIOB_BASE, &gpio_cfg);

    /* TIM3 (0x40000400): 10 kHz TRGO/CC1 trigger for ADC3 (120 MHz / 121 / 100) */
    dbgmcu_config(0x1000U, 1U);
    g_tim1_arr = 0x0063U;
    RCC_APB1PeriphClockCmd(0x0002U, 1U); /* TIM3 */
    tb_cfg.prescaler    = 0x0078U;
    tb_cfg.counter_mode = 0U;
    tb_cfg.period       = 0x0063U;
    tb_cfg.clock_div    = 0U;
    tb_cfg.rep_counter  = 0U;
    TIM_ARRPreloadConfig(0x40000400U, 1U);
    TIM_TimeBaseInit(0x40000400U, &tb_cfg);
    oc_cfg.oc_mode      = 0x0060U;
    oc_cfg.out_state    = 0x0001U;
    oc_cfg.out_nstate   = 0U;
    oc_cfg.pulse        = 0x0008U;
    oc_cfg.oc_polarity  = 0U;
    oc_cfg.oc_npolarity = 0x0008U;
    oc_cfg.oc_idle      = 0x0100U;
    oc_cfg.oc_nidle     = 0U;
    TIM_OC1Init(0x40000400U, &oc_cfg);
    TIM_SelectOutputTrigger(0x40000400U, 0x0040U);
    TIM_Cmd(0x40000400U, 1U);
    TIM_CtrlPWMOutputs(0x40000400U, 0U);
    dbgmcu_config(0x1000U, 1U);

    g_tim0_arr = 4999U;
    RCC_APB2PeriphClockCmd(0x0800U, 1U); /* TIM1 */
    TIM_Cmd(TIM0_BASE, 0U);
    TIM_DeInit(TIM0_BASE);

    tb_cfg.prescaler    = 1200U;
    tb_cfg.counter_mode = 0U;
    tb_cfg.period       = g_tim0_arr;
    tb_cfg.clock_div    = 0U;
    tb_cfg.rep_counter  = 0U;
    TIM_ARRPreloadConfig(TIM0_BASE, 1U);
    TIM_TimeBaseInit(TIM0_BASE, &tb_cfg);

    oc_cfg.oc_mode      = 0x0060U;
    oc_cfg.out_state    = 0x0000U;
    oc_cfg.out_nstate   = 0U;
    oc_cfg.pulse        = 0U;
    oc_cfg.oc_polarity  = 0U;
    oc_cfg.oc_npolarity = 0x0008U;
    oc_cfg.oc_idle      = 0x0100U;
    oc_cfg.oc_nidle     = 0U;
    TIM_OC3Init(TIM0_BASE, &oc_cfg);
    TIM_OC4Init(TIM0_BASE, &oc_cfg);
    tim_oc3_preload(TIM0_BASE, 0U);
    tim_oc4_preload(TIM0_BASE, 0U);

    TIM_ITConfig(TIM0_BASE, 0x0008U, 1U);
    TIM_ITConfig(TIM0_BASE, 0x0010U, 1U);
    TIM_ITConfig(TIM0_BASE, 0x0001U, 1U);
    {
        struct { uint8_t irq; uint8_t prio; uint8_t sub; uint8_t en; } nvic;
        nvic.prio = 0U;
        nvic.sub  = 0U;
        nvic.en   = 1U;
        nvic.irq  = 25U; /* TIM1_UP */
        NVIC_Init(&nvic);
        nvic.irq  = 27U; /* TIM1_CC */
        NVIC_Init(&nvic);
    }
    TIM_Cmd(TIM0_BASE, 1U);
}
