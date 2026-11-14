/**
 * @file comm.c
 * @brief Decompiled USART1 + DMA serial/USB communication and TIM2 fan PWM init (v1.28).
 *
 * Addresses:
 *   - 0x0803679C: Fan_TimerInit (TIM2 @ 0x40000000)
 *   - 0x0803684A: Hardware_PostInit
 *   - 0x0803685A: Fan_SetPWM
 *   - 0x08036894: USART1_Init
 *   - 0x08036930: USART1_DmaInit
 *   - 0x080369B0: UART_Init
 *   - 0x080369C0: UART_SendDma
 *   - 0x080369F0: UART_CheckRxIdle
 *   - 0x08036A2E: UART_PollComm
 */

#include "tc22_hw.h"
#include <stddef.h>

#define TIM2_BASE           0x40000000U
#define GPIOA_BASE          0x40010800U
#define USART1_BASE         0x40013800U
#define DMA1_CH4_BASE       0x40020044U /* USART1_TX */
#define DMA1_CH5_BASE       0x40020058U /* USART1_RX */

#define UART_BUF_SIZE       128U
#define g_uart_tx_buf       ((uint8_t *)0x20003980U)
#define g_uart_rx_buf       ((uint8_t *)0x20003A00U)
#define g_fan_tim_arr       (*(volatile uint16_t *)0x20003ABAU)
#define g_uart_rx_last_tick (*(volatile uint32_t *)0x20003ABCU)
#define g_uart_rx_last_len  (*(volatile uint32_t *)0x20003AC0U)
#define g_ui_tick_cnt       (*(volatile uint32_t *)0x20003ACCU)

extern void     RCC_APB2PeriphClockCmd(uint32_t periph, uint8_t en);    /* 0x0803060C */
extern void     RCC_APB1PeriphClockCmd(uint32_t periph, uint8_t en);    /* 0x08030620 */
extern void     RCC_AHBPeriphClockCmd(uint32_t periph, uint8_t en);     /* 0x080305F8 */
extern void     GPIO_PinRemapConfig(uint32_t remap, uint8_t en);        /* 0x0802F89E */
extern void     GPIO_Init(uint32_t gpio_base, const void *cfg);         /* 0x0802F7B4 */
extern void     TIM_TimeBaseInit(uint32_t tim, const void *cfg);        /* 0x08031658 */
extern void     TIM_Cmd(uint32_t tim, uint8_t en);                      /* 0x08031832 */
extern void     TIM_CtrlPWMOutputs(uint32_t tim, uint8_t en);           /* 0x0803184A */
extern void     TIM_ARRPreloadConfig(uint32_t tim, uint8_t en);         /* 0x08031880 */
extern void     TIM_SetCCR4(uint32_t tim, uint16_t ccr4);               /* 0x080318D0 */
extern void     DMA_DeInit(uint32_t ch);                                /* 0x0803293C */
extern void     DMA_Init(uint32_t ch, const void *cfg);                 /* 0x08032A2C */
extern void     DMA_Cmd(uint32_t ch, uint8_t en);                       /* 0x08032A76 */
extern void     DMA_SetCurrDataCounter(uint32_t ch, uint16_t len);      /* 0x08032A8E */
extern uint16_t DMA_GetCurrDataCounter(uint32_t ch);                    /* 0x08032A92 */
typedef struct {
    uint8_t  *buf;
    uint16_t  len;
    uint16_t  cap;
} comm_tx_ctx_t;

extern void     RCC_GetClocksFreq(uint32_t *clocks);                    /* 0x0803057A */
extern void     NVIC_PriorityGroupConfig(uint32_t grp);                 /* 0x08032104 */
extern void     NVIC_SetVectorTable(uint32_t base, uint32_t off);       /* 0x08032168 */
extern void     Settings_ResetDefaults(void);                           /* 0x080322B8 */
extern void     Flash_MarkDirty(void);                                  /* 0x08032690 */
extern void     BKP_WriteBackupRegister(uint16_t reg, uint16_t val);    /* 0x08032E62 */
extern const char *Comm_StrChr(const char *s, int32_t ch);         /* 0x08030F70 */
extern void     USART_DeInit(uint32_t usart);                           /* 0x08036CA0 */
extern void     USART_Init(uint32_t usart, const void *cfg);            /* 0x08036D30 */
extern void     USART_Cmd(uint32_t usart, uint8_t en);                  /* 0x08036DF0 */
extern void     USART_DMACmd(uint32_t usart, uint16_t req, uint8_t en); /* 0x08036E08 */
extern void     USART_ClearFlag(uint32_t usart, uint16_t flag);         /* 0x08036E18 */
extern void     Buzzer_TimerInit(void);                                 /* 0x08036770 */

