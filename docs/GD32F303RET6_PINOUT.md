# GD32F303RET6 (LQFP64) pinout and TC22 usage

**Board:** TC22 `26132` / `20240708`  
**MCU:** GD32F303RET6, LQFP64, Cortex-M4F, 512 KB flash, 64 KB SRAM  
**Sources:** GD32F303xx datasheet Rev2.0, Figure 2-4 / Table 2-6; TC22 v1.31 reconstructed firmware; v1.32 USB branch.  
**Diagram:** [gd32f303ret6_pinout.svg](gd32f303ret6_pinout.svg) / [gd32f303ret6_pinout.png](gd32f303ret6_pinout.png)

![GD32F303RET6 LQFP64 pinout](gd32f303ret6_pinout.png)

## Key finding: PC13 is the boot/reset trigger

`Encoder_Init()` configures **PC13** as an input with pull-down.
`Input_DispatchEncoder()` (called from the 10 ms input task) increments a
counter while PC13 is high; at **101 ticks (~1.01 s)** it writes
`SCB->AIRCR = SYSRESETREQ`, resetting the MCU. The bootloader then runs and,
with USB VBUS present, stays in `GEEBOON-MSD`.

That matches the observed behavior exactly:

- wall charger / normal USB (VBUS) → PC13 high → reset after ~1 s → `USB OK`;
- data-only cable (no VBUS) → PC13 low → no reset, app keeps running.

So the VBUS reset is **firmware-controlled**, not a hardware reset. To use the
app's USBFS peripheral, condition or remove this PC13 reset path (or require a
long deliberate button hold) while keeping the power-off + USB bootloader
recovery path. The USBFS controller itself is correct for the F303.

## Summary

| Category | Pins |
|---|---|
| Used by the app | 37 |
| PC13 boot/reset | 1 |
| Reserved (USB/SWD) | 4 (PA11, PA12, PA13, PA14) |
| Free / no app use | 3 (PA8, PB10, PC12) |
| Configured but no consumer | 1 (PB5) |
| Oscillator pins, free if unpopulated | 4 (PC14, PC15, PD0, PD1) |
| BOOT1 strap | 1 (PB2) |
| Power / ground | 11 |
| NRST / BOOT0 | 2 |

## Full pin table

