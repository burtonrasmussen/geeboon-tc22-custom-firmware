#include <stdint.h>
#define BYTE(a) (*(volatile uint8_t *)(uintptr_t)(a))
#define WORD(a) (*(volatile uint32_t *)(uintptr_t)(a))

/* Stock 0x0802efe4..0x0802f03c. Despite its historical application name,
 * this selects the preset and model ID; it does not repair preset contents.
 */
void r128_select_preset(void)
{
    uint8_t tip = BYTE(0x200015c0U);
    uint8_t saved = BYTE(0x2000055cU);
    if (saved <= 4U) tip = saved;
    BYTE(0x200015c0U) = tip;
    tip = BYTE(0x200015c0U);
    uint32_t preset;
    if (tip >= 5U) preset = 0x200015e8U;
    else {
        preset = 0x20000444U + (uint32_t)tip * 56U;
        WORD(0x200015d8U) = WORD(0x20001a84U + (uint32_t)tip * 4U);
    }
    WORD(0x200015d4U) = preset;
}

void PID_ResetIntegrator(void) __attribute__((alias("r128_select_preset")));
