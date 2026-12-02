/*
 * Step generation for four axes, independently or as coordinated lines.
 *
 * Timer1 and Timer3 run freely at 2 MHz (0.5 us per tick). Each axis owns
 * one output-compare channel for its own moves: X = Timer1 A, Y = Timer1 B,
 * Z = Timer1 C, E = Timer3 A. Its compare interrupt pulses STEP and moves
 * the compare register on by the axis's current step interval, so every
 * axis keeps its own rate independently of the others.
 *
 * A coordinated line uses one more channel, Timer3 B. Its interrupt times
 * the steps of the line's longest axis (the "dominant" axis, which steps on
 * every interrupt); the other axes in the line step in proportion using
 * Bresenham's integer algorithm, so all of them start and finish together.
 *
 * Speed profiles (one per axis plus one for the line) are updated once per
 * millisecond in stepper_tick(): the speed changes by accel/1000 each tick,
 * and the step interval is recomputed from it (one division per moving
 * profile per ms, instead of one per step). A move accelerates until it
 * reaches its top speed or half its length, cruises, and starts slowing
 * down when the steps left equal the steps it took to speed up;
 * acceleration and deceleration are mirror images.
 */
#include "stepper.h"
#include "board.h"

#include <avr/interrupt.h>
#include <math.h>
#include <util/atomic.h>
#include <util/delay.h>

#define TIMER_HZ   (F_CPU / 8)        /* prescaler /8 -> 2 MHz */
#define V_SHIFT    8                  /* speeds in 1/256 steps/s */
#define MIN_AHEAD  40                 /* ticks: schedule no closer than 20 us */

enum { ACCEL, CRUISE, DECEL };

/* A trapezoidal speed profile over `total` steps. */
struct profile {
    /* shared with the step interrupt */
    volatile bool busy;
    volatile uint32_t total;          /* steps in this move */
    volatile uint32_t done;           /* steps issued so far */
    volatile uint16_t interval;       /* timer ticks between steps */
    /* updated in stepper_tick() */
    uint8_t phase;
    uint32_t v, v_min, v_max, dv;     /* steps/s << V_SHIFT */
    uint32_t ramp;                    /* steps spent accelerating */
};

struct axis {
    struct profile p;                 /* this axis's own moves */
    volatile int32_t position;
    int8_t dir;
};

static struct axis ax[NUM_AXES];

/* The coordinated line in progress, if any. */
static struct {
    struct profile p;                 /* in steps of the dominant axis */
    uint8_t mask;                     /* axes taking part */
    uint32_t longest;                 /* dominant axis's steps (fixed, even
                                         when a stop shortens the profile) */
    uint32_t steps[NUM_AXES];         /* |steps| per axis */
    uint32_t err[NUM_AXES];           /* Bresenham accumulators */
} line;

/* Per-axis hardware. */
static const uint8_t step_bit[NUM_AXES] = { _BV(PA0), _BV(PA2), _BV(PA4), _BV(PA6) };
static const uint8_t dir_bit[NUM_AXES]  = { _BV(PA1), _BV(PA3), _BV(PA5), _BV(PA7) };

static volatile uint16_t *const ocr[NUM_AXES] = { &OCR1A, &OCR1B, &OCR1C, &OCR3A };
static volatile uint16_t *const tcnt[NUM_AXES] = { &TCNT1, &TCNT1, &TCNT1, &TCNT3 };
static volatile uint8_t *const timsk[NUM_AXES] = { &TIMSK1, &TIMSK1, &TIMSK1, &TIMSK3 };
static volatile uint8_t *const tifr[NUM_AXES] = { &TIFR1, &TIFR1, &TIFR1, &TIFR3 };
static const uint8_t ocie[NUM_AXES] = { _BV(OCIE1A), _BV(OCIE1B), _BV(OCIE1C), _BV(OCIE3A) };

void stepper_init(void)
{
    PORTA = 0;                        /* all STEP and DIR low */
    DDRA = ALL_STEPDIR_MASK;

    TCCR1A = 0;                       /* normal mode, free-running */
    TCCR1B = _BV(CS11);               /* clk/8 */
    TCCR3A = 0;
    TCCR3B = _BV(CS31);
    TIMSK1 = 0;
    TIMSK3 = 0;
}

void stepper_enable(uint8_t axis, bool on)
{
    /* /ENABLE is active low. The pins are on two ports, so spell them out. */
    switch (axis) {
    case AXIS_X: if (on) X_EN_PORT &= ~_BV(X_EN_BIT); else X_EN_PORT |= _BV(X_EN_BIT); break;
    case AXIS_Y: if (on) Y_EN_PORT &= ~_BV(Y_EN_BIT); else Y_EN_PORT |= _BV(Y_EN_BIT); break;
    case AXIS_Z: if (on) Z_EN_PORT &= ~_BV(Z_EN_BIT); else Z_EN_PORT |= _BV(Z_EN_BIT); break;
    case AXIS_E: if (on) E_EN_PORT &= ~_BV(E_EN_BIT); else E_EN_PORT |= _BV(E_EN_BIT); break;
    }
}

