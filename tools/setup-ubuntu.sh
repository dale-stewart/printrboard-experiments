#!/bin/sh
# One-time setup on Ubuntu/Debian: AVR toolchain, flashing tools, and a udev
# rule so the board can be flashed without sudo. Run: sh tools/setup-ubuntu.sh
set -eu

sudo apt-get install -y gcc-avr avr-libc binutils-avr make dfu-programmer avrdude python3-serial usbutils

# Atmel DFU bootloader for AT90USB128x shows up as 03eb:2ffb. The console
# firmware shows up as 1209:0001 (/dev/ttyACM*, group dialout); tell
# ModemManager not to probe it as a modem.
RULE=/etc/udev/rules.d/60-printrboard-dfu.rules
sudo tee "$RULE" >/dev/null <<'EOF'
# Printrboard (AT90USB1286) in Atmel DFU bootloader mode
SUBSYSTEM=="usb", ATTRS{idVendor}=="03eb", ATTRS{idProduct}=="2ffb", MODE="0660", TAG+="uaccess", GROUP="plugdev"
# Printrboard console firmware (USB serial)
ATTRS{idVendor}=="1209", ATTRS{idProduct}=="0001", ENV{ID_MM_DEVICE_IGNORE}="1"
EOF
sudo udevadm control --reload-rules
sudo udevadm trigger

echo
echo "Done. Toolchain: $(avr-gcc --version | head -1)"
echo "If the board was already plugged in, unplug and replug it."
