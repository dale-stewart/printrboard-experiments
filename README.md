# Printrboard Rev F5 experiments

Repurposing a Printrboard Rev F5 (the controller from a Printrbot 3D printer):
bare-metal firmware built and flashed from the command line, plus the board's
design files converted from Eagle to KiCad.

![3D render of the Printrboard Rev F5 from the KiCad conversion](docs/images/pcb-3d.png)

```
firmware/            avr-gcc firmware + Makefile (build / flash / console)
  src/board.h        pin map, read from the Rev F5 schematic
  src/console.c      USB serial command console
  src/usb_serial.c   USB CDC-ACM device driver
hardware/
  eagle-revF5/       original Eagle files at upstream tag revF5
  kicad-revF5/       KiCad 10 conversion of the board
  printrboard-upstream/  clone of github.com/Printrbot/printrboard (reference)
  Makefile           reproducible Eagle -> KiCad conversion
tools/
  setup-ubuntu.sh    installs the AVR toolchain + udev rules
  eagle_netlist.py   dump nets/pins from an Eagle schematic
  eagle_remap_layers.py  pre-pass that makes the board importable by kicad-cli
```

## The board

| | |
|---|---|
| MCU | AT90USB1286, 16 MHz crystal, 128 KB flash |
| Bootloader | Atmel DFU over USB (`03eb:2ffb`) |
| Stepper drivers | 4x Allegro A4982, 1/16 microstep by default |
| Motor current | set in software: MCP4728 I²C DAC drives each driver's VREF |
| Power | 12 V in (screw terminal or PCIe 6-pin), on-board 5 V buck |

**USB does not power the board.** The `USBPWR` solder jumper ships open, so
the 12 V supply has to be connected even just to flash it.

Upstream `master` is Rev F6/F7 (added a second fan port, USB-B footprint,
different microSD socket). Everything here uses the `revF5` git tag, which
matches this board.

## Firmware quick start

One-time setup (asks for sudo):

```sh
sh tools/setup-ubuntu.sh
```

Build:

```sh
cd firmware
make
```

Flash:

1. Connect 12 V and USB. Plug steppers into **MOT-X/Y/Z/E** (JP9, JP1, JP3,
   JP5). Only plug or unplug motors with the power off: doing it live can
   kill an A4982.
2. Put the board in DFU mode: fit a jumper on **BOOT** (JP14) and press
   **Reset**. `lsusb` should show `03eb:2ffb Atmel Corp. at90usb AVR DFU bootloader`.
3. Optional: `make backup` saves the current flash as `backup-<date>.hex`.
   On this board the Printrbot firmware was read-protected (security bit), so
   it couldn't be saved; what it reported over serial is in
   `docs/original-firmware.md`. Since the first erase the chip is unlocked,
   so backups now work.
4. `make flash`, then remove the BOOT jumper and `make launch` (or press Reset).

Once this firmware is running, the BOOT jumper isn't needed any more:
`make flash launch` sends `boot` to the console to enter the bootloader,
flashes, and starts the new firmware.

## The console

The firmware is a command console on USB. The board shows up as a serial
port (`1209:0001`, `/dev/ttyACM0`, also
`/dev/serial/by-id/usb-printrboard-experiments_Printrboard_F5_console-if00`).
No driver is needed.

```sh
cd firmware
make console          # exit with Ctrl-]
```

Any terminal works (`screen /dev/ttyACM0`, picocom, ...); the baud rate is
ignored.

```
Printrboard F5 console (built Dec  2 2026 14:04:09)
type help for commands
> rev xy 2
ok
> 
done: x 6400, y 6400
> status
axis  driver    state   position              current  speed     accel
x     enabled   idle         6400 (2.00 rev)   400 mA   60 rpm    2 rev/s^2
y     enabled   idle         6400 (2.00 rev)   400 mA   60 rpm    2 rev/s^2
z     released  idle            0 (0.00 rev)   400 mA   60 rpm    2 rev/s^2
e     released  idle            0 (0.00 rev)   400 mA   60 rpm    2 rev/s^2
...
```