| Pin | Name | TC22 use | Notes / alternate functions |
|---:|---|---|---|
| 1 | VBAT | VBAT | Backup supply |
| 2 | PC13 | Boot/reset detect | PC13/TAMPER-RTC; high >= 101 ticks -> NVIC reset |
| 3 | PC14 | — | PC14/OSC32IN; LSE disabled (free if no 32k crystal) |
| 4 | PC15 | — | PC15/OSC32OUT; LSE disabled (free if no 32k crystal) |
| 5 | PD0 | — | PD0/OSCIN; HSE disabled, HSI used (free if no crystal; remap PD0) |
| 6 | PD1 | — | PD1/OSCOUT; HSE disabled (free if no crystal; remap PD1) |
| 7 | NRST | Reset | NRST |
| 8 | PC0 | LCD D0 | PC0 / ADC012_IN10 |
| 9 | PC1 | LCD D1 | PC1 / ADC012_IN11 |
| 10 | PC2 | LCD D2 | PC2 / ADC012_IN12 |
| 11 | PC3 | LCD D3 | PC3 / ADC012_IN13 |
| 12 | VSSA | VSSA | Analog ground |
| 13 | VDDA | VDDA | Analog supply |
| 14 | PA0 | ADC3 analog | PA0/WKUP / ADC012_IN0 / TIMER1_CH0 |
| 15 | PA1 | ADC2 analog | PA1 / ADC012_IN1 / USART1_RTS |
| 16 | PA2 | ADC1 analog | PA2 / ADC012_IN2 / USART1_TX |
| 17 | PA3 | ADC3 analog | PA3 / ADC012_IN3 / USART1_RX |
| 18 | VSS_4 | VSS | Ground |
| 19 | VDD_4 | VDD | Supply |
| 20 | PA4 | ADC1 analog | PA4 / ADC01_IN4 / SPI0_NSS / DAC_OUT0 |
| 21 | PA5 | ADC2 analog | PA5 / ADC01_IN5 / SPI0_SCK / DAC_OUT1 |
| 22 | PA6 | ADC2 analog | PA6 / ADC01_IN6 / TIMER2_CH0 / SPI0_MISO |
| 23 | PA7 | ADC2 analog | PA7 / ADC01_IN7 / TIMER2_CH1 / SPI0_MOSI |
| 24 | PC4 | LCD D4 | PC4 / ADC01_IN14 |
| 25 | PC5 | LCD D5 | PC5 / ADC01_IN15 |
| 26 | PB0 | Tip-ID divider power | PB0 output high; ADC01_IN8 / TIMER2_CH2 |
| 27 | PB1 | Heater gate | PB1 push-pull; ADC01_IN9 / TIMER2_CH3 |
| 28 | PB2 | — (BOOT1) | PB2/BOOT1 strap; avoid as GPIO |
| 29 | PB10 | — | I2C1_SCL / USART2_TX / TIMER1_CH2 remap |
| 30 | PB11 | Fan PWM | TIM2_CH4 full remap |
| 31 | VSS_1 | VSS | Ground |
| 32 | VDD_1 | VDD | Supply |
| 33 | PB12 | Key input | Input floating; no explicit init; SPI1_NSS/USART2_CK |
| 34 | PB13 | Key input | Input pull-up; SPI1_SCK/USART2_CTS |
| 35 | PB14 | Key input | Input pull-up; SPI1_MISO/USART2_RTS |
| 36 | PB15 | Aux/power enable | Output; active level by hw_ver; SPI1_MOSI |
| 37 | PC6 | LCD D6 | PC6 / I2S1_MCK / TIMER7_CH0 / SDIO_D6 |
| 38 | PC7 | LCD D7 | PC7 / I2S2_MCK / TIMER7_CH1 / SDIO_D7 |
| 39 | PC8 | Tool/error output | Open-drain output; net not documented |
| 40 | PC9 | Buzzer PWM | TIM8_CH4 |
| 41 | PA8 | — | USART0_CK / TIMER0_CH0 / CK_OUT0 / CTC_SYNC |
| 42 | PA9 | USART1 TX | PA9 / USART0_TX / TIMER0_CH1 |
| 43 | PA10 | USART1 RX | PA10 / USART0_RX / TIMER0_CH2 |
| 44 | PA11 | USB D- (parked) | USBDM / USART0_CTS / CAN0_RX / TIMER0_CH3 |
| 45 | PA12 | USB D+ (parked) | USBDP / USART0_RTS / CAN0_TX / TIMER0_ETI |
| 46 | PA13 | SWDIO | SWD debug; JTMS |
| 47 | VSS_2 | VSS | Ground |
| 48 | VDD_2 | VDD | Supply |
| 49 | PA14 | SWCLK | SWD debug; JTCK |
| 50 | PA15 | Key input | Input pull-up; JTDI / TIMER1_CH0 remap |
| 51 | PC10 | Encoder A | Input pull-up; UART3_TX / SDIO_D2 |
| 52 | PC11 | Encoder B | Input pull-up; UART3_RX / SDIO_D3 |
| 53 | PC12 | — | UART4_TX / SDIO_CK / USART2_CK remap / SPI2_MOSI |
| 54 | PD2 | LCD WR | PD2 / TIMER2_ETI / SDIO_CMD / UART4_RX |
| 55 | PB3 | LCD RS | Freed from JTDO; SPI2_SCK / TIMER1_CH1 remap |
| 56 | PB4 | LCD CS | Freed from NJTRST; SPI2_MISO / TIMER2_CH0 remap |
| 57 | PB5 | PB5 input | Float input configured; no consumer found; I2C0_SMBA/SPI2_MOSI |
| 58 | PB6 | Tilt sensor | Input; I2C0_SCL / TIMER3_CH0 |
| 59 | PB7 | Stand switch | Input; I2C0_SDA / TIMER3_CH1 |
| 60 | BOOT0 | BOOT0 | Boot strap |
| 61 | PB8 | Aux output | Push-pull output; TIMER3_CH2 / SDIO_D4 |
| 62 | PB9 | Backlight PWM | TIM4_CH4 |
| 63 | VSS_3 | VSS | Ground |
| 64 | VDD_3 | VDD | Supply |