bool stepper_enabled(uint8_t axis)
{
    switch (axis) {
    case AXIS_X: return !(X_EN_PORT & _BV(X_EN_BIT));
    case AXIS_Y: return !(Y_EN_PORT & _BV(Y_EN_BIT));
    case AXIS_Z: return !(Z_EN_PORT & _BV(Z_EN_BIT));
    case AXIS_E: return !(E_EN_PORT & _BV(E_EN_BIT));
    }
    return false;
}

bool stepper_busy(uint8_t axis)
{
    return ax[axis].p.busy || (line.p.busy && (line.mask & (1u << axis)));
}

int32_t stepper_position(uint8_t axis)
{
    int32_t p;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) { p = ax[axis].position; }
    return p;
}

void stepper_set_position(uint8_t axis, int32_t pos)
{
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) { ax[axis].position = pos; }
}

/* ---- Speed profiles -------------------------------------------------- */

static uint16_t interval_for(uint32_t v)
{
    uint32_t c = ((uint32_t)TIMER_HZ << V_SHIFT) / v;
    return c > 65535u ? 65535u : (uint16_t)c;
}

/* Set up a profile for `total` steps. Call with interrupts off. */
static void profile_start(struct profile *p, uint32_t total, uint32_t max_sps, uint32_t accel)
{
    if (max_sps > STEPPER_MAX_SPS)
        max_sps = STEPPER_MAX_SPS;
    if (accel == 0)
        accel = 1;

    /* Starting speed: the rate a motor accelerating from rest at `accel`
     * would average over its first step, 1 / (0.676 * sqrt(2 / a)) (the
     * 0.676 is Austin's first-step correction). Never below what the
     * 16-bit timer can time, never above the top speed. */
    float v0 = sqrtf((float)accel / 2.0f) / 0.676f;
    uint32_t v_min = (uint32_t)v0 << V_SHIFT;
    if (v_min < ((uint32_t)STEPPER_MIN_SPS << V_SHIFT))
        v_min = (uint32_t)STEPPER_MIN_SPS << V_SHIFT;
    uint32_t v_max = max_sps << V_SHIFT;
    if (v_min > v_max)
        v_min = v_max;

    uint32_t dv = (accel << V_SHIFT) / 1000u;   /* per 1 ms tick */
    p->dv = dv ? dv : 1;
    p->total = total;
    p->done = 0;
    p->v_min = v_min;
    p->v_max = v_max;
    p->v = v_min;
    p->ramp = 0;
    p->phase = v_min >= v_max ? CRUISE : ACCEL;
    p->interval = interval_for(v_min);
    p->busy = true;
}

static void profile_stop(struct profile *p)
{
    if (!p->busy || p->phase == DECEL)
        return;
    /* Slowing down from here takes as many steps as speeding up did. */
    uint32_t k = p->phase == ACCEL ? p->done : p->ramp;
    if (k == 0)
        k = 1;
    if (p->done + k < p->total)
        p->total = p->done + k;
    p->ramp = k;
    p->phase = DECEL;
}

/* One 1 ms update. Runs in the timer interrupt, so step interrupts can't
 * change the counters while it reads them. */
static void profile_tick(struct profile *p)
{
    if (!p->busy)
        return;
    uint32_t left = p->total - p->done;
    uint32_t v = p->v;

    switch (p->phase) {
    case ACCEL:
        if (left <= p->done) {            /* half way: turn round */
            p->ramp = p->done;
            p->phase = DECEL;
        } else {
            v += p->dv;
            if (v >= p->v_max) {
                v = p->v_max;
                p->ramp = p->done;
                p->phase = CRUISE;
            }
        }
        break;
    case CRUISE:
        if (left <= p->ramp)
            p->phase = DECEL;
        break;
    }
    if (p->phase == DECEL)
        v = v > p->v_min + p->dv ? v - p->dv : p->v_min;

    if (v != p->v) {
        p->v = v;
        p->interval = interval_for(v);
    }
}

void stepper_tick(void)
{
    for (uint8_t i = 0; i < NUM_AXES; i++)
        profile_tick(&ax[i].p);
    profile_tick(&line.p);
}

/* Next compare time, `interval` after the last one. If this interrupt ran
 * late (another interrupt held it up) that could already be behind the
 * counter and would then wait a whole 32 ms timer wrap, so push it to just
 * ahead instead. */
static inline uint16_t next_compare(uint16_t last, uint16_t interval, uint16_t now)
{
    uint16_t next = last + interval;
    if ((int16_t)(next - now) < MIN_AHEAD)
        next = now + MIN_AHEAD;
    return next;
}

static void set_dir(uint8_t axis, int32_t steps)
{
    if (steps > 0) {
        PORTA |= dir_bit[axis];
        ax[axis].dir = 1;
    } else {
        PORTA &= ~dir_bit[axis];
        ax[axis].dir = -1;
    }
}

