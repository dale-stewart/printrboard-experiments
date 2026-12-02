/*
 * Command console on the USB serial port.
 *
 * Line-based: type a command and press Enter. Ctrl-C stops all motion.
 * Most commands take an optional axis list (x, y, z, e in any combination,
 * or "all"); without one they apply to all four axes. Replies are plain
 * text; finished moves print "done: x 3200, y -800" so scripts can wait.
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
#include <util/atomic.h>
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

static const char axis_name[NUM_AXES] = { 'x', 'y', 'z', 'e' };
static const uint8_t dac_channel[NUM_AXES] = { DAC_CH_X, DAC_CH_Y, DAC_CH_Z, DAC_CH_E };
#define ALL_AXES 0x0F

static bool dac_ok;
static uint16_t current_ma[NUM_AXES] = { MOTOR_CURRENT_MA, MOTOR_CURRENT_MA, MOTOR_CURRENT_MA, MOTOR_CURRENT_MA };
static uint16_t rpm[NUM_AXES] = { DEMO_RPM, DEMO_RPM, DEMO_RPM, DEMO_RPM };
static uint16_t accel_rps2[NUM_AXES] = { DEMO_ACCEL_RPS2, DEMO_ACCEL_RPS2, DEMO_ACCEL_RPS2, DEMO_ACCEL_RPS2 };

static bool was_connected;
static uint8_t reporting;         /* axes whose finished move we announce */
static uint8_t demo;              /* axes running the demo */
static uint8_t demo_moving;       /* of those, the ones mid-move (else pausing) */
static int8_t demo_dir[NUM_AXES];
static uint32_t demo_wait_until[NUM_AXES];

#define LINE_MAX 48
static char line[LINE_MAX + 1];
static uint8_t line_len;
static uint8_t esc_state;         /* skipping an ANSI escape (arrow keys) */
static char prev_char;

#define FOR_AXES(mask, i) for (uint8_t i = 0; i < NUM_AXES; i++) if ((mask) & (1u << i))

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

static uint16_t sps_for_rpm(uint16_t r)      { return (uint32_t)r * STEPS_PER_REV / 60; }
static uint32_t accel_steps(uint8_t axis)    { return (uint32_t)accel_rps2[axis] * STEPS_PER_REV; }

/* ---- Motion helpers -------------------------------------------------- */

static bool apply_current(uint8_t axis, uint16_t ma)
{
    return mcp4728_set(MCP4728_ADDR, dac_channel[axis],
                       mcp4728_code_for_ma(ma, RSENSE_MILLIOHM));
}

/* Checks before moving the axes in `mask`. Prints the reason and returns
 * false if they can't move now; otherwise enables their drivers. */
static bool ready_to_move(uint8_t mask)
{
    if (!dac_ok) {
        say("error: motor current DAC not responding; motors stay off "
            "(retry with: current <mA>)\n");
        return false;
    }
    bool ok = true;
    FOR_AXES(mask, i) {
        if (stepper_busy(i)) {
            say("error: %c still moving (stop first)\n", axis_name[i]);
            ok = false;
        }
    }
    if (!ok)
        return false;
    bool waited = false;
    FOR_AXES(mask, i) {
        if (!stepper_enabled(i)) {
            stepper_enable(i, true);
            if (!waited) {
                _delay_ms(2);           /* A4982 output-enable to step: generous */
                waited = true;
            }
        }
    }
    return true;
}

static void start_moves(uint8_t mask, int32_t steps)
{
    FOR_AXES(mask, i)
        stepper_move(i, steps, sps_for_rpm(rpm[i]), accel_steps(i));
    reporting |= mask;
}

static void stop_axes(uint8_t mask)
{
    demo &= ~mask;
    FOR_AXES(mask, i) {
        if (stepper_busy(i))
            reporting |= 1u << i;
        stepper_stop(i);
    }
}

/* ---- Parsing --------------------------------------------------------- */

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

/* "x", "xz", "all", ... -> bit mask; 0 if the token isn't an axis list. */
static uint8_t parse_axes(const char *s)
{
    if (!s)
        return 0;
    if (!strcmp_P(s, PSTR("all")))
        return ALL_AXES;
    uint8_t mask = 0;
    for (; *s; s++) {
        const char *p = memchr(axis_name, *s | 0x20, NUM_AXES);
        if (!p)
            return 0;
        mask |= 1u << (p - axis_name);
    }
    return mask;
}

