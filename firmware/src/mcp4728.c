#include "mcp4728.h"
#include "twi.h"

/*
 * "Multi-Write" command (datasheet 5.6.2), one channel:
 *   byte 1: 0 1 0 0 0 DAC1 DAC0 /UDAC
 *   byte 2: VREF PD1 PD0 Gx D11 D10 D9 D8
 *   byte 3: D7 .. D0
 * /UDAC = 0 makes the output update as soon as the write is acknowledged,
 * which matters here because the board ties /LDAC high permanently.
 */
bool mcp4728_set(uint8_t addr, uint8_t channel, uint16_t code)
{
    if (code > 4095)
        code = 4095;
    uint8_t buf[3] = {
        (uint8_t)(0x40 | ((channel & 0x03) << 1)),      /* /UDAC = 0 */
        (uint8_t)(0x80 | ((code >> 8) & 0x0F)),         /* VREF=internal, PD=normal, G=x1 */
        (uint8_t)(code & 0xFF),
    };
    return twi_write(addr, buf, sizeof buf);
}
