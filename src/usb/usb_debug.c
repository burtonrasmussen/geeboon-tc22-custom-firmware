/**
 * @file usb_debug.c
 * @brief Polled USBFS CDC ACM transport for the TC22 debug port.
 *
 * Phase 1 scope (docs/V132_USB_DEBUG_PLAN.md):
 *   - GD32F10x USBFS (DWC2) device core, CDC ACM, VID:PID 1209:0001.
 *   - USBFS clock = PLL / 2.5 = 48 MHz at the stock 120 MHz system clock.
 *   - No NVIC enable for USBFS IRQ 67 (the app vector table ends at 75):
 *     usbd_isr() is called from usb_debug_poll() every 1 ms instead.
 *   - Banner on configuration plus a byte echo for host bring-up.
 *   - TX ring in the 120-byte unused SRAM gap at 0x20003B08.
 *
 * The vendor stack state is trimmed in src/usb/gd32; see src/usb/README.md.
 *
 * Direct register access is used instead of the GD32 SPL: RCU_CFG0 USBFSPSC
 * (bits 22:23) = 2 (PLL/2.5), RCU_AHBEN.USBFSEN (bit 12), RCU_AHBRST.USBFSRST
 * (bit 12), and GPIOA CRH pins 11/12 as 50 MHz alternate-function push-pull.
 */

#include "usb_debug.h"

#include "usb_conf.h"
#include "drv_usb_hw.h"
#include "usbd_core.h"
#include "drv_usbd_int.h"
#include "cdc_acm_core.h"

/* ------------------------------------------------------------------------- */
/* Direct register definitions (no GD32 SPL)                                 */
/* ------------------------------------------------------------------------- */

#define RCU_CFG0            (*(volatile uint32_t *)0x40021004U)
#define RCU_AHBEN           (*(volatile uint32_t *)0x40021014U)
#define RCU_AHBRST          (*(volatile uint32_t *)0x40021028U)
#define RCU_APB2EN          (*(volatile uint32_t *)0x40021018U)
#define GPIOA_CRH           (*(volatile uint32_t *)0x40010804U)

#define RCU_CFG0_USBFSPSC_MASK  (3U << 22)
#define RCU_CFG0_USBFSPSC_DIV25 (2U << 22)   /* PLL / 2.5 = 48 MHz */
#define RCU_AHBEN_USBFSEN       (1U << 12)
#define RCU_AHBRST_USBFSRST     (1U << 12)
#define RCU_APB2EN_GPIOAEN      (1U << 2)

#define GPIOA_CRH_PA11_PA12_MASK (0xFFU << 12)
#define GPIOA_CRH_AF_PP_50MHZ    (0xBBU << 12) /* CNF=10 AF-PP, MODE=11 50 MHz */

/* NVIC set/clear-enable and clear-pending registers.  USBFS IRQ 67 (vector 83)
 * is outside the app's 76-entry vector table, and USBFS wakeup IRQ 42 is a
 * Default_Handler spin.  The bootloader can leave either enabled when it jumps
 * into the app without a full reset; the first USB event would then vector
 * into asset data or spin, and the HardFault handler would reset the MCU back
 * into the bootloader.  Disable and clear both before touching USBFS. */
#define NVIC_ICER1  (*(volatile uint32_t *)0xE000E184U)
#define NVIC_ICER2  (*(volatile uint32_t *)0xE000E188U)
#define NVIC_ICPR1  (*(volatile uint32_t *)0xE000E284U)
#define NVIC_ICPR2  (*(volatile uint32_t *)0xE000E288U)
#define USBFS_WKUP_IRQ_BIT  (1U << (42U - 32U))
#define USBFS_IRQ_BIT       (1U << (67U - 64U))

/* ------------------------------------------------------------------------- */
/* Static state                                                              */
/* ------------------------------------------------------------------------- */

/* USB device core state: ~300 bytes, placed in the normal .bss. */
static usb_core_driver g_cdc_acm;

/* Zero-initialised by the stock startup code, so safe before usb_debug_init. */
static uint8_t g_usb_initialized;

/* TX ring plus bookkeeping. Lives in the 120-byte linker gap at 0x20003B08;
 * usb_debug_init() clears the whole .usb_bss region before use. */
#define USB_DEBUG_TX_RING_SIZE 40U

typedef struct {
    uint8_t  tx_ring[USB_DEBUG_TX_RING_SIZE];
    uint16_t tx_head;
    uint16_t tx_tail;
    uint16_t tx_inflight;   /* bytes inside tx_ring reserved by an IN transfer */
    uint8_t  configured;
    uint8_t  out_armed;
    uint8_t  ready;
    uint8_t  pad;
    uint32_t tx_dropped;
    uint32_t rx_dropped;
} usb_debug_state_t;

static usb_debug_state_t g_usb __attribute__((section(".usb_bss")));