The four motor outputs are independent: each axis runs its own move with
its own speed, acceleration and current, at the same time as the others.
Commands take an optional axis list: any of `x y z e` (`x`, `xz`, `yze`),
or `all`. Without one, a command applies to all four axes.

| Command | |
|---|---|
| `status` | per-axis position, current, speed; endstop inputs; DAC state |
| `move [axes] <steps>` | relative move in microsteps; negative reverses |
| `rev [axes] <n>` | relative move of n revolutions |
| `line x<n> y<n> ...` | coordinated move: the named axes start and finish together (n in microsteps; `2r` = 2 revolutions) |
| `stop [axes]` | decelerate to a stop; Ctrl-C stops all axes |
| `speed [axes] [rpm]` | top speed for later moves (max 150 at 1/16 stepping); no value shows it |
| `accel [axes] [rev/s²]` | acceleration for later moves |
| `current [axes] [mA]` | motor current, 0–1500; also retries a DAC that didn't answer |
| `zero [axes]` | call the current position 0 |
| `off [axes]` | release the motors (moves enable them automatically) |
| `demo [axes]` | the back-and-forth demo, until any key |
| `boot` | restart into the DFU bootloader (what `make dfu` sends) |

`line x4r y2r z-1r` moves the axes in proportion all the way, a straight
line in step space: X turns 4 revolutions while Y turns 2 and Z turns back
1. Its speed and acceleration are the highest that keep every axis within
its own `speed` and `accel` settings. `stop` on any axis in the line stops
the whole line, still on the line. Other axes can run their own moves at
the same time.

Finished moves print `done: x 3200, y -800`, so scripts can wait for them.
Motors stay released after power-up until their first move.

The firmware ignores the port until a terminal opens it, and drops output
if the terminal stops reading, so it never stalls waiting on the PC.

### Build-time defaults

Current, speed and acceleration can be changed from the console; these set
their values at power-up. Pass them to `make` (a change rebuilds
automatically):

| Variable | Default | |
|---|---|---|
| `MOTOR_CURRENT_MA` | 400 | per-phase current, all axes; firmware refuses > 1500 |
| `DEMO_RPM` | 60 | top speed |
| `DEMO_ACCEL_RPS2` | 2 | acceleration, rev/s² |
| `DEMO_REVS` | 1 | revolutions per demo move |
| `DEMO_PAUSE_MS` | 500 | pause between demo moves |
| `MICROSTEPS` | 16 | must match the MS-X solder jumpers |
| `FULL_STEPS_PER_REV` | 200 | 1.8° motor |
| `USB_VID`, `USB_PID` | 0x1209, 0x0001 | pid.codes test ID: fine on your own desk, not for products |

```sh
make flash launch MOTOR_CURRENT_MA=700 DEMO_RPM=120
```

Start low on current and raise it if the motor skips. A good target is around
70% of the motor's rated phase current.

### If the motor doesn't move

