/**
 * @file hal_drivers.c
 * @brief Decompiled array helpers, encoder/reset-pin init, and SPL/HAL wrappers (v1.28).
 *
 * Addresses:
 *   - 0x0802C800: Encoder_Init
 *   - 0x0802C8D8: Input_DispatchEncoder (PC13 long-hold system reset)
 *   - 0x0802F7B4: GPIO_Init
 *   - 0x0802F870: GPIO_ReadInputDataBit
 *   - 0x0802F87E: GPIO_ReadOutputDataBit
 *   - 0x0802F88C: GPIO_SetBits
 *   - 0x0802F890: GPIO_ResetBits
 *   - 0x0802F894: GPIO_WriteBit
 *   - 0x0802F89E: GPIO_PinRemapConfig
 *   - 0x0803057A: RCC_GetClocksFreq
 *   - 0x08030550: RCC_ADCCLKConfig
 *   - 0x080305F8: RCC_AHBPeriphClockCmd
 *   - 0x0803060C: RCC_APB2PeriphClockCmd
 *   - 0x08030620: RCC_APB1PeriphClockCmd
 *   - 0x08030634: RCC_APB2PeriphResetCmd
 *   - 0x08030648: RCC_APB1PeriphResetCmd
 *   - 0x0803065C: RCC_GetFlagStatus
 *   - 0x0803079E: EXTI_ConfigEncoder
 *   - 0x08031658: TIM_TimeBaseInit
 *   - 0x080316E6: TIM_OC1Init
 *   - 0x08031766: TIM_OC3Init
 *   - 0x080317D8: TIM_OC4Init
 *   - 0x08031832: TIM_Cmd
 *   - 0x0803184A: TIM_CtrlPWMOutputs
 *   - 0x08031860: TIM_ITConfig
 *   - 0x08031880: TIM_ARRPreloadConfig
 *   - 0x08031898 / 0x080318A6 / 0x080318B6: TIM_OC3PreloadConfig / TIM_OC4PreloadConfig / TIM_SelectOutputTrigger
 *   - 0x080318C8 / 0x080318CC / 0x080318D0 / 0x080318D6 / 0x080318EA: TIM_SetARR / TIM_SetCCR3 / TIM_SetCCR4 / TIM_GetITStatus / TIM_ClearITPendingBit
 *   - 0x08031A92 / 0x08031AF2: ADC1_TempVref_Init / ADC_TempSensorInit
 *   - 0x08032104: NVIC_PriorityGroupConfig
 *   - 0x0803210E: NVIC_Init
 *   - 0x08032168: NVIC_SetVectorTable
 *   - 0x080326D4: Sort_U16
 *   - 0x08032740: Sum_U16
 *   - 0x08032784: ADC_Init
 *   - 0x080327C4: ADC_Cmd
 *   - 0x080327D6: ADC_DMACmd
 *   - 0x080327E8: ADC_ExternalTrigConvCmd
 *   - 0x080327FA: ADC_ResetCalibration
 *   - 0x08032804: ADC_GetResetCalibrationStatus
 *   - 0x0803280E: ADC_StartCalibration
 *   - 0x08032818: ADC_GetCalibrationStatus
 *   - 0x08032822: ADC_TempSensorVrefintCmd
 *   - 0x08032834: ADC_RegularChannelConfig
 *   - 0x080328B8 / 0x080328CA / 0x080328D6 / 0x080328DC / 0x080328E8: ADC_SoftwareStartConvCmd / ADC_ExternalTrig / ADC_Injected
 *   - 0x08032910 / 0x08032916 / 0x08032932: ADC_ClearFlag / ADC_GetITStatus / ADC_ClearITPendingBit
 *   - 0x0803293C: DMA_DeInit
 */

#include "tc22_hw.h"

#define GPIOC_BASE          0x40011000U
#define SCB_AIRCR           (*(volatile uint32_t *)0xE000ED0CU)
#define g_pc13_hold_cnt     (*(volatile uint8_t  *)0x20003B04U)

/* SPL/HAL init structs matching firmware stack layouts */
typedef struct {
    uint16_t pin;
    uint8_t  speed;
    uint8_t  mode;
} TC22_GPIO_InitTypeDef;

typedef struct {
    uint16_t prescaler;
    uint16_t counter_mode;
    uint16_t period;
    uint16_t clock_division;
    uint8_t  repetition_counter;
} TC22_TIM_TimeBaseInitTypeDef;

typedef struct {
    uint16_t oc_mode;
    uint16_t output_state;
    uint16_t output_n_state;
    uint16_t pulse;
    uint16_t oc_polarity;
    uint16_t oc_n_polarity;
    uint16_t oc_idle_state;
    uint16_t oc_n_idle_state;
} TC22_TIM_OCInitTypeDef;

typedef struct {
    uint8_t irq_channel;
    uint8_t preemption_priority;
    uint8_t sub_priority;
    uint8_t cmd;
} TC22_NVIC_InitTypeDef;

typedef struct {
    uint32_t mode;
    uint8_t  scan_conv_mode;
    uint8_t  continuous_conv_mode;
    uint16_t pad;
    uint32_t external_trig_conv;
    uint32_t data_align;
    uint8_t  nbr_of_channel;
} TC22_ADC_InitTypeDef;

void    GPIO_Init(uint32_t gpio_base, const TC22_GPIO_InitTypeDef *cfg);
uint8_t GPIO_ReadInputDataBit(uint32_t gpio_base, uint16_t pin);
void    RCC_APB2PeriphClockCmd(uint32_t periph, uint8_t en);
void    RCC_APB1PeriphClockCmd(uint32_t periph, uint8_t en);
void    TIM_TimeBaseInit(uint32_t tim_base, const TC22_TIM_TimeBaseInitTypeDef *cfg);
void    TIM_ITConfig(uint32_t tim_base, uint16_t it, uint8_t en);
void    TIM_Cmd(uint32_t tim_base, uint8_t en);
void    NVIC_Init(const TC22_NVIC_InitTypeDef *cfg);
void    EXTI_ConfigEncoder(void);

/**
 * @brief In-place ascending bubble sort for uint16_t arrays.
 * Address: 0x080326D4
 */