extern uint8_t _usb_bss_start[];
extern uint8_t _usb_bss_end[];

/* Stock RTOS delay (0x08030C14). usb_mdelay() must yield, not spin: the
 * communication task runs at priority 6 and would otherwise starve the heater
 * control loop and every lower-priority task during the ~26 ms init. */
extern void vTaskDelay(uint32_t ticks);

/* ------------------------------------------------------------------------- */
/* USB hardware glue (declared by drv_usb_hw.h)                              */
/* ------------------------------------------------------------------------- */

/**
 * @brief Configure the USBFS kernel clock and reset.
 *
 * The system PLL runs at 120 MHz, so USBFSPSC must be 2 (PLL/2.5 = 48 MHz).
 * The GD32 example only implements 48/72/96 MHz system clocks.
 */
void usb_rcu_config(void)
{
    uint32_t cfg = RCU_CFG0;

    cfg &= ~RCU_CFG0_USBFSPSC_MASK;
    cfg |= RCU_CFG0_USBFSPSC_DIV25;
    RCU_CFG0 = cfg;

    RCU_AHBEN |= RCU_AHBEN_USBFSEN;
    (void)RCU_AHBEN;

    /* Reset the USBFS controller, then release it. */
    usb_udelay(10U);
    RCU_AHBRST |= RCU_AHBRST_USBFSRST;
    (void)RCU_AHBRST;
    usb_udelay(10U);
    RCU_AHBRST &= ~RCU_AHBRST_USBFSRST;
    (void)RCU_AHBRST;
    usb_udelay(10U);
}

/**
 * @brief Microsecond busy-wait used only inside the USB init/reset sequence.
 *        used for <= 20 us total; 30 loop iterations per microsecond at
 *        120 MHz is a conservative over-estimate.
 */
void usb_udelay(const uint32_t usec)
{
    volatile uint32_t loops = usec * 30U;

    while (loops != 0U) {
        loops--;
        __asm volatile ("nop");
    }
}

/**
 * @brief Millisecond delay that yields to the scheduler.
 */
void usb_mdelay(const uint32_t msec)
{
    uint32_t i;

    for (i = 0U; i < msec; i++) {
        vTaskDelay(1U);
    }
}

/**
 * @brief Configure PA11/PA12 as USB D-/D+ alternate-function push-pull.
 *        No other GPIOA pin is touched (SWD PA13/14 stay intact).
 */
