/* Single-axis step generator on Timer1 with trapezoidal acceleration. */
#ifndef STEPPER_H
#define STEPPER_H

#include <stdint.h>
#include <stdbool.h>

/* Highest step rate this generator will produce (steps/s). The ISR does a
 * 32-bit divide per step (~40 us worst case), so leave plenty of margin. */
#define STEPPER_MAX_SPS 8000u
/* Slowest step rate: 2 MHz timer / 65535 ticks, about 31 steps/s. Slower
 * requests run at that rate instead. */

void stepper_init(void);
void stepper_enable(bool on);
bool stepper_enabled(void);

/* Start a relative move of `steps` (sign = direction), accelerating at
 * `accel` steps/s^2 up to `max_sps` steps/s, then decelerating to a stop.
 * Returns immediately; poll stepper_busy(). Ignored if a move is running. */
void stepper_move(int32_t steps, uint16_t max_sps, uint32_t accel);
bool stepper_busy(void);

/* Decelerate the current move to a stop as quickly as the move's own
 * acceleration allows. No effect when idle. */
void stepper_stop(void);

/* Absolute position in microsteps, counted from power-up or the last
 * stepper_set_position(). */
int32_t stepper_position(void);
void stepper_set_position(int32_t pos);

#endif