void Sort_U16(volatile uint16_t *arr, uint16_t len)
{
    if (len <= 1U) {
        return;
    }
    for (uint16_t i = 0U; i < (uint16_t)(len - 1U); i++) {
        for (uint16_t j = 0U; j < (uint16_t)(len - 1U - i); j++) {
            if (arr[j + 1U] < arr[j]) {
                uint16_t tmp = arr[j];
                arr[j] = arr[j + 1U];
                arr[j + 1U] = tmp;
            }
        }
    }
}

/**
 * @brief Sum all elements of a uint16_t array.
 * Address: 0x08032740
 */
uint32_t Sum_U16(const volatile uint16_t *arr, uint16_t len)
{
    uint32_t sum = 0U;
    for (uint16_t i = 0U; i < len; i++) {
        sum += arr[i];
    }
    return sum;
}

/**
 * @brief Initialize PC10/PC11 pull-up inputs and TIM6 1ms polling IRQ (IRQ 54).
 * Address: 0x0803079E
 */
void TIM6_EncoderInit(void)
{
    RCC_APB2PeriphClockCmd(0x10U, 1U); /* GPIOC */

    TC22_GPIO_InitTypeDef gcfg = { 0x0400U, 3U, 0x48U }; /* PC10 IPU */
    GPIO_Init(0x40011000U, &gcfg);
    gcfg.pin = 0x0800U;                                  /* PC11 IPU */
    GPIO_Init(0x40011000U, &gcfg);

    RCC_APB1PeriphClockCmd(0x10U, 1U); /* TIM6 */
    TC22_TIM_TimeBaseInitTypeDef tb = { 108U, 0U, 199U, 0U, 0U };
    TIM_TimeBaseInit(0x40001000U, &tb);
    TIM_ITConfig(0x40001000U, 1U, 1U);

    TC22_NVIC_InitTypeDef nvic = { 0x36U, 1U, 0U, 1U }; /* IRQ 54 */
    NVIC_Init(&nvic);
    TIM_Cmd(0x40001000U, 1U);
}

/**
 * @brief Initialize key/encoder GPIOs (PA15, PB13, PB14, PC8, PC13) and EXTI.
 * Address: 0x0802C800
 */
void Encoder_Init(void)
{
    TC22_GPIO_InitTypeDef gcfg;
    RCC_APB2PeriphClockCmd(0x04U, 1U); /* GPIOA */
    gcfg.pin   = 0x8000U;              /* PA15: Input pull-up */
    gcfg.speed = 2U;
    gcfg.mode  = 0x48U;
    GPIO_Init(0x40010800U, &gcfg);

    RCC_APB2PeriphClockCmd(0x08U, 1U); /* GPIOB (x3 as stock 0x0802C82A..0x0802C83E) */
    RCC_APB2PeriphClockCmd(0x08U, 1U);
    RCC_APB2PeriphClockCmd(0x08U, 1U);
    gcfg.pin   = 0x4000U;              /* PB14: Input pull-up */
    gcfg.speed = 2U;
    gcfg.mode  = 0x48U;
    GPIO_Init(0x40010C00U, &gcfg);
    gcfg.pin   = 0x2000U;              /* PB13: Input pull-up */
    gcfg.speed = 2U;
    gcfg.mode  = 0x48U;
    GPIO_Init(0x40010C00U, &gcfg);
    gcfg.pin   = 0x4000U;              /* PB14 repeated as stock 0x0802C87A..0x0802C88E */
    gcfg.speed = 2U;
    gcfg.mode  = 0x48U;
    GPIO_Init(0x40010C00U, &gcfg);

    gcfg.pin   = 0x2000U;              /* PC13: Input pull-down (before GPIOC clock enable) */
    gcfg.speed = 3U;
    gcfg.mode  = 0x28U;
    GPIO_Init(0x40011000U, &gcfg);

    RCC_APB2PeriphClockCmd(0x10U, 1U); /* GPIOC */
    gcfg.pin   = 0x0100U;              /* PC8: Output open-drain 50MHz */
    gcfg.speed = 3U;
    gcfg.mode  = 0x14U;
    GPIO_Init(0x40011000U, &gcfg);

    TIM6_EncoderInit();
}

/**
 * @brief Check PC13 (boot/reset pin); trigger NVIC system reset if held >= 101 ticks.
 * Address: 0x0802C8D8
 */
void Input_DispatchEncoder(void)
{
#ifdef TC22_USB_DEBUG
    /* v1.32 USB test: PC13 is driven by USB VBUS. Treating that as a
     * boot/reset request forces the bootloader whenever USB is plugged in.
     * The stock PC13 auto-reset is intentionally bypassed for this build;
     * bootloader recovery remains power-off + USB and the sys+update; path. */
    g_pc13_hold_cnt = 0U;
    return;
#else
    if (GPIO_ReadInputDataBit(GPIOC_BASE, 0x2000U) != 0U) {
        g_pc13_hold_cnt++;
        if (g_pc13_hold_cnt >= 101U) {
            __asm volatile ("dsb sy");
            SCB_AIRCR = (SCB_AIRCR & 0x00000700U) | 0x05FA0004U;
            __asm volatile ("dsb sy");
            for (;;) {
            }
        }
    } else {
        g_pc13_hold_cnt = 0U;
    }
#endif
}

/* =========================================================================
 * GPIO (0x0802F7B4 - 0x0802F8DE)
 * ========================================================================= */

void GPIO_Init(uint32_t gpio_base, const TC22_GPIO_InitTypeDef *cfg)
{
    volatile uint32_t *crl  = (volatile uint32_t *)(uintptr_t)(gpio_base + 0x00U);
    volatile uint32_t *crh  = (volatile uint32_t *)(uintptr_t)(gpio_base + 0x04U);
    volatile uint32_t *brr  = (volatile uint32_t *)(uintptr_t)(gpio_base + 0x14U);
    volatile uint32_t *bsrr = (volatile uint32_t *)(uintptr_t)(gpio_base + 0x10U);
    uint32_t mode_bits = (uint32_t)(cfg->mode & 0x0FU);
    if ((cfg->mode & 0x10U) != 0U) {
        mode_bits |= (uint32_t)cfg->speed;
    }
    uint16_t pin = cfg->pin;
    if ((pin & 0x00FFU) != 0U) {
        uint32_t reg = *crl;
        for (uint32_t i = 0U; i < 8U; i++) {
            uint32_t mask = 1U << i;
            if ((pin & mask) != 0U) {
                uint32_t shift = i * 4U;
                reg = (reg & ~(0x0FU << shift)) | (mode_bits << shift);
                if (cfg->mode == 0x28U) {
                    *brr = mask;
                } else if (cfg->mode == 0x48U) {
                    *bsrr = mask;
                }
            }
        }
        *crl = reg;
    }
    if (pin >= 0x0100U) {
        uint32_t reg = *crh;
        for (uint32_t i = 0U; i < 8U; i++) {
            uint32_t mask = 1U << (i + 8U);
            if ((pin & mask) != 0U) {
                uint32_t shift = i * 4U;
                reg = (reg & ~(0x0FU << shift)) | (mode_bits << shift);
                if (cfg->mode == 0x28U) {
                    *brr = mask;
                } else if (cfg->mode == 0x48U) {
                    *bsrr = mask;
                }
            }
        }
        *crh = reg;
    }
}

