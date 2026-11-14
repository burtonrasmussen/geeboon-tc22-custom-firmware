/**
 * @file input.c
 * @brief Decompiled hardware key/button polling and debounce state machine (v1.28).
 *
 * Addresses:
 *   - 0x0802C950: Input_PollKeys
 *   - 0x0802CA38: Input_ReadKeyEvent
 *   - 0x0802CA56: Input_ConsumePressFlag
 */

#include "tc22_hw.h"

#define GPIOA_BASE  0x40010800U
#define GPIOB_BASE  0x40010C00U

typedef struct {
    uint8_t  event_ready;    /* +0x00: 0=short-release, 1=long-press */
    uint8_t  key_code;       /* +0x01: bitmask of pressed keys */
    uint8_t  press_done;     /* +0x02: 2 when event latched */
    uint8_t  pad_03[2];      /* +0x03..0x04 */
    uint8_t  raw_bits;       /* +0x05: current debounced GPIO bits */
    uint8_t  pad_06[3];      /* +0x06..0x08 */
    uint8_t  prev_bits;      /* +0x09: previous scan bits */
    uint16_t pad_0a;         /* +0x0A */
    uint16_t hold_ticks;     /* +0x0C: long-press threshold = 100 ticks */
} tc22_input_state_t;

#define g_input            (*(volatile tc22_input_state_t *)0x20003AACU)
#define g_ext_keys_enabled (*(volatile uint8_t *)0x20000572U)

extern uint8_t GPIO_ReadInputDataBit(uint32_t gpio_base, uint16_t pin); /* 0x0802F870 */
extern void    OS_EnterCritical(void);                                  /* 0x080308A6 */
extern void    OS_ExitCritical(void);                                   /* 0x080308BE */
extern void    Buzzer_Beep(uint8_t ms);                                 /* 0x080309F0 */
extern void    Input_DispatchEncoder(void);                             /* 0x0802C8D8 */

/**
 * @brief Scan PA15 (encoder switch) and optional PB12..PB14 keys, detect short/long press.
 * Address: 0x0802C950
 */
void Input_PollKeys(void)
{
    uint8_t pa15 = GPIO_ReadInputDataBit(GPIOA_BASE, 0x8000U);
    g_input.raw_bits = (uint8_t)((g_input.raw_bits & 0xFEU) | (pa15 == 0U ? 1U : 0U));

    if (g_ext_keys_enabled != 0U) {
        uint8_t b14 = GPIO_ReadInputDataBit(GPIOB_BASE, 0x4000U);
        g_input.raw_bits = (uint8_t)((g_input.raw_bits & 0xFDU) | (b14 == 0U ? 2U : 0U));
        uint8_t b13 = GPIO_ReadInputDataBit(GPIOB_BASE, 0x2000U);
        g_input.raw_bits = (uint8_t)((g_input.raw_bits & 0xFBU) | (b13 == 0U ? 4U : 0U));
        uint8_t b12 = GPIO_ReadInputDataBit(GPIOB_BASE, 0x1000U);
        g_input.raw_bits = (uint8_t)((g_input.raw_bits & 0xF7U) | (b12 == 0U ? 8U : 0U));
    }

    /* Short-press release detection */
    if (g_input.raw_bits == 0U && g_input.prev_bits != 0U && g_input.hold_ticks < 100U) {
        OS_EnterCritical();
        g_input.key_code = g_input.prev_bits;
        g_input.event_ready = 0U;
        g_input.press_done = 2U;
        OS_ExitCritical();
        Buzzer_Beep(40U);
    }

    /* Long-press detection at 100 ticks */
    if (g_input.raw_bits != 0U) {
        if (g_input.prev_bits == g_input.raw_bits) {
            if (g_input.hold_ticks == 100U) {
                OS_EnterCritical();
                g_input.key_code = g_input.prev_bits;
                g_input.event_ready = 1U;
                OS_ExitCritical();
                Buzzer_Beep(30U);
                g_input.press_done = 2U;
            }
            if (g_input.hold_ticks <= 100U) {
                g_input.hold_ticks++;
            }
        }
    } else {
        g_input.hold_ticks = 0U;
    }

    g_input.prev_bits = g_input.raw_bits;
    Input_DispatchEncoder();
}

/**
 * @brief Pop latched key event into caller buffer [event_type, key_code].
 * Address: 0x0802CA38
 */
void Input_ReadKeyEvent(uint8_t out[2])
{
    OS_EnterCritical();
    out[1] = g_input.key_code;
    out[0] = g_input.event_ready;
    g_input.event_ready = 0U;
    g_input.key_code = 0U;
    OS_ExitCritical();
}

/**
 * @brief Return and clear press_done flag; optionally clear pending key event.
 * Address: 0x0802CA56
 */
uint8_t Input_ConsumePressFlag(uint8_t clear_key)
{
    OS_EnterCritical();
    if (clear_key != 0U) {
        g_input.event_ready = 0U;
        g_input.key_code = 0U;
    }
    uint8_t done = g_input.press_done;
    g_input.press_done = 0U;
    OS_ExitCritical();
    return done;
}

/**
 * @brief Initialize rotary encoder and key GPIO inputs (PB6/PB7/PB5).
 * Address: 0x0802F900
 */
void Input_Init(void)
{
    extern void Tool_SensorGpioInit(void);
    Tool_SensorGpioInit();
}
