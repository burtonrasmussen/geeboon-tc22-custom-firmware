/**
 * @file usb_debug.c
 * @brief Interrupt-driven USBD CDC ACM transport for the TC22 debug port.
 *
 * Hardware (verified):
 *   - GD32F303RET6 is a GD32F30x HD part. Its device USB is the classic
 *     USBD controller at 0x40005C00 (PMA 0x40006000), IRQ 20 / vector 36.
 *     The GD32F30x_CL-only USBFS core at 0x50000000 / IRQ 67 is not used.
 *   - USB kernel clock = PLL / 2.5 = 48 MHz at the stock 120 MHz system clock
 *     (RCU_CFG0.USBFSPSC bits 22:23 = 2).
 *   - USBD clock enable and reset are RCU_APB1EN.USBEN bit 23 and
 *     RCU_APB1RST.USBRST bit 23.
 *
 * Stack: GD32F30x USBD library V2.1.2 + CDC ACM class, vendored in
 * src/usb/gd32. The control path (enumeration, SETUP/IN/OUT on EP0) runs in
 * USB_LP_CAN1_RX0_IRQHandler; usb_debug_poll() only moves CDC bulk data
 * between the 40-byte TX ring and the class buffers. The banner and the byte
 * echo are unchanged from the v1.32 Phase 1 API.
 */

#pragma GCC optimize("Os")
#include "usb_debug.h"

#include "usb_conf.h"
#include "usbd_core.h"
#include "usbd_lld_int.h"
#include "cdc_acm_core.h"
#include "usb_protocol.h"

/* ------------------------------------------------------------------------- */
/* Direct register definitions (no GD32 SPL)                                 */
/* ------------------------------------------------------------------------- */

#define RCU_CFG0            (*(volatile uint32_t *)0x40021004U)
#define RCU_APB1RST         (*(volatile uint32_t *)0x40021010U)
#define RCU_APB2EN          (*(volatile uint32_t *)0x40021018U)
#define RCU_APB1EN          (*(volatile uint32_t *)0x4002101CU)
#define GPIOA_CRH           (*(volatile uint32_t *)0x40010804U)
#define GPIOA_BRR           (*(volatile uint32_t *)0x40010814U)

#define RCU_CFG0_USBFSPSC_MASK  (3U << 22)
#define RCU_CFG0_USBFSPSC_DIV25 (2U << 22)   /* PLL / 2.5 = 48 MHz */
#define RCU_APB1EN_USBEN        (1U << 23)   /* USBD clock enable */
#define RCU_APB1RST_USBRST      (1U << 23)   /* USBD reset */
#define RCU_APB2EN_GPIOAEN      (1U << 2)

/* PA11/PA12 are USBDM/USBDP. The F30x USBD example does not configure them
 * (the transceiver drives the pads); explicit input-floating matches the
 * reset state and avoids contention. CRH nibble 0x4 = input floating. */
#define GPIOA_CRH_PA11_PA12_MASK (0xFFU << 12)
#define GPIOA_CRH_IN_FLOATING    (0x44U << 12)  /* CNF=01, MODE=00 */
#define GPIOA_CRH_OUT_PP_2MHZ    (0x22U << 12)  /* CNF=00, MODE=10 */

/* NVIC: IRQ 19 = USB_HP_CAN1_TX, IRQ 20 = USB_LP_CAN1_RX0 (vector 36).
 * The bootloader uses IRQ 20; disable and clear both lines before init so a
 * stale pending bit cannot vector into the app before usbd_init(). */
#define NVIC_ICER0  (*(volatile uint32_t *)0xE000E180U)
#define NVIC_ICPR0  (*(volatile uint32_t *)0xE000E280U)
#define NVIC_ISER0  (*(volatile uint32_t *)0xE000E100U)
#define NVIC_IPR20  (*(volatile uint8_t  *)0xE000E414U)
#define USB_HP_IRQ_BIT  (1U << 19)
#define USBD_IRQ_BIT    (1U << 20)

/* Priority below heater (IRQ 25/27) and ADC/DMA (IRQ 47), which use 0. */
#define USBD_IRQ_PRIORITY   0xF0U

/* ------------------------------------------------------------------------- */
/* Static state                                                              */
/* ------------------------------------------------------------------------- */

/* USBD device core state. Zero-initialised in .bss. */
static usb_dev g_usbd;

/* Zero-initialised by the stock startup code, so safe before usb_debug_init. */
static uint8_t g_usb_initialized;

/* Protocol rings live in the 8 KB USBRAM region at 0x20004000, above the
 * stock MSP; usb_debug_init() clears the whole .usb_bss region before use. */