uint8_t GPIO_ReadInputDataBit(uint32_t gpio_base, uint16_t pin)
{
    uint32_t idr = *(volatile uint32_t *)(uintptr_t)(gpio_base + 0x08U);
    return ((idr & pin) != 0U) ? 1U : 0U;
}

uint8_t GPIO_ReadOutputDataBit(uint32_t gpio_base, uint16_t pin)
{
    uint32_t odr = *(volatile uint32_t *)(uintptr_t)(gpio_base + 0x0CU);
    return ((odr & pin) != 0U) ? 1U : 0U;
}

void GPIO_SetBits(uint32_t gpio_base, uint16_t pin)
{
    *(volatile uint32_t *)(uintptr_t)(gpio_base + 0x10U) = pin;
}

void GPIO_ResetBits(uint32_t gpio_base, uint16_t pin)
{
    *(volatile uint32_t *)(uintptr_t)(gpio_base + 0x14U) = pin;
}

void GPIO_WriteBit(uint32_t gpio_base, uint16_t pin, uint8_t val)
{
    if (val != 0U) {
        *(volatile uint32_t *)(uintptr_t)(gpio_base + 0x10U) = pin;
    } else {
        *(volatile uint32_t *)(uintptr_t)(gpio_base + 0x14U) = pin;
    }
}

void GPIO_PinRemapConfig(uint32_t remap, uint8_t en)
{
    volatile uint32_t *mapr  = (volatile uint32_t *)0x40010004U;
    volatile uint32_t *mapr2 = (volatile uint32_t *)0x4001001CU;
    uint32_t tmp = ((int32_t)remap < 0) ? *mapr2 : *mapr;
    uint32_t tmpmask = (remap & 0x000F0000U) >> 16;
    if ((remap & 0x00300000U) == 0x00300000U) {
        tmp &= ~0x0F000000U;
        *mapr &= ~0x0F000000U;
    } else {
        if ((remap & 0x00100000U) != 0U) {
            tmp &= ~(3U << tmpmask);
        } else {
            tmp &= ~((remap & 0x0000FFFFU) << (((remap >> 21) & 1U) * 16U));
        }
        tmp |= 0x0F000000U;
    }
    if (en != 0U) {
        tmp |= (remap & 0x0000FFFFU) << (((remap >> 21) & 1U) * 16U);
    }
    if ((int32_t)remap < 0) {
        *mapr2 = tmp;
    } else {
        *mapr = tmp;
    }
}

/* =========================================================================
 * RCC (0x0803055E - 0x0803067E)
 * ========================================================================= */

void RCC_LSEConfig(uint8_t state)
{
    volatile uint8_t *bdcr = (volatile uint8_t *)0x40021020U;
    *bdcr = 0U;
    *bdcr = 0U;
    if (state == 1U) {
        *bdcr = 1U;
    } else if (state == 4U) {
        *bdcr = 5U;
    }
}

void RCC_AHBPeriphClockCmd(uint32_t periph, uint8_t en)
{
    volatile uint32_t *ahbenr = (volatile uint32_t *)0x40021014U;
    if (en != 0U) { *ahbenr |= periph; } else { *ahbenr &= ~periph; }
}

void RCC_APB2PeriphClockCmd(uint32_t periph, uint8_t en)
{
    volatile uint32_t *apb2enr = (volatile uint32_t *)0x40021018U;
    if (en != 0U) { *apb2enr |= periph; } else { *apb2enr &= ~periph; }
}

void RCC_APB1PeriphClockCmd(uint32_t periph, uint8_t en)
{
    volatile uint32_t *apb1enr = (volatile uint32_t *)0x4002101CU;
    if (en != 0U) { *apb1enr |= periph; } else { *apb1enr &= ~periph; }
}

void RCC_APB2PeriphResetCmd(uint32_t periph, uint8_t en)
{
    volatile uint32_t *apb2rstr = (volatile uint32_t *)0x4002100CU;
    if (en != 0U) { *apb2rstr |= periph; } else { *apb2rstr &= ~periph; }
}

void RCC_APB1PeriphResetCmd(uint32_t periph, uint8_t en)
{
    volatile uint32_t *apb1rstr = (volatile uint32_t *)0x40021010U;
    if (en != 0U) { *apb1rstr |= periph; } else { *apb1rstr &= ~periph; }
}

uint8_t RCC_GetFlagStatus(uint8_t flag)
{
    volatile uint32_t *rcc = (volatile uint32_t *)0x40021000U;
    uint32_t reg_idx = (uint32_t)flag >> 5;
    uint32_t reg = (reg_idx == 1U) ? rcc[0] : ((reg_idx == 2U) ? rcc[8] : rcc[9]);
    return (uint8_t)((reg >> (flag & 0x1FU)) & 1U);
}

/* =========================================================================
 * Encoder Timer + EXTI Config (0x0803079E)
 * ========================================================================= */

void EXTI_ConfigEncoder(void)
{
    TC22_GPIO_InitTypeDef gpio;
    TC22_TIM_TimeBaseInitTypeDef tim;
    TC22_NVIC_InitTypeDef nvic;

    RCC_APB2PeriphClockCmd(0x10U, 1U);
    gpio.mode = 0x48U; /* IPU */
    gpio.speed = 3U;
    gpio.pin = 0x0400U; /* PC10 */
    GPIO_Init(GPIOC_BASE, &gpio);
    gpio.pin = 0x0800U; /* PC11 */
    GPIO_Init(GPIOC_BASE, &gpio);

    RCC_APB1PeriphClockCmd(0x10U, 1U); /* TIM6 / encoder poll timer */
    tim.prescaler = 0x6CU;
    tim.counter_mode = 0U;
    tim.period = 0xC7U;
    tim.clock_division = 0U;
    tim.repetition_counter = 0U;
    TIM_TimeBaseInit(0x40001000U, &tim);
    TIM_ITConfig(0x40001000U, 1U, 1U);

    nvic.irq_channel = 0x36U;
    nvic.preemption_priority = 0U;
    nvic.sub_priority = 0U;
    nvic.cmd = 1U;
    NVIC_Init(&nvic);
    TIM_Cmd(0x40001000U, 1U);
}

