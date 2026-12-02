/*
 * Command console on the USB serial port.
 *
 * Line-based: type a command and press Enter. Ctrl-C stops any motion.
 * Replies are plain text; a finished move prints "done, position N" so
 * scripts can wait for it.
 */
#include "console.h"
#include "board.h"
#include "mcp4728.h"
#include "stepper.h"
#include "system.h"
#include "usb_serial.h"

#include <avr/pgmspace.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <util/delay.h>

#ifndef MOTOR_CURRENT_MA
#define MOTOR_CURRENT_MA 400      /* per-phase trip current at start-up */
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

/* The A4982 is rated 2 A, but it has no heatsink here and relies on the
 * board's copper for cooling, so stay well clear of that. */
#define MAX_CURRENT_MA 1500
#define STEPS_PER_REV  ((uint32_t)FULL_STEPS_PER_REV * MICROSTEPS)
#define MAX_RPM        ((uint16_t)((uint32_t)STEPPER_MAX_SPS * 60 / STEPS_PER_REV))
#define MAX_ACCEL_RPS2 100

_Static_assert(MOTOR_CURRENT_MA <= MAX_CURRENT_MA, "MOTOR_CURRENT_MA above 1.5 A; are you sure?");
_Static_assert(DEMO_RPM > 0 && DEMO_RPM <= MAX_RPM,
               "DEMO_RPM too high for the step generator at this microstepping");
_Static_assert(DEMO_ACCEL_RPS2 > 0 && DEMO_ACCEL_RPS2 <= MAX_ACCEL_RPS2, "DEMO_ACCEL_RPS2 out of range");

static bool dac_ok;
static uint16_t current_ma = MOTOR_CURRENT_MA;
static uint16_t rpm = DEMO_RPM;
static uint16_t accel_rps2 = DEMO_ACCEL_RPS2;

static bool was_connected;
static bool reporting;            /* a move we started: say when it ends */
static bool demo;
static bool demo_moving;          /* else pausing until demo_wait_until */
static int8_t demo_dir;
static uint32_t demo_wait_until;

#define LINE_MAX 48
static char line[LINE_MAX + 1];
static uint8_t line_len;
static uint8_t esc_state;         /* skipping an ANSI escape (arrow keys) */
static char prev_char;

/* ---- Output ---------------------------------------------------------- */

static int put(char c, FILE *f)
{
    (void)f;
    if (c == '\n')
        usb_serial_putchar('\r');
    usb_serial_putchar(c);
    return 0;
}

static FILE out = FDEV_SETUP_STREAM(put, NULL, _FDEV_SETUP_WRITE);

#define say(fmt, ...) printf_P(PSTR(fmt), ##__VA_ARGS__)

static void prompt(void)
{
    say("> ");
    for (uint8_t i = 0; i < line_len; i++)
        putchar(line[i]);
}

/* Print a message that isn't a reply to the line being typed: start a fresh
 * line, then put the prompt and the partial input back. */
#define notify(fmt, ...) do { say("\r\n" fmt "\n", ##__VA_ARGS__); prompt(); } while (0)

static uint16_t sps_for_rpm(uint16_t r)  { return (uint32_t)r * STEPS_PER_REV / 60; }
static uint32_t accel_steps(void)        { return (uint32_t)accel_rps2 * STEPS_PER_REV; }

/* ---- Motion helpers -------------------------------------------------- */

static bool apply_current(uint16_t ma)
{
    bool ok = mcp4728_set(MCP4728_ADDR, DAC_CH_X, mcp4728_code_for_ma(ma, RSENSE_MILLIOHM));
    /* Unused axes get 0 V; their drivers stay disabled anyway. */
    ok = ok && mcp4728_set(MCP4728_ADDR, DAC_CH_Y, 0);
    ok = ok && mcp4728_set(MCP4728_ADDR, DAC_CH_Z, 0);
    ok = ok && mcp4728_set(MCP4728_ADDR, DAC_CH_E, 0);
    return ok;
}

/* Common checks before any move. Prints the reason and returns false if the
 * motor can't move now. */
static bool ready_to_move(void)
{
    if (!dac_ok) {
        say("error: motor current DAC not responding; motor stays off "
            "(retry with: current <mA>)\n");
        return false;
    }
    if (stepper_busy()) {
        say("error: still moving (stop first)\n");
        return false;
    }
    if (!stepper_enabled()) {
        stepper_enable(true);
        _delay_ms(2);               /* A4982 output-enable to step: generous */
    }
    return true;
}

static void start_move(int32_t steps)
{
    stepper_move(steps, sps_for_rpm(rpm), accel_steps());
    reporting = true;
}

