/**
 * @file adc_cal.c
 * @brief Decompiled ADC1/ADC2/DMA1 initialization, sensor sampling/filtering, NTC lookup, and stand/tilt sensors (v1.28).
 *
 * Addresses:
 *   - 0x0802F900: Tool_SensorGpioInit
 *   - 0x0802F992: Tool_StandResetWindow
 *   - 0x0802F99A: Tool_ReadStandSensor
 *   - 0x0802F9CC: Tool_IsInStand
 *   - 0x0802F9D8: Tool_ReadTiltSensor
 *   - 0x0802FA1C: Tool_IsWakeTriggered
 *   - 0x0803001C: ADC_CalibrateAndInit
 *   - 0x080300D0: ADC_DmaInit
 *   - 0x08030128: ADC_GpioInit
 *   - 0x08030152: ADC_SampleAndFilterSensors
 *   - 0x08032ACC: NTC_RawToTemp
 */

#include "tc22_hw.h"

/* Sensor & ADC RAM globals */
#define g_ntc_lut           ((const volatile uint16_t *)0x20000000U)
#define g_amb_temp_d10      (*(volatile int16_t  *)0x200005C8U)
#define g_vbus_en_flag      (*(volatile uint8_t  *)0x20000572U)

#define g_stand_state       (*(volatile uint8_t  *)0x20001E0CU)
#define g_stand_mask        (*(volatile uint16_t *)0x20001E0EU)
#define g_stand_history     (*(volatile uint16_t *)0x20001E10U)

#define g_tilt_state        (*(volatile uint8_t  *)0x20001E12U)
#define g_tilt_last_pin     (*(volatile uint16_t *)0x20001E14U)
#define g_tilt_cnt          (*(volatile uint16_t *)0x20001E16U)

#define g_vref_raw          (*(volatile uint16_t *)0x20001E18U)
#define g_mosfet_temp_d10   (*(volatile int16_t  *)0x20001E1AU)
#define g_adc_dma_buf       ((volatile uint16_t  *)0x2000363CU)
#define g_vbus_mv           (*(volatile int16_t  *)0x20003AF8U)
#define g_tc_raw_ch         (*(volatile uint16_t *)0x20003AFAU)

/* SPL Peripheral helpers */
typedef struct {
    uint16_t GPIO_Pin;
    uint8_t  GPIO_Speed;
    uint8_t  GPIO_Mode;
} GPIO_InitTypeDef_t;

typedef struct {
    uint32_t ADC_Mode;
    uint8_t  ADC_ScanConvMode;
    uint8_t  ADC_ContinuousConvMode;
    uint32_t ADC_ExternalTrigConv;
    uint32_t ADC_DataAlign;
    uint8_t  ADC_NbrOfChannel;
} ADC_InitTypeDef_t;

typedef struct {
    uint32_t DMA_PeripheralBaseAddr;
    uint32_t DMA_MemoryBaseAddr;
    uint32_t DMA_DIR;
    uint32_t DMA_BufferSize;
    uint32_t DMA_PeripheralInc;
    uint32_t DMA_MemoryInc;
    uint32_t DMA_PeripheralDataSize;
    uint32_t DMA_MemoryDataSize;
    uint32_t DMA_Mode;
    uint32_t DMA_Priority;
    uint32_t DMA_M2M;
} DMA_InitTypeDef_t;

extern void    RCC_AHBPeriphClockCmd(uint32_t periph, uint8_t state);
extern void    RCC_APB2PeriphClockCmd(uint32_t periph, uint8_t state);
extern void    RCC_ADCCLKConfig(uint32_t div);
extern void    GPIO_Init(uint32_t port, const GPIO_InitTypeDef_t *cfg);
extern uint8_t GPIO_ReadInputDataBit(uint32_t port, uint16_t pin);
extern void    GPIO_SetBits(uint32_t port, uint16_t pin);
extern void    GPIO_WriteBit(uint32_t port, uint16_t pin, uint8_t val);