/* =========================================================================
 * TIM (0x08031658 - 0x0803186E)
 * ========================================================================= */

void TIM_TimeBaseInit(uint32_t tim_base, const TC22_TIM_TimeBaseInitTypeDef *cfg)
{
    volatile uint16_t *tim = (volatile uint16_t *)(uintptr_t)tim_base;
    uint16_t cr1 = tim[0];
    /* Stock 0x08031658 applies counter_mode to TIM1/TIM8/TIM2/TIM3/TIM4/TIM5,
     * clock_division to everything except TIM6/TIM7, and repetition_counter
     * to TIM1/TIM8/TIM15/TIM16/TIM17. */
    if (tim_base == 0x40012C00U || tim_base == 0x40013400U ||
        tim_base == 0x40000000U || tim_base == 0x40000400U ||
        tim_base == 0x40000800U || tim_base == 0x40000C00U) {
        cr1 = (uint16_t)((cr1 & 0xFF8FU) | cfg->counter_mode);
    }
    if (tim_base != 0x40001000U && tim_base != 0x40001400U) {
        cr1 = (uint16_t)((cr1 & 0xFCFFU) | cfg->clock_division);
    }
    tim[0] = cr1;
    tim[0x2CU / 2U] = cfg->period;
    tim[0x28U / 2U] = cfg->prescaler;
    if (tim_base == 0x40012C00U || tim_base == 0x40013400U ||
        tim_base == 0x40014000U || tim_base == 0x40014400U ||
        tim_base == 0x40014800U) {
        tim[0x30U / 2U] = cfg->repetition_counter;
    }
    tim[0x14U / 2U] = 1U; /* EGR = UG */
}

void TIM_OC1Init(uint32_t tim_base, const TC22_TIM_OCInitTypeDef *cfg)
{
    volatile uint16_t *tim = (volatile uint16_t *)(uintptr_t)tim_base;
    tim[0x20U / 2U] &= 0xFFFEU;
    uint16_t ccer  = (uint16_t)((tim[0x20U / 2U] & 0xFFFDU) | cfg->oc_polarity | cfg->output_state);
    uint16_t cr2   = tim[0x04U / 2U];
    uint16_t ccmr1 = (uint16_t)((tim[0x18U / 2U] & 0xFF8CU) | cfg->oc_mode);
    if (tim_base == 0x40012C00U || tim_base == 0x40013400U) {
        ccer = (uint16_t)((ccer & 0xFFF7U) | cfg->oc_n_polarity);
        ccer = (uint16_t)((ccer & 0xFFFBU) | cfg->output_n_state);
        cr2  = (uint16_t)((cr2  & 0xFCFFU) | cfg->oc_idle_state | cfg->oc_n_idle_state);
    }
    tim[0x04U / 2U] = cr2;
    tim[0x18U / 2U] = ccmr1;
    tim[0x34U / 2U] = cfg->pulse;
    tim[0x20U / 2U] = ccer;
}

void TIM_OC2Init(uint32_t tim_base, const TC22_TIM_OCInitTypeDef *cfg)
{
    volatile uint16_t *tim = (volatile uint16_t *)(uintptr_t)tim_base;
    tim[0x20U / 2U] &= 0xFFEFU;
    uint16_t ccer  = (uint16_t)((tim[0x20U / 2U] & 0xFFDFU) | (uint16_t)((cfg->oc_polarity | cfg->output_state) << 4));
    uint16_t cr2   = tim[0x04U / 2U];
    uint16_t ccmr1 = (uint16_t)((tim[0x18U / 2U] & 0x8CFFU) | (uint16_t)(cfg->oc_mode << 8));
    if (tim_base == 0x40012C00U || tim_base == 0x40013400U) {
        ccer = (uint16_t)((ccer & 0xF7FFU) | (uint16_t)(cfg->oc_n_polarity << 4));
        ccer = (uint16_t)((ccer & 0xFBFFU) | (uint16_t)(cfg->output_n_state << 4));
        cr2  = (uint16_t)((cr2  & 0xCFFBU) | (uint16_t)((cfg->oc_idle_state | cfg->oc_n_idle_state) << 2));
    }
    tim[0x04U / 2U] = cr2;
    tim[0x18U / 2U] = ccmr1;
    tim[0x38U / 2U] = cfg->pulse;
    tim[0x20U / 2U] = ccer;
}

void TIM_OC3Init(uint32_t tim_base, const TC22_TIM_OCInitTypeDef *cfg)
{
    volatile uint16_t *tim = (volatile uint16_t *)(uintptr_t)tim_base;
    tim[0x20U / 2U] &= 0xFEFFU;
    uint16_t ccer  = (uint16_t)((tim[0x20U / 2U] & 0xFDFFU) | (uint16_t)((cfg->oc_polarity | cfg->output_state) << 8));
    uint16_t cr2   = tim[0x04U / 2U];
    uint16_t ccmr2 = (uint16_t)((tim[0x1CU / 2U] & 0xFF8CU) | cfg->oc_mode);
    if (tim_base == 0x40012C00U || tim_base == 0x40013400U) {
        ccer = (uint16_t)((ccer & 0xF7FFU) | (uint16_t)(cfg->oc_n_polarity << 8));
        ccer = (uint16_t)((ccer & 0xFBFFU) | (uint16_t)(cfg->output_n_state << 8));
        cr2  = (uint16_t)((cr2  & 0xCFFFU) | (uint16_t)((cfg->oc_idle_state | cfg->oc_n_idle_state) << 4));
    }
    tim[0x04U / 2U] = cr2;
    tim[0x1CU / 2U] = ccmr2;
    tim[0x3CU / 2U] = cfg->pulse;
    tim[0x20U / 2U] = ccer;
}