void Comm_HandleFrame(const uint8_t *rx, uint16_t rx_len,
                      comm_tx_ctx_t *tx, uint8_t echo_mode);

/**
 * @brief Set cooling fan PWM duty cycle (0..100%) on TIM2 CH4.
 * Address: 0x0803685A
 */
void Fan_SetPWM(uint8_t duty_pct)
{
    int32_t prod = (int32_t)(((uint32_t)g_fan_tim_arr - 1U) * (uint32_t)duty_pct);
    uint16_t ccr = (uint16_t)(prod / 100);
    TIM_SetCCR4(TIM2_BASE, ccr);
}

/**
 * @brief Initialize TIM2 for fan PWM and call buzzer timer init.
 * Address: 0x0803684A (inlines Fan_TimerInit @ 0x0803679C)
 */
void Hardware_PostInit(void)
{
    extern void TIM_TimeBaseInit(uint32_t tim_base, const void *cfg);
    extern void TIM_OC4Init(uint32_t tim_base, const void *cfg);
    struct {
        uint16_t prescaler;
        uint16_t counter_mode;
        uint16_t period;
        uint16_t clock_div;
        uint8_t  rep_counter;
    } tb_cfg;
    struct {
        uint16_t oc_mode;
        uint16_t out_state;
        uint16_t out_nstate;
        uint16_t pulse;
        uint16_t oc_polarity;
        uint16_t oc_npolarity;
        uint16_t oc_idle;
        uint16_t oc_nidle;
    } oc_cfg;

    GPIO_PinRemapConfig(0x00180200U, 1U);
    g_fan_tim_arr = 75U;
    RCC_APB1PeriphClockCmd(1U, 1U);
    tb_cfg.prescaler    = 0x78U;
    tb_cfg.counter_mode = 0U;
    tb_cfg.period       = g_fan_tim_arr;
    tb_cfg.clock_div    = 0U;
    tb_cfg.rep_counter  = 0U;
    TIM_TimeBaseInit(TIM2_BASE, &tb_cfg);

    uint16_t hw_ver = *(volatile uint16_t *)0x20000562U;
    oc_cfg.oc_mode      = (hw_ver < 0x0136U) ? 0x0060U : 0x0070U;
    oc_cfg.out_state    = 1U;
    oc_cfg.out_nstate   = 4U;
    oc_cfg.oc_polarity  = 0U;
    oc_cfg.oc_npolarity = 8U;
    oc_cfg.oc_idle      = 0x0100U;
    oc_cfg.oc_nidle     = 0U;
    TIM_ARRPreloadConfig(TIM2_BASE, 1U);
    oc_cfg.pulse        = (uint16_t)(g_fan_tim_arr - 1U);
    TIM_OC4Init(TIM2_BASE, &oc_cfg);
    TIM_Cmd(TIM2_BASE, 1U);
    TIM_CtrlPWMOutputs(TIM2_BASE, 1U);
    Buzzer_TimerInit();
}

/**
 * @brief Initialize USART1 (PA9 TX, PA10 RX) and DMA1 Ch4/Ch5.
 * Address: 0x080369B0 (USART1_Init @ 0x08036894 + USART1_DmaInit @ 0x08036930)
 */
