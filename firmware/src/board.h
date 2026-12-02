/*
 * Printrboard Rev F5 pin map (AT90USB1286 @ 16 MHz).
 *
 * Every assignment below was read from the Rev F5 schematic
 * (hardware/eagle-revF5/Printrboard.sch, upstream tag revF5) with
 *     python3 tools/eagle_netlist.py hardware/eagle-revF5/Printrboard.sch --part U6
 * Net names from the schematic are given in the comments.
 *
 * Stepper drivers are Allegro A4982 (U2=X, U3=Y, U4=Z, U5=E):
 *   - STEP/DIR are plain logic inputs, step on rising edge.
 *   - /ENABLE is active low and has a 100k pull-up to +5V, so drivers are
 *     off at reset until firmware drives the pin low.
 *   - /RESET and /SLEEP are tied high through 100k (always awake).
 *   - MS1/MS2 go to +5V through solder jumpers MS-X/Y/Z/E which ship bridged:
 *     MS1=MS2=1 -> 1/16 microstepping. Cut a jumper to change it.
 *   - Current limit: I_trip = VREF / (8 * Rsense), Rsense = 0.11 ohm.
 *     VREF comes from the MCP4728 quad DAC (U10) on I2C, NOT from trimpots.
 */
#ifndef BOARD_H
#define BOARD_H

#include <avr/io.h>

/* ---- Stepper STEP / DIR: all on PORTA ------------------------------- */
#define X_STEP_PORT   PORTA
#define X_STEP_DDR    DDRA
#define X_STEP_BIT    PA0          /* net X-STEP */
#define X_DIR_PORT    PORTA
#define X_DIR_DDR     DDRA
#define X_DIR_BIT     PA1          /* net X-DIR  */
/* Y: PA2/PA3, Z: PA4/PA5, E: PA6/PA7 */
#define ALL_STEPDIR_MASK 0xFF      /* PA0..PA7 */

/* ---- Stepper /ENABLE (active low) ----------------------------------- */
#define X_EN_PORT     PORTE
#define X_EN_DDR      DDRE
#define X_EN_BIT      PE7          /* net !X-ENABLE */
#define Y_EN_PORT     PORTE
#define Y_EN_DDR      DDRE
#define Y_EN_BIT      PE6          /* net !Y-ENABLE */
#define Z_EN_PORT     PORTC
#define Z_EN_DDR      DDRC
#define Z_EN_BIT      PC7          /* net !Z-ENABLE */
#define E_EN_PORT     PORTC
#define E_EN_DDR      DDRC
#define E_EN_BIT      PC3          /* net !E-ENABLE */

/* ---- Power outputs (N-MOSFET gates, 100k pull-down = off) ----------- *
 * The schematic names these "!HOTBED" etc., but the gates are driven
 * directly through series resistors with pull-downs, so HIGH = ON.
 * Firmware drives them LOW at start-up and never touches them again.  */
#define HOTBED_BIT    PC4          /* net !HOTBED  -> Q2 */
#define HOTEND_BIT    PC5          /* net !HOTEND  -> Q1 */
#define FAN_BIT       PC6          /* net !PWM-FAN -> Q3 */
#define POWER_OUT_PORT PORTC
#define POWER_OUT_DDR  DDRC
#define POWER_OUT_MASK (_BV(HOTBED_BIT) | _BV(HOTEND_BIT) | _BV(FAN_BIT))

/* ---- Endstops (JP12/JP8/JP10, 3-pin: signal, +5V, GND) -------------- */
#define X_STOP_PIN    PINE
#define X_STOP_BIT    PE3          /* net X-STOP */
#define Y_STOP_PIN    PINB
#define Y_STOP_BIT    PB4          /* net Y-STOP */
#define Z_STOP_PIN    PINE
#define Z_STOP_BIT    PE4          /* net Z-STOP */

/* ---- I2C to MCP4728 (U10); 4.7k pull-ups R5/R15 on board ------------ */
/* SCL = PD0, SDA = PD1 (hardware TWI). /LDAC is tied to +5V.           */
#define MCP4728_ADDR  0x60         /* factory default address bits 000 */

/* MCP4728 channel -> axis (U10 VO_A..VO_D nets) */
#define DAC_CH_E      0            /* VO_A -> VREF_E */
#define DAC_CH_Z      1            /* VO_B -> VREF_Z */
#define DAC_CH_Y      2            /* VO_C -> VREF_Y */
#define DAC_CH_X      3            /* VO_D -> VREF_X */

/* Current sense resistors R16..R19, R24, R25, R30, R31 */
#define RSENSE_MILLIOHM 110

/* ---- Other things worth knowing ------------------------------------- *
 * Thermistors: B-THERM = PF0/ADC0, E-THERM = PF1/ADC1
 * BOOT jumper JP14 pulls HWB (PE2) to GND: fit it and press Reset (S1)
 * to enter the Atmel DFU bootloader.
 * ICSP header JP4: MISO PB3, SCK PB1, MOSI PB2, /RESET.
 * I2C header JP7: 1 SCL, 2 SDA, 3 GND, 4 +5V (shared with the DAC).
 * EXP1 (JP2): 1 PB5, 2 PF2, 3 PE5, 4 PF3, 5 PD2/RX1, 6 PF4/TCK, 7 PD3/TX1,
 *             8 PF5/TMS, 10 PF6/TDO, 11 PB6, 12 PF7/TDI, 13 +5V, 14 GND
 * EXP2 (JP11): 1 GND, 2 +5V, 5 PD4, 6 PD5, 7 PD6, 8 PD7, 10 PE0, 11 PE1,
 *              12 PC0, 13 PC1, 14 PC2
 * PF4..PF7 are the JTAG pins: to use them as GPIO, set JTD in MCUCR (write
 * it twice within 4 cycles) or clear the JTAGEN fuse.
 */

#endif /* BOARD_H */
