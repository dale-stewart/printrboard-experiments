/*
 * Printrboard Rev F5 - first experiment: drive the X stepper back and forth.
 *
 * Plug a stepper into MOT-X (JP9), supply 12 V on the power input, and the
 * motor turns DEMO_REVS revolutions one way, pauses, turns back, and repeats.
 *
 * Tunables come from the Makefile (e.g. `make flash MOTOR_CURRENT_MA=600`).
 */
#include "board.h"
#include "mcp4728.h"
#include "stepper.h"
#include "twi.h"

#include <avr/interrupt.h>
#include <avr/power.h>
#include <avr/sleep.h>
#include <avr/wdt.h>
#include <util/delay.h>

#ifndef MOTOR_CURRENT_MA
#define MOTOR_CURRENT_MA 400      /* per-phase trip current */
#endif
#ifndef FULL_STEPS_PER_REV
#define FULL_STEPS_PER_REV 200    /* 1.8 degree motor */
#endif
#ifndef MICROSTEPS
#define MICROSTEPS 16             /* must match the MS-X solder jumpers */
#endif
#ifndef DEMO_REVS
#define DEMO_REVS 1
#endif
#ifndef DEMO_RPM
#define DEMO_RPM 60
#endif
#ifndef DEMO_ACCEL_RPS2
#define DEMO_ACCEL_RPS2 2         /* revolutions per second squared */
#endif
#ifndef DEMO_PAUSE_MS
#define DEMO_PAUSE_MS 500
#endif

#define STEPS_PER_REV ((uint32_t)FULL_STEPS_PER_REV * MICROSTEPS)
#define DEMO_SPS      ((uint32_t)DEMO_RPM * STEPS_PER_REV / 60)
#define DEMO_ACCEL    ((uint32_t)DEMO_ACCEL_RPS2 * STEPS_PER_REV)

/* The A4982 is rated 2 A, but it has no heatsink here and relies on the
 * board's copper for cooling, so stay well clear of that. Raise this limit deliberately if needed. */
_Static_assert(MOTOR_CURRENT_MA <= 1500, "MOTOR_CURRENT_MA above 1.5 A; are you sure?");
_Static_assert(DEMO_SPS > 0 && DEMO_SPS <= STEPPER_MAX_SPS,
               "DEMO_RPM too high for the step generator at this microstepping");

/*
 * Runs before main(). If we were started by a watchdog reset (the DFU
 * bootloader uses one to launch the application), the watchdog stays enabled
 * and would reset us every 15 ms unless it is turned off right away.
 */
void early_init(void) __attribute__((naked, used, section(".init3")));
void early_init(void)
{
    MCUSR = 0;
    wdt_disable();
}

static void board_init(void)
{
    /* Heater and fan MOSFETs: drive low = off, and keep them that way. */
    POWER_OUT_PORT &= ~POWER_OUT_MASK;
    POWER_OUT_DDR  |= POWER_OUT_MASK;

    /* All four drivers disabled (pins high) before making them outputs, so
     * there is no low glitch on /ENABLE. */
    X_EN_PORT |= _BV(X_EN_BIT);  X_EN_DDR |= _BV(X_EN_BIT);
    Y_EN_PORT |= _BV(Y_EN_BIT);  Y_EN_DDR |= _BV(Y_EN_BIT);
    Z_EN_PORT |= _BV(Z_EN_BIT);  Z_EN_DDR |= _BV(Z_EN_BIT);
    E_EN_PORT |= _BV(E_EN_BIT);  E_EN_DDR |= _BV(E_EN_BIT);

    /* All STEP/DIR lines low. */
    PORTA = 0;
    DDRA = ALL_STEPDIR_MASK;
}

static void halt(void)
{
    stepper_enable(false);
    cli();
    set_sleep_mode(SLEEP_MODE_PWR_DOWN);
    for (;;)
        sleep_mode();
}

int main(void)
{
    /* The CKDIV8 fuse may leave us at 2 MHz; run at the full 16 MHz. */
    clock_prescale_set(clock_div_1);

    board_init();
    stepper_init();

    twi_init(100000);
    _delay_ms(10);                   /* let the DAC settle after power-up */

    /* Program the motor current. Unused axes get 0 V (their drivers are
     * disabled anyway). If the DAC doesn't answer, don't run the motor with
     * an unknown current. */
    bool ok = mcp4728_set(MCP4728_ADDR, DAC_CH_X,
                          mcp4728_code_for_ma(MOTOR_CURRENT_MA, RSENSE_MILLIOHM));
    ok = ok && mcp4728_set(MCP4728_ADDR, DAC_CH_Y, 0);
    ok = ok && mcp4728_set(MCP4728_ADDR, DAC_CH_Z, 0);
    ok = ok && mcp4728_set(MCP4728_ADDR, DAC_CH_E, 0);
    if (!ok)
        halt();

    sei();
    stepper_enable(true);
    _delay_ms(2);                    /* A4982 output-enable to step: generous */

    for (;;) {
        stepper_move((int32_t)(DEMO_REVS * STEPS_PER_REV), DEMO_SPS, DEMO_ACCEL);
        while (stepper_busy())
            ;
        _delay_ms(DEMO_PAUSE_MS);

        stepper_move(-(int32_t)(DEMO_REVS * STEPS_PER_REV), DEMO_SPS, DEMO_ACCEL);
        while (stepper_busy())
            ;
        _delay_ms(DEMO_PAUSE_MS);
    }
}
