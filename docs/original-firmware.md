# Firmware that was on the board (read 2026-12-02, before reflashing)

Read over USB serial (`/dev/ttyACM0`, enumerates as `16c0:0483 Teensyduino USB Serial`).

## M115

```
FIRMWARE_NAME: Marlin V1 FIRMWARE_URL: https://github.com/Printrbot/Marlin/ PROTOCOL_VERSION: 1.0
MACHINE_TYPE: Printrbot Simple EXTRUDER_COUNT: 1 SERIAL_NUMBER: 573431353731153A5
```

Boot banner: `Marlin 1.0.0`, `Last Updated: Dec 28 2017 14:54:42 | Author: Printrbot`.

## M909 (stepper current via MCP4728 DAC)

```
X:50.00(1760) Y:50.00(1760) Z:60.00(2112) E:60.00(2112)
```

Percent is of raw 3520. Assuming the DAC's internal 2.048 V reference at gain x1
(the only reading that keeps these within the A4982's 2 A rating):
X/Y = 1760 -> 0.88 V -> **1.0 A**; Z/E = 2112 -> 1.056 V -> **1.2 A**
(I = VREF / (8 x 0.11 ohm)).

## M503 (EEPROM settings)

```
M92 X80.00 Y80.00 Z233.33 E96.00          ; steps/mm (1/16 microstepping)
M203 X500.00 Y500.00 Z12.00 E120.00       ; max feedrate mm/s
M201 X9000 Y9000 Z500 E10000              ; max accel mm/s^2
M204 S3000.00 T1500.00
M205 S0.00 T0.00 B20000 X10.00 Z0.20 E2.50
M206 X0.00 Y0.00 Z0.00
M301 P22.20 I1.08 D114.00                 ; hotend PID
M210 X0.00 Y0.00 Z0.00                    ; min position
M211 X152.00 Y152.00 Z152.00              ; max position
M212 X20.00 Y0.00 Z-0.90                  ; bed probe offset
```