/* ---- Single-axis moves ----------------------------------------------- */

void stepper_move(uint8_t axis, int32_t steps, uint16_t max_sps, uint32_t accel)
{
    if (stepper_busy(axis) || steps == 0 || max_sps == 0 || accel == 0)
        return;
    uint32_t total = steps > 0 ? (uint32_t)steps : (uint32_t)(-steps);

    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        set_dir(axis, steps);
        profile_start(&ax[axis].p, total, max_sps, accel);
        /* First step one interval from now: also gives the A4982 its
         * 200 ns DIR set-up time. */
        *ocr[axis] = *tcnt[axis] + ax[axis].p.interval;
        *tifr[axis] = ocie[axis];     /* flag bits line up with enable bits */
        *timsk[axis] |= ocie[axis];
    }
}

void stepper_stop(uint8_t axis)
{
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        profile_stop(&ax[axis].p);
        if (line.p.busy && (line.mask & (1u << axis)))
            profile_stop(&line.p);    /* the whole line slows down together */
    }
}

/* One step on `axis`, then schedule the next. Inlined into each vector. */
static inline __attribute__((always_inline)) void step(uint8_t axis)
{
    struct axis *a = &ax[axis];
    PORTA |= step_bit[axis];

    uint32_t done = a->p.done + 1;
    a->p.done = done;
    a->position += a->dir;
    if (done >= a->p.total) {
        *timsk[axis] &= ~ocie[axis];
        a->p.busy = false;
    } else {
        *ocr[axis] = next_compare(*ocr[axis], a->p.interval, *tcnt[axis]);
    }

    _delay_us(1);                     /* A4982 minimum STEP high time */
    PORTA &= ~step_bit[axis];
}

ISR(TIMER1_COMPA_vect) { step(AXIS_X); }
ISR(TIMER1_COMPB_vect) { step(AXIS_Y); }
ISR(TIMER1_COMPC_vect) { step(AXIS_Z); }
ISR(TIMER3_COMPA_vect) { step(AXIS_E); }

/* ---- Coordinated lines ----------------------------------------------- */

bool stepper_line(const int32_t steps[NUM_AXES], const uint16_t max_sps[NUM_AXES],
                  const uint32_t accel[NUM_AXES])
{
    uint8_t mask = 0;
    uint32_t n[NUM_AXES], longest = 0;
    for (uint8_t i = 0; i < NUM_AXES; i++) {
        n[i] = steps[i] >= 0 ? (uint32_t)steps[i] : (uint32_t)(-steps[i]);
        if (n[i]) {
            if (stepper_busy(i))
                return false;
            mask |= 1u << i;
            if (n[i] > longest)
                longest = n[i];
        }
    }
    if (!mask || line.p.busy)
        return false;

    /* Axis i moves n[i]/longest as fast as the dominant axis, so the line
     * may go at most limit_i * longest / n[i] (in dominant-axis steps) for
     * each axis's speed and acceleration limits. Take the tightest. */
    float v = STEPPER_MAX_SPS, a = 1e9f;
    for (uint8_t i = 0; i < NUM_AXES; i++) {
        if (!n[i])
            continue;
        float scale = (float)longest / (float)n[i];
        if (max_sps[i] * scale < v)
            v = max_sps[i] * scale;
        if (accel[i] * scale < a)
            a = accel[i] * scale;
    }

    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        line.mask = mask;
        line.longest = longest;
        for (uint8_t i = 0; i < NUM_AXES; i++) {
            line.steps[i] = n[i];
            line.err[i] = longest / 2;     /* centred: steps spread evenly */
            if (n[i])
                set_dir(i, steps[i]);
        }
        profile_start(&line.p, longest, (uint32_t)v, (uint32_t)a);
        OCR3B = TCNT3 + line.p.interval;
        TIFR3 = _BV(OCF3B);
        TIMSK3 |= _BV(OCIE3B);
    }
    return true;
}

ISR(TIMER3_COMPB_vect)
{
    /* Bresenham: each axis accumulates its step count every interrupt and
     * steps whenever that passes the dominant axis's count. */
    uint32_t longest = line.longest;
    uint8_t pulse = 0;
    for (uint8_t i = 0; i < NUM_AXES; i++) {
        if (!(line.mask & (1u << i)))
            continue;
        uint32_t e = line.err[i] + line.steps[i];
        if (e >= longest) {
            e -= longest;
            pulse |= step_bit[i];
            ax[i].position += ax[i].dir;
        }
        line.err[i] = e;
    }
    PORTA |= pulse;

    uint32_t done = line.p.done + 1;
    line.p.done = done;
    if (done >= line.p.total) {
        TIMSK3 &= ~_BV(OCIE3B);
        line.p.busy = false;
    } else {
        OCR3B = next_compare(OCR3B, line.p.interval, TCNT3);
    }

    _delay_us(1);                     /* A4982 minimum STEP high time */
    PORTA &= ~pulse;
}