void TIM_OC4Init(uint32_t tim_base, const TC22_TIM_OCInitTypeDef *cfg)
{
    volatile uint16_t *tim = (volatile uint16_t *)(uintptr_t)tim_base;
    tim[0x20U / 2U] &= 0xEFFFU;
    uint16_t ccer  = (uint16_t)((tim[0x20U / 2U] & 0xDFFFU) | (uint16_t)((cfg->oc_polarity | cfg->output_state) << 12));
    uint16_t cr2   = tim[0x04U / 2U];
    uint16_t ccmr2 = (uint16_t)((tim[0x1CU / 2U] & 0x8CFFU) | (uint16_t)(cfg->oc_mode << 8));
    if (tim_base == 0x40012C00U || tim_base == 0x40013400U) {
        cr2 = (uint16_t)((cr2 & 0xBFFBU) | (uint16_t)(cfg->oc_idle_state << 6));
    }
    tim[0x04U / 2U] = cr2;
    tim[0x1CU / 2U] = ccmr2;
    tim[0x40U / 2U] = cfg->pulse;
    tim[0x20U / 2U] = ccer;
}

void TIM_SelectOutputTrigger(uint32_t tim_base, uint16_t trgo_source)
{
    volatile uint16_t *cr2 = (volatile uint16_t *)(uintptr_t)(tim_base + 0x04U);
    /* Stock 0x080318B6 stores the cleared field first, then reloads and ORs
     * the trigger source, producing two visible MMIO writes. */
    uint16_t cleared = (uint16_t)(*cr2 & 0xFF8FU);
    *cr2 = cleared;
    *cr2 = (uint16_t)(*cr2 | trgo_source);
}

void TIM_Cmd(uint32_t tim_base, uint8_t en)
{
    volatile uint16_t *cr1 = (volatile uint16_t *)(uintptr_t)tim_base;
    if (en != 0U) { *cr1 |= 1U; } else { *cr1 &= 0xFFFEU; }
}

void TIM_CtrlPWMOutputs(uint32_t tim_base, uint8_t en)
{
    volatile uint16_t *bdtr = (volatile uint16_t *)(uintptr_t)(tim_base + 0x44U);
    if (en != 0U) { *bdtr |= 0x8000U; } else { *bdtr &= 0x7FFFU; }
}

void TIM_ITConfig(uint32_t tim_base, uint16_t it, uint8_t en)
{
    volatile uint16_t *dier = (volatile uint16_t *)(uintptr_t)(tim_base + 0x0CU);
    if (en != 0U) { *dier |= it; } else { *dier &= (uint16_t)~it; }
}

/* =========================================================================
 * NVIC (0x08032104 - 0x08032172)
 * ========================================================================= */

void NVIC_PriorityGroupConfig(uint32_t group)
{
    SCB_AIRCR = 0x05FA0000U | group;
}

void NVIC_Init(const TC22_NVIC_InitTypeDef *cfg)
{
    volatile uint32_t *iser = (volatile uint32_t *)0xE000E100U;
    volatile uint32_t *icer = (volatile uint32_t *)0xE000E180U;
    volatile uint8_t  *ip   = (volatile uint8_t  *)0xE000E400U;
    uint8_t irq = cfg->irq_channel;
    if (cfg->cmd != 0U) {
        uint32_t prigroup = (0x700U - (SCB_AIRCR & 0x700U)) >> 8;
        uint32_t pre_bits = 4U - prigroup;
        uint32_t sub_mask = 0x0FU >> prigroup;
        uint8_t prio = (uint8_t)(((cfg->preemption_priority << pre_bits) | (cfg->sub_priority & sub_mask)) << 4);
        ip[irq] = prio;
        iser[irq >> 5] = 1U << (irq & 0x1FU);
    } else {
        icer[irq >> 5] = 1U << (irq & 0x1FU);
    }
}

void NVIC_SetVectorTable(uint32_t vect_tab, uint32_t offset)
{
    *(volatile uint32_t *)0xE000ED08U = vect_tab | (offset & 0x1FFFFF80U);
}

/* =========================================================================
 * ADC & DMA (0x08032784 - 0x08032A96)
 * ========================================================================= */

void ADC_Init(uint32_t adc_base, const TC22_ADC_InitTypeDef *cfg)
{
    volatile uint32_t *adc = (volatile uint32_t *)(uintptr_t)adc_base;
    adc[1] = (adc[1] & 0xFFF0FEFFU) | cfg->mode | ((uint32_t)cfg->scan_conv_mode << 8);
    adc[2] = (adc[2] & 0xFFF1F7FDU) | cfg->data_align | cfg->external_trig_conv | ((uint32_t)cfg->continuous_conv_mode << 1);
    adc[0x2CU / 4U] = (adc[0x2CU / 4U] & 0xFF0FFFFFU) | ((uint32_t)(uint8_t)(cfg->nbr_of_channel - 1U) << 20);
}

void ADC_Cmd(uint32_t adc_base, uint8_t en)
{
    volatile uint32_t *cr2 = (volatile uint32_t *)(uintptr_t)(adc_base + 0x08U);
    if (en != 0U) { *cr2 |= 1U; } else { *cr2 &= ~1U; }
}

void ADC_DMACmd(uint32_t adc_base, uint8_t en)
{
    volatile uint32_t *cr2 = (volatile uint32_t *)(uintptr_t)(adc_base + 0x08U);
    if (en != 0U) { *cr2 |= 0x100U; } else { *cr2 &= ~0x100U; }
}

void ADC_ExternalTrigConvCmd(uint32_t adc_base, uint8_t en)
{
    volatile uint32_t *cr2 = (volatile uint32_t *)(uintptr_t)(adc_base + 0x08U);
    if (en != 0U) { *cr2 |= 0x100000U; } else { *cr2 &= ~0x100000U; }
}

void ADC_ResetCalibration(uint32_t adc_base)
{
    *(volatile uint32_t *)(uintptr_t)(adc_base + 0x08U) |= 0x08U;
}

uint8_t ADC_GetResetCalibrationStatus(uint32_t adc_base)
{
    return (uint8_t)((*(volatile uint32_t *)(uintptr_t)(adc_base + 0x08U) >> 3) & 1U);
}

void ADC_StartCalibration(uint32_t adc_base)
{
    *(volatile uint32_t *)(uintptr_t)(adc_base + 0x08U) |= 0x04U;
}

uint8_t ADC_GetCalibrationStatus(uint32_t adc_base)
{
    return (uint8_t)((*(volatile uint32_t *)(uintptr_t)(adc_base + 0x08U) >> 2) & 1U);
}

