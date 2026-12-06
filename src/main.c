/**
 * @file main.c
 * @brief Decompiled main(), FreeRTOS tasks, fan control, and hardware bring-up (v1.28).
 *
 * Addresses:
 *   - 0x080362C8: Task_ControlLoop (priority 3, stack 512)
 *   - 0x080362EC: Task_UI (priority 2, stack 512)
 *   - 0x08036302: Fan_ControlStep
 *   - 0x08036390: Task_InputAndFan (priority 5, stack 128)
 *   - 0x080363C0: Task_Comm (priority 6, stack 128)
 *   - 0x080363D8: main
 *   - 0x080364A2: UI_TickInc
 *   - 0x0803651A: System_AdcAndClockInit
 *   - 0x08036680: UI_PreLoopInit
 */

#include "tc22_hw.h"
#include "usb_debug.h"
#include "usb_protocol.h"
#include "tip_ctrl.h"

#define GPIOC_IDR (*(volatile uint32_t *)0x40011008U)

#define g_ui_tick_cnt       (*(volatile uint32_t *)0x20003ACCU)
#define g_fan_state         ((volatile uint16_t  *)0x20003ADCU) /* [0]=hold_ticks, [1]=duty_pct */
#define g_fan_enabled       (*(volatile uint8_t  *)0x20000572U)
#define g_boot_info         ((volatile uint16_t  *)0x20000560U)
#define g_opt_bytes_ro      (*(volatile uint16_t *)0x1FFFF808U)

/* External subsystem functions */
extern void     Flash_Unlock(void);                                     /* 0x08032ED0 */
extern void     Flash_Lock(void);                                       /* 0x08032EE2 */
extern void     Flash_OptionByteProgram(uint16_t val);                  /* 0x08032FDA */
extern void     Flash_OptionByteRead(uint8_t idx);                      /* 0x08033072 */
extern void     BKP_TamperPinCmd(uint8_t en);
extern void     PWR_BackupAccessCmd(uint8_t en);
extern void     Clock_Init(void);                                       /* 0x08036B08 */
extern void     RCC_APB2PeriphClockCmd(uint32_t periph, uint8_t en);    /* 0x0803060C */
extern void     GPIO_PinRemapConfig(uint32_t remap, uint8_t en);        /* 0x0802F89E */
extern void     NVIC_PriorityGroupConfig(uint32_t grp);                 /* 0x08032190 */
extern void     PB15_AuxInit(void);                                     /* 0x0802F518 */
extern void     Settings_ApplyDefaults(void);                           /* 0x08034710 */
extern void     Hardware_PostInit(void);                                /* 0x0803684A */
extern void     Buzzer_Init(void);                                      /* 0x080309E0 */
extern int32_t  FreeRTOS_CreateTask(void (*fn)(void *), const char *name,
                                    uint16_t stack, void *arg,
                                    uint32_t prio, void *handle);       /* 0x08030A6C */
extern void     FreeRTOS_StartScheduler(void);                          /* 0x08030C90 */
extern void     vTaskDelay(uint32_t ticks);                             /* 0x08030C14 */

/* Task helper calls */
extern void     Control_Init(void);                                     /* 0x0803650C */
extern void     ADC_CalibrateAndInit(void);                             /* 0x0803001C */
extern void     TIM_StartAll(void);                                     /* 0x08031924 */
extern void     TIM0_Init(void);                                        /* 0x0802AD80 -> 0x0802E476 */
extern void     Flash_SaveIfDirty(void);                                /* 0x08032650 */
extern void     Flash_MarkDirty(void);                                  /* 0x08032690 */
extern void     Tool_StateMachine(void);                                /* 0x0802F1FE */
extern void     UI_Dispatch(uint32_t tick);                             /* 0x080366D8 */
extern void     UI_PreInit(void);                                       /* 0x08036680 */
extern void     Encoder_Init(void);                                     /* 0x0802C800 */
extern void     Input_Init(void);                                       /* 0x0802F900 */
extern void     Input_PollKeys(void);                                   /* 0x0802C950 */
extern void     Buzzer_Tick(uint32_t ms);                               /* 0x08030A30 */
extern void     UI_KeyDispatch(uint32_t tick);                          /* 0x080366FC */
extern void     UART_Init(uint32_t baud);                               /* 0x080369B0 */
extern void     UART_PollComm(void);                                    /* 0x08036A2E */
extern void     Fan_SetPWM(uint8_t duty_pct);                           /* 0x0803685A */

/**
 * @brief Temperature- and power-driven cooling fan hysteresis controller.
 * Address: 0x08036302
 */
