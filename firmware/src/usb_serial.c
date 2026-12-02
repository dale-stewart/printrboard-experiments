/*
 * Minimal USB CDC-ACM device for the AT90USB1286 (full speed).
 *
 * Endpoints:
 *   0  control, 64 bytes          handled in USB_COM_vect
 *   2  interrupt IN, 16 bytes     CDC notifications (never sent)
 *   3  bulk OUT, 64 bytes x 2     host -> board
 *   4  bulk IN,  64 bytes x 2     board -> host
 *
 * The data endpoints are polled from the main loop with interrupts masked
 * around each access, because UENUM selects the endpoint for every other USB
 * register and the interrupt handlers change it.
 *
 * The interface protocol is 0 ("no specific protocol") rather than 1 (AT
 * commands): Linux's cdc_acm driver binds either way, and ModemManager's
 * default filter then leaves the port alone instead of probing it with AT
 * commands.
 */
#include "usb_serial.h"
#include "trace.h"

#include <avr/interrupt.h>
#include <avr/io.h>
#include <avr/pgmspace.h>
#include <stddef.h>
#include <util/delay.h>

#ifndef USB_VID
#define USB_VID 0x1209    /* pid.codes */
#endif
#ifndef USB_PID
#define USB_PID 0x0001    /* pid.codes test PID: fine for private use */
#endif

#define EP0_SIZE      64
#define NOTIFY_EP     2
#define NOTIFY_SIZE   16
#define RX_EP         3
#define TX_EP         4
#define DATA_SIZE     64

/* UECFG0X / UECFG1X values */
#define EP_TYPE_CONTROL      0x00
#define EP_TYPE_BULK_IN      0x81
#define EP_TYPE_BULK_OUT     0x80
#define EP_TYPE_INTERRUPT_IN 0xC1
#define EP_SIZE(s)  ((s) == 64 ? 0x30 : (s) == 32 ? 0x20 : (s) == 16 ? 0x10 : 0x00)
#define EP_SINGLE   0x02    /* one bank,  ALLOC */
#define EP_DOUBLE   0x06    /* two banks, ALLOC */

/* UEINTX write values (from the datasheet's endpoint state machines):
 * release an OUT bank to the controller / hand an IN bank to the host. */
#define RELEASE_RX  0x6B
#define RELEASE_TX  0x3A

/* ---- Descriptors ----------------------------------------------------- */

static const uint8_t PROGMEM device_desc[] = {
    18, 1,                      /* bLength, DEVICE */
    0x00, 0x02,                 /* USB 2.0 */
    0x02, 0, 0,                 /* class: CDC (communications device) */
    EP0_SIZE,
    USB_VID & 0xFF, USB_VID >> 8,
    USB_PID & 0xFF, USB_PID >> 8,
    0x00, 0x01,                 /* bcdDevice 1.00 */
    1, 2, 0,                    /* strings: manufacturer, product, no serial */
    1                           /* one configuration */
};

#define CONFIG_DESC_SIZE 67
static const uint8_t PROGMEM config_desc[CONFIG_DESC_SIZE] = {
    9, 2, CONFIG_DESC_SIZE, 0,  /* CONFIGURATION, total length */
    2, 1, 0,                    /* 2 interfaces, config 1, no string */
    0xC0, 50,                   /* self-powered (12 V), 100 mA max */

    /* interface 0: CDC communications, ACM, no AT protocol */
    9, 4, 0, 0, 1, 0x02, 0x02, 0x00, 0,
    5, 0x24, 0x00, 0x10, 0x01,  /* CDC header, CDC 1.10 */
    5, 0x24, 0x01, 0x00, 1,     /* call management: none, data on interface 1 */
    4, 0x24, 0x02, 0x02,        /* ACM: supports line coding / control line state */
    5, 0x24, 0x06, 0, 1,        /* union: master 0, slave 1 */
    7, 5, 0x80 | NOTIFY_EP, 0x03, NOTIFY_SIZE, 0, 64,

    /* interface 1: CDC data */
    9, 4, 1, 0, 2, 0x0A, 0x00, 0x00, 0,
    7, 5, RX_EP, 0x02, DATA_SIZE, 0, 0,
    7, 5, 0x80 | TX_EP, 0x02, DATA_SIZE, 0, 0,
};

#define STRING_DESC(name, text)                         \
    static const struct {                               \
        uint8_t len, type;                              \
        int16_t s[sizeof(text) / 2 - 1];                \
    } PROGMEM name = { sizeof(text), 3, text }