/* Show a per-axis setting, e.g. "speed: x 60, y 60, z 60, e 60 rpm". */
static void show_setting(const char *name_P, const uint16_t *val, const char *unit_P, uint8_t mask)
{
    printf_P(PSTR("%S:"), name_P);
    bool first = true;
    FOR_AXES(mask, i) {
        say("%s %c %u", first ? "" : ",", axis_name[i], val[i]);
        first = false;
    }
    printf_P(PSTR(" %S\n"), unit_P);
}

/* ---- Commands -------------------------------------------------------- */

/* line x3200 y-1600 z2r: coordinated move. Each argument is an axis letter
 * and a microstep count; a trailing r means revolutions instead. */
static void cmd_line(uint8_t argc, char **argv)
{
    int32_t steps[NUM_AXES] = { 0 };
    uint16_t sps[NUM_AXES];
    uint32_t acc[NUM_AXES];
    uint8_t mask = 0;
    for (uint8_t k = 0; k < argc; k++) {
        char *t = argv[k];
        uint8_t m = 0;
        const char *p = memchr(axis_name, *t | 0x20, NUM_AXES);
        if (p)
            m = 1u << (p - axis_name);
        char *end;
        long n = strtol(t + 1, &end, 10);
        bool revs = (*end | 0x20) == 'r';
        if (revs)
            end++;
        if (!m || end == t + 1 || *end || (mask & m)) {
            say("usage: line <axis><steps>..., e.g. line x3200 y-1600, "
                "or line x2r y-1r for revolutions; each axis once\n");
            return;
        }
        if (revs ? labs(n) > 10000 : labs(n) > 10000L * (long)STEPS_PER_REV) {
            say("error: %s too far (limit 10000 rev)\n", t);
            return;
        }
        mask |= m;
        steps[p - axis_name] = revs ? n * (int32_t)STEPS_PER_REV : n;
    }
    for (uint8_t i = 0; i < NUM_AXES; i++)
        if (!steps[i])
            mask &= ~(1u << i);         /* x0 takes no part */
    if (!mask) {
        say("usage: line <axis><steps>..., e.g. line x3200 y-1600\n");
        return;
    }
    if (!ready_to_move(mask))
        return;
    for (uint8_t i = 0; i < NUM_AXES; i++) {
        sps[i] = sps_for_rpm(rpm[i]);
        acc[i] = accel_steps(i);
    }
    if (stepper_line(steps, sps, acc)) {
        reporting |= mask;
        say("ok\n");
    } else {
        say("error: another line is still running\n");
    }
}

static void cmd_help(void)
{
    say("commands; [axes] is any of x y z e (e.g. xy), or all (the default):\n"
        "  status                position, settings, endstops, DAC\n"
        "  move [axes] <steps>   relative move in microsteps (negative = reverse)\n"
        "  rev [axes] <n>        relative move of n revolutions\n"
        "  line x<n> y<n> ...    coordinated move: axes start and finish together\n"
        "                        (n in microsteps; n followed by r = revolutions)\n"
        "  stop [axes]           decelerate to a stop (Ctrl-C stops all)\n"
        "  speed [axes] [rpm]    top speed, 1-%u\n"
        "  accel [axes] [rev/s^2] acceleration, 1-%u\n"
        "  current [axes] [mA]   motor current, 0-%u\n"
        "  zero [axes]           call the current position 0\n"
        "  off [axes]            release the motors (no holding torque)\n"
        "  demo [axes]           back and forth until any key\n"
        "  boot                  restart into the DFU bootloader to flash\n",
        MAX_RPM, MAX_ACCEL_RPS2, MAX_CURRENT_MA);
}