void Fan_ControlStep(void)
{
    uint16_t hold = g_fan_state[0];
    int16_t mos_dc = g_mos_temp_dc;
    int16_t amb_dc = g_amb_temp_dc;

    /* High power (>60%) on C210/T12 etc. (tip_model==3) or hot MOSFET/ambient */
    if ((g_power_permille >= 601U && g_tip_model_idx == 3U) ||
        (hold == 0U && (mos_dc >= 601 || amb_dc >= 551))) {
        hold = 3000U;
        g_fan_state[1] = 100U;
    } else if (hold == 0U && (mos_dc >= 501 || amb_dc >= 481)) {
        hold = 3000U;
        g_fan_state[1] = 60U;
    } else if (hold == 0U && (mos_dc >= 401 || amb_dc >= 401)) {
        hold = 3000U;
        g_fan_state[1] = 20U;
    }

    g_fan_state[0] = hold;
    if (hold != 0U) {
        Fan_SetPWM((uint8_t)g_fan_state[1]);
        g_fan_state[0] = (uint16_t)(hold - 1U);
    } else {
        Fan_SetPWM(0U);
    }
}

/**
 * @brief FreeRTOS Task: PID control loop, flash save, and tool state machine (2 ms period).
 * Address: 0x080362C8
 */
void Task_ControlLoop(void *arg)
{
    extern void ADC2_Init(void); /* 0x0803650C */
    (void)arg;
    ADC2_Init();
    ADC_CalibrateAndInit();
    TIM_StartAll();
    TIM0_Init();
    tip_ctrl_init();

    for (;;) {
        Flash_SaveIfDirty();
        tip_ctrl_flush_if_dirty();
        usb_bench_pre_state_machine();
        tip_ctrl_pre_state_machine();
        Tool_StateMachine();
        vTaskDelay(2U);
    }
}

/**
 * @brief FreeRTOS Task: Display rendering & UI state machine (2 ms period).
 * Address: 0x080362EC
 */
void Task_UI(void *arg)
{
    (void)arg;
    UI_PreInit();
    for (;;) {
        UI_Dispatch(g_ui_tick_cnt);
        vTaskDelay(2U);
    }
}

/**
 * @brief FreeRTOS Task: Fan control, encoder/button scan, buzzer tick (10 ms period).
 * Address: 0x08036390
 */
void Task_InputAndFan(void *arg)
{
    (void)arg;
    extern void Tool_SensorGpioInit(void);
    Encoder_Init();
    Tool_SensorGpioInit();

    for (;;) {
        if (g_fan_enabled != 0U) {
            Fan_ControlStep();
        }
        Input_PollKeys();
        Buzzer_Tick(10U);
        UI_KeyDispatch(g_ui_tick_cnt);

        /* PC13 is driven by USB VBUS. Start USBD lazily when USB is actually
         * present, so boot does not pay the ~40 ms init and the emulator can
         * run the app without a USB host. The PC13 auto-reset is disabled in
         * v1.32; this is a level detect only. */
        if ((usb_debug_is_initialized() == 0) && ((GPIOC_IDR & 0x2000U) != 0U)) {
            usb_debug_init();
        }
        vTaskDelay(10U);
    }
}

/**
 * @brief FreeRTOS Task: UART / USB serial telemetry & command handler (115200 baud).
 * Address: 0x080363C0
 */
void Task_Comm(void *arg)
{
    (void)arg;
    UART_Init(115200U);

    for (;;) {
        UART_PollComm();
        usb_debug_poll();
        usb_protocol_poll();
        vTaskDelay(1U);
    }
}

/**
 * @brief Increment global UI tick counter.
 * Address: 0x080364A2
 */
void UI_TickInc(void)
{
    g_ui_tick_cnt++;
}

/**
 * @brief Load board/hardware version and calibration metadata from BKP registers.
 * Address: 0x08032190
 */