void UART_Init(uint32_t baud)
{
    struct {
        uint16_t pin;
        uint8_t  speed;
        uint8_t  mode;
    } gpio;
    struct {
        uint32_t baud;
        uint16_t word_len;
        uint16_t stop_bits;
        uint16_t parity;
        uint16_t mode;
        uint16_t hw_flow;
    } usart_cfg;
    struct {
        uint32_t periph_addr;
        uint32_t mem_addr;
        uint32_t dir;
        uint32_t buf_size;
        uint32_t periph_inc;
        uint32_t mem_inc;
        uint32_t periph_size;
        uint32_t mem_size;
        uint32_t mode;
        uint32_t prio;
        uint32_t m2m;
    } dma_cfg;

    RCC_APB2PeriphClockCmd(0x0021U, 1U); /* Stock 0x0803689C: movs r0, #0x21 */
    RCC_APB2PeriphClockCmd(0x4000U, 1U); /* USART1 */

    gpio.pin   = 0x0200U; /* PA9 TX: AF_PP 50 MHz */
    gpio.speed = 3U;
    gpio.mode  = 0x18U;
    GPIO_Init(GPIOA_BASE, &gpio);

    gpio.pin   = 0x0400U; /* PA10 RX: IN_FLOATING */
    gpio.speed = 3U;
    gpio.mode  = 0x04U;
    GPIO_Init(GPIOA_BASE, &gpio);

    USART_DeInit(USART1_BASE);
    usart_cfg.baud      = baud;
    usart_cfg.word_len  = 0U;
    usart_cfg.stop_bits = 0U;
    usart_cfg.parity    = 0U;
    usart_cfg.mode      = 0x0CU; /* TE | RE */
    usart_cfg.hw_flow   = 0U;
    USART_Init(USART1_BASE, &usart_cfg);
    USART_Cmd(USART1_BASE, 1U);
    USART_DMACmd(USART1_BASE, 0x40U, 1U); /* DMAR */
    USART_DMACmd(USART1_BASE, 0x80U, 1U); /* DMAT */
    USART_Cmd(USART1_BASE, 1U);

    RCC_AHBPeriphClockCmd(1U, 1U); /* DMA1 */

    /* DMA1 Ch4: USART1_TX (M2P) */
    DMA_DeInit(DMA1_CH4_BASE);
    dma_cfg.periph_addr = USART1_BASE + 0x04U;
    dma_cfg.mem_addr    = (uint32_t)(uintptr_t)g_uart_tx_buf;
    dma_cfg.dir         = 0x0010U;
    dma_cfg.buf_size    = 0U;
    dma_cfg.periph_inc  = 0U;
    dma_cfg.mem_inc     = 0x0080U;
    dma_cfg.periph_size = 0U;
    dma_cfg.mem_size    = 0U;
    dma_cfg.mode        = 0U;
    dma_cfg.prio        = 0x2000U;
    dma_cfg.m2m         = 0U;
    DMA_Init(DMA1_CH4_BASE, &dma_cfg);

    /* DMA1 Ch5: USART1_RX (P2M) */
    DMA_DeInit(DMA1_CH5_BASE);
    dma_cfg.mem_addr    = (uint32_t)(uintptr_t)g_uart_rx_buf;
    dma_cfg.dir         = 0U;
    dma_cfg.buf_size    = UART_BUF_SIZE;
    dma_cfg.prio        = 0x3000U;
    DMA_Init(DMA1_CH5_BASE, &dma_cfg);
    DMA_Cmd(DMA1_CH5_BASE, 1U);
}

/**
 * @brief Transmit `len` bytes from g_uart_tx_buf over USART1 TX DMA.
 * Address: 0x080369C0
 */
void UART_SendDma(uint16_t len)
{
    while (DMA_GetCurrDataCounter(DMA1_CH4_BASE) != 0U) {
    }
    DMA_Cmd(DMA1_CH4_BASE, 0U);
    DMA_SetCurrDataCounter(DMA1_CH4_BASE, len);
    DMA_Cmd(DMA1_CH4_BASE, 1U);
}

/**
 * @brief Return received byte count once RX DMA has been idle for >= 5 ticks.
 * Address: 0x080369F0
 */
uint16_t UART_CheckRxIdle(void)
{
    uint16_t rx_len = (uint16_t)(UART_BUF_SIZE - DMA_GetCurrDataCounter(DMA1_CH5_BASE));
    if (rx_len == 0U) {
        return 0U;
    }
    if (g_uart_rx_last_len != rx_len) {
        g_uart_rx_last_tick = g_ui_tick_cnt;
        g_uart_rx_last_len = rx_len;
        USART_ClearFlag(USART1_BASE, 0x10U);
        return 0U;
    }
    if (g_uart_rx_last_tick < (g_ui_tick_cnt - 5U)) {
        return rx_len;
    }
    return 0U;
}

/**
 * @brief Poll USART1 RX DMA and dispatch incoming command/telemetry frames.
 * Address: 0x08036A2E
 */
