#include <stdint.h>
#define U8(a) (*(volatile uint8_t *)(uintptr_t)(a))
#define U16(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define U32(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define F32(a) (*(volatile float *)(uintptr_t)(a))

extern uint32_t r128_tip_sample_ready(void);
extern uint8_t Tip_DetectModel(void);
extern void GPIO_ResetBits(uint32_t, uint16_t);
extern void ADC_ResetTcFilter(void);
extern void PID_ResetIntegrator(void);
extern void Tip_ApplyCalibration(void);
extern uint8_t Tool_IsWakeTriggered(void);
extern uint8_t Tool_IsInStand(void);
extern void Tool_DetectInit(void);
extern uint16_t Thermocouple_GetTargetTemp(void);
extern uint16_t PID_UpdateFromPreset(float, float);

/* Stock 0x0802adbe..0x0802b07c. Keep transient zero-duty stores and the
 * detection return-code distinctions: code 2 requests a 20/1000 probe pulse.
 */
void r128_control_step(void)
{
    uint8_t model = U8(0x200015c0U);
    if (!r128_tip_sample_ready()) return;
    uint32_t preset = U32(0x200015d4U);
    uint16_t frequency = U16(preset + 0x1cU);
    if (U8(0x20000e9eU) & 1U) {
        if (U8(0x20000e9eU) & 2U) U32(0x20000eb4U) = 0;
        uint8_t detected = Tip_DetectModel();
        if (detected == 0) {
            GPIO_ResetBits(0x40010c00U, 1U);
            ADC_ResetTcFilter();
            PID_ResetIntegrator();
            Tip_ApplyCalibration();
            U8(0x20000e9eU) &= (uint8_t)~1U;
            U32(0x20000eb4U) = 0;
            U32(0x20000eccU) = 0;
            preset = U32(0x200015d4U);
            U16(0x20000ea4U) = U16(preset + 0x1aU);
            if (!Tool_IsWakeTriggered() && !Tool_IsInStand() &&
                    (U8(0x20000440U) >> 7)) U8(0x20000e9fU) = 3;
        } else if (detected == 2) {
            U32(0x20000eb4U) = 20;
        } else if (detected == 1 || detected == 255) {
            if (detected == 255) {
                uint16_t count = U16(0x20000eacU) + 1U;
                U16(0x20000eacU) = count;
                preset = U32(0x200015d4U);
                if ((uint32_t)count > 2U * U16(preset + 0x1cU)) {
                    Tool_DetectInit();
                    U16(0x20000eacU) = 0;
                }
            }
            U32(0x20000eb4U) = 0;
        }
        return;
    }

    if (!U8(0x20000e9dU)) U32(0x20000eb4U) = 0;
    float target;
    uint8_t state = U8(0x20000e9fU);
    if (state == 2 || state == 3) target = 0.0f;
    else {
        uint16_t set = U16(preset);
        if (U8(0x20000e9fU) == 1 && U16(preset + 2U) < set)
            set = U16(preset + 2U);
        target = (float)set;
    }
    F32(0x20000ec8U) = target;
    if (target == 0.0f) {
        U32(0x20000eb4U) = 0;
        return;
    }
    uint16_t override = U16(0x20000ea6U);
    if (override) {
        float raw = (float)Thermocouple_GetTargetTemp() / 10.0f;
        U32(0x20000eb4U) = PID_UpdateFromPreset((float)override / 10.0f, raw);
        return;
    }
    target = (float)U16(0x200015c4U) + target;
    float raw = F32(0x20000ec4U);
    float offset = (float)U8(0x20000ed8U + model);
    if ((F32(0x20000ebcU) + offset) + 20.0f < target) {
        target = target - offset;
        F32(0x20000eccU) = target;
    } else {
        float ramp = F32(0x20000eccU);
        if (ramp < target) {
            double step = (double)U8(0x20000ed0U + model) * (1.0 / (double)frequency);
            if (!(10.0f + raw < target)) step = 0.5 * step;
            target = (float)step + ramp;
            F32(0x20000eccU) = target;
        }
    }
    U32(0x20000eb4U) = PID_UpdateFromPreset(target, raw);
}

void Thermocouple_And_PID_Step(void) __attribute__((alias("r128_control_step")));
