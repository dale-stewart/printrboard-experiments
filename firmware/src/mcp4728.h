/* MCP4728 quad 12-bit DAC: sets the A4982 VREF (motor current) per axis. */
#ifndef MCP4728_H
#define MCP4728_H

#include <stdint.h>
#include <stdbool.h>

/* Set one channel's output (0..4095) using the internal 2.048 V reference,
 * gain x1, so 1 LSB = 0.5 mV. Updates the output immediately; does NOT
 * touch the chip's EEPROM (the power-on value stays whatever was stored).
 * Returns false if the DAC did not acknowledge. */
bool mcp4728_set(uint8_t addr, uint8_t channel, uint16_t code);

/* DAC code for a given A4982 trip current with the board's sense resistors.
 * I_trip = VREF / (8 * Rs)  ->  VREF_mV = I_mA * 8 * Rs_ohm. */
static inline uint16_t mcp4728_code_for_ma(uint16_t ma, uint16_t rsense_milliohm)
{
    uint32_t vref_mv = (uint32_t)ma * 8u * rsense_milliohm / 1000u;
    uint32_t code = vref_mv * 2u;               /* 0.5 mV per LSB */
    return code > 4095u ? 4095u : (uint16_t)code;
}

#endif