void UART_PollComm(void)
{
    uint16_t rx_len = UART_CheckRxIdle();
    if (rx_len == 0U) {
        return;
    }
    DMA_Cmd(DMA1_CH5_BASE, 0U);
    DMA_SetCurrDataCounter(DMA1_CH5_BASE, UART_BUF_SIZE);
    DMA_Cmd(DMA1_CH5_BASE, 1U);

    comm_tx_ctx_t tx_ctx = { g_uart_tx_buf, 0U, (uint16_t)UART_BUF_SIZE };
    Comm_HandleFrame(g_uart_rx_buf, rx_len, &tx_ctx, 1U);
    UART_SendDma(tx_ctx.len);
}

/* Clock_Init is supplied by reconstruction/clock128.c. */

/**
 * @brief Write bootloader/IAP magic value to Backup Register DR1.
 * Address: 0x08036B70
 */
void BKP_WriteBootFlag(uint16_t val)
{
    *(volatile uint32_t *)0x40007000U |= 0x100U; /* PWR->CR |= DBP */
    BKP_WriteBackupRegister(4U, val);
    *(volatile uint32_t *)0x40007000U &= ~0x100U;
}

/**
 * @brief Enable PWR and BKP peripheral clocks on APB1.
 * Address: 0x08036B8E
 */
void BKP_ClockEnable(void)
{
    RCC_APB1PeriphClockCmd(0x18000000U, 1U);
}

/**
 * @brief Append a NUL-terminated string into comm_tx_ctx_t if capacity allows.
 * Address: 0x08036FA0
 */
uint8_t Comm_AppendTx(comm_tx_ctx_t *tx, const char *str)
{
    while (*str != '\0') {
        if ((int32_t)tx->len >= (int32_t)(tx->cap - 1U)) {
            return 0U;
        }
        tx->buf[tx->len++] = (uint8_t)*str++;
    }
    tx->buf[tx->len] = '\0';
    return 1U;
}

/**
 * @brief Append raw byte slice into comm_tx_ctx_t if capacity allows.
 * Address: 0x0803701C
 */
uint8_t Comm_AppendTxBytes(comm_tx_ctx_t *tx, const uint8_t *src, uint16_t count)
{
    for (uint16_t i = 0U; i < count; i++) {
        if ((int32_t)tx->len >= (int32_t)(tx->cap - 1U)) {
            return 0U;
        }
        tx->buf[tx->len++] = src[i];
    }
    tx->buf[tx->len] = '\0';
    return 1U;
}

/**
 * @brief Compare up to n bytes of two strings (strncmp).
 * Address: 0x080371E4
 */
int32_t Comm_MatchPrefix(const char *a, const char *b, uint32_t n)
{
    for (uint32_t i = 0U; i < n; i++) {
        uint8_t ca = (uint8_t)a[i];
        uint8_t cb = (uint8_t)b[i];
        if (ca != cb) {
            return (ca < cb) ? -1 : 1;
        }
        if (ca == '\0') {
            return 0;
        }
    }
    return 0;
}

/**
 * @brief Substring search helper using Comm_StrChr loop.
 * Address: 0x0803720C
 */
const char *Comm_FindStr(const char *haystack, const char *needle)
{
    if (!haystack || !needle) {
        return NULL;
    }
    uint8_t first = (uint8_t)needle[0];
    if (first == '\0') {
        return haystack;
    }
    const char *cur = haystack;
    for (;;) {
        const char *hit = Comm_StrChr(cur, (int32_t)first);
        if (hit == NULL) {
            return NULL;
        }
        const char *h = hit;
        const char *n = needle;
        for (;;) {
            n++;
            if (*n == '\0') {
                return hit;
            }
            h++;
            if (*h != *n) {
                cur = hit + 1;
                break;
            }
        }
    }
}

/**
 * @brief Dispatch a single AT-style command token (`sysrst`, `iapmode`, `init`, `psave`, `call`).
 * Address: 0x080370BC
 */
