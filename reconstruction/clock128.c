/* Instruction-derived RCC/clock path for v1.28. See reference/v128.json.
 * Keep individual volatile operations: write order, width and bit-band access
 * are part of the reference behavior, even when final values look equivalent.
 */
#include <stdint.h>
#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define REG8(a) (*(volatile uint8_t *)(uintptr_t)(a))
#define RCC_CR REG32(0x40021000U)
#define RCC_CFGR REG32(0x40021004U)

void r128_rcc_deinit(void)
{
    RCC_CR |= 1U;
    RCC_CFGR &= 0xf8ff0000U;
    RCC_CR &= 0xfef6ffffU;
    RCC_CR &= ~0x40000U;
    RCC_CFGR &= ~0x7f0000U;
    REG32(0x40021008U) = 0x9f0000U;
}

void r128_rcc_hse_config(uint32_t value)
{
    RCC_CR &= ~0x10000U;
    RCC_CR &= ~0x40000U;
    if (value == 0x10000U) RCC_CR |= 0x10000U;
    else if (value == 0x40000U) RCC_CR |= 0x50000U;
}

void r128_rcc_hsi_cmd(uint32_t value) { REG32(0x42420000U) = value; }
void r128_rcc_pll_cmd(uint32_t value) { REG32(0x42420060U) = value; }

void r128_rcc_pll_config(uint32_t source, uint32_t multiplier)
{
    RCC_CFGR = (RCC_CFGR & ~0x3f0000U) | source | multiplier;
}

void r128_rcc_sysclk_config(uint32_t value)
{
    RCC_CFGR = (RCC_CFGR & ~3U) | value;
}

uint32_t r128_rcc_sysclk_source(void) { return RCC_CFGR & 0xcU; }
void r128_rcc_hclk_config(uint32_t value) { RCC_CFGR = (RCC_CFGR & ~0xf0U) | value; }
void r128_rcc_pclk1_config(uint32_t value) { RCC_CFGR = (RCC_CFGR & ~0x700U) | value; }
void r128_rcc_pclk2_config(uint32_t value) { RCC_CFGR = (RCC_CFGR & ~0x3800U) | (value << 3); }

uint32_t r128_rcc_flag(uint32_t flag)
{
    uint32_t group = flag >> 5;
    uint32_t value = REG32(group == 1U ? 0x40021000U :
                           group == 2U ? 0x40021020U : 0x40021024U);
    return (value >> (flag & 31U)) & 1U;
}

void r128_flash_latency(uint32_t value)
{
    REG32(0x40022000U) = (REG32(0x40022000U) & 0x38U) | value;
}

void r128_flash_prefetch(uint32_t value)
{
    REG32(0x40022000U) &= ~0x10U;
    REG32(0x40022000U) |= value;
}

/* 0x0803057a: the division tables are scatter-loaded to 0x20001960.
 * Preserve separate RCC reads and the stock extended multiplier bit (27).
 */
void r128_get_clocks(volatile uint32_t *clocks)
{
    uint32_t sysclk;
    if ((RCC_CFGR & 0xcU) == 8U) {
        uint32_t multiplier_bits = RCC_CFGR;
        uint32_t source_bits = RCC_CFGR;
        uint32_t extension_bits = RCC_CFGR;
        uint32_t multiplier = ((multiplier_bits >> 18) & 15U) + 2U;
        if (extension_bits & (1U << 27)) multiplier += 15U;
        uint32_t input;
        if (!(source_bits & (1U << 16))) input = 4000000U;
        else input = (RCC_CFGR & (1U << 17)) ? 4000000U : 8000000U;
        sysclk = multiplier * input;
    } else sysclk = 8000000U;
    clocks[0] = sysclk;
    uint32_t shift = REG8(0x20001960U + ((RCC_CFGR >> 4) & 15U));
    clocks[1] = shift < 32U ? sysclk >> shift : 0U;
    uint32_t prescaler = RCC_CFGR;
    uint32_t hclk = clocks[1];
    shift = REG8(0x20001960U + ((prescaler >> 8) & 7U));
    clocks[2] = shift < 32U ? hclk >> shift : 0U;
    prescaler = RCC_CFGR;
    hclk = clocks[1];
    shift = REG8(0x20001960U + ((prescaler >> 11) & 7U));
    clocks[3] = shift < 32U ? hclk >> shift : 0U;
    prescaler = RCC_CFGR;
    uint32_t pclk2 = clocks[3];
    uint32_t divisor = REG8(0x20001970U + ((prescaler >> 14) & 3U));
    clocks[4] = pclk2 / divisor;
}

void r128_clock_pll_setup(void)
{
    r128_rcc_deinit();
    r128_rcc_hse_config(0U);
    r128_rcc_hsi_cmd(1U);
    while (!r128_rcc_flag(0x21U)) {}
    r128_rcc_hclk_config(0U);
    r128_rcc_pclk2_config(0U);
    r128_rcc_pclk1_config(0x400U);
    r128_flash_latency(2U);
    r128_flash_prefetch(0x10U);
    r128_rcc_pll_config(0U, 0x08340000U);
    r128_rcc_pll_cmd(1U);
    while (!r128_rcc_flag(0x39U)) {}
    r128_rcc_sysclk_config(2U);
    while (r128_rcc_sysclk_source() != 8U) {}
}

void r128_clock_init(void)
{
    uint32_t clocks[5];
    REG32(0xe000ed08U) = 0x0800c000U;
    REG32(0xe000ed0cU) = 0x05fa0500U;
    r128_clock_pll_setup();
    REG32(0x40021018U) |= 0x27dU;
    r128_get_clocks(clocks);
    uint32_t reload = clocks[0] / 1000U - 1U;
    if (reload < 0x1000000U) {
        REG32(0xe000e014U) = reload;
        REG8(0xe000ed23U) = 0xf0U;
        REG32(0xe000e018U) = 0U;
        REG32(0xe000e010U) = 7U;
    }
    REG8(0xe000ed23U) = 0x40U;
}

#ifdef TC22_RUNTIME_APPLICATION
void Clock_Init(void) __attribute__((alias("r128_clock_init")));
#endif
