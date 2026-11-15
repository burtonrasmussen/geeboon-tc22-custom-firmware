/**
 * @file startup.c
 * @brief Decompiled CMSIS SystemInit clock/VTOR reset setup (v1.28).
 *
 * Addresses:
 *   - 0x08037988: SystemInit
 */

#include <stdint.h>

extern uint32_t _estack;
extern uint32_t _sidata;
extern uint32_t _sdata;
extern uint32_t _edata;
extern uint32_t _sbss;
extern uint32_t _ebss;
/* Named C SRAM initialization replaces compressed scatter records */

extern int main(void);
extern void TIM0_UP_IRQHandler(void);
extern void TIM0_CC_IRQHandler(void);
extern void USB_LP_CAN1_RX0_IRQHandler(void);

extern void SystemInit(void);
extern void HardFault_Handler(void);
extern void Reset_Handler(void);
extern void Data_InitNamedSram(void);
extern void r128_relocate_data(void);

/* Stock unused IRQs and MemManage/BusFault/UsageFault spin without MMIO. */
__attribute__((naked)) void Default_Handler(void)
{
    __asm volatile ("1: b 1b");
}

static void Noop_IRQHandler(void) {}
void NMI_Handler(void) {}           /* Stock 0x080379d8: bx lr */
void DebugMon_Handler(void) {}      /* Stock 0x08037a02: bx lr */
void MemManage_Handler(void) __attribute__((weak, alias("Default_Handler")));
void BusFault_Handler(void) __attribute__((weak, alias("Default_Handler")));
void UsageFault_Handler(void) __attribute__((weak, alias("Default_Handler")));
void SVC_Handler(void)        __attribute__((weak, alias("Default_Handler")));
void PendSV_Handler(void)     __attribute__((weak, alias("Default_Handler")));
void SysTick_Handler(void)    __attribute__((weak, alias("Default_Handler")));
void DMA_ADC_IRQHandler(void) __attribute__((weak, alias("Default_Handler")));
void TIM6_IRQHandler(void)    __attribute__((weak, alias("Default_Handler")));

void r128_application_runtime(void)
{
    /* The recovered assembly reset entry has already called SystemInit.
     * Stock's scatter dispatch (0x08037a4c) runs the zero record first, then
     * the decompressor. Zero initialization covers 0x20001E24..0x20003B07;
     * the two bytes at 0x20001E22 are left untouched, and decompression fills
     * 0x20000000..0x20001E21. The stock records use absolute destinations, so
     * R9/static_base is not consulted for this image. */
    Data_InitNamedSram();

    uint32_t *src = &_sidata;
    uint32_t *dst = &_sdata;
    while (dst < &_edata) {
        *dst++ = *src++;
    }
    dst = &_sbss;
    while (dst < &_ebss) {
        *dst++ = 0U;
    }
    r128_relocate_data();
    (void)main();
    for (;;) {
    }
}

typedef void (*isr_fn_t)(void);

__attribute__((section(".isr_vector"), used))
const isr_fn_t g_isr_vector[76] = {
    [0]  = (isr_fn_t)(&_estack),        /* 0x0800C000: Initial SP (0x20003F08) */
    [1]  = Reset_Handler,               /* Reset */
    [2]  = NMI_Handler,                 /* NMI */
    [3]  = HardFault_Handler,           /* HardFault */
    [4]  = MemManage_Handler,           /* MemManage */
    [5]  = BusFault_Handler,            /* BusFault */
    [6]  = UsageFault_Handler,          /* UsageFault */
    [11] = SVC_Handler,                 /* SVCall */
    [12] = DebugMon_Handler,            /* DebugMon */
    [14] = PendSV_Handler,              /* PendSV */
    [15] = SysTick_Handler,             /* SysTick */
    [16 ... 23] = Default_Handler,
    [24] = Noop_IRQHandler,             /* IRQ 8: EXTI2 (stock bx lr) */
    [25 ... 35] = Default_Handler,
    [36] = USB_LP_CAN1_RX0_IRQHandler,  /* IRQ 20: USBD low-priority */
    [37 ... 40] = Default_Handler,
    [41] = TIM0_UP_IRQHandler,          /* IRQ 25: TIM0/TIM1 Update */
    [42] = Default_Handler,
    [43] = TIM0_CC_IRQHandler,          /* IRQ 27: TIM0/TIM1 Capture/Compare */
    [44 ... 55] = Default_Handler,
    [56] = Noop_IRQHandler,             /* IRQ 40: EXTI15_10 (stock bx lr) */
    [57 ... 62] = Default_Handler,
    [63] = DMA_ADC_IRQHandler,          /* IRQ 47: DMA/ADC */
    [64 ... 69] = Default_Handler,
    [70] = TIM6_IRQHandler,             /* IRQ 54: TIM6 encoder poll */
    [71 ... 75] = Default_Handler,
};