void ADC_TempSensorVrefintCmd(uint8_t en)
{
    volatile uint32_t *cr2 = (volatile uint32_t *)0x40012408U;
    if (en != 0U) { *cr2 |= 0x00800000U; } else { *cr2 &= ~0x00800000U; }
}

void ADC_RegularChannelConfig(uint32_t adc_base, uint8_t ch, uint8_t rank, uint8_t sample_time)
{
    volatile uint32_t *adc = (volatile uint32_t *)(uintptr_t)adc_base;
    if (ch >= 10U) {
        uint32_t sh = (uint32_t)(ch - 10U) * 3U;
        adc[3] = (adc[3] & ~(7U << sh)) | ((uint32_t)sample_time << sh);
    } else {
        uint32_t sh = (uint32_t)ch * 3U;
        adc[4] = (adc[4] & ~(7U << sh)) | ((uint32_t)sample_time << sh);
    }
    if (rank < 7U) {
        uint32_t sh = (uint32_t)(rank - 1U) * 5U;
        adc[0x34U / 4U] = (adc[0x34U / 4U] & ~(0x1FU << sh)) | ((uint32_t)ch << sh);
    } else if (rank < 13U) {
        uint32_t sh = (uint32_t)(rank - 7U) * 5U;
        adc[0x30U / 4U] = (adc[0x30U / 4U] & ~(0x1FU << sh)) | ((uint32_t)ch << sh);
    } else {
        uint32_t sh = (uint32_t)(rank - 13U) * 5U;
        adc[0x2CU / 4U] = (adc[0x2CU / 4U] & ~(0x1FU << sh)) | ((uint32_t)ch << sh);
    }
}

void DMA_DeInit(uint32_t dma_ch_base)
{
    volatile uint32_t *ch = (volatile uint32_t *)(uintptr_t)dma_ch_base;
    ch[0] &= 0xFFFEU;
    ch[0] = 0U;
    ch[1] = 0U;
    ch[2] = 0U;
    ch[3] = 0U;

    /* Stock 0x08032950..0x08032A2A clears the matching four IFCR bits
     * (read-modify-write) for DMA1 ch1..7 and DMA2 ch1..5. */
    if (dma_ch_base >= 0x40020008U && dma_ch_base <= 0x40020080U) {
        uint32_t index = (dma_ch_base - 0x40020008U) / 0x14U;
        volatile uint32_t *ifcr = (volatile uint32_t *)0x40020004U;
        *ifcr |= 0x0FU << (index * 4U);
    } else if (dma_ch_base >= 0x40020408U && dma_ch_base <= 0x40020458U) {
        uint32_t index = (dma_ch_base - 0x40020408U) / 0x14U;
        volatile uint32_t *ifcr = (volatile uint32_t *)0x40020404U;
        *ifcr |= 0x0FU << (index * 4U);
    }
}

typedef struct {
    uint32_t periph_addr;
    uint32_t mem_addr;
    uint32_t dir;
    uint32_t buffer_size;
    uint32_t periph_inc;
    uint32_t mem_inc;
    uint32_t periph_data_size;
    uint32_t mem_data_size;
    uint32_t mode;
    uint32_t priority;
    uint32_t m2m;
} TC22_DMA_InitTypeDef;

void DMA_Init(uint32_t dma_ch_base, const TC22_DMA_InitTypeDef *cfg)
{
    volatile uint32_t *ch = (volatile uint32_t *)(uintptr_t)dma_ch_base;
    uint32_t ccr = ch[0] & 0xFFFF800FU;
    ccr |= cfg->dir | cfg->mode | cfg->periph_inc | cfg->mem_inc |
           cfg->periph_data_size | cfg->mem_data_size | cfg->priority | cfg->m2m;
    ch[0] = ccr;
    ch[1] = cfg->buffer_size;
    ch[2] = cfg->periph_addr;
    ch[3] = cfg->mem_addr;
}

void DMA_Cmd(uint32_t dma_ch_base, uint8_t en)
{
    volatile uint32_t *ccr = (volatile uint32_t *)(uintptr_t)dma_ch_base;
    if (en != 0U) { *ccr |= 1U; } else { *ccr &= ~1U; }
}

void DMA_SetCurrDataCounter(uint32_t dma_ch_base, uint16_t cnt)
{
    *(volatile uint32_t *)(uintptr_t)(dma_ch_base + 0x04U) = cnt;
}

uint16_t DMA_GetCurrDataCounter(uint32_t dma_ch_base)
{
    return (uint16_t)*(volatile uint32_t *)(uintptr_t)(dma_ch_base + 0x04U);
}

void ADC_SoftwareStartConvCmd(uint32_t adc_base, uint8_t en)
{
    volatile uint32_t *cr2 = (volatile uint32_t *)(uintptr_t)(adc_base + 0x08U);
    if (en != 0U) { *cr2 |= 0x00500000U; } else { *cr2 &= ~0x00500000U; }
}

void RCC_ADCCLKConfig(uint32_t div)
{
    volatile uint32_t *cfgr = (volatile uint32_t *)0x40021004U;
    *cfgr = (*cfgr & 0xFFFF3FFFU) | div;
}

typedef struct {
    uint32_t sysclk_freq;
    uint32_t hclk_freq;
    uint32_t pclk1_freq;
    uint32_t pclk2_freq;
    uint32_t adcclk_freq;
} TC22_RCC_ClocksTypeDef;

extern void r128_get_clocks(volatile uint32_t *clocks);
void RCC_GetClocksFreq(TC22_RCC_ClocksTypeDef *clocks)
{
    r128_get_clocks((volatile uint32_t *)clocks);
}

void TIM_ARRPreloadConfig(uint32_t tim_base, uint8_t en)
{
    volatile uint16_t *cr1 = (volatile uint16_t *)(uintptr_t)tim_base;
    if (en != 0U) { *cr1 |= 0x0080U; } else { *cr1 &= 0xFF7FU; }
}

void TIM_SetARR(uint32_t tim_base, uint16_t arr)
{
    *(volatile uint16_t *)(uintptr_t)(tim_base + 0x2CU) = arr;
}

void TIM_SetCCR1(uint32_t tim_base, uint16_t ccr1)
{
    *(volatile uint16_t *)(uintptr_t)(tim_base + 0x34U) = ccr1;
}

void TIM_SetCCR2(uint32_t tim_base, uint16_t ccr2)
{
    *(volatile uint16_t *)(uintptr_t)(tim_base + 0x38U) = ccr2;
}