static const uint8_t PROGMEM lang_desc[] = { 4, 3, 0x09, 0x04 };  /* en-US */
STRING_DESC(manufacturer_desc, L"printrboard-experiments");
STRING_DESC(product_desc, L"Printrboard F5 console");

static const struct {
    uint16_t value;             /* descriptor type << 8 | index */
    const void *addr;
    uint8_t len;
} PROGMEM desc_list[] = {
    { 0x0100, device_desc,        sizeof device_desc },
    { 0x0200, config_desc,        sizeof config_desc },
    { 0x0300, lang_desc,          sizeof lang_desc },
    { 0x0301, &manufacturer_desc, sizeof manufacturer_desc },
    { 0x0302, &product_desc,      sizeof product_desc },
};

/* ---- State ----------------------------------------------------------- */

static volatile uint8_t configuration;    /* 0 until SET_CONFIGURATION */
static volatile uint8_t line_state;       /* bit 0 DTR, bit 1 RTS */
static volatile uint8_t flush_timer;      /* SOFs until a partial packet goes */
static uint8_t tx_timed_out;              /* host stopped reading */
static uint8_t pll_config;                /* PLLCSR value that locked */
static uint8_t line_coding[7] = { 0x00, 0xC2, 0x01, 0x00, 0, 0, 8 };  /* 115200 8N1 */

/* ---- Setup / teardown ------------------------------------------------ */

void usb_init(void)
{
    UHWCON = _BV(UIMOD) | _BV(UVREGE);    /* device mode, pad regulator on (UVCC = VBUS) */
    USBCON = _BV(USBE) | _BV(FRZCLK);     /* enable, clock frozen */
    /* PLL input prescaler for the 16 MHz crystal. The AT90USB128x and
     * AT90USB64x need different PLLP bits for the same crystal; try the
     * 128x setting first, and never hang if the PLL won't lock. */
    static const uint8_t PROGMEM pll_try[] = {
        _BV(PLLP2) | _BV(PLLP0) | _BV(PLLE),
        _BV(PLLP2) | _BV(PLLP1) | _BV(PLLE),
    };
    TRACE_STAGE(TRACE_PLL_WAIT);
    pll_config = 0;
    for (uint8_t i = 0; i < sizeof pll_try && !pll_config; i++) {
        PLLCSR = 0;
        PLLCSR = pgm_read_byte(&pll_try[i]);
        for (uint8_t t = 0; t < 100; t++) {          /* up to 10 ms */
            if (PLLCSR & _BV(PLOCK)) {
                pll_config = PLLCSR & ~_BV(PLOCK);
                break;
            }
            _delay_us(100);
        }
    }
    if (!pll_config) {                    /* no USB clock: stay detached */
        sei();
        return;
    }
    TRACE_STAGE(TRACE_PLL_LOCK);
    USBCON = _BV(USBE) | _BV(OTGPADE);    /* unfreeze; VBUS pad on */
    UDCON = 0;                            /* attach */
    configuration = 0;
    UDIEN = _BV(EORSTE) | _BV(SOFE);
    sei();
}

void usb_shutdown(void)
{
    uint8_t sreg = SREG;
    cli();
    UDIEN = 0;
    UDCON = _BV(DETACH);
    USBCON = _BV(FRZCLK);
    PLLCSR = 0;
    UHWCON = 0;
    configuration = 0;
    SREG = sreg;
}

uint8_t usb_pll_config(void)
{
    return pll_config;
}

bool usb_configured(void)
{
    return configuration != 0;
}

bool usb_serial_dtr(void)
{
    return configuration && (line_state & 0x01);
}

/* ---- Device interrupts: bus reset, start of frame -------------------- */

ISR(USB_GEN_vect)
{
    uint8_t bits = UDINT;
    UDINT = 0;
    if (bits & _BV(SOFI))
        TRACE_USB(TRACE_USB_SOF);
    if (bits & _BV(EORSTI)) {
        TRACE_USB(TRACE_USB_RESET);
        UENUM = 0;
        UECONX = _BV(EPEN);
        UECFG0X = EP_TYPE_CONTROL;
        UECFG1X = EP_SIZE(EP0_SIZE) | EP_SINGLE;
        UEIENX = _BV(RXSTPE);
        configuration = 0;
        line_state = 0;
    }
    /* Every 1 ms frame: send a partly filled IN packet once the main loop
     * has stopped adding to it for a few ms. */
    if ((bits & _BV(SOFI)) && configuration && flush_timer && --flush_timer == 0) {
        UENUM = TX_EP;
        if (UEINTX & _BV(RWAL))
            UEINTX = RELEASE_TX;
    }
}