extern void    ADC_Init(uint32_t adc, const ADC_InitTypeDef_t *cfg);
extern void    ADC_Cmd(uint32_t adc, uint8_t state);
extern void    ADC_DMACmd(uint32_t adc, uint8_t state);
extern void    ADC_ResetCalibration(uint32_t adc);
extern uint8_t ADC_GetResetCalibrationStatus(uint32_t adc);
extern void    ADC_StartCalibration(uint32_t adc);
extern uint8_t ADC_GetCalibrationStatus(uint32_t adc);
extern void    ADC_SoftwareStartConvCmd(uint32_t adc, uint8_t state);
extern void    ADC_RegularChannelConfig(uint32_t adc, uint8_t ch, uint8_t rank, uint8_t sample_time);
extern void    ADC_ExternalTrigConvCmd(uint32_t adc, uint8_t state);
extern void    ADC_TempSensorVrefintCmd(uint8_t state);

extern void    DMA_DeInit(uint32_t ch);
extern void    DMA_Init(uint32_t ch, const DMA_InitTypeDef_t *cfg);
extern void    DMA_Cmd(uint32_t ch, uint8_t state);

#define GPIOA_BASE  0x40010800U
#define GPIOB_BASE  0x40010C00U
#define ADC1_BASE   0x40012400U
#define ADC2_BASE   0x40012800U
#define ADC1_DR     0x4001244CU
#define DMA1_CH1    0x40020008U

/**
 * @brief Initialize GPIOB pins for stand switch (PB7), tilt/vibration (PB6), and auxiliary control (PB0/PB5/PB8).
 * Address: 0x0802F900
 */
void Tool_SensorGpioInit(void)
{
    GPIO_InitTypeDef_t cfg;
    RCC_APB2PeriphClockCmd(0x08U, 1U);

    cfg.GPIO_Pin   = 0x0040U; /* PB6: tilt sensor */
    cfg.GPIO_Speed = 3U;
    cfg.GPIO_Mode  = 0x04U;   /* Floating input */
    GPIO_Init(GPIOB_BASE, &cfg);

    cfg.GPIO_Pin   = 0x0080U; /* PB7: stand switch */
    cfg.GPIO_Mode  = 0x04U;
    GPIO_Init(GPIOB_BASE, &cfg);

    cfg.GPIO_Pin   = 0x0020U; /* PB5 */
    cfg.GPIO_Mode  = 0x04U;
    GPIO_Init(GPIOB_BASE, &cfg);

    cfg.GPIO_Pin   = 0x0100U; /* PB8 */
    cfg.GPIO_Speed = 3U;
    cfg.GPIO_Mode  = 0x10U;   /* Push-pull output */
    GPIO_Init(GPIOB_BASE, &cfg);

    cfg.GPIO_Pin   = 0x0001U; /* PB0 */
    cfg.GPIO_Speed = 3U;
    cfg.GPIO_Mode  = 0x10U;
    GPIO_Init(GPIOB_BASE, &cfg);

    GPIO_SetBits(GPIOB_BASE, 0x0001U); /* PB0 = HIGH (stock 0x0802F98A: bl GPIO_SetBits) */
}

/**
 * @brief Reset stand sensor debounce window mask.
 * Address: 0x0802F992
 */
void Tool_StandResetWindow(void)
{
    g_stand_mask = 0x00FFU;
}

/**
 * @brief Poll stand sensor on PB7 and update debounced stand state.
 * Address: 0x0802F99A
 */
void Tool_ReadStandSensor(void)
{
    g_stand_history <<= 1;
    if (GPIO_ReadInputDataBit(GPIOB_BASE, 0x0080U) != 0U) {
        g_stand_history |= 1U;
    }
    uint16_t masked = g_stand_history & g_stand_mask;
    if (masked == g_stand_mask) {
        g_stand_state = 1U;
    } else if (masked == 0U) {
        g_stand_state = 0U;
    }
}

/**
 * @brief Return 1 if tool is currently detected in stand.
 * Address: 0x0802F9CC
 */
uint8_t Tool_IsInStand(void)
{
    return (g_stand_state == 0U) ? 1U : 0U;
}

/**
 * @brief Poll tilt/vibration sensor on PB6 with asymmetric debounce (6 low / 51 high).
 * Address: 0x0802F9D8
 */
void Tool_ReadTiltSensor(void)
{
    uint8_t bit = GPIO_ReadInputDataBit(GPIOB_BASE, 0x0040U);
    if (bit != g_tilt_last_pin) {
        g_tilt_cnt = 0U;
        g_tilt_last_pin = bit;
        return;
    }
    uint16_t cnt = (uint16_t)(g_tilt_cnt + 1U);
    if (bit == 0U) {
        if (cnt >= 6U) {
            g_tilt_state = 0U;
        }
    } else {
        if (cnt >= 51U) {
            g_tilt_state = bit;
        }
    }
    g_tilt_cnt = cnt;
}

