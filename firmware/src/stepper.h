/*
 * Four independent step generators (X, Y, Z, E) with trapezoidal speed
 * profiles. Each axis can run its own move at the same time as the others.
 */
#ifndef STEPPER_H
#define STEPPER_H

#include <stdbool.h>
#include <stdint.h>

enum { AXIS_X, AXIS_Y, AXIS_Z, AXIS_E, NUM_AXES };

/* Highest step rate per axis (steps/s). All four at this rate together
 * still leave most of the CPU free. */
#define STEPPER_MAX_SPS 8000u
/* Slowest step rate: 2 MHz timer / 65535 ticks, about 31 steps/s. Slower
 * requests run at that rate instead. */
#define STEPPER_MIN_SPS 31u

void stepper_init(void);

/* Driver output stage on/off (the A4982 /ENABLE pin). */
void stepper_enable(uint8_t axis, bool on);
bool stepper_enabled(uint8_t axis);

/* Start a relative move of `steps` (sign = direction), accelerating at
 * `accel` steps/s^2 up to `max_sps` steps/s, then decelerating to a stop.
 * Returns immediately. Ignored if that axis is already moving. */
void stepper_move(uint8_t axis, int32_t steps, uint16_t max_sps, uint32_t accel);
bool stepper_busy(uint8_t axis);

/* Decelerate the axis's current move to a stop as quickly as the move's own
 * acceleration allows. No effect when idle. */
void stepper_stop(uint8_t axis);

/* Absolute position in microsteps, counted from power-up or the last
 * stepper_set_position(). */
int32_t stepper_position(uint8_t axis);
void stepper_set_position(uint8_t axis, int32_t pos);

/* Speed-profile update. Call every 1 ms from a timer interrupt. */
void stepper_tick(void);

#endif
