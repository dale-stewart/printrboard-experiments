/*
 * USB CDC-ACM ("virtual serial port") device for the AT90USB1286.
 *
 * The board enumerates as /dev/ttyACM* on Linux (no driver needed). Line
 * coding (baud rate etc.) is accepted and ignored: data moves at USB speed.
 */
#ifndef USB_SERIAL_H
#define USB_SERIAL_H

#include <stdbool.h>
#include <stdint.h>

/* Start the USB controller and attach to the bus. Enables interrupts. */
void usb_init(void);

/* Detach from the bus and stop the USB controller. */
void usb_shutdown(void);

/* PLLCSR value that locked (0 = PLL never locked, USB off). */
uint8_t usb_pll_config(void);

/* True once the host has configured the device. */
bool usb_configured(void);

/* True while a terminal has the port open (host asserts DTR). */
bool usb_serial_dtr(void);

/* Next received byte, or -1 if none is waiting. Never blocks. */
int16_t usb_serial_getchar(void);

/* Queue bytes for the host. Output is discarded while no terminal has the
 * port open, and dropped (returns false) if the host stops reading for
 * ~50 ms, so a closed or stuck terminal can never hang the firmware. */
bool usb_serial_write(const uint8_t *buf, uint16_t len);
bool usb_serial_putchar(uint8_t c);

/* Send any partly filled packet now (otherwise it goes within ~4 ms). */
void usb_serial_flush(void);

#endif
