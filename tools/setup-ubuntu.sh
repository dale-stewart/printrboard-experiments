#!/bin/sh
# One-time setup on Ubuntu/Debian: AVR toolchain, flashing tools, and a udev
# rule so the board can be flashed without sudo. Run: sh tools/setup-ubuntu.sh
set -eu

sudo apt-get install -y gcc-avr avr-libc binutils-avr make dfu-programmer avrdude

# Atmel DFU bootloader for AT90USB128x shows up as 03eb:2ffb.
RULE=/etc/udev/rules.d/60-printrboard-dfu.rules
sudo tee "$RULE" >/dev/null <<'EOF'
# Printrboard (AT90USB1286) in Atmel DFU bootloader mode
SUBSYSTEM=="usb", ATTRS{idVendor}=="03eb", ATTRS{idProduct}=="2ffb", MODE="0660", TAG+="uaccess", GROUP="plugdev"
EOF
sudo udevadm control --reload-rules
sudo udevadm trigger

echo
echo "Done. Toolchain: $(avr-gcc --version | head -1)"
echo "If the board was already plugged in, unplug and replug it."
