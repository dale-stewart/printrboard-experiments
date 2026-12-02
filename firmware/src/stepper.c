/*
 * Step pulses come from the Timer1 compare-match interrupt. Each interrupt
 * issues one STEP pulse and loads the delay until the next one.
 *
 * Speed ramps use David Austin's real-time approximation
 * ("Generate stepper-motor speed profiles in real time", 2005):
 *   accelerating:  c_n = c_(n-1) - 2*c_(n-1) / (4n + 1)
 *   decelerating:  the same curve run backwards
 * where c is the delay between steps in timer ticks. c is kept in 24.8 fixed
 * point so the small per-step corrections are not lost to rounding.
 */
#include "stepper.h"
#include "board.h"

#include <avr/interrupt.h>
#include <math.h>
#include <util/atomic.h>
#include <util/delay.h>

#define TIMER_HZ  (F_CPU / 8)        /* Timer1 prescaler /8 -> 2 MHz, 0.5 us/tick */
#define FP_SHIFT  8

static volatile bool busy;
static volatile int32_t position;    /* microsteps */
static int8_t dir;                   /* +1 / -1 for the current move */
static uint32_t total;               /* steps in this move */
static uint32_t done;                /* steps issued so far */
static uint32_t ramp;                /* steps spent accelerating (and decelerating) */
static uint32_t c;                   /* current interval, ticks << FP_SHIFT */
static uint32_t c_min;               /* interval at full speed, ticks << FP_SHIFT */
static uint32_t c_start;             /* first (slowest) interval, ticks << FP_SHIFT */

void stepper_init(void)
{
    X_STEP_PORT &= ~_BV(X_STEP_BIT);
    X_DIR_PORT  &= ~_BV(X_DIR_BIT);
    X_STEP_DDR  |= _BV(X_STEP_BIT);
    X_DIR_DDR   |= _BV(X_DIR_BIT);

    TCCR1A = 0;
    TCCR1B = 0;                      /* stopped until a move starts */
    TIMSK1 = _BV(OCIE1A);
}

void stepper_enable(bool on)
{
    if (on)
        X_EN_PORT &= ~_BV(X_EN_BIT); /* active low */
    else
        X_EN_PORT |= _BV(X_EN_BIT);
}

bool stepper_enabled(void)
{
    return !(X_EN_PORT & _BV(X_EN_BIT));
}

bool stepper_busy(void)
{
    return busy;
}

int32_t stepper_position(void)
{
    int32_t p;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) { p = position; }
    return p;
}

void stepper_set_position(int32_t pos)
{
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) { position = pos; }
}

void stepper_stop(void)
{
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        if (!busy)
            return;
        /* The speed now matches step k of the ramp, where k is the steps
         * accelerated so far (or the full ramp once cruising). Shorten the
         * move so exactly k steps remain and mark them all as ramp: the ISR
         * then runs the deceleration curve from this speed. Already
         * decelerating means the move ends sooner anyway. */
        uint32_t k = done < ramp ? done : ramp;
        if (k == 0)
            k = 1;
        if (done + k < total) {
            total = done + k;
            ramp = k;
        }
    }
}

void stepper_move(int32_t steps, uint16_t max_sps, uint32_t accel)
{
    if (busy || steps == 0 || max_sps == 0 || accel == 0)
        return;
    if (max_sps > STEPPER_MAX_SPS)
        max_sps = STEPPER_MAX_SPS;

    if (steps > 0) {
        X_DIR_PORT |= _BV(X_DIR_BIT);
        dir = 1;
        total = (uint32_t)steps;
    } else {
        X_DIR_PORT &= ~_BV(X_DIR_BIT);
        dir = -1;
        total = (uint32_t)(-steps);
    }
    _delay_us(1);                    /* A4982 DIR setup time is 200 ns */

    c_min = ((uint32_t)TIMER_HZ << FP_SHIFT) / max_sps;
    if (c_min > (65535ul << FP_SHIFT))   /* below ~31 steps/s the 16-bit */
        c_min = 65535ul << FP_SHIFT;     /* timer can't wait long enough  */

    /* First delay: c0 = 0.676 * f * sqrt(2 / a). The 0.676 factor corrects
     * the error of the approximation on the first step. Clamp to what the
     * 16-bit timer can count. */
    float c0f = 0.676f * (float)TIMER_HZ * sqrtf(2.0f / (float)accel);
    if (c0f > 65535.0f)
        c0f = 65535.0f;
    c = (uint32_t)c0f << FP_SHIFT;
    if (c < c_min)
        c = c_min;
    c_start = c;

    /* Steps needed to reach max speed: v^2 / (2a). Short moves become a
     * triangle: accelerate for half, decelerate for half. */
    ramp = ((uint32_t)max_sps * max_sps) / (2u * accel);
    if (ramp > total / 2)
        ramp = total / 2;

    done = 0;
    busy = true;

    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        OCR1A = (uint16_t)(c >> FP_SHIFT);
        TCNT1 = 0;
        TIFR1 = _BV(OCF1A);
        TCCR1B = _BV(WGM12) | _BV(CS11);   /* CTC on OCR1A, clk/8: go */
    }
}

ISR(TIMER1_COMPA_vect)
{
    X_STEP_PORT |= _BV(X_STEP_BIT);
    _delay_us(1);                    /* A4982 minimum STEP high time is 1 us */

    done++;
    position += dir;
    uint32_t left = total - done;

    if (left == 0) {
        TCCR1B = 0;                  /* stop the timer */
        busy = false;
    } else {
        if (done < ramp) {
            /* accelerating: n == done */
            c -= (2 * c) / (4 * done + 1);
            if (c < c_min)
                c = c_min;
        } else if (left <= ramp) {
            /* decelerating: mirror image, indexed by steps remaining */
            c += (2 * c) / (4 * left - 1);
            if (c > c_start)         /* never slower than the start, which */
                c = c_start;         /* also keeps c within the 16-bit timer */
        } else {
            c = c_min;
        }
        /* In CTC mode OCR1A is not double-buffered; this write lands well
         * before TCNT1 reaches it because c_min >= 250 ticks at 8000 sps. */
        OCR1A = (uint16_t)(c >> FP_SHIFT);
    }

    X_STEP_PORT &= ~_BV(X_STEP_BIT);
}
