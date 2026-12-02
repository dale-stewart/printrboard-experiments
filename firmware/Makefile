# Printrboard Rev F5 firmware (AT90USB1286 @ 16 MHz)
#
#   make                 build build/printrboard.hex
#   make flash           flash over USB with the Atmel DFU bootloader
#   make backup          save the board's current firmware before replacing it
#   make flash-isp       flash over the ICSP header with avrdude (fallback)
#   make size | clean | help
#
# Tunables (override on the command line, e.g. `make flash MOTOR_CURRENT_MA=600`):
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
            DEMO_ACCEL_RPS2 DEMO_PAUSE_MS
DEFS := -DF_CPU=$(F_CPU) $(foreach v,$(TUNABLES),-D$(v)=$(strip $($(v))))

CFLAGS  := -mmcu=$(MCU) $(DEFS) -std=gnu11 -Os -g \
           -Wall -Wextra -Werror=implicit-function-declaration \
           -ffunction-sections -fdata-sections -MMD -MP
LDFLAGS := -mmcu=$(MCU) -Wl,--gc-sections
LDLIBS  := -lm

.PHONY: all flash backup flash-isp size clean help check-tools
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

# --- Flashing over USB (Atmel DFU bootloader) -----------------------------
# Put the board in DFU mode first: fit the BOOT jumper (JP14) and press Reset.
# The board should then appear in `lsusb` as 03eb:2ffb.
flash: $(BUILD)/$(TARGET).hex check-tools
	$(DFU) $(MCU) erase
	$(DFU) $(MCU) flash $<
	@echo "Flashed. Remove the BOOT jumper, then press Reset (or run: make launch)."

.PHONY: launch
launch:
	$(DFU) $(MCU) launch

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