#define USB_DEBUG_TX_RING_SIZE 4096U
#define USB_DEBUG_RX_RING_SIZE 1024U
#define USB_DEBUG_TX_MASK      (USB_DEBUG_TX_RING_SIZE - 1U)
#define USB_DEBUG_RX_MASK      (USB_DEBUG_RX_RING_SIZE - 1U)

typedef struct {
    uint8_t  tx_ring[USB_DEBUG_TX_RING_SIZE];
    uint8_t  rx_ring[USB_DEBUG_RX_RING_SIZE];
    uint16_t tx_head;
    uint16_t tx_tail;
    uint16_t tx_inflight;   /* bytes inside tx_ring reserved by an IN transfer */
    uint16_t rx_head;
    uint16_t rx_tail;
    volatile uint8_t  in_complete;
    volatile uint8_t  out_complete;
    volatile uint16_t out_len;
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
/* Interrupt callbacks (run in USB IRQ context)                              */
/* ------------------------------------------------------------------------- */

/* The CDC class only records flags here. The actual PMA copy and ring
 * movement happen in usb_debug_poll(), so the ISR stays short. */
static void usb_debug_data_in(usb_dev *udev, uint8_t ep_num)
{
    (void)udev;
    (void)ep_num;

    g_usb.in_complete = 1U;
}

static void usb_debug_data_out(usb_dev *udev, uint8_t ep_num)
{
    g_usb.out_len = udev->transc_out[ep_num].xfer_count;
    g_usb.out_complete = 1U;
}

/* ------------------------------------------------------------------------- */
/* USB hardware glue                                                         */
/* ------------------------------------------------------------------------- */

void usb_rcu_config(void);
void usb_udelay(const uint32_t usec);
void usb_mdelay(const uint32_t msec);

/**
 * @brief Configure the USBD kernel clock, enable and reset the controller.
 *
 * The system PLL runs at 120 MHz, so USBFSPSC must be 2 (PLL/2.5 = 48 MHz).
 */
void usb_rcu_config(void)
{
    uint32_t cfg = RCU_CFG0;

    cfg &= ~RCU_CFG0_USBFSPSC_MASK;
    cfg |= RCU_CFG0_USBFSPSC_DIV25;
    RCU_CFG0 = cfg;

    RCU_APB1EN |= RCU_APB1EN_USBEN;
    (void)RCU_APB1EN;

    /* Reset the USBD controller, then release it. */
    usb_udelay(10U);
    RCU_APB1RST |= RCU_APB1RST_USBRST;
    (void)RCU_APB1RST;
    usb_udelay(10U);
    RCU_APB1RST &= ~RCU_APB1RST_USBRST;
    (void)RCU_APB1RST;
    usb_udelay(10U);
}

/**
 * @brief Microsecond busy-wait used only inside the USB init/reset sequence.
 *        Used for <= 30 us total; 30 loop iterations per microsecond at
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
 * @brief Force a host-visible USB disconnect, then release D+.
 *
 * The TC22 board's 1.5k D+ pull-up is hardwired (the USB-disabled diagnostic
 * image still showed a full-speed attach). If USB was already connected while
 * the bootloader ran, the host may never see a new connect when the app takes
 * over. Driving D+/D- low for 20 ms creates a real disconnect; releasing the
 * pins lets the host re-enumerate the app. The delay yields to the scheduler.
 */
static void usb_soft_disconnect(void)
{
    uint32_t crh;
    uint32_t primask;

    RCU_APB2EN |= RCU_APB2EN_GPIOAEN;
    (void)RCU_APB2EN;

    __asm volatile ("mrs %0, primask" : "=r" (primask));
    __asm volatile ("cpsid i" ::: "memory");
    crh = GPIOA_CRH;
    crh &= ~GPIOA_CRH_PA11_PA12_MASK;
    crh |= GPIOA_CRH_OUT_PP_2MHZ;
    GPIOA_CRH = crh;
    GPIOA_BRR = (1U << 11) | (1U << 12);   /* drive both lines low */
    __asm volatile ("msr primask, %0" :: "r" (primask) : "memory");

    usb_mdelay(20U);

    __asm volatile ("mrs %0, primask" : "=r" (primask));
    __asm volatile ("cpsid i" ::: "memory");
    crh = GPIOA_CRH;
    crh &= ~GPIOA_CRH_PA11_PA12_MASK;
    crh |= GPIOA_CRH_IN_FLOATING;
    GPIOA_CRH = crh;
    __asm volatile ("msr primask, %0" :: "r" (primask) : "memory");

    __asm volatile ("dsb sy");
    usb_mdelay(5U);
}

/**
 * @brief Configure PA11/PA12 as USBD D-/D+ (input floating, USB transceiver
 *        drives the pads). No other GPIOA pin is touched.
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
    crh |= GPIOA_CRH_IN_FLOATING;
    GPIOA_CRH = crh;
    __asm volatile ("msr primask, %0" :: "r" (primask) : "memory");

    __asm volatile ("dsb sy");
    usb_udelay(10U);
}

/* Short task-level critical sections around usbd_ep_send()/usbd_ep_recev():
 * the USB ISR must not observe a half-updated transaction descriptor. */
static uint32_t usb_irq_save(void)
{
    uint32_t primask;

    __asm volatile ("mrs %0, primask" : "=r" (primask));
    __asm volatile ("cpsid i" ::: "memory");

    return primask;
}

static void usb_irq_restore(uint32_t primask)
{
    __asm volatile ("msr primask, %0" :: "r" (primask) : "memory");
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

    /* Clear the bootloader's inherited USB HP/LP lines before touching USBD. */
    NVIC_ICER0 = USB_HP_IRQ_BIT | USBD_IRQ_BIT;
    NVIC_ICPR0 = USB_HP_IRQ_BIT | USBD_IRQ_BIT;
    __asm volatile ("dsb sy" ::: "memory");
    __asm volatile ("isb sy" ::: "memory");

    usb_soft_disconnect();

    usb_rcu_config();
    usb_gpio_config();

    /* The linker gap is untouched by the stock startup code. */
    for (p = _usb_bss_start; p < _usb_bss_end; p++) {
        *p = 0U;
    }

    cdc_acm_desc_init();

    usbd_init(&g_usbd, &cdc_desc, &cdc_class);
    usbd_connect(&g_usbd);

    /* Lowest priority, below the heater and ADC IRQs. */
    NVIC_IPR20 = USBD_IRQ_PRIORITY;
    NVIC_ICPR0 = USBD_IRQ_BIT;
    NVIC_ISER0 = USBD_IRQ_BIT;
    __asm volatile ("dsb sy" ::: "memory");
    __asm volatile ("isb sy" ::: "memory");

    usb_protocol_init();
    g_usb.ready = 1U;
    g_usb_initialized = 1U;
}

/**
 * @brief USBD low-priority interrupt (IRQ 20, vector 36).
 *
 * STM32F103 heritage name; the GD32F30x name is USBD_LP_CAN0_RX0_IRQHandler.
 * NVIC only enables this line after usbd_init() has installed g_usbd.
 */
void USB_LP_CAN1_RX0_IRQHandler(void)
{
    usbd_isr();
}

void usb_debug_write(const char *text)
{
    if ((g_usb_initialized == 0U) || (text == NULL)) {
        return;
    }

    while (*text != '\0') {
        uint16_t next = (uint16_t)((g_usb.tx_head + 1U) & USB_DEBUG_TX_MASK);

        if (next == g_usb.tx_tail) {
            g_usb.tx_dropped++;
            text++;
            continue;
        }

        g_usb.tx_ring[g_usb.tx_head] = (uint8_t)*text++;
        g_usb.tx_head = next;
    }
}

uint16_t usb_debug_tx_free(void)
{
    uint16_t used;

    if (g_usb_initialized == 0U) {
        return 0U;
    }
    used = (uint16_t)((g_usb.tx_head - g_usb.tx_tail) & USB_DEBUG_TX_MASK);
    return (uint16_t)((USB_DEBUG_TX_RING_SIZE - 1U) - used);
}

int usb_debug_write_bytes(const uint8_t *data, uint16_t len)
{
    uint16_t i;

    if ((g_usb_initialized == 0U) || (data == NULL) || (len == 0U)) {
        return 0;
    }
    if (len > usb_debug_tx_free()) {
        g_usb.tx_dropped += len;
        return 0;
    }

    for (i = 0U; i < len; i++) {
        uint16_t next = (uint16_t)((g_usb.tx_head + 1U) & USB_DEBUG_TX_MASK);
        g_usb.tx_ring[g_usb.tx_head] = data[i];
        g_usb.tx_head = next;
    }
    return 1;
}

uint16_t usb_debug_read_bytes(uint8_t *dst, uint16_t max)
{
    uint16_t used;
    uint16_t i;

    if ((g_usb_initialized == 0U) || (dst == NULL) || (max == 0U)) {
        return 0U;
    }
    used = (uint16_t)((g_usb.rx_head - g_usb.rx_tail) & USB_DEBUG_RX_MASK);
    if (used > max) {
        used = max;
    }
    for (i = 0U; i < used; i++) {
        dst[i] = g_usb.rx_ring[g_usb.rx_tail];
        g_usb.rx_tail = (uint16_t)((g_usb.rx_tail + 1U) & USB_DEBUG_RX_MASK);
    }
    return used;
}

void usb_debug_poll(void)
{
    usb_cdc_handler *cdc;

    /* Guard against a poll before init: .usb_bss contains dirty SRAM until
     * usb_debug_init() clears it. */
    if ((g_usb_initialized == 0U) || (g_usb.ready == 0U)) {
        return;
    }

    cdc = (usb_cdc_handler *)g_usbd.class_data[CDC_COM_INTERFACE];
    if ((g_usbd.cur_status != (uint8_t)USBD_CONFIGURED) || (cdc == NULL)) {
        g_usb.configured = 0U;
        g_usb.out_armed = 0U;
        g_usb.tx_inflight = 0U;
        g_usb.in_complete = 0U;
        g_usb.out_complete = 0U;
        return;
    }

    if (g_usb.configured == 0U) {
        g_usb.configured = 1U;
        g_usb.tx_head = 0U;
        g_usb.tx_tail = 0U;
        g_usb.tx_inflight = 0U;
        g_usb.rx_head = 0U;
        g_usb.rx_tail = 0U;
        g_usb.out_armed = 0U;
        g_usb.in_complete = 0U;
        g_usb.out_complete = 0U;
        g_usb.out_len = 0U;
        g_usb.tx_dropped = 0U;
        g_usb.rx_dropped = 0U;

        g_usbd.ep_transc[EP_ID(CDC_DATA_IN_EP)][TRANSC_IN] = usb_debug_data_in;
        g_usbd.ep_transc[EP_ID(CDC_DATA_OUT_EP)][TRANSC_OUT] = usb_debug_data_out;

        usb_debug_write("TC22 v2.00 USB debug\r\n");
        /* Terminate the human banner with a frame delimiter so a binary host
         * discards it instead of trying to COBS-decode it with the first frame. */
        (void)usb_debug_write_bytes((const uint8_t *)"\0", 1U);
    }

    if ((g_usb.tx_inflight != 0U) && (g_usb.in_complete != 0U)) {
        g_usb.tx_tail = (uint16_t)((g_usb.tx_tail + g_usb.tx_inflight) &
                                   USB_DEBUG_TX_MASK);
        g_usb.tx_inflight = 0U;
        g_usb.in_complete = 0U;
    }

    if (g_usb.out_complete != 0U) {
        uint16_t received = g_usb.out_len;
        uint16_t i;

        if (received > USB_CDC_DATA_PACKET_SIZE) {
            received = USB_CDC_DATA_PACKET_SIZE;
        }
        for (i = 0U; i < received; i++) {
            uint16_t next = (uint16_t)((g_usb.rx_head + 1U) & USB_DEBUG_RX_MASK);
            if (next == g_usb.rx_tail) {
                g_usb.rx_dropped++;
                break;
            }
            g_usb.rx_ring[g_usb.rx_head] = cdc->data[i];
            g_usb.rx_head = next;
        }
        g_usb.out_complete = 0U;
        g_usb.out_armed = 0U;
    }

    if (g_usb.out_armed == 0U) {
        uint32_t primask = usb_irq_save();

        g_usb.out_complete = 0U;
        (void)usbd_ep_recev(&g_usbd, CDC_DATA_OUT_EP, cdc->data,
                            USB_CDC_DATA_PACKET_SIZE);
        g_usb.out_armed = 1U;

        usb_irq_restore(primask);
    }

    if ((g_usb.tx_inflight == 0U) && (g_usb.in_complete == 0U) &&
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

        {
            uint32_t primask = usb_irq_save();

            (void)usbd_ep_send(&g_usbd, CDC_DATA_IN_EP,
                               &g_usb.tx_ring[g_usb.tx_tail], count);
            g_usb.in_complete = 0U;
            g_usb.tx_inflight = count;

            usb_irq_restore(primask);
        }
    }
}

__attribute__((used)) uint32_t usb_debug_tx_dropped(void)
{
    return (g_usb_initialized != 0U) ? g_usb.tx_dropped : 0U;
}

__attribute__((used)) uint32_t usb_debug_rx_dropped(void)
{
    return (g_usb_initialized != 0U) ? g_usb.rx_dropped : 0U;
}

int usb_debug_is_initialized(void)
{
    return g_usb_initialized != 0U;
}

int usb_debug_is_configured(void)
{
    return (g_usb_initialized != 0U) && (g_usb.ready != 0U) &&
           (g_usb.configured != 0U);
}