- No 12 V: the drivers have no motor supply (and with `USBPWR` open, the MCU
  isn't running either).
- DAC not answering: if the MCP4728 doesn't acknowledge on I²C, the console
  says so when you connect and refuses moves rather than run at an unknown
  current. `current <mA>` retries it.
- Motor buzzes but doesn't turn: speed or acceleration too high, or current
  too low.
- Coils mis-paired: the motor vibrates in place. On every MOT connector,
  pins 1–2 are one coil (A4982 OUT2B, OUT2A) and pins 3–4 the other (OUT1A, OUT1B). With a
  meter, the two wires of one coil read a few ohms; wires from different
  coils read open. Reversing one coil just reverses direction.

### Without the bootloader

If the DFU bootloader is gone, use an ISP programmer on the 6-pin ICSP header
(JP4): `make flash-isp ISP_PROGRAMMER=usbasp`. An ISP chip erase also wipes
the bootloader area.

## How the firmware works

- `system.c`: sets the clock to 16 MHz, puts every output in a safe state
  (heater and fan MOSFETs off, all four drivers disabled), runs a 1 ms tick,
  and handles `boot`. That sets a flag in RAM and lets the watchdog reset the
  chip; code that runs right after reset sees the flag and jumps to the boot
  section (the fuses put it at 0x1E000, shown by `status`). The bootloader
  starts as if from the BOOT jumper.
- `main.c`: programs the X current through the DAC, starts USB, then runs
  the console.
- `usb_serial.c`: a small CDC-ACM device (control endpoint in interrupts,
  data endpoints polled). It declares no AT-command protocol, so
  ModemManager doesn't probe the port.
- `console.c`: line editing, the commands, and the demo.
- `trace.h`: `make TRACE=1` builds a version that records start-up progress
  in the first EEPROM bytes, for debugging when USB doesn't come up. The
  bootloader often refuses to read it back (its security bit), so it's of
  limited use; `status` reports the USB PLL setting (`PLLCSR 0x16` is
  correct for the AT90USB1286 with a 16 MHz crystal).
- `stepper.c`: four independent step generators. Timer1 and Timer3 run
  freely at 2 MHz; each axis owns a compare channel (X Timer1 A, Y Timer1 B,
  Z Timer1 C, E Timer3 A) whose interrupt pulses STEP and schedules the next
  one. Speeds follow a trapezoid updated every 1 ms (one division per moving
  axis per ms, not per step), and deceleration mirrors the steps spent
  accelerating. Range is about 31 to 8000 steps/s per axis. A `line` uses
  one more channel (Timer3 B) timed for its longest axis; the other axes
  step in proportion by Bresenham's algorithm. By estimate
  (not measured), all four ramping at full speed take under half the CPU.
- `mcp4728.c` / `twi.c`: I²C master and the DAC's single-channel write. The
  DAC's EEPROM is never written, so the power-on defaults stay as they were.
- Current: `I = VREF / (8 × 0.11 Ω)`. With the DAC on its internal 2.048 V
  reference, 1 LSB is 0.5 mV, so 400 mA → 352 mV → code 704.

The MOSFET outputs are named `!HOTBED`, `!HOTEND`, `!PWM-FAN` in the schematic,
but they're active **high** (gate pull-downs). The firmware drives them low.

To look up any other connection:

```sh
python3 tools/eagle_netlist.py hardware/eagle-revF5/Printrboard.sch --part U6
python3 tools/eagle_netlist.py hardware/eagle-revF5/Printrboard.sch --net 'STOP'
```

## KiCad conversion

### Board (done, from the command line)

`hardware/kicad-revF5/Printrboard.kicad_pcb` was converted with `kicad-cli`
and checked with DRC. To regenerate it: `cd hardware && make pcb`. That
refuses to overwrite a board you've edited since.

- 129 footprints, 4 copper layers, zones refilled; **0 unconnected items**.
- `Printrboard.kicad_pro` carries the original Eagle rules (6 mil
  clearance and track). Without them KiCad's 0.2 mm default flags ~80 false
  violations.
- Eagle user layers 121/122 (extra silkscreen and the logo bitmap) are
  mapped to F.Silkscreen. Without that pre-pass the import produced a board
  KiCad couldn't open.

Known DRC errors, all expected:

- **Shorts, clearance and mask bridges on MS-X/Y/Z/E**: these are the
  microstep solder jumpers, intentionally bridged with copper. In KiCad they
  could be redone as net-tie footprints.
- **USB micro-B slots**: in this CLI conversion, Eagle's "Milling" outlines
  for the shield tabs' plated slots are only on `Cmts.User`. They are fixed
  in `kicad-revF5-project/`, where pads GND1/6/7/8 of J3 have oval
  plated drills that cover each original drill plus its milling area:
  0.9 × 0.5 mm (front tabs) and 1.275 × 0.6 mm (rear tabs).
- A few starved thermals, one zone priority clash, one courtyard overlap
  (C43/C44): cosmetic, and inherited from the original.

### Schematic + board as one project (one GUI step)

`kicad-cli` can't import Eagle schematics. KiCad 10 has no schematic-only
import either: the GUI imports a whole Eagle project, converting the
schematic and board together and linking them. That's the version to work in;
the CLI-converted board above is a standalone check.

```sh
cd hardware && make gui-import
```

This stages a complete Eagle project (`.sch`, layer-remapped `.brd`,
`eagle.epf`, libraries) in `hardware/kicad-revF5/build/gui-import/`. In the
KiCad project manager choose **File → Import Non-KiCad Project → EAGLE
Project…**, point it at that folder (select `Printrboard.sch` if it asks for
a file), and give it an empty destination such as
`hardware/kicad-revF5-project`. Because the board is pre-remapped, you
shouldn't get layer-mapping prompts.

After importing:

1. Set both net classes (Default, power) to 0.1524 mm (6 mil) clearance, and
   the minimum track width to 0.1524 mm, or DRC flags ~80 false clearance errors.
2. In the PCB editor run **Update PCB from Schematic** (F8) with **"Re-link
   footprints to schematic symbols based on their reference designators"**
   ticked. The importer leaves footprints unlinked, so without it F8 adds a
   second copy of every part beside the board.

The imported project is in `hardware/kicad-revF5-project/`. After these steps
its netlist matches the Eagle schematic pad for pad (504 pads, 138 nets).

![Top view of the KiCad board](docs/images/pcb-top.png)

The README images are rendered from this project with `cd hardware && make render`.

### Silkscreen

The board's real silkscreen is Eagle's `_tsilk` layer (121): part
outlines, the part names as placed for production, and function labels
such as X-MOT, FAN and T-BED. The importer also puts each footprint's
reference designator on F.Silkscreen, which printed names twice and
put JP9 over X-MOT and so on. In `kicad-revF5-project/` the reference
fields are on F.Fab (visible in the editor, not printed). The stale
copies of the credit texts that Eagle kept on tPlace are removed.
Eagle layer 122 held a mirrored Printrbot logo bitmap (7027 tiny
rectangles, imported as unfilled F.Silkscreen zones) that isn't on the
top of the real board; it's removed too.

### 3D models

Eagle has no 3D models, so the import has none. `tools/fit_3d_models.py`
adds KiCad library models: for each package it fits the pads of a matching
stock KiCad footprint onto ours (rotation + shift, with pin 1 forced to
match so polarised parts and connectors face the right way) and gives the
model the same transform. The package → footprint choices are in
`hardware/kicad-revF5/3d-model-map.json`.

```sh
cd hardware
python3 ../tools/fit_3d_models.py kicad-revF5-project/Printrboard.kicad_pcb \
  <dir of stock .kicad_mod files> kicad-revF5/3d-model-map.json \
  --models <list of installed model files> --max-error 0.31 \
  --apply --replace --lib kicad-revF5-project/Printrboard-import-fps.pretty
```

122 of 129 footprints have models; the rest are fiducials and solder
jumpers. KiCad has no model for the Molex Mini-Fit Jr PCIe header or the
Bourns SDR1006 inductor, so `tools/make_vrml.py` generates approximate ones
into `kicad-revF5-project/3d/`. The polyfuse uses KiCad's 1812 resistor body.

## License

Firmware, tools and documentation: [MIT](LICENSE).

The hardware design files (everything under `hardware/`) are by Laine
Walker-Avina / Printrbot, licensed
[CC BY-SA 3.0](http://creativecommons.org/licenses/by-sa/3.0/); derived
KiCad files and the board renders in `docs/images/` carry the same license.