/* ---- Commands -------------------------------------------------------- */

static bool parse_int(const char *s, int32_t *v)
{
    if (!s)
        return false;
    char *end;
    long n = strtol(s, &end, 10);
    if (end == s || *end)
        return false;
    *v = n;
    return true;
}

static void cmd_help(void)
{
    say("commands (motor on MOT-X):\n"
        "  status             position, settings, endstops, DAC\n"
        "  move <steps>       relative move in microsteps (negative = reverse)\n"
        "  rev <n>            relative move of n revolutions\n"
        "  stop               decelerate to a stop (also Ctrl-C)\n"
        "  speed <rpm>        top speed, 1-%u\n"
        "  accel <rev/s^2>    acceleration, 1-%u\n"
        "  current <mA>       motor current, 0-%u\n"
        "  zero               call the current position 0\n"
        "  off                release the motor (no holding torque)\n"
        "  demo               back and forth until any key\n"
        "  boot               restart into the DFU bootloader to flash\n",
        MAX_RPM, MAX_ACCEL_RPS2, MAX_CURRENT_MA);
}

static void cmd_status(void)
{
    int32_t pos = stepper_position();
    int32_t whole = pos / (int32_t)STEPS_PER_REV;
    uint16_t frac = (uint16_t)((labs(pos) % STEPS_PER_REV) * 100 / STEPS_PER_REV);
    say("motor:    %s, %s\n",
        stepper_enabled() ? "enabled" : "released",
        demo ? "demo running" : stepper_busy() ? "moving" : "idle");
    say("position: %ld microsteps (%s%ld.%02u rev)\n",
        (long)pos, (pos < 0 && whole == 0) ? "-" : "", (long)whole, frac);
    say("current:  %u mA, DAC %s\n", current_ma, dac_ok ? "ok" : "NOT RESPONDING");
    say("speed:    %u rpm (%u steps/s), accel %u rev/s^2\n",
        rpm, sps_for_rpm(rpm), accel_rps2);
    say("stepping: %u full steps/rev x %u microsteps\n", FULL_STEPS_PER_REV, MICROSTEPS);
    say("endstops: X %s, Y %s, Z %s (raw input level)\n",
        (X_STOP_PIN & _BV(X_STOP_BIT)) ? "high" : "low",
        (Y_STOP_PIN & _BV(Y_STOP_BIT)) ? "high" : "low",
        (Z_STOP_PIN & _BV(Z_STOP_BIT)) ? "high" : "low");
    say("uptime:   %lu s; bootloader at 0x%05lX; PLLCSR 0x%02X\n",
        (unsigned long)(millis() / 1000), (unsigned long)bootloader_address(),
        usb_pll_config());
}

static void execute(char *s)
{
    char *cmd = strtok(s, " \t");
    char *arg = strtok(NULL, " \t");
    char *extra = strtok(NULL, " \t");
    int32_t v;

    if (!cmd)
        return;
    if (extra) {
        say("error: too many arguments\n");
        return;
    }

    if (!strcmp_P(cmd, PSTR("help")) || !strcmp_P(cmd, PSTR("?"))) {
        cmd_help();
    } else if (!strcmp_P(cmd, PSTR("status"))) {
        cmd_status();
    } else if (!strcmp_P(cmd, PSTR("move"))) {
        if (!parse_int(arg, &v) || v == 0) {
            say("usage: move <steps>, e.g. move 3200 or move -800\n");
        } else if (ready_to_move()) {
            start_move(v);
            say("ok\n");
        }
    } else if (!strcmp_P(cmd, PSTR("rev"))) {
        if (!parse_int(arg, &v) || v == 0 || labs(v) > 10000) {
            say("usage: rev <n>, n = -10000..10000, not 0\n");
        } else if (ready_to_move()) {
            start_move(v * (int32_t)STEPS_PER_REV);
            say("ok\n");
        }
    } else if (!strcmp_P(cmd, PSTR("stop"))) {
        demo = false;
        stepper_stop();
        say("ok\n");
    } else if (!strcmp_P(cmd, PSTR("speed"))) {
        if (!arg) {
            say("speed: %u rpm\n", rpm);
        } else if (!parse_int(arg, &v) || v < 1 || v > MAX_RPM) {
            say("usage: speed <rpm>, 1-%u\n", MAX_RPM);
        } else {
            rpm = v;
            say("ok (next move)\n");
        }
    } else if (!strcmp_P(cmd, PSTR("accel"))) {
        if (!arg) {
            say("accel: %u rev/s^2\n", accel_rps2);
        } else if (!parse_int(arg, &v) || v < 1 || v > MAX_ACCEL_RPS2) {
            say("usage: accel <rev/s^2>, 1-%u\n", MAX_ACCEL_RPS2);
        } else {
            accel_rps2 = v;
            say("ok (next move)\n");
        }
    } else if (!strcmp_P(cmd, PSTR("current"))) {
        if (!arg) {
            say("current: %u mA\n", current_ma);
        } else if (!parse_int(arg, &v) || v < 0 || v > MAX_CURRENT_MA) {
            say("usage: current <mA>, 0-%u\n", MAX_CURRENT_MA);
        } else {
            dac_ok = apply_current(v);
            if (dac_ok) {
                current_ma = v;
                say("ok, VREF %u mV\n", mcp4728_code_for_ma(v, RSENSE_MILLIOHM) / 2);
            } else {
                stepper_stop();
                say("error: DAC not responding; moves are refused until it does\n");
            }
        }
    } else if (!strcmp_P(cmd, PSTR("zero"))) {
        if (stepper_busy()) {
            say("error: still moving\n");
        } else {
            stepper_set_position(0);
            say("ok\n");
        }
    } else if (!strcmp_P(cmd, PSTR("off"))) {
        if (stepper_busy()) {
            say("error: still moving (stop first)\n");
        } else {
            stepper_enable(false);
            say("ok, motor released\n");
        }
    } else if (!strcmp_P(cmd, PSTR("demo"))) {
        if (ready_to_move()) {
            demo = true;
            demo_moving = false;
            demo_dir = 1;
            demo_wait_until = millis();
            say("demo: %u rev each way at %u rpm; press any key to stop\n", DEMO_REVS, rpm);
        }
    } else if (!strcmp_P(cmd, PSTR("boot"))) {
        say("restarting into the DFU bootloader (03eb:2ffb)\n");
        usb_serial_flush();
        _delay_ms(50);
        enter_bootloader();
    } else {
        say("unknown command '%s'; type help\n", cmd);
    }
}

