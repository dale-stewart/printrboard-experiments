/*
 * Optional start-up trace for debugging without a console (build with
 * `make TRACE=1`). Progress markers go to the first EEPROM bytes, which the
 * DFU bootloader can read back: `make trace-read`.
 *
 *   byte 0  furthest start-up stage reached (TRACE_* below)
 *   byte 1  reset cause (MCUSR) of the last start
 *   byte 2  USBSTA a few ms after attaching (bit 0 = VBUS seen)
 *   byte 3  USB events seen since start (TRACE_USB_* bits)
 *   byte 4  number of starts (stops at 250), so a reset loop shows up
 *   byte 5  0x5A once initialised
 */
#ifndef TRACE_H
#define TRACE_H

#define TRACE_MAIN       0xA1
#define TRACE_SYSTEM     0xA2
#define TRACE_DAC        0xA3
#define TRACE_PLL_WAIT   0xA4
#define TRACE_PLL_LOCK   0xA5
#define TRACE_ATTACHED   0xA6
#define TRACE_LOOP       0xA7

#define TRACE_USB_RESET  0x01
#define TRACE_USB_SOF    0x02
#define TRACE_USB_SETUP  0x04
#define TRACE_USB_ADDR   0x08
#define TRACE_USB_DESC   0x10
#define TRACE_USB_CONFIG 0x20
#define TRACE_USB_DTR    0x40

#ifdef TRACE
#include <avr/eeprom.h>
#define TRACE_SET(addr, v) eeprom_update_byte((uint8_t *)(addr), (v))
#define TRACE_STAGE(v)     TRACE_SET(0, (v))
#define TRACE_USB(bit) do {                                         \
        uint8_t f_ = eeprom_read_byte((uint8_t *)3);                \
        if (!(f_ & (bit)))                                          \
            eeprom_update_byte((uint8_t *)3, f_ | (bit));           \
    } while (0)
static inline void trace_start(uint8_t reset_cause)
{
    if (eeprom_read_byte((uint8_t *)5) != 0x5A) {
        TRACE_SET(4, 0);
        TRACE_SET(5, 0x5A);
    }
    uint8_t n = eeprom_read_byte((uint8_t *)4);
    if (n < 250)
        TRACE_SET(4, n + 1);
    TRACE_SET(1, reset_cause);
    TRACE_SET(2, 0);
    TRACE_SET(3, 0);
    TRACE_STAGE(TRACE_MAIN);
}
#else
#define TRACE_SET(addr, v) ((void)0)
#define TRACE_STAGE(v)     ((void)0)
#define TRACE_USB(bit)     ((void)0)
#define trace_start(c)     ((void)(c))
#endif

#endif
