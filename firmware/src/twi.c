#include "twi.h"

#include <avr/io.h>
#include <util/twi.h>

/* Give up on a stuck bus instead of hanging forever. At 100 kHz one byte
 * takes ~90 us, so this many polls is far more than any legitimate wait. */
#define TWI_TIMEOUT 20000u

static bool wait_twint(void)
{
    for (uint16_t i = 0; i < TWI_TIMEOUT; i++) {
        if (TWCR & _BV(TWINT))
            return true;
    }
    return false;
}

void twi_init(uint32_t scl_hz)
{
    TWSR = 0;                                   /* prescaler 1 */
    TWBR = (uint8_t)(((F_CPU / scl_hz) - 16) / 2);
    TWCR = _BV(TWEN);
}

static void stop(void)
{
    TWCR = _BV(TWINT) | _BV(TWSTO) | _BV(TWEN);
}

bool twi_write(uint8_t addr, const uint8_t *data, uint8_t len)
{
    TWCR = _BV(TWINT) | _BV(TWSTA) | _BV(TWEN);
    if (!wait_twint() || (TW_STATUS != TW_START && TW_STATUS != TW_REP_START))
        goto fail;

    TWDR = (uint8_t)(addr << 1) | TW_WRITE;
    TWCR = _BV(TWINT) | _BV(TWEN);
    if (!wait_twint() || TW_STATUS != TW_MT_SLA_ACK)
        goto fail;

    for (uint8_t i = 0; i < len; i++) {
        TWDR = data[i];
        TWCR = _BV(TWINT) | _BV(TWEN);
        if (!wait_twint() || TW_STATUS != TW_MT_DATA_ACK)
            goto fail;
    }
    stop();
    return true;

fail:
    stop();
    return false;
}
