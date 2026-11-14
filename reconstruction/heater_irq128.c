/* Stock heater timer interrupt dispatch, including sensor polling and rc_w0
 * status writes. Compiled separately for normal and heater-disabled images.
 */
#include <stdint.h>
#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define REG16(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define REG8(a) (*(volatile uint8_t *)(uintptr_t)(a))

extern void ADC_CalcAvgCurrent(void);
extern void ADC_ProcessDmaWindow(void);
extern void ADC_SampleSwitch(void);
extern void Tool_ReadStandSensor(void);
extern void Tool_ReadTiltSensor(void);
extern void Heater_SetPWM(uint16_t duty);
extern void Graph_SampleAndFilter(void);

/* 0x080318d6: read both SR and DIER as halfwords, in that order. */
static uint32_t pending(uint16_t mask)
{
    uint16_t status = REG16(0x40012c10U);
    uint16_t enabled = REG16(0x40012c0cU);
    return (status & mask) != 0U && (enabled & mask) != 0U;
}

/* 0x0802e3a4..0x0802e3de. */
void r128_heater_update_irq(void)
{
    if (pending(1U)) {
#ifdef TC22_DRY_RUN_HEATER_DISABLED
        REG32(0x40010c14U) = 2U;
#else
        if (REG32(0x20000eb4U) != 0U) REG32(0x40010c10U) = 2U;
        else REG32(0x40010c14U) = 2U;
#endif
        ADC_CalcAvgCurrent();
        REG16(0x40012c10U) = (uint16_t)~1U;
    }
}

/* 0x0802e3de..0x0802e476. CC4 takes priority if both flags are pending. */
void r128_heater_compare_irq(void)
{
    if (pending(0x10U)) {
        REG8(0x20001e20U) = (REG32(0x40010c08U) & 0x20U) != 0U;
        REG32(0x40010c14U) = 2U;
        REG16(0x40012c10U) = (uint16_t)~0x10U;
        ADC_ProcessDmaWindow();
    } else if (pending(8U)) {
        REG32(0x40010c10U) = 0x100U;
        ADC_SampleSwitch();
        Tool_ReadStandSensor();
        Tool_ReadTiltSensor();
        REG32(0x40010c14U) = 0x100U;
        REG8(0x20001e20U) = 1U;
        Heater_SetPWM((uint16_t)REG32(0x20000eb4U));
        Graph_SampleAndFilter();
        REG16(0x40012c10U) = (uint16_t)~8U;
    }
}

void TIM0_UP_IRQHandler(void) __attribute__((alias("r128_heater_update_irq")));
void TIM0_CC_IRQHandler(void) __attribute__((alias("r128_heater_compare_irq")));