/**
 * @brief Return 1 if tilt/wake sensor is triggered.
 * Address: 0x0802FA1C
 */
uint8_t Tool_IsWakeTriggered(void)
{
    return (g_tilt_state == 0U) ? 1U : 0U;
}

/**
 * @brief Configure GPIOA pins PA2 and PA4 as analog inputs for ADC1.
 * Address: 0x08030128
 */
void ADC_GpioInit(void)
{
    GPIO_InitTypeDef_t cfg;
    RCC_APB2PeriphClockCmd(0x04U, 1U);
    cfg.GPIO_Pin   = 0x0014U; /* PA2 | PA4 */
    cfg.GPIO_Speed = 3U;
    cfg.GPIO_Mode  = 0x00U;   /* Analog input */
    GPIO_Init(GPIOA_BASE, &cfg);
}

/**
 * @brief Configure DMA1 Channel 1 for ADC1 circular transfer (60 halfwords).
 * Address: 0x080300D0
 */
void ADC_DmaInit(void)
{
    DMA_InitTypeDef_t dma;
    RCC_AHBPeriphClockCmd(0x01U, 1U);
    DMA_DeInit(DMA1_CH1);

    dma.DMA_PeripheralBaseAddr = ADC1_DR;
    dma.DMA_MemoryBaseAddr     = (uint32_t)0x2000363CU;
    dma.DMA_DIR                = 0U;
    dma.DMA_BufferSize         = 0x3CU; /* 60 halfwords */
    dma.DMA_PeripheralInc      = 0U;
    dma.DMA_MemoryInc          = 0x80U;
    dma.DMA_PeripheralDataSize = 0x0200U;
    dma.DMA_MemoryDataSize     = 0x0800U;
    dma.DMA_Mode               = 0x20U;   /* Circular */
    dma.DMA_Priority           = 0x2000U;
    dma.DMA_M2M                = 0U;
    DMA_Init(DMA1_CH1, &dma);
    DMA_Cmd(DMA1_CH1, 1U);
}

/**
 * @brief Initialize GPIOA (PA1, PA5, PA6, PA7) analog inputs and dual-mode slave ADC2.
 * Address: 0x0803650C
 */
void ADC2_Init(void)
{
    GPIO_InitTypeDef_t gpio;
    ADC_InitTypeDef_t adc;

    RCC_APB2PeriphClockCmd(0x0004U, 1U); /* GPIOA */
    gpio.GPIO_Pin   = 0x00E2U;           /* PA1, PA5, PA6, PA7 */
    gpio.GPIO_Speed = 3U;
    gpio.GPIO_Mode  = 0U;                /* Analog input */
    GPIO_Init(0x40010800U, &gpio);

    RCC_ADCCLKConfig(0xC000U);
    RCC_APB2PeriphClockCmd(0x0400U, 1U); /* ADC2 */

    adc.ADC_Mode               = 0x00060000U;
    adc.ADC_ScanConvMode       = 1U;
    adc.ADC_ContinuousConvMode = 1U;
    adc.ADC_ExternalTrigConv   = 0x000E0000U;
    adc.ADC_DataAlign          = 0U;
    adc.ADC_NbrOfChannel       = 4U;
    ADC_Init(0x40012800U, &adc);

    ADC_TempSensorVrefintCmd(1U);
    ADC_RegularChannelConfig(0x40012800U, 1U, 1U, 3U);
    ADC_RegularChannelConfig(0x40012800U, 6U, 2U, 3U);
    ADC_RegularChannelConfig(0x40012800U, 5U, 3U, 3U);
    ADC_RegularChannelConfig(0x40012800U, 7U, 4U, 3U);

    ADC_DMACmd(0x40012800U, 0U);
    ADC_Cmd(0x40012800U, 1U);
    ADC_ResetCalibration(0x40012800U);
    while (ADC_GetResetCalibrationStatus(0x40012800U) != 0U) {}
    ADC_StartCalibration(0x40012800U);
    while (ADC_GetCalibrationStatus(0x40012800U) != 0U) {}
    ADC_SoftwareStartConvCmd(0x40012800U, 1U);
}

/**
 * @brief Initialize and calibrate ADC1/DMA1 for ambient NTC, MOSFET NTC, Vbus, and Vref.
 * Address: 0x0803001C
 */
