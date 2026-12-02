/* Board bring-up, a millisecond clock, and the jump to the DFU bootloader. */
#ifndef SYSTEM_H
#define SYSTEM_H

#include <stdint.h>

/* Safe pin states (heaters, fan off; drivers disabled), 16 MHz clock,
 * endstop pull-ups, and the 1 ms tick on Timer0. Call before sei(). */
void system_init(void);

/* MCUSR as it was at the last reset (EXTRF, WDRF, BORF, PORF bits). */
extern uint8_t reset_cause;

/* Milliseconds since start-up (wraps after ~49 days). */
uint32_t millis(void);

/* Byte address where the boot section starts, read from the BOOTSZ fuses.
 * The Atmel DFU bootloader is 8 KB, at 0x1E000. */
uint32_t bootloader_address(void);

/* Disable everything, detach from USB, and restart into the DFU bootloader
 * so the board can be flashed without the BOOT jumper. Does not return. */
void enter_bootloader(void) __attribute__((noreturn));

#endif
