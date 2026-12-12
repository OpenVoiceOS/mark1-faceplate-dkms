#!/bin/sh
# SPDX-License-Identifier: MIT
# Run as root from the repository's driver/ directory after `make mark1-faceplate.dtbo`.
# Needs dkms, device-tree-compiler and the headers of the running kernel.
# Needs enable_uart=1, dtoverlay=miniuart-bt and no serial console in cmdline.txt.
set -eu
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
cd "$(dirname "$0")"
VER=$(sed -n 's/^PACKAGE_VERSION="\(.*\)"$/\1/p' dkms.conf)
CONFIG=/boot/firmware/config.txt
grep -qx 'dtoverlay=miniuart-bt' "$CONFIG" || { echo "add dtoverlay=miniuart-bt to $CONFIG first" >&2; exit 1; }
sh ./uninstall.sh --keep-config
# DKMS rebuilds the modules for each kernel that apt installs.
install -d "/usr/src/mark1-faceplate-$VER"
install -m 644 mark1-faceplate.c mark1-audio.c mark1-dsp.h mark1-dsp-coeffs.h mouth-icons.h mouth-anims.h Kbuild dkms.conf "/usr/src/mark1-faceplate-$VER/"
dkms install mark1-faceplate/"$VER"
install -m 644 mark1-faceplate.dtbo /boot/firmware/overlays/mark1-faceplate.dtbo
# The overlay declares the codec card, so proto-codec must go.
# The firmware audio (bcm2835 headphones) must go too, so that the codec is card 0.
sed -i '/^dtoverlay=proto-codec$/d; s/^dtparam=audio=on$/dtparam=audio=off/' "$CONFIG"
grep -qx 'dtoverlay=mark1-faceplate' "$CONFIG" || echo 'dtoverlay=mark1-faceplate' >> "$CONFIG"
install -m 644 99-mark1-faceplate.rules /etc/udev/rules.d/99-mark1-faceplate.rules
install -m 644 ../alsa/mark1-audio.conf /usr/share/alsa/cards/mark1-audio.conf
udevadm control --reload
# Boot stages: each target wants one instance, and the driver draws the stage face.
install -m 644 ../systemd/mark1-stage@.service /etc/systemd/system/
systemctl daemon-reload
for t in sysinit local-fs basic network-online multi-user; do
	systemctl add-wants "$t.target" "mark1-stage@$t.service"
done
install -m 644 ../systemd/mark1-stage-ready.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable mark1-stage-ready.service
echo "installed; reboot to apply the overlay"