static void cmd_status(void)
{
    say("axis  driver    state   position              current  speed     accel\n");
    for (uint8_t i = 0; i < NUM_AXES; i++) {
        int32_t pos = stepper_position(i);
        int32_t whole = pos / (int32_t)STEPS_PER_REV;
        uint16_t frac = (uint16_t)((labs(pos) % STEPS_PER_REV) * 100 / STEPS_PER_REV);
        say("%c     %-8s  %-6s  %9ld (%s%ld.%02u rev)  %4u mA  %3u rpm  %3u rev/s^2\n",
            axis_name[i],
            stepper_enabled(i) ? "enabled" : "released",
            (demo & (1u << i)) ? "demo" : stepper_busy(i) ? "moving" : "idle",
            (long)pos, (pos < 0 && whole == 0) ? "-" : "", (long)whole, frac,
            current_ma[i], rpm[i], accel_rps2[i]);
    }
    say("DAC %s; %u full steps/rev x %u microsteps\n",
        dac_ok ? "ok" : "NOT RESPONDING (motors stay off)", FULL_STEPS_PER_REV, MICROSTEPS);
    say("endstops: X %s, Y %s, Z %s (raw input level)\n",
        (X_STOP_PIN & _BV(X_STOP_BIT)) ? "high" : "low",
        (Y_STOP_PIN & _BV(Y_STOP_BIT)) ? "high" : "low",
        (Z_STOP_PIN & _BV(Z_STOP_BIT)) ? "high" : "low");
    say("uptime %lu s; bootloader at 0x%05lX; PLLCSR 0x%02X\n",
        (unsigned long)(millis() / 1000), (unsigned long)bootloader_address(),
        usb_pll_config());
}

/* speed / accel / current: show, or set for the given axes. */
static void cmd_setting(const char *name_P, uint16_t *val, const char *unit_P,
                        uint8_t mask, const char *arg, int32_t lo, int32_t hi)
{
    int32_t v;
    if (!arg) {
        show_setting(name_P, val, unit_P, mask);
        return;
    }
    if (!parse_int(arg, &v) || v < lo || v > hi) {
        printf_P(PSTR("usage: %S [axes] <%S>, %ld-%ld\n"), name_P, unit_P, (long)lo, (long)hi);
        return;
    }
    FOR_AXES(mask, i)
        val[i] = v;
    say("ok (next move)\n");
}

