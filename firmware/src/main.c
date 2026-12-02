/*
 * Printrboard Rev F5 firmware: a command console on the USB serial port
 * that drives the four steppers on MOT-X/Y/Z/E.
 *
 * Connect 12 V and USB, then open the port (`make console`) and type `help`.
 * Start-up defaults come from the Makefile, e.g. `make flash MOTOR_CURRENT_MA=600`.
 */
#include "board.h"
#include "console.h"
#include "mcp4728.h"
#include "stepper.h"
#include "system.h"
#include "trace.h"
#include "twi.h"
#include "usb_serial.h"

#include <avr/interrupt.h>
#include <util/delay.h>

#ifndef MOTOR_CURRENT_MA
#define MOTOR_CURRENT_MA 400
#endif

int main(void)
{
    system_init();
    trace_start(reset_cause);
    TRACE_STAGE(TRACE_SYSTEM);
    stepper_init();

    twi_init(100000);
    _delay_ms(10);                   /* let the DAC settle after power-up */

    /* Program all four motor currents (the drivers stay disabled until a
     * move). If the DAC doesn't answer, the console reports it and refuses
     * to move motors at an unknown current. */
    uint16_t code = mcp4728_code_for_ma(MOTOR_CURRENT_MA, RSENSE_MILLIOHM);
    bool ok = mcp4728_set(MCP4728_ADDR, DAC_CH_X, code);
    ok = ok && mcp4728_set(MCP4728_ADDR, DAC_CH_Y, code);
    ok = ok && mcp4728_set(MCP4728_ADDR, DAC_CH_Z, code);
    ok = ok && mcp4728_set(MCP4728_ADDR, DAC_CH_E, code);

    TRACE_STAGE(TRACE_DAC);
    console_init(ok);
    usb_init();                      /* also enables interrupts */
    TRACE_STAGE(TRACE_ATTACHED);
#ifdef TRACE
    _delay_ms(20);
    TRACE_SET(2, USBSTA);
#endif

    TRACE_STAGE(TRACE_LOOP);
    for (;;)
        console_poll();
}