/* ---- Input ----------------------------------------------------------- */

static void handle_char(char c)
{
    char prev = prev_char;
    prev_char = c;

    if (demo) {                     /* any key ends the demo */
        demo = false;
        stepper_stop();
        reporting = true;
        say("\ndemo stopping\n");
        if (c != '\r' && c != '\n')
            return;
    }

    if (esc_state) {                /* ESC [ ... final byte: ignore */
        if (esc_state == 1)
            esc_state = (c == '[') ? 2 : 0;
        else if (c >= 0x40 && c <= 0x7E)
            esc_state = 0;
        return;
    }

    switch (c) {
    case 0x1B:
        esc_state = 1;
        return;
    case 0x03:                      /* Ctrl-C */
        stepper_stop();
        line_len = 0;
        say("^C\n");
        prompt();
        return;
    case '\b':
    case 0x7F:
        if (line_len) {
            line_len--;
            say("\b \b");
        }
        return;
    case '\n':
        if (prev == '\r')           /* CR LF: already handled the CR */
            return;
        /* fall through */
    case '\r':
        say("\n");
        line[line_len] = '\0';
        line_len = 0;
        execute(line);
        prompt();
        return;
    default:
        if (c >= ' ' && c < 0x7F && line_len < LINE_MAX) {
            line[line_len++] = c;
            putchar(c);
        }
    }
}

/* ---- Main loop hooks ------------------------------------------------- */

void console_init(bool ok)
{
    dac_ok = ok;
    stdout = &out;
}

void console_poll(void)
{
    /* Greet each time a terminal opens the port. */
    bool connected = usb_serial_dtr();
    if (connected && !was_connected) {
        _delay_ms(10);              /* some terminals open, then configure */
        say("\nPrintrboard F5 console (built " __DATE__ " " __TIME__ ")\n");
        if (!dac_ok)
            say("warning: motor current DAC not responding; motor stays off\n");
        say("type help for commands\n");
        line_len = 0;
        prompt();
    }
    was_connected = connected;

    int16_t c;
    while ((c = usb_serial_getchar()) >= 0)
        handle_char((char)c);

    if (demo) {
        if (demo_moving) {
            if (!stepper_busy()) {          /* move finished: pause */
                demo_moving = false;
                demo_wait_until = millis() + DEMO_PAUSE_MS;
            }
        } else if ((int32_t)(millis() - demo_wait_until) >= 0) {
            stepper_move(demo_dir * (int32_t)(DEMO_REVS * STEPS_PER_REV),
                         sps_for_rpm(rpm), accel_steps());
            demo_dir = -demo_dir;
            demo_moving = true;
        }
    }

    if (reporting && !stepper_busy()) {
        reporting = false;
        notify("done, position %ld", (long)stepper_position());
    }

    usb_serial_flush();
}