void ADC_CalibrateAndInit(void)
{
    ADC_InitTypeDef_t adc;
    ADC_GpioInit();
    ADC_DmaInit();

    RCC_ADCCLKConfig(0xC000U);
    RCC_APB2PeriphClockCmd(0x0200U, 1U);

    adc.ADC_Mode               = 0x00060000U;
    adc.ADC_ScanConvMode       = 1U;
    adc.ADC_ContinuousConvMode = 1U;
    adc.ADC_ExternalTrigConv   = 0x000E0000U;
    adc.ADC_DataAlign          = 0U;
    adc.ADC_NbrOfChannel       = 2U;
    ADC_Init(ADC1_BASE, &adc);

    ADC_TempSensorVrefintCmd(1U);
    ADC_RegularChannelConfig(ADC1_BASE, 2U, 1U, 3U);
    ADC_RegularChannelConfig(ADC1_BASE, 4U, 2U, 3U);

    ADC_DMACmd(ADC1_BASE, 1U);
    ADC_ExternalTrigConvCmd(ADC1_BASE, 1U);
    ADC_Cmd(ADC1_BASE, 1U);

    ADC_ResetCalibration(ADC1_BASE);
    while (ADC_GetResetCalibrationStatus(ADC1_BASE) != 0U) {}
    ADC_StartCalibration(ADC1_BASE);
    while (ADC_GetCalibrationStatus(ADC1_BASE) != 0U) {}
    ADC_SoftwareStartConvCmd(ADC1_BASE, 1U);
}

/**
 * @brief Binary search 262-entry NTC table at 0x20000000 and interpolate to 0.1 degC.
 * Address: 0x08032ACC
 */
int16_t NTC_RawToTemp(uint16_t raw)
{
    if (raw >= g_ntc_lut[0]) {
        return -200; /* 0xFF38 */
    }
    if (raw <= g_ntc_lut[0x105]) {
        return 2400; /* 0x0960 */
    }

    int32_t low = 0;
    int32_t high = 0x105;
    int32_t mid = 0;
    uint16_t iter = 0;

    while (low < high) {
        mid = (low + high) / 2;
        uint16_t val = g_ntc_lut[mid];
        if (raw == val) {
            break;
        }
        if (raw < val) {
            if (g_ntc_lut[mid + 1] < raw) {
                break;
            }
            low = mid;
        } else {
            high = mid;
        }
        if (iter >= 0x107U) {
            break;
        }
        iter++;
    }
    if (high < low) {
        mid = 0;
    }

    uint16_t v0 = g_ntc_lut[mid];
    uint16_t v1 = g_ntc_lut[mid + 1];
    int32_t frac = ((int32_t)(v0 - raw) * 10) / (int32_t)(v0 - v1);
    return (int16_t)(mid * 10 + frac - 200);
}

/**
 * @brief Sort ADC DMA buffer, filter 5 cycles of secondary channels, update NTC temps and Vbus, and restart ADC.
 * Address: 0x08030152
 */
