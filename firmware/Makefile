# Printrboard Rev F5 firmware (AT90USB1286 @ 16 MHz)
#
#   make                 build build/printrboard.hex
#   make console         open the board's USB serial console (type help)
#   make flash launch    flash over USB and start it; enters the bootloader
#                        through the console if the firmware is running
#   make dfu             restart the running firmware into the bootloader
#   make backup          save the board's current firmware before replacing it
#   make flash-isp       flash over the ICSP header with avrdude (fallback)
#   make size | clean | help
#
# Start-up defaults (all but the step geometry can be changed from the
# console), e.g. `make flash MOTOR_CURRENT_MA=600`:
MOTOR_CURRENT_MA   ?= 400     # per-phase current for the X motor
FULL_STEPS_PER_REV ?= 200     # 1.8 deg motor
MICROSTEPS         ?= 16      # must match MS-X solder jumpers (bridged = 16)
DEMO_REVS          ?= 1
DEMO_RPM           ?= 60
DEMO_ACCEL_RPS2    ?= 2
DEMO_PAUSE_MS      ?= 500

MCU    := at90usb1286
F_CPU  := 16000000UL
TARGET := printrboard

# USB IDs for the console. 1209:0001 is the pid.codes test ID: fine for a
# board on your own desk, not for distributing hardware.
# make TRACE=1: record start-up progress in EEPROM (see src/trace.h)
TRACE ?=
USB_VID ?= 0x1209
USB_PID ?= 0x0001
# Serial port of the running firmware (stable name from udev, else ttyACM0)
PORT ?= $(firstword $(wildcard /dev/serial/by-id/usb-printrboard-experiments_*) /dev/ttyACM0)

# ISP programmer for flash-isp (see `avrdude -c ?` for the list)
ISP_PROGRAMMER ?= usbasp
ISP_PORT       ?= usb

BUILD := build
SRCS  := $(wildcard src/*.c)
OBJS  := $(SRCS:src/%.c=$(BUILD)/%.o)
DEPS  := $(OBJS:.o=.d)

CC      := avr-gcc
OBJCOPY := avr-objcopy
SIZE    := avr-size
DFU     := dfu-programmer
AVRDUDE := avrdude

TUNABLES := MOTOR_CURRENT_MA FULL_STEPS_PER_REV MICROSTEPS DEMO_REVS DEMO_RPM \
            DEMO_ACCEL_RPS2 DEMO_PAUSE_MS USB_VID USB_PID
DEFS := -DF_CPU=$(F_CPU) $(foreach v,$(TUNABLES),-D$(v)=$(strip $($(v)))) $(if $(TRACE),-DTRACE)

CFLAGS  := -mmcu=$(MCU) $(DEFS) -std=gnu11 -Os -g \
           -Wall -Wextra -Werror=implicit-function-declaration \
           -ffunction-sections -fdata-sections -MMD -MP
LDFLAGS := -mmcu=$(MCU) -Wl,--gc-sections
LDLIBS  := -lm

.PHONY: all flash backup flash-isp size clean help check-tools console dfu
all: $(BUILD)/$(TARGET).hex size

$(BUILD)/$(TARGET).elf: $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/%.hex: $(BUILD)/%.elf
	$(OBJCOPY) -O ihex -R .eeprom $< $@

# Rebuild everything when a tunable changes.
$(BUILD)/config.stamp: FORCE | $(BUILD)
	@echo '$(DEFS)' | cmp -s - $@ || echo '$(DEFS)' > $@

$(BUILD)/%.o: src/%.c $(BUILD)/config.stamp | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD):
	mkdir -p $@

size: $(BUILD)/$(TARGET).elf
	@$(SIZE) --format=avr --mcu=$(MCU) $< 2>/dev/null || $(SIZE) $<

# --- USB serial console --------------------------------------------------
# Exit miniterm with Ctrl-]. Any terminal works (screen $(PORT), picocom ...).
console:
	@test -e $(PORT) || { echo "No console at $(PORT): is the firmware running and USB connected?"; exit 1; }
	python3 -m serial.tools.miniterm --eol CR $(PORT) 115200

# --- Flashing over USB (Atmel DFU bootloader) -----------------------------
# The bootloader shows up in `lsusb` as 03eb:2ffb. `make dfu` gets there by
# sending `boot` to the running console; otherwise fit the BOOT jumper (JP14)
# and press Reset.
DFU_PRESENT = lsusb 2>/dev/null | grep -qE "(^| )03eb:2ffb"

dfu:
	@if $(DFU_PRESENT); then echo "Bootloader already running."; exit 0; fi; \
	test -e $(PORT) || { echo "No console at $(PORT). Fit the BOOT jumper (JP14) and press Reset."; exit 1; }; \
	echo "Sending boot to $(PORT)"; \
	python3 -c "import serial, time; s = serial.Serial('$(PORT)'); s.write(b'\x03boot\r'); s.flush(); time.sleep(0.3)" 2>/dev/null; \
	for i in 1 2 3 4 5 6 7 8 9 10; do \
	  $(DFU) $(MCU) get bootloader-version >/dev/null 2>&1 && { sleep 1; echo "Bootloader running."; exit 0; }; sleep 0.5; done; \
	echo "The bootloader did not appear. Fit the BOOT jumper (JP14) and press Reset."; exit 1

flash: $(BUILD)/$(TARGET).hex check-tools
	@$(DFU_PRESENT) || $(MAKE) --no-print-directory dfu
	$(DFU) $(MCU) erase
	$(DFU) $(MCU) flash $<
	@echo "Flashed. Run: make launch (if the BOOT jumper is fitted, remove it first)."

# Read the TRACE=1 markers back (board in the bootloader). See src/trace.h.
# The bootloader refuses reads while its security bit is set, which it may
# set again after flashing; then this prints nothing.
.PHONY: trace-read
trace-read: check-tools
	@$(DFU) $(MCU) read --eeprom 2>/dev/null | head -1 | cut -c10-21 | \
	  sed 's/../& /g; s/^/EEPROM 0-5: /'

.PHONY: launch
# dfu-programmer sometimes reports an error here because the bootloader
# resets into the application before answering; that's still a success.
launch:
	@$(DFU) $(MCU) launch 2>/dev/null; sleep 1; \
	if $(DFU_PRESENT); then echo "The bootloader is still running. Remove the BOOT jumper and press Reset."; exit 1; fi; \
	echo "Started the firmware."

# Read the current application out of the chip. Fails if the security bit is
# set (the bootloader answers reads with errWRITE): the Printrbot-shipped
# firmware on this board is locked that way. Erasing clears the bit, so
# anything we flash later can be backed up.
backup: check-tools | $(BUILD)
	@f=backup-$$(date +%Y%m%d-%H%M%S).hex; \
	if $(DFU) $(MCU) read > $$f.part; then mv $$f.part $$f; ls -l $$f; \
	else rm -f $$f.part; echo "Read refused: the chip's security bit is set; nothing saved."; exit 1; fi

# --- Flashing over ICSP (JP4), e.g. if the bootloader is gone -------------
# Note: a chip erase over ISP also removes the DFU bootloader.
flash-isp: $(BUILD)/$(TARGET).hex
	$(AVRDUDE) -p usb1286 -c $(ISP_PROGRAMMER) -P $(ISP_PORT) -U flash:w:$<:i

check-tools:
	@command -v $(DFU) >/dev/null || { echo "dfu-programmer not found: run tools/setup-ubuntu.sh"; exit 1; }

clean:
	rm -rf $(BUILD)

help:
	@sed -n '1,20p' Makefile

.PHONY: FORCE
FORCE:

-include $(DEPS)