static void execute(char *s)
{
    char *argv[6];
    uint8_t argc = 0;
    int32_t v;

    for (char *t = strtok(s, " \t"); t; t = strtok(NULL, " \t")) {
        if (argc == sizeof argv / sizeof argv[0]) {
            say("error: too many arguments\n");
            return;
        }
        argv[argc++] = t;
    }
    if (!argc)
        return;

    char *cmd = argv[0];
    if (!strcmp_P(cmd, PSTR("line"))) {
        cmd_line(argc - 1, argv + 1);
        return;
    }
    char *arg = argc > 1 ? argv[1] : NULL;
    char *arg2 = argc > 2 ? argv[2] : NULL;

    /* Optional axis list first; default all axes. */
    uint8_t mask = parse_axes(arg);
    bool had_axes = mask != 0;
    if (mask) {
        arg = arg2;
        arg2 = argc > 3 ? argv[3] : NULL;
    } else {
        mask = ALL_AXES;
    }
    if (arg2 || argc > 4) {
        if (had_axes || parse_axes(arg2))
            say("error: too many arguments\n");
        else
            say("error: '%s' is not an axis list (any of x y z e, or all)\n", arg);
        return;
    }

    if (!strcmp_P(cmd, PSTR("help")) || !strcmp_P(cmd, PSTR("?"))) {
        cmd_help();
    } else if (!strcmp_P(cmd, PSTR("status"))) {
        cmd_status();
    } else if (!strcmp_P(cmd, PSTR("move"))) {
        if (!parse_int(arg, &v) || v == 0) {
            say("usage: move [axes] <steps>, e.g. move 3200 or move xy -800\n");
        } else if (ready_to_move(mask)) {
            start_moves(mask, v);
            say("ok\n");
        }
    } else if (!strcmp_P(cmd, PSTR("rev"))) {
        if (!parse_int(arg, &v) || v == 0 || labs(v) > 10000) {
            say("usage: rev [axes] <n>, n = -10000..10000, not 0\n");
        } else if (ready_to_move(mask)) {
            start_moves(mask, v * (int32_t)STEPS_PER_REV);
            say("ok\n");
        }
    } else if (!strcmp_P(cmd, PSTR("stop"))) {
        stop_axes(mask);
        say("ok\n");
    } else if (!strcmp_P(cmd, PSTR("speed"))) {
        cmd_setting(PSTR("speed"), rpm, PSTR("rpm"), mask, arg, 1, MAX_RPM);
    } else if (!strcmp_P(cmd, PSTR("accel"))) {
        cmd_setting(PSTR("accel"), accel_rps2, PSTR("rev/s^2"), mask, arg, 1, MAX_ACCEL_RPS2);
    } else if (!strcmp_P(cmd, PSTR("current"))) {
        if (!arg) {
            show_setting(PSTR("current"), current_ma, PSTR("mA"), mask);
        } else if (!parse_int(arg, &v) || v < 0 || v > MAX_CURRENT_MA) {
            say("usage: current [axes] <mA>, 0-%u\n", MAX_CURRENT_MA);
        } else {
            bool ok = true;
            FOR_AXES(mask, i) {
                if (apply_current(i, v))
                    current_ma[i] = v;
                else
                    ok = false;
            }
            dac_ok = ok;
            if (ok) {
                say("ok, VREF %u mV\n", mcp4728_code_for_ma(v, RSENSE_MILLIOHM) / 2);
            } else {
                stop_axes(ALL_AXES);
                say("error: DAC not responding; moves are refused until it does\n");
            }
        }
    } else if (!strcmp_P(cmd, PSTR("zero"))) {
        bool ok = true;
        FOR_AXES(mask, i) {
            if (stepper_busy(i)) {
                say("error: %c still moving\n", axis_name[i]);
                ok = false;
            }
        }
        if (ok) {
            FOR_AXES(mask, i)
                stepper_set_position(i, 0);
            say("ok\n");
        }
    } else if (!strcmp_P(cmd, PSTR("off"))) {
        bool ok = true;
        FOR_AXES(mask, i) {
            if (stepper_busy(i)) {
                say("error: %c still moving (stop first)\n", axis_name[i]);
                ok = false;
            }
        }
        if (ok) {
            FOR_AXES(mask, i)
                stepper_enable(i, false);
            say("ok, released\n");
        }
    } else if (!strcmp_P(cmd, PSTR("demo"))) {
        if (arg) {
            say("usage: demo [axes]\n");
        } else if (ready_to_move(mask)) {
            uint32_t now = millis();
            FOR_AXES(mask, i) {
                demo_dir[i] = 1;
                demo_wait_until[i] = now;
            }
            demo = mask;
            demo_moving = 0;
            say("demo: %u rev each way; press any key to stop\n", DEMO_REVS);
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
        stop_axes(demo);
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
        stop_axes(ALL_AXES);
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

static void run_demo(void)
{
    FOR_AXES(demo, i) {
        uint8_t bit = 1u << i;
        if (demo_moving & bit) {
            if (!stepper_busy(i)) {         /* move finished: pause */
                demo_moving &= ~bit;
                demo_wait_until[i] = millis() + DEMO_PAUSE_MS;
            }
        } else if ((int32_t)(millis() - demo_wait_until[i]) >= 0) {
            stepper_move(i, demo_dir[i] * (int32_t)(DEMO_REVS * STEPS_PER_REV),
                         sps_for_rpm(rpm[i]), accel_steps(i));
            demo_dir[i] = -demo_dir[i];
            demo_moving |= bit;
        }
    }
}

/* One line for every axis that finished since the last poll. */
static void report_done(void)
{
    /* Snapshot all axes at once, so the axes of a line (which finish on
     * the same interrupt) are reported together. */
    uint8_t finished = 0;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        FOR_AXES(reporting, i)
            if (!stepper_busy(i))
                finished |= 1u << i;
    }
    if (!finished)
        return;
    reporting &= ~finished;
    say("\r\ndone:");
    bool first = true;
    FOR_AXES(finished, i) {
        say("%s %c %ld", first ? "" : ",", axis_name[i], (long)stepper_position(i));
        first = false;
    }
    say("\n");
    prompt();
}

void console_poll(void)
{
    /* Greet each time a terminal opens the port. */
    bool connected = usb_serial_dtr();
    if (connected && !was_connected) {
        _delay_ms(10);              /* some terminals open, then configure */
        say("\nPrintrboard F5 console (built " __DATE__ " " __TIME__ ")\n");
        if (!dac_ok)
            say("warning: motor current DAC not responding; motors stay off\n");
        say("type help for commands\n");
        line_len = 0;
        prompt();
    }
    was_connected = connected;

    int16_t c;
    while ((c = usb_serial_getchar()) >= 0)
        handle_char((char)c);

    if (demo)
        run_demo();
    report_done();

    usb_serial_flush();
}