static void usb_gpio_config(void)
{
    uint32_t crh;
    uint32_t primask;

    RCU_APB2EN |= RCU_APB2EN_GPIOAEN;
    (void)RCU_APB2EN;

    /* GPIOA_CRH also holds pins used by the UI/buzzer; keep the
     * read-modify-write atomic with respect to the 1 ms tick. */
    __asm volatile ("mrs %0, primask" : "=r" (primask));
    __asm volatile ("cpsid i" ::: "memory");
    crh = GPIOA_CRH;
    crh &= ~GPIOA_CRH_PA11_PA12_MASK;
    crh |= GPIOA_CRH_AF_PP_50MHZ;
    GPIOA_CRH = crh;
    __asm volatile ("msr primask, %0" :: "r" (primask) : "memory");

    __asm volatile ("dsb sy");
    usb_udelay(10U);
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

void usb_debug_init(void)
{
    uint8_t *p;

    if (g_usb_initialized != 0U) {
        return;
    }

    NVIC_ICER1 = USBFS_WKUP_IRQ_BIT;
    NVIC_ICER2 = USBFS_IRQ_BIT;
    NVIC_ICPR1 = USBFS_WKUP_IRQ_BIT;
    NVIC_ICPR2 = USBFS_IRQ_BIT;
    __asm volatile ("dsb sy" ::: "memory");
    __asm volatile ("isb sy" ::: "memory");

    usb_rcu_config();
    usb_gpio_config();

    /* The linker gap is untouched by the stock startup code. */
    for (p = _usb_bss_start; p < _usb_bss_end; p++) {
        *p = 0U;
    }

    cdc_acm_desc_init();

    /* usbd_init() enables the USBFS core's global interrupt but the USBFS IRQ
     * line stays disabled in the NVIC; polling drives usbd_isr(). */
    usbd_init(&g_cdc_acm, USB_CORE_ENUM_FS, &cdc_desc, &cdc_class);

    g_usb.ready = 1U;
    g_usb_initialized = 1U;
}

void usb_debug_write(const char *text)
{
    if ((g_usb_initialized == 0U) || (text == NULL)) {
        return;
    }

    while (*text != '\0') {
        uint16_t next = (uint16_t)((g_usb.tx_head + 1U) % USB_DEBUG_TX_RING_SIZE);

        if (next == g_usb.tx_tail) {
            /* Ring full: drop this byte without blocking the caller. */
            g_usb.tx_dropped++;
            text++;
            continue;
        }

        g_usb.tx_ring[g_usb.tx_head] = (uint8_t)*text++;
        g_usb.tx_head = next;
    }
}

/**
 * @brief Push one received byte into the echo path without blocking.
 */
static void usb_debug_echo_byte(uint8_t byte)
{
    uint16_t next = (uint16_t)((g_usb.tx_head + 1U) % USB_DEBUG_TX_RING_SIZE);

    if (next == g_usb.tx_tail) {
        g_usb.rx_dropped++;
        return;
    }

    g_usb.tx_ring[g_usb.tx_head] = byte;
    g_usb.tx_head = next;
}

void usb_debug_poll(void)
{
    usb_cdc_handler *cdc;

    /* Guard against a poll before init: .usb_bss contains dirty SRAM until
     * usb_debug_init() clears it. */
    if ((g_usb_initialized == 0U) || (g_usb.ready == 0U)) {
        return;
    }

    usbd_isr(&g_cdc_acm);

    cdc = (usb_cdc_handler *)g_cdc_acm.dev.class_data[CDC_COM_INTERFACE];
    if ((g_cdc_acm.dev.cur_status != (uint8_t)USBD_CONFIGURED) || (cdc == NULL)) {
        g_usb.configured = 0U;
        g_usb.out_armed = 0U;
        g_usb.tx_inflight = 0U;
        return;
    }

    if (g_usb.configured == 0U) {
        /* SET_CONFIGURATION just completed. */
        g_usb.configured = 1U;
        g_usb.tx_head = 0U;
        g_usb.tx_tail = 0U;
        g_usb.tx_inflight = 0U;
        g_usb.out_armed = 0U;
        g_usb.tx_dropped = 0U;
        g_usb.rx_dropped = 0U;
        cdc->packet_sent = 1U;
        cdc->packet_receive = 0U;

        usb_debug_write("TC22 v1.32 USB debug\r\n");
    }

    /* Retire the previous bulk IN transfer only after it (and any ZLP) is
     * done, so the producer cannot overwrite the in-flight region. */
    if (g_usb.tx_inflight != 0U) {
        if (cdc->packet_sent != 0U) {
            g_usb.tx_tail = (uint16_t)((g_usb.tx_tail + g_usb.tx_inflight) %
                                       USB_DEBUG_TX_RING_SIZE);
            g_usb.tx_inflight = 0U;
        }
    }

    /* Consume a completed bulk OUT packet. */
    if ((g_usb.out_armed != 0U) && (cdc->packet_receive == 1U)) {
        uint16_t received = (uint16_t)usbd_rxcount_get(&g_cdc_acm,
                                                       EP_ID(CDC_DATA_OUT_EP));
        uint16_t i;

        if (received > USB_CDC_DATA_PACKET_SIZE) {
            received = USB_CDC_DATA_PACKET_SIZE;
        }
        for (i = 0U; i < received; i++) {
            usb_debug_echo_byte(cdc->data[i]);
        }

        cdc->packet_receive = 0U;
        g_usb.out_armed = 0U;
    }

    /* Re-arm the bulk OUT endpoint. */
    if (g_usb.out_armed == 0U) {
        cdc->packet_receive = 0U;
        (void)usbd_ep_recev(&g_cdc_acm, CDC_DATA_OUT_EP, cdc->data,
                            USB_CDC_DATA_PACKET_SIZE);
        g_usb.out_armed = 1U;
    }

    /* Start the next bulk IN packet when the previous one has completed. */
    if ((g_usb.tx_inflight == 0U) && (cdc->packet_sent == 1U) &&
        (g_usb.tx_head != g_usb.tx_tail)) {
        uint16_t count;

        if (g_usb.tx_head > g_usb.tx_tail) {
            count = (uint16_t)(g_usb.tx_head - g_usb.tx_tail);
        } else {
            count = (uint16_t)(USB_DEBUG_TX_RING_SIZE - g_usb.tx_tail);
        }
        if (count > USB_CDC_DATA_PACKET_SIZE) {
            count = USB_CDC_DATA_PACKET_SIZE;
        }

        (void)usbd_ep_send(&g_cdc_acm, CDC_DATA_IN_EP,
                           &g_usb.tx_ring[g_usb.tx_tail], count);
        cdc->packet_sent = 0U;
        g_usb.tx_inflight = count;
    }
}

uint32_t usb_debug_tx_dropped(void)
{
    return (g_usb_initialized != 0U) ? g_usb.tx_dropped : 0U;
}

uint32_t usb_debug_rx_dropped(void)
{
    return (g_usb_initialized != 0U) ? g_usb.rx_dropped : 0U;
}

int usb_debug_is_configured(void)
{
    return (g_usb_initialized != 0U) && (g_usb.ready != 0U) &&
           (g_usb.configured != 0U);
}