void TIM_SetCCR3(uint32_t tim_base, uint16_t ccr3)
{
    *(volatile uint16_t *)(uintptr_t)(tim_base + 0x3CU) = ccr3;
}

void TIM_SetCCR4(uint32_t tim_base, uint16_t ccr4)
{
    *(volatile uint16_t *)(uintptr_t)(tim_base + 0x40U) = ccr4;
}

void TIM_StartAll(void)
{
    /* 0x08031AF2: GPIOA PA0 + PA3 analog inputs */
    RCC_APB2PeriphClockCmd(0x04U, 1U);
    TC22_GPIO_InitTypeDef gcfg = { 0x0009U, 3U, 0x00U };
    GPIO_Init(0x40010800U, &gcfg);

    /* 0x08031A92: DMA2 Channel5 circular capture -> 0x200005D0 (1000 halfwords) */
    RCC_AHBPeriphClockCmd(2U, 1U); /* RCC_AHBENR |= DMA2EN */
    DMA_DeInit(0x40020458U);
    TC22_DMA_InitTypeDef dcfg = {
        0x40013C4CU, /* ADC3->DR */
        0x200005D0U, /* g_adc_dma.samples */
        0U,          /* peripheral -> memory */
        1000U,
        0U,          /* periph_inc = 0 */
        0x80U,       /* mem_inc = 1 */
        0x100U,      /* 16-bit periph */
        0x400U,      /* 16-bit mem */
        0x20U,       /* circular */
        0x2000U,     /* high priority */
        0U
    };
    DMA_Init(0x40020458U, &dcfg);
    DMA_Cmd(0x40020458U, 1U);

    /* 0x0803198A: ADC3 init, calibration, AWD, and IRQ 47 */
    RCC_APB2PeriphClockCmd(0x8000U, 1U); /* ADC3 */
    TC22_ADC_InitTypeDef acfg = { 0U, 1U, 0U, 0U, 0U, 0U, 2U };
    ADC_Init(0x40013C00U, &acfg);
    ADC_RegularChannelConfig(0x40013C00U, 3U, 2U, 6U);
    ADC_RegularChannelConfig(0x40013C00U, 0U, 1U, 6U);

    volatile uint32_t *adc3 = (volatile uint32_t *)0x40013C00U;
    adc3[2] |= (1U << 8) | (1U << 0); /* CR2: DMA | ADON */
    adc3[2] |= (1U << 3);             /* RSTCAL */
    while ((adc3[2] & (1U << 3)) != 0U) {}
    adc3[2] |= (1U << 2);             /* CAL */
    while ((adc3[2] & (1U << 2)) != 0U) {}

    /* Match stock ADC_ClearFlag(ADC3, 2) + ADC_ClearITPendingBit(ADC3, 0x220) */
    adc3[0] = ~2U;
    adc3[0] = ~2U;

    adc3[2] |= (1U << 20);             /* EXTTRIG */
    adc3[1] = (adc3[1] & ~0x1FU) | 3U; /* AWDCH = ch3 */

    /* Match stock 0x08031A26..0x08031A58 threshold computation from board config */
    uint16_t i_scale = *(const volatile uint16_t *)0x20000566U;
    uint8_t  bi_dir  = *(const volatile uint8_t  *)0x20000568U;
    uint32_t diff    = (uint32_t)i_scale - 1000U;
    uint16_t htr = 0U;
    uint16_t ltr = 0U;
    if (i_scale != 0U) {
        if (bi_dir != 0U) {
            uint32_t delta = (diff * 2047U) / i_scale;
            ltr = (uint16_t)(0x07FFU - delta);
            htr = (uint16_t)(0x07FFU + delta);
        } else {
            htr = (uint16_t)((diff * 4095U) / i_scale);
            ltr = 0U;
        }
    }
    adc3[9]  = htr; /* HTR (0x40013C24) */
    adc3[10] = ltr; /* LTR (0x40013C28) */

    adc3[1] = (adc3[1] & 0xFF3FFDFFU) | 0x00800200U; /* AWDEN | AWDSGL */

    TC22_NVIC_InitTypeDef nvic = { 47U, 0U, 0U, 1U };
    NVIC_Init(&nvic);

    adc3[1] |= (1U << 6); /* AWDIE (ADC_ITConfig(ADC3, 0x0140, 1)) */
}

typedef struct {
    uint32_t baud;
    uint16_t word_len;
    uint16_t stop_bits;
    uint16_t parity;
    uint16_t mode;
    uint16_t hw_flow;
} TC22_USART_InitTypeDef;

void USART_Init(uint32_t usart_base, const TC22_USART_InitTypeDef *cfg)
{
    TC22_RCC_ClocksTypeDef clocks;
    volatile uint16_t *cr2 = (volatile uint16_t *)(uintptr_t)(usart_base + 0x10U);
    volatile uint16_t *cr1 = (volatile uint16_t *)(uintptr_t)(usart_base + 0x0CU);
    volatile uint16_t *cr3 = (volatile uint16_t *)(uintptr_t)(usart_base + 0x14U);
    volatile uint16_t *brr = (volatile uint16_t *)(uintptr_t)(usart_base + 0x08U);

    *cr2 = (uint16_t)((*cr2 & 0xCFFFU) | cfg->stop_bits);
    *cr1 = (uint16_t)((*cr1 & 0xE9F3U) | cfg->word_len | cfg->parity | cfg->mode);
    *cr3 = (uint16_t)((*cr3 & 0xFCFFU) | cfg->hw_flow);

    RCC_GetClocksFreq(&clocks);
    uint32_t pclk = (usart_base == 0x40013800U) ? clocks.pclk2_freq : clocks.pclk1_freq;
    uint32_t baud = cfg->baud;
    if (baud == 0U) {
        /* Stock's UDIV-by-zero returns zero; avoid C division by zero. */
        *brr = 0U;
        return;
    }
    uint32_t int_div;
    if ((*cr1 & 0x8000U) != 0U) {
        int_div = (25U * pclk) / (2U * baud);
    } else {
        int_div = (25U * pclk) / (4U * baud);
    }
    uint32_t mant = int_div / 100U;
    uint32_t tmpreg = mant << 4;
    uint32_t rem = int_div - (mant * 100U);
    if ((*cr1 & 0x8000U) != 0U) {
        tmpreg |= ((((rem * 8U) + 50U) / 100U) & 0x07U);
    } else {
        tmpreg |= ((((rem * 16U) + 50U) / 100U) & 0x0FU);
    }
    *brr = (uint16_t)tmpreg;
}