void Comm_DispatchCmd(const char *cmd, comm_tx_ctx_t *tx)
{
    if (Comm_FindStr(cmd + 4, "sysrst") != NULL) {
        Comm_AppendTx(tx, "SET_SUCC!;\r\n");
        __asm volatile ("dsb sy");
        *(volatile uint32_t *)0xE000ED0CU =
            (*(volatile uint32_t *)0xE000ED0CU & 0x700U) | 0x05FA0004U;
        __asm volatile ("dsb sy");
        for (;;) {}
    }
    if (Comm_FindStr(cmd + 4, "update") != NULL) {
        BKP_WriteBootFlag(0xEEEEU);
        __asm volatile ("dsb sy");
        *(volatile uint32_t *)0xE000ED0CU =
            (*(volatile uint32_t *)0xE000ED0CU & 0x700U) | 0x05FA0004U;
        __asm volatile ("dsb sy");
        for (;;) {}
    }
    if (Comm_FindStr(cmd + 4, "iapmenu") != NULL) {
        BKP_WriteBootFlag(0x5555U);
        __asm volatile ("dsb sy");
        *(volatile uint32_t *)0xE000ED0CU =
            (*(volatile uint32_t *)0xE000ED0CU & 0x700U) | 0x05FA0004U;
        __asm volatile ("dsb sy");
        for (;;) {}
    }
    if (Comm_FindStr(cmd + 4, "deinit") != NULL) {
        Comm_AppendTx(tx, "SET_SUCC!;\r\n");
        Settings_ResetDefaults();
        return;
    }
    if (Comm_FindStr(cmd, "psave") != NULL) {
        Comm_AppendTx(tx, "SET_SUCC!;\r\n");
        Flash_MarkDirty();
        return;
    }
    Comm_AppendTx(tx, "CMD_ERR;\r\n");
}

/**
 * @brief Parse semicolon-delimited ASCII command frame from USART1 RX buffer.
 * Address: 0x08036E20
 */
void Comm_HandleFrame(const uint8_t *rx, uint16_t rx_len,
                      comm_tx_ctx_t *tx, uint8_t echo_mode)
{
    char tok[301];
    uint16_t tok_len = 0U;
    uint16_t cmd_cnt = 0U;
    uint8_t all_query = 0U;

    tok[300] = '\0';
    Comm_AppendTx(tx, "");

    for (uint16_t i = 0U; i < rx_len; i++) {
        uint8_t cur;
        if (tok_len < 300U) {
            uint8_t ch = rx[i];
            if (ch < 0x20U || (tok_len == 0U && ch == ' ')) {
                continue;
            }
            if ((uint8_t)(ch - 'A') < 26U) {
                ch = (uint8_t)(ch + 0x20U);
            }
            tok[tok_len] = (char)ch;
            cur = ch;
        } else {
            Comm_AppendTx(tx, "DATA_ERR!;\r\n");
            cur = (tok_len == 300U) ? (uint8_t)tok[300] : 0U;
        }
        if (cur == ';') {
            tok[tok_len + 1U] = '\0';
            if (Comm_MatchPrefix("sys", tok, 3U) == 0) {
                if (Comm_FindStr(tok, "?") == NULL) {
                    all_query = 0U;
                } else {
                    all_query = (Comm_FindStr(tok, "all") != NULL) ? 1U : 0U;
                }
                if (echo_mode != 0U) {
                    Comm_AppendTxBytes(tx, (const uint8_t *)tok, (uint16_t)(tok_len + 1U));
                    Comm_AppendTx(tx, "\r\n");
                }
                if (all_query != 0U && cmd_cnt != 0U) {
                    Comm_AppendTx(tx, "err Is ALl Query in list!");
                } else {
                    Comm_DispatchCmd(tok, tx);
                    if (tx->len == tx->cap || (all_query != 0U && cmd_cnt == 0U)) {
                        return;
                    }
                    cmd_cnt++;
                }
            }
            if (i == 1U) {
                Comm_AppendTx(tx, "CMD_ERR;\r\n");
            }
            tok_len = 0U;
        } else {
            tok_len++;
        }
    }

    if (tx->len == 0U) {
        Comm_AppendTx(tx, "CMD_ERR;\r\n");
    }
}

/**
 * @brief Locate first occurrence of byte (uint8_t)ch in C string s (matches stock strchr @ 0x08030F70).
 * Address: 0x08030F70
 */
const char *Comm_StrChr(const char *s, int32_t ch)
{
    uint8_t c = (uint8_t)ch;
    if (!s) {
        return NULL;
    }
    for (;; s++) {
        uint8_t cur = (uint8_t)*s;
        if (cur == c) {
            return s;
        }
        if (cur == '\0') {
            return NULL;
        }
    }
}
