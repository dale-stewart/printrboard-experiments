/* Command console on the USB serial port. Type `help` for the commands. */
#ifndef CONSOLE_H
#define CONSOLE_H

#include <stdbool.h>

/* dac_ok: whether the motor-current DAC answered at start-up. */
void console_init(bool dac_ok);

/* Call continuously from the main loop: handles input, reports finished
 * moves, and runs the demo. */
void console_poll(void);

#endif