void USART_DeInit(uint32_t usart_base)
{
    if (usart_base == 0x40013800U) {
        RCC_APB2PeriphResetCmd(0x4000U, 1U);
        RCC_APB2PeriphResetCmd(0x4000U, 0U);
    } else if (usart_base == 0x40004400U) {
        RCC_APB1PeriphResetCmd(0x20000U, 1U);
        RCC_APB1PeriphResetCmd(0x20000U, 0U);
    } else if (usart_base == 0x40004800U) {
        RCC_APB1PeriphResetCmd(0x40000U, 1U);
        RCC_APB1PeriphResetCmd(0x40000U, 0U);
    } else if (usart_base == 0x40004C00U) {
        RCC_APB1PeriphResetCmd(0x80000U, 1U);
        RCC_APB1PeriphResetCmd(0x80000U, 0U);
    } else if (usart_base == 0x40005000U) {
        RCC_APB1PeriphResetCmd(0x100000U, 1U);
        RCC_APB1PeriphResetCmd(0x100000U, 0U);
    }
}

void USART_DMACmd(uint32_t usart_base, uint16_t req, uint8_t en)
{
    volatile uint16_t *cr3 = (volatile uint16_t *)(uintptr_t)(usart_base + 0x14U);
    if (en != 0U) { *cr3 |= req; } else { *cr3 &= (uint16_t)~req; }
}

void USART_Cmd(uint32_t usart_base, uint8_t en)
{
    volatile uint16_t *cr1 = (volatile uint16_t *)(uintptr_t)(usart_base + 0x0CU);
    if (en != 0U) { *cr1 |= 0x2000U; } else { *cr1 &= 0xDFFFU; }
}

void USART_ClearFlag(uint32_t usart_base, uint16_t flag)
{
    /* Stock 0x08036E18 writes ~flag to SR (rc_w0), not a read-back getter. */
    *(volatile uint16_t *)(uintptr_t)usart_base = (uint16_t)~flag;
}

void TIM_DeInit(uint32_t tim_base)
{
    /* Stock 0x080314A8 toggles the RCC reset bit for the matching timer; the
     * peripheral reset (not direct register writes) clears its registers. */
    if (tim_base == 0x40012C00U) {                 /* TIM1 */
        RCC_APB2PeriphResetCmd(0x00000800U, 1U);
        RCC_APB2PeriphResetCmd(0x00000800U, 0U);
    } else if (tim_base == 0x40013400U) {          /* TIM8 */
        RCC_APB2PeriphResetCmd(0x00002000U, 1U);
        RCC_APB2PeriphResetCmd(0x00002000U, 0U);
    } else if (tim_base == 0x40000000U) {          /* TIM2 */
        RCC_APB1PeriphResetCmd(0x00000001U, 1U);
        RCC_APB1PeriphResetCmd(0x00000001U, 0U);
    } else if (tim_base == 0x40000400U) {          /* TIM3 */
        RCC_APB1PeriphResetCmd(0x00000002U, 1U);
        RCC_APB1PeriphResetCmd(0x00000002U, 0U);
    } else if (tim_base == 0x40000800U) {          /* TIM4 */
        RCC_APB1PeriphResetCmd(0x00000004U, 1U);
        RCC_APB1PeriphResetCmd(0x00000004U, 0U);
    } else if (tim_base == 0x40000C00U) {          /* TIM5 */
        RCC_APB1PeriphResetCmd(0x00000008U, 1U);
        RCC_APB1PeriphResetCmd(0x00000008U, 0U);
    } else if (tim_base == 0x40001000U) {          /* TIM6 */
        RCC_APB1PeriphResetCmd(0x00000010U, 1U);
        RCC_APB1PeriphResetCmd(0x00000010U, 0U);
    } else if (tim_base == 0x40001400U) {          /* TIM7 */
        RCC_APB1PeriphResetCmd(0x00000020U, 1U);
        RCC_APB1PeriphResetCmd(0x00000020U, 0U);
    } else if (tim_base == 0x40013800U) {          /* USART1, stock mapping */
        RCC_APB2PeriphResetCmd(0x00004000U, 1U);
        RCC_APB2PeriphResetCmd(0x00004000U, 0U);
    }
}

/**
 * @brief TIM6 1ms encoder debounce polling IRQ handler (IRQ 54).
 * Address: 0x080306BC
 */
void TIM6_IRQHandler(void)
{
    volatile uint16_t *tim6_sr = (volatile uint16_t *)0x40001010U;
    if ((*tim6_sr & 0x0001U) == 0U) {
        return;
    }
    *tim6_sr = (uint16_t)~0x0001U;

    volatile uint8_t *enc = (volatile uint8_t *)0x20003AF0U;
    uint32_t gpioc_idr = *(volatile uint32_t *)0x40011008U;

    enc[0] = (uint8_t)((enc[0] << 1) | ((gpioc_idr & 0x0800U) != 0U ? 1U : 0U)); /* PC11 */
    enc[1] = (uint8_t)((enc[1] << 1) | ((gpioc_idr & 0x0400U) != 0U ? 1U : 0U)); /* PC10 */

    uint8_t a_low = (uint8_t)(enc[0] & 0x0FU);
    uint8_t b_low = (uint8_t)(enc[1] & 0x0FU);
    uint8_t a_state = (a_low == 0x0FU) ? 1U : ((a_low == 0x00U) ? 0U : 3U);
    uint8_t b_state = (b_low == 0x0FU) ? 1U : ((b_low == 0x00U) ? 0U : 3U);

    if (a_state == 0U && enc[2] == 1U) {
        extern void Buzzer_Beep(uint8_t ms);
        Buzzer_Beep(0x14U);

        uint8_t rev = (uint8_t)((((const volatile uint8_t *)0x20000430U)[0x10U] >> 4) & 1U);
        volatile uint8_t *inp = (volatile uint8_t *)0x20003AACU;
        uint8_t mask = ((enc[3] != 0U) == (rev == 0U)) ? 0x20U : 0x10U;
        inp[1] |= mask;
        inp[2] = 2U;
    }

    if (a_state != 3U) {
        enc[2] = a_state;
    }
    if (b_state != 3U) {
        enc[3] = b_state;
    }
}
