#include <stdint.h>
#define U8(a) (*(volatile uint8_t *)(uintptr_t)(a))
#define U16(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define U32(a) (*(volatile uint32_t *)(uintptr_t)(a))

extern void PID_ResetIntegrator(void);
extern void PB15_AuxOn(void);
extern void Tool_DetectInit(void);

/* Stock control prefix 0x0802adbe..0x0802ae9a. Return one when control
 * proceeds at ae9a, zero when it exits through the zero-duty store at b074.
 * Dependency bodies are tested separately from this decision block.
 */
uint32_t r128_tip_sample_ready(void)
{
    uint8_t model = U8(0x200015c0U);
    uint32_t missing = 0;
    if (model == 5 || model == 4 || model == 2 || model == 0) {
        missing = U16(0x20003760U) >= 4090 || U16(0x2000375eU) >= 4090;
    } else if (model == 3 || model == 1) {
        if (U16(0x20000562U) < 310) {
            missing = U16(0x2000375eU) >= 4090;
        } else if (U16(0x20003760U) >= 4090) {
            uint16_t other = U16(0x2000375eU);
            missing = other < 20 || other >= 4080;
        }
    }
    if (missing) {
        U8(0x20000ea0U) = 0;
        uint8_t count = U8(0x20000ea1U);
        if (count < 2) {
            U8(0x20000ea1U) = count + 1;
        } else {
            U16(0x20000ea4U) = 500;
            PID_ResetIntegrator();
            U8(0x20000e9eU) = (U8(0x20000e9eU) & 0xf3U) | 1U;
            U16(0x20000eacU) = 0;
            PB15_AuxOn();
            Tool_DetectInit();
        }
    } else {
        U8(0x20000ea1U) = 0;
        uint32_t preset = U32(0x200015d4U);
        uint8_t count = U8(0x20000ea0U);
        uint16_t frequency = U16(preset + 0x1cU);
        if (count >= frequency) return 1;
        U8(0x20000ea0U) = count + 1;
    }
    U32(0x20000eb4U) = 0;
    return 0;
}
