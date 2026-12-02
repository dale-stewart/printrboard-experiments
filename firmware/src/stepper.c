/*
 * Step generation for four axes.
 *
 * Timer1 and Timer3 run freely at 2 MHz (0.5 us per tick). Each axis owns
 * one output-compare channel: X = Timer1 A, Y = Timer1 B, Z = Timer1 C,
 * E = Timer3 A. Its compare interrupt pulses STEP and moves the compare
 * register on by the axis's current step interval, so every axis keeps its
 * own rate independently of the others.
 *
 * Speed profiles are updated once per millisecond in stepper_tick(): the
 * speed changes by accel/1000 each tick, and the step interval is
 * recomputed from it (one division per moving axis per ms, instead of one
 * per step). A move accelerates until it reaches its top speed or half its
 * length, cruises, and starts slowing down when the steps left equal the
 * steps it took to speed up; acceleration and deceleration are mirror
 * images.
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

struct axis {
    /* shared with the step interrupt */
    volatile bool busy;
    volatile uint32_t total;          /* steps in this move */
    volatile uint32_t done;           /* steps issued so far */
    volatile uint16_t interval;       /* timer ticks between steps */
    volatile int32_t position;
    int8_t dir;
    /* speed profile, updated in stepper_tick() */
    uint8_t phase;
    uint32_t v, v_min, v_max, dv;     /* steps/s << V_SHIFT */
    uint32_t ramp;                    /* steps spent accelerating */
};

static struct axis ax[NUM_AXES];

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
    return ax[axis].busy;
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

static uint16_t interval_for(uint32_t v)
{
    uint32_t c = ((uint32_t)TIMER_HZ << V_SHIFT) / v;
    return c > 65535u ? 65535u : (uint16_t)c;
}

void stepper_move(uint8_t axis, int32_t steps, uint16_t max_sps, uint32_t accel)
{
    struct axis *a = &ax[axis];
    if (a->busy || steps == 0 || max_sps == 0 || accel == 0)
        return;
    if (max_sps > STEPPER_MAX_SPS)
        max_sps = STEPPER_MAX_SPS;

    /* Starting speed: the rate a motor accelerating from rest at `accel`
     * would average over its first step, 1 / (0.676 * sqrt(2 / a)) (the
     * 0.676 is Austin's first-step correction). Never below what the
     * 16-bit timer can time, never above the top speed. */
    float v0 = sqrtf((float)accel / 2.0f) / 0.676f;
    uint32_t v_min = (uint32_t)v0 << V_SHIFT;
    if (v_min < ((uint32_t)STEPPER_MIN_SPS << V_SHIFT))
        v_min = (uint32_t)STEPPER_MIN_SPS << V_SHIFT;
    uint32_t v_max = (uint32_t)max_sps << V_SHIFT;
    if (v_min > v_max)
        v_min = v_max;

    uint32_t dv = (accel << V_SHIFT) / 1000u;   /* per 1 ms tick */
    if (dv == 0)
        dv = 1;

    uint32_t total = steps > 0 ? (uint32_t)steps : (uint32_t)(-steps);

    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        if (steps > 0) {
            PORTA |= dir_bit[axis];
            a->dir = 1;
        } else {
            PORTA &= ~dir_bit[axis];
            a->dir = -1;
        }
        a->total = total;
        a->done = 0;
        a->v_min = v_min;
        a->v_max = v_max;
        a->dv = dv;
        a->v = v_min;
        a->ramp = 0;
        a->phase = v_min >= v_max ? CRUISE : ACCEL;
        a->interval = interval_for(v_min);
        a->busy = true;

        /* First step one interval from now: also gives the A4982 its
         * 200 ns DIR set-up time. */
        *ocr[axis] = *tcnt[axis] + a->interval;
        *tifr[axis] = ocie[axis];     /* flag bits line up with enable bits */
        *timsk[axis] |= ocie[axis];
    }
}

void stepper_stop(uint8_t axis)
{
    struct axis *a = &ax[axis];
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        if (!a->busy || a->phase == DECEL)
            return;
        /* Slowing down from here takes as many steps as speeding up did. */
        uint32_t k = a->phase == ACCEL ? a->done : a->ramp;
        if (k == 0)
            k = 1;
        if (a->done + k < a->total)
            a->total = a->done + k;
        a->ramp = k;
        a->phase = DECEL;
    }
}

/* Called from the 1 ms timer interrupt, so step interrupts can't run while
 * it reads their counters. */
void stepper_tick(void)
{
    for (uint8_t i = 0; i < NUM_AXES; i++) {
        struct axis *a = &ax[i];
        if (!a->busy)
            continue;
        uint32_t left = a->total - a->done;
        uint32_t v = a->v;

        switch (a->phase) {
        case ACCEL:
            if (left <= a->done) {            /* half way: turn round */
                a->ramp = a->done;
                a->phase = DECEL;
            } else {
                v += a->dv;
                if (v >= a->v_max) {
                    v = a->v_max;
                    a->ramp = a->done;
                    a->phase = CRUISE;
                }
            }
            break;
        case CRUISE:
            if (left <= a->ramp)
                a->phase = DECEL;
            break;
        }
        if (a->phase == DECEL)
            v = v > a->v_min + a->dv ? v - a->dv : a->v_min;

        if (v != a->v) {
            a->v = v;
            a->interval = interval_for(v);
        }
    }
}

/* One step on `axis`, then schedule the next. Inlined into each vector. */
static inline __attribute__((always_inline)) void step(uint8_t axis)
{
    struct axis *a = &ax[axis];
    PORTA |= step_bit[axis];

    uint32_t done = a->done + 1;
    a->done = done;
    a->position += a->dir;
    if (done >= a->total) {
        *timsk[axis] &= ~ocie[axis];
        a->busy = false;
    } else {
        /* If this interrupt ran late (another interrupt held it up) the
         * next compare could already be behind the counter, and would then
         * wait a whole 32 ms timer wrap. Push it to just ahead instead. */
        uint16_t now = *tcnt[axis];
        uint16_t next = *ocr[axis] + a->interval;
        if ((int16_t)(next - now) < MIN_AHEAD)
            next = now + MIN_AHEAD;
        *ocr[axis] = next;
    }

    _delay_us(1);                     /* A4982 minimum STEP high time */
    PORTA &= ~step_bit[axis];
}

ISR(TIMER1_COMPA_vect) { step(AXIS_X); }
ISR(TIMER1_COMPB_vect) { step(AXIS_Y); }
ISR(TIMER1_COMPC_vect) { step(AXIS_Z); }
ISR(TIMER3_COMPA_vect) { step(AXIS_E); }