/* ---- Endpoint 0: standard and CDC class requests --------------------- */

static inline void ep0_wait_in(void)  { while (!(UEINTX & _BV(TXINI))) ; }
static inline void ep0_send_in(void)  { UEINTX = ~_BV(TXINI); }
static inline void ep0_wait_out(void) { while (!(UEINTX & _BV(RXOUTI))) ; }
static inline void ep0_ack_out(void)  { UEINTX = ~_BV(RXOUTI); }

static void configure_endpoints(void)
{
    static const uint8_t PROGMEM cfg[][2] = {
        { 0, 0 },                                              /* 1: unused */
        { EP_TYPE_INTERRUPT_IN, EP_SIZE(NOTIFY_SIZE) | EP_SINGLE },  /* 2 */
        { EP_TYPE_BULK_OUT, EP_SIZE(DATA_SIZE) | EP_DOUBLE },  /* 3 */
        { EP_TYPE_BULK_IN,  EP_SIZE(DATA_SIZE) | EP_DOUBLE },  /* 4 */
    };
    /* Endpoints must be allocated in increasing order (shared DPRAM). */
    for (uint8_t i = 1; i <= 6; i++) {
        UENUM = i;
        uint8_t type = i <= 4 ? pgm_read_byte(&cfg[i - 1][0]) : 0;
        uint8_t size = i <= 4 ? pgm_read_byte(&cfg[i - 1][1]) : 0;
        if (size) {
            UECONX = _BV(EPEN);
            UECFG0X = type;
            UECFG1X = size;
        } else {
            UECONX = 0;
        }
    }
    UERST = 0x7E;
    UERST = 0;
}

static void send_descriptor(uint16_t value, uint16_t length)
{
    const uint8_t *p = NULL;
    uint8_t len = 0;
    for (uint8_t i = 0; i < sizeof desc_list / sizeof desc_list[0]; i++) {
        if (pgm_read_word(&desc_list[i].value) == value) {
            p = pgm_read_ptr(&desc_list[i].addr);
            len = pgm_read_byte(&desc_list[i].len);
            break;
        }
    }
    if (!p) {
        UECONX = _BV(STALLRQ) | _BV(EPEN);    /* unknown descriptor */
        return;
    }
    if (length < len)
        len = length;
    uint8_t n;
    do {
        /* Wait until the bank is free, or stop if the host gave up early
         * (it sends the status OUT packet). */
        uint8_t i;
        do {
            i = UEINTX;
        } while (!(i & (_BV(TXINI) | _BV(RXOUTI))));
        if (i & _BV(RXOUTI))
            return;
        n = len < EP0_SIZE ? len : EP0_SIZE;
        for (uint8_t k = 0; k < n; k++)
            UEDATX = pgm_read_byte(p++);
        len -= n;
        ep0_send_in();
    } while (len || n == EP0_SIZE);   /* a full last packet needs a ZLP */
}