void Board_InitFromBkp(void)
{
    volatile uint8_t *base = (volatile uint8_t *)0x20000430U;
    volatile uint16_t *bkp = (volatile uint16_t *)0x40006C00U;
    uint16_t dr4 = bkp[0x14U / 2U];

    *(volatile uint16_t *)(base + 0x130U) = bkp[0x08U / 2U]; /* app_ver (0x20000560) */
    *(volatile uint16_t *)(base + 0x132U) = bkp[0x0CU / 2U]; /* hw_ver  (0x20000562) */
    *(volatile uint16_t *)(base + 0x134U) = bkp[0x10U / 2U]; /*         (0x20000564) */
    *(volatile uint16_t *)(base + 0x136U) = (uint16_t)((dr4 & 0x7FFFU) * 10U); /* 0x20000566 */
    *(volatile uint8_t  *)(base + 0x138U) = (uint8_t)(dr4 >> 15);              /* 0x20000568 */
    *(volatile uint8_t  *)(base + 0x139U) = (uint8_t)(bkp[0x18U / 2U] & 1U);   /* 0x20000569 */
    *(volatile uint8_t  *)(base + 0x13AU) = (uint8_t)bkp[0x1CU / 2U];          /* 0x2000056A */
    *(volatile uint8_t  *)(base + 0x13BU) = (uint8_t)bkp[0x20U / 2U];          /* 0x2000056B */

    uint16_t hw_ver = *(volatile uint16_t *)(base + 0x132U);
    if (hw_ver <= 0x0130U) {
        *(volatile uint32_t *)(base + 0x13CU) = (uint32_t)(uintptr_t)"TC22";
        *(volatile uint8_t  *)(base + 0x142U) = 0U;
        *(volatile uint8_t  *)(base + 0x143U) = 0x10U;
    } else {
        *(volatile uint32_t *)(base + 0x13CU) = (uint32_t)(uintptr_t)"HC24";
        *(volatile uint8_t  *)(base + 0x142U) = 1U;
        *(volatile uint8_t  *)(base + 0x143U) = (hw_ver < 0x0136U) ? 0x10U : 0x12U;
    }

    if ((uint16_t)(hw_ver - 0x012CU) >= 0x0014U) {
        extern void RCC_APB1PeriphClockCmd(uint32_t periph, uint8_t en);
        extern void BKP_WriteBackupRegister(uint16_t reg_offset, uint16_t val);
        RCC_APB1PeriphClockCmd(0x18000000U, 1U);
        BKP_TamperPinCmd(1U);
        *(volatile uint32_t *)0x40007000U |= 0x100U;
        BKP_WriteBackupRegister(4U, 2U);
        __asm volatile ("dsb sy");
        *(volatile uint32_t *)0xE000ED0CU =
            (*(volatile uint32_t *)0xE000ED0CU & 0x700U) | 0x05FA0004U;
        __asm volatile ("dsb sy");
        for (;;) {}
    }

    extern void Settings_ResetDefaults(void);
    if (*(const volatile uint32_t *)0x0800B800U == 0x130U) {
        const volatile uint8_t *cal = (const volatile uint8_t *)0x0800B800U;
        *(volatile uint8_t *)(base + 0x141U) = 0U;
        for (uint32_t i = 0U; i < 0x130U; i++) {
            base[i] = cal[i];
        }

        /* v1.31 non-destructive settings migration. Flash blocks written by
         * stock v1.28 (or the v1.29/v1.30 binary patches) predate the new
         * Theme + Scalding defaults. Preserve every calibration, PID, DTC,
         * PIN and setpoint byte and adopt the two new defaults exactly once,
         * keyed on the migration marker at +0x13 (a byte stock never writes). */
        if (base[0x13U] != 0x31U) {
            base[0x10U] = (uint8_t)((base[0x10U] & 0xF0U) | 0x81U);
            base[0x13U] = 0x31U;
            Flash_MarkDirty();
        }
    } else {
        Settings_ResetDefaults();
    }
}

/**
 * @brief Firmware entry point after Reset_Handler / SystemInit.
 * Address: 0x080363D8
 */
int main(void)
{
    if (g_opt_bytes_ro == 0xFFFFU) {
        extern void Flash_EraseOptionBytes(void);
        Flash_Unlock();
        Flash_EraseOptionBytes();
        Flash_OptionByteProgram(0x0FFFU);
        Flash_OptionByteRead(1U);
        Flash_Lock();
    }

    Clock_Init();
    RCC_APB2PeriphClockCmd(1U, 1U);
    GPIO_PinRemapConfig(0x00300200U, 1U); /* Disable JTAG, keep SWD */
    BKP_TamperPinCmd(1U);                 /* PWR_BackupAccessCmd(ENABLE) @ 0x08032EA0 */
    extern void RCC_LSEConfig(uint8_t state); /* 0x0803055E */
    RCC_LSEConfig(0U);
    PWR_BackupAccessCmd(0U);              /* BKP_TamperPinCmd(DISABLE) @ 0x08032E5C */
    BKP_TamperPinCmd(0U);                 /* PWR_BackupAccessCmd(DISABLE) @ 0x08032EA0 */
    Board_InitFromBkp();
    extern void BKP_ClockEnable(void); /* 0x08036B8E */
    BKP_ClockEnable();
    PB15_AuxInit();
    Settings_ApplyDefaults();
    Hardware_PostInit();
    Buzzer_Init();

    FreeRTOS_CreateTask(Task_UI,          "vPanel",        512U, (void *)0, 2U, (void *)0x20003AD8U);
    FreeRTOS_CreateTask(Task_InputAndFan, "vKey",          128U, (void *)0, 5U, (void *)0);
    FreeRTOS_CreateTask(Task_ControlLoop, "main",          512U, (void *)0, 3U, (void *)0);
    FreeRTOS_CreateTask(Task_Comm,        "communication", 128U, (void *)0, 6U, (void *)0);

    FreeRTOS_StartScheduler();
    for (;;) {
    }
}
