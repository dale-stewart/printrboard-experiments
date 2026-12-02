#include "system.h"
#include "board.h"
#include "stepper.h"
#include "usb_serial.h"

#include <avr/boot.h>
#include <avr/interrupt.h>
#include <avr/power.h>
#include <avr/wdt.h>
#include <util/atomic.h>
#include <util/delay.h>

/*
 * Entering the bootloader: set a key in RAM that start-up code doesn't
 * clear, then let the watchdog reset the chip. Right after the reset, before
 * any of our own initialisation, early_init() sees the key and jumps to the
 * boot section. Going through a reset means the bootloader starts with every
 * peripheral in its reset state, exactly as if it had been entered with the
 * BOOT jumper.
 */
#define BOOT_KEY 0xDF00B007ul
static uint32_t boot_key __attribute__((section(".noinit")));
uint8_t reset_cause __attribute__((section(".noinit")));

static void jump_to_bootloader(void)
{
    /* Function pointers are word addresses on AVR. */
    void (*boot)(void) = (void (*)(void))(uint16_t)(bootloader_address() / 2);
    boot();
}

/*
 * Runs before main() and before .data/.bss are set up. If we were started
 * by a watchdog reset (ours, or the DFU bootloader's "launch"), the watchdog
 * stays enabled and would reset us every 15 ms unless turned off right away.
 */
void early_init(void) __attribute__((naked, used, section(".init3")));
void early_init(void)
{
    uint8_t mcusr = MCUSR;
    reset_cause = mcusr;
    MCUSR = 0;
    wdt_disable();
    if ((mcusr & _BV(WDRF)) && boot_key == BOOT_KEY) {
        boot_key = 0;               /* so the bootloader's launch runs us */
        jump_to_bootloader();
    }
}

uint32_t bootloader_address(void)
{
    /* High fuse bits 2:1 = BOOTSZ1:0. 11 = 512 words ... 00 = 4096 words. */
    uint8_t hfuse = boot_lock_fuse_bits_get(GET_HIGH_FUSE_BITS);
    uint8_t bootsz = (hfuse >> 1) & 0x03;
    uint32_t words = 512ul << (3 - bootsz);
    return (FLASHEND + 1ul) - 2 * words;
}

static volatile uint32_t ms;

ISR(TIMER0_COMPA_vect)
{
    ms++;
    stepper_tick();                 /* motor speed profiles */
}

uint32_t millis(void)
{
    uint32_t m;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) { m = ms; }
    return m;
}

void system_init(void)
{
    /* The CKDIV8 fuse may leave us at 2 MHz; run at the full 16 MHz. */
    clock_prescale_set(clock_div_1);

    /* Heater and fan MOSFETs: drive low = off, and keep them that way. */
    POWER_OUT_PORT &= ~POWER_OUT_MASK;
    POWER_OUT_DDR  |= POWER_OUT_MASK;

    /* All four drivers disabled (pins high) before making them outputs, so
     * there is no low glitch on /ENABLE. */
    X_EN_PORT |= _BV(X_EN_BIT);  X_EN_DDR |= _BV(X_EN_BIT);
    Y_EN_PORT |= _BV(Y_EN_BIT);  Y_EN_DDR |= _BV(Y_EN_BIT);
    Z_EN_PORT |= _BV(Z_EN_BIT);  Z_EN_DDR |= _BV(Z_EN_BIT);
    E_EN_PORT |= _BV(E_EN_BIT);  E_EN_DDR |= _BV(E_EN_BIT);

    /* All STEP/DIR lines low. */
    PORTA = 0;
    DDRA = ALL_STEPDIR_MASK;

    /* Endstop inputs with pull-ups, so an unplugged switch reads high. */
    PORTE |= _BV(X_STOP_BIT) | _BV(Z_STOP_BIT);
    PORTB |= _BV(Y_STOP_BIT);

    /* Timer0: CTC, clk/64 = 250 kHz, 250 counts = 1 ms. */
    TCCR0A = _BV(WGM01);
    OCR0A = 249;
    TIMSK0 = _BV(OCIE0A);
    TCCR0B = _BV(CS01) | _BV(CS00);
}

void enter_bootloader(void)
{
    cli();
    X_EN_PORT |= _BV(X_EN_BIT);     /* motors off */
    Y_EN_PORT |= _BV(Y_EN_BIT);
    Z_EN_PORT |= _BV(Z_EN_BIT);
    E_EN_PORT |= _BV(E_EN_BIT);
    usb_shutdown();
    _delay_ms(100);                 /* long enough for the host to see us go */
    boot_key = BOOT_KEY;
    wdt_enable(WDTO_15MS);
    for (;;)
        ;
}