ISR(USB_COM_vect)
{
    UENUM = 0;
    if (!(UEINTX & _BV(RXSTPI)))
        return;

    uint8_t  type    = UEDATX;
    uint8_t  request = UEDATX;
    uint16_t value   = UEDATX;  value  |= (uint16_t)UEDATX << 8;
    uint16_t index   = UEDATX;  index  |= (uint16_t)UEDATX << 8;
    uint16_t length  = UEDATX;  length |= (uint16_t)UEDATX << 8;
    UEINTX = ~(_BV(RXSTPI) | _BV(RXOUTI) | _BV(TXINI));
    TRACE_USB(TRACE_USB_SETUP);

    switch (request) {
    case 6:     /* GET_DESCRIPTOR */
        if (type == 0x80 || type == 0x81) {
            TRACE_USB(TRACE_USB_DESC);
            send_descriptor(value, length);
            return;
        }
        break;

    case 5:     /* SET_ADDRESS */
        if (type == 0x00) {
            ep0_send_in();
            ep0_wait_in();
            UDADDR = (value & 0x7F) | _BV(ADDEN);
            TRACE_USB(TRACE_USB_ADDR);
            return;
        }
        break;

    case 9:     /* SET_CONFIGURATION */
        if (type == 0x00) {
            configuration = value;
            TRACE_USB(TRACE_USB_CONFIG);
            line_state = 0;
            flush_timer = 0;
            ep0_send_in();
            configure_endpoints();
            return;
        }
        break;

    case 8:     /* GET_CONFIGURATION */
        if (type == 0x80) {
            ep0_wait_in();
            UEDATX = configuration;
            ep0_send_in();
            return;
        }
        break;

    case 0x21:  /* CDC GET_LINE_CODING */
        if (type == 0xA1) {
            ep0_wait_in();
            for (uint8_t i = 0; i < 7; i++)
                UEDATX = line_coding[i];
            ep0_send_in();
            return;
        }
        break;

    case 0x20:  /* CDC SET_LINE_CODING */
        if (type == 0x21) {
            ep0_wait_out();
            for (uint8_t i = 0; i < 7; i++)
                line_coding[i] = UEDATX;
            ep0_ack_out();
            ep0_send_in();
            return;
        }
        break;

    case 0x22:  /* CDC SET_CONTROL_LINE_STATE */
        if (type == 0x21) {
            line_state = value;
            if (value & 1)
                TRACE_USB(TRACE_USB_DTR);
            ep0_wait_in();
            ep0_send_in();
            return;
        }
        break;

    case 0:     /* GET_STATUS */
        if (type == 0x80 || type == 0x81 || type == 0x82) {
            uint8_t halted = 0;
            if (type == 0x82) {
                UENUM = index & 0x7F;
                halted = (UECONX & _BV(STALLRQ)) ? 1 : 0;
                UENUM = 0;
            }
            ep0_wait_in();
            UEDATX = halted;
            UEDATX = 0;
            ep0_send_in();
            return;
        }
        break;

    case 1:     /* CLEAR_FEATURE */
    case 3:     /* SET_FEATURE */
        if (type == 0x02 && value == 0) {   /* ENDPOINT_HALT */
            uint8_t ep = index & 0x7F;
            if (ep >= 1 && ep <= 4) {
                ep0_send_in();
                UENUM = ep;
                if (request == 3) {
                    UECONX = _BV(STALLRQ) | _BV(EPEN);
                } else {
                    UECONX = _BV(STALLRQC) | _BV(RSTDT) | _BV(EPEN);
                    UERST = _BV(ep);
                    UERST = 0;
                }
                return;
            }
        }
        break;
    }
    UECONX = _BV(STALLRQ) | _BV(EPEN);      /* unsupported: stall */
}

/* ---- Data endpoints (main loop) -------------------------------------- */

int16_t usb_serial_getchar(void)
{
    uint8_t sreg = SREG;
    cli();
    if (!configuration) {
        SREG = sreg;
        return -1;
    }
    UENUM = RX_EP;
    for (;;) {
        uint8_t i = UEINTX;
        if (i & _BV(RWAL))
            break;
        if (i & _BV(RXOUTI)) {          /* empty bank (zero-length packet) */
            UEINTX = RELEASE_RX;
            continue;
        }
        SREG = sreg;
        return -1;
    }
    uint8_t c = UEDATX;
    if (!(UEINTX & _BV(RWAL)))          /* bank now empty: give it back */
        UEINTX = RELEASE_RX;
    SREG = sreg;
    return c;
}

bool usb_serial_write(const uint8_t *buf, uint16_t len)
{
    if (!usb_serial_dtr())
        return true;                    /* nobody listening: discard */

    uint8_t sreg = SREG;
    cli();
    UENUM = TX_EP;
    if (tx_timed_out) {
        /* Last write timed out. Don't wait again until the host has
         * drained a bank, or every write would stall for 50 ms. */
        if (!(UEINTX & _BV(RWAL))) {
            SREG = sreg;
            return false;
        }
        tx_timed_out = 0;
    }
    uint8_t deadline = UDFNUML + 50;    /* 50 frames = 50 ms */
    while (len) {
        while (!(UEINTX & _BV(RWAL))) {
            SREG = sreg;                /* let USB interrupts run while waiting */
            if (UDFNUML == deadline || !configuration) {
                tx_timed_out = 1;
                return false;
            }
            cli();
            UENUM = TX_EP;
        }
        while (len && (UEINTX & _BV(RWAL))) {
            UEDATX = *buf++;
            len--;
        }
        if (!(UEINTX & _BV(RWAL)))      /* bank full: send it */
            UEINTX = RELEASE_TX;
        flush_timer = 4;
        SREG = sreg;
        if (len) {
            cli();
            UENUM = TX_EP;
        }
    }
    return true;
}

bool usb_serial_putchar(uint8_t c)
{
    return usb_serial_write(&c, 1);
}

void usb_serial_flush(void)
{
    uint8_t sreg = SREG;
    cli();
    if (configuration && flush_timer) {
        UENUM = TX_EP;
        if (UEINTX & _BV(RWAL))
            UEINTX = RELEASE_TX;
        flush_timer = 0;
    }
    SREG = sreg;
}
