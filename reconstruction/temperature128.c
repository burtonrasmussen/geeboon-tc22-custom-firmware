#include <stdint.h>

/* Stock ADC_SampleSwitch temperature-combination block 0x0802b59e..0x0802b5f4.
 * The preceding interpolation result is capped before cold-junction addition.
 * The stock comparison uses 0x4479c001, the next binary32 value above 999.0.
 * This explicit test interface supplies values loaded by the original block.
 */
float r128_temperature_combine(float interpolated, int32_t ambient_deci_c,
                               int32_t offset_c, uint32_t error_flags)
{
    union { float f; uint32_t u; } raw = { .f = interpolated };
    /* ARMCC stock helpers propagate the original NaN payload without quieting. */
    if (!(error_flags & 1U) && (raw.u & 0x7fffffffU) > 0x7f800000U) return raw.f;
    if (interpolated > 999.0f) interpolated = 999.0f;
    if (error_flags & 1U) return (float)(int16_t)(ambient_deci_c / 10);
    return ((float)ambient_deci_c / 10.0f + interpolated) - (float)offset_c;
}
