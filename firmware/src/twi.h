/* Minimal blocking I2C (TWI) master for the AT90USB1286. */
#ifndef TWI_H
#define TWI_H

#include <stdint.h>
#include <stdbool.h>

void twi_init(uint32_t scl_hz);

/* Write len bytes to 7-bit address addr. Returns true if every byte was ACKed. */
bool twi_write(uint8_t addr, const uint8_t *data, uint8_t len);

#endif
