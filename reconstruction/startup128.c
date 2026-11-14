#include <stdint.h>
#define REG32(address) (*(volatile uint32_t *)(uintptr_t)(address))

/* Stock 0x08037988..0x080379c8. Preserve the separate read/modify/write
 * operations and their ordering; these run before C data initialization. */
void r128_system_init(void)
{
    REG32(0x40021000U) |= 1U;
    REG32(0x40021004U) &= 0xf8ff0000U;
    REG32(0x40021000U) &= 0xfef6ffffU;
    REG32(0x40021000U) &= ~0x00040000U;
    REG32(0x40021004U) &= ~0x007f0000U;
    REG32(0x40021008U) = 0x009f0000U;
    REG32(0xe000ed08U) = 0x08000000U;
}

/* Stock 0x080379da..0x080379f4: AIRCR SYSRESETREQ, preserving PRIGROUP.
 * No LCD diagnostics and no return; hardware carries out the reset. */
__attribute__((noreturn)) void r128_hardfault(void)
{
    __asm volatile ("dsb" ::: "memory");
    REG32(0xe000ed0cU) = (REG32(0xe000ed0cU) & 0x700U) | 0x05fa0004U;
    __asm volatile ("dsb" ::: "memory");
    for (;;) {
        __asm volatile ("nop");
    }
}

#ifdef TC22_RUNTIME_APPLICATION
void SystemInit(void) __attribute__((alias("r128_system_init")));
void HardFault_Handler(void) __attribute__((noreturn, alias("r128_hardfault")));
#endif