## Free and conditional pins

### Clean free pins

| Pin | MCU pin | Alternate functions |
|---:|---|---|
| 41 | PA8 | USART0_CK, TIMER0_CH0, CK_OUT0, CTC_SYNC |
| 29 | PB10 | I2C1_SCL, USART2_TX, TIMER1_CH2 (remap) |
| 53 | PC12 | UART4_TX, SDIO_CK, USART2_CK (remap), SPI2_MOSI (remap) |

These are not configured by the app and have no board function in the source.
PA8 is the cleanest single pin; PB10 and PC12 are also good.

### Conditional / reserved

- **PB5 (pin 57):** configured as a floating input but no consumer was found.
  Trace the net before using it. Alternate: I2C0_SMBA, SPI2_MOSI, SPI0_MOSI,
  TIMER2_CH1 (remap).
- **PB2 / BOOT1 (pin 28):** boot strap. It can be a GPIO, but the BOOT1 level
  at reset affects the boot mode. Avoid unless the boot strategy is understood.
- **PC14/PC15 (pins 3/4):** OSC32IN/OSC32OUT. LSE is disabled in firmware, so
  they are free **if no 32.768 kHz crystal is fitted**.
- **PD0/PD1 (pins 5/6):** OSCIN/OSCOUT. HSE is disabled (HSI is used), so they
  are free **if no HSE crystal is fitted**; the datasheet lists PD0/PD1 remap.
- **PA11/PA12 (pins 44/45):** USB FS D-/D+. Reserved for the USB debug work;
  if abandoned, alternates include USART0_CTS/CAN0_RX/TIMER0_CH3 and
  USART0_RTS/CAN0_TX/TIMER0_ETI.
- **PA13/PA14 (pins 46/49):** SWDIO/SWCLK. Keep for debug/SWD.
- **PC13 (pin 2):** boot/reset detect. Keep until the app-USB boot strategy is
  changed; it is also TAMPER-RTC.

## Firmware evidence

- `src/hal_drivers.c` — `Encoder_Init()`: PC13 input pull-down; PC8 output;
  PA15/PB13/PB14 inputs; PC10/PC11 encoder.
- `src/hal_drivers.c` — `Input_DispatchEncoder()`: PC13 high for 101 ticks →
  `SCB_AIRCR` system reset.
- `src/lcd.c` — PC0..PC7 data; PB3 RS; PB4 CS; PD2 WR.
- `src/comm.c` — PA9/PA10 USART1; TIM2 CH4 fan (PB11 via full remap).
- `src/buzzer.c` — PC9 TIM8_CH4 buzzer; PB11 fan GPIO (misnamed function).
- `src/ui_main.c` — PB9 TIM4_CH4 backlight.
- `src/heater_pwm.c` — PB1 heater gate; TIM3 PWM.
- `src/adc_cal.c` — PA1/2/4/5/6/7 analog; PB0 tip-ID power; PB6 tilt; PB7 stand;
  PB8 output; PB5 input.
- `src/tool_state.c` — PB15 aux/power; PC8 tool/error output.
- `src/main.c` — PA13/PA14 SWD kept; JTAG disabled.
- `src/usb/usb_debug.c` (v1.32, parked) — PA11/PA12 USBFS.

## Caveats

- This is an audit of the reconstructed v1.31 app and the parked v1.32 USB
  branch. Unrecovered stock code or board wiring can still own a pin; verify
  the net before repurposing.
- PC13 is inferred from firmware behavior; tracing PC13 to USB VBUS (or the
  boot button) will confirm the exact trigger.
- `PB8` and `PC8` are used as outputs but their board nets are not documented
  in the source; do not repurpose without tracing.
- `PB5` is configured but has no consumer in the source; treat it as
  conditional, not clean-free.