void ADC_SampleAndFilterSensors(void)
{
    /* Stock keeps these at fixed SRAM offsets from 0x2000363C, not in
     * linker .bss: filt_idx +0x120, ch1 +0xF0, ch3 +0xFC, ch7 +0x108,
     * ch5 +0x114 (0x08030200..0x08030222). */
    #define g_filt_idx  (*(volatile uint8_t  *)0x2000375CU)
    #define ring_ch1    ((volatile uint16_t *)0x2000372CU)
    #define ring_ch3    ((volatile uint16_t *)0x20003738U)
    #define ring_ch7    ((volatile uint16_t *)0x20003744U)
    #define ring_ch5    ((volatile uint16_t *)0x20003750U)

    ADC_Cmd(ADC1_BASE, 0U);
    ADC_Cmd(ADC2_BASE, 0U);
    DMA_Cmd(DMA1_CH1, 0U);

    /* Sort ch0/ch2 pairs (stride 4 halfwords) descending */
    for (int32_t i = 0; i < 29; i++) {
        for (int32_t j = 0; j < 29 - i; j++) {
            int32_t idx = j * 4;
            if (g_adc_dma_buf[idx] < g_adc_dma_buf[idx + 4]) {
                uint16_t t = g_adc_dma_buf[idx];
                g_adc_dma_buf[idx] = g_adc_dma_buf[idx + 4];
                g_adc_dma_buf[idx + 4] = t;
            }
            if (g_adc_dma_buf[idx + 2] < g_adc_dma_buf[idx + 6]) {
                uint16_t t = g_adc_dma_buf[idx + 2];
                g_adc_dma_buf[idx + 2] = g_adc_dma_buf[idx + 6];
                g_adc_dma_buf[idx + 6] = t;
            }
        }
    }

    g_adc_dma_buf[0x122 / 2] = g_adc_dma_buf[0x78 / 2];
    g_adc_dma_buf[0x124 / 2] = g_adc_dma_buf[0x7C / 2];

    /* Sort ch1/ch3/ch5/ch7 groups (stride 8 halfwords) descending */
    for (int32_t i = 0; i < 14; i++) {
        for (int32_t j = 0; j < 14 - i; j++) {
            int32_t idx = j * 8;
            for (int32_t k = 1; k <= 7; k += 2) {
                if (g_adc_dma_buf[idx + k] < g_adc_dma_buf[idx + k + 8]) {
                    uint16_t t = g_adc_dma_buf[idx + k];
                    g_adc_dma_buf[idx + k] = g_adc_dma_buf[idx + k + 8];
                    g_adc_dma_buf[idx + k + 8] = t;
                }
            }
        }
    }

    ring_ch1[g_filt_idx] = g_adc_dma_buf[0x22 / 2];
    ring_ch3[g_filt_idx] = g_adc_dma_buf[0x26 / 2];
    ring_ch5[g_filt_idx] = g_adc_dma_buf[0x2A / 2];
    ring_ch7[g_filt_idx] = g_adc_dma_buf[0x2E / 2];
    g_filt_idx++;

    if (g_filt_idx >= 5U) {
        g_filt_idx = 0U;
        uint32_t s1 = ring_ch1[0] + ring_ch1[1] + ring_ch1[2] + ring_ch1[3] + ring_ch1[4];
        uint32_t s3 = ring_ch3[0] + ring_ch3[1] + ring_ch3[2] + ring_ch3[3] + ring_ch3[4];
        uint32_t s5 = ring_ch5[0] + ring_ch5[1] + ring_ch5[2] + ring_ch5[3] + ring_ch5[4];
        uint32_t s7 = ring_ch7[0] + ring_ch7[1] + ring_ch7[2] + ring_ch7[3] + ring_ch7[4];

        g_amb_temp_d10 = NTC_RawToTemp((uint16_t)(s1 / 5U));
        if (g_amb_temp_d10 < -190) g_amb_temp_d10 = 250; /* 0x080302B8..C4 */
        g_vref_raw = (uint16_t)(s3 / 5U);
        g_mosfet_temp_d10 = NTC_RawToTemp((uint16_t)(s7 / 5U));
        if (g_mosfet_temp_d10 < -190) g_mosfet_temp_d10 = 250; /* 0x080302EA..F2 */

        if (g_vbus_en_flag != 0U) {
            int32_t v_avg = (int32_t)(s5 / 5U) - 0x800;
            int32_t x = v_avg * 0x46DC;
            /* 0x08030316..0x08030320: signed SMULL with magic 0x80080081
             * (interpreted as -2147483647), high word plus x, ASR #11,
             * then +1 for negative results (round toward zero). */
            int32_t hi = (int32_t)(((int64_t)x * (int32_t)0x80080081U) >> 32);
            int32_t v = (hi + x) >> 11;
            v += (uint32_t)v >> 31;
            g_vbus_mv = (int16_t)v;
        } else {
            g_vbus_mv = 0;
        }
    }

    g_tc_raw_ch = g_adc_dma_buf[0x2A / 2];

    /* Restart DMA1_CH1 and ADC1/ADC2 */
    DMA_Cmd(DMA1_CH1, 0U);
    *(volatile uint32_t *)(DMA1_CH1 + 0x04U) = 0x3CU; /* DMA_SetCurrDataCounter (CNDTR1) */
    DMA_Cmd(DMA1_CH1, 1U);
    ADC_Cmd(ADC1_BASE, 1U);
    ADC_Cmd(ADC2_BASE, 1U);
    ADC_SoftwareStartConvCmd(ADC2_BASE, 1U);
    ADC_SoftwareStartConvCmd(ADC1_BASE, 1U);
}
