#!/bin/sh
# SPDX-License-Identifier: MIT
# Run as root from the repository's driver/ directory after `make mark1-faceplate.dtbo`.
# Needs dkms, device-tree-compiler and the headers of the running kernel.
# Needs enable_uart=1, dtoverlay=miniuart-bt and no serial console in cmdline.txt.
set -eu
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
cd "$(dirname "$0")"
SYSTEMD=../systemd
VER=$(sed -n 's/^PACKAGE_VERSION="\(.*\)"$/\1/p' dkms.conf)
CONFIG=/boot/firmware/config.txt
grep -qx 'dtoverlay=miniuart-bt' "$CONFIG" || { echo "add dtoverlay=miniuart-bt to $CONFIG first" >&2; exit 1; }
# DKMS rebuilds the module for each kernel that apt installs.
dkms status mark1-faceplate/"$VER" | grep -q . && dkms remove mark1-faceplate/"$VER" --all
install -d "/usr/src/mark1-faceplate-$VER"
install -m 644 mark1-faceplate.c mouth-icons.h mouth-anims.h Kbuild dkms.conf "/usr/src/mark1-faceplate-$VER/"
dkms install mark1-faceplate/"$VER"
install -m 644 mark1-faceplate.dtbo /boot/firmware/overlays/mark1-faceplate.dtbo
grep -qx 'dtoverlay=mark1-faceplate' "$CONFIG" || echo 'dtoverlay=mark1-faceplate' >> "$CONFIG"
install -m 644 99-mark1-faceplate.rules /etc/udev/rules.d/99-mark1-faceplate.rules
install -m 755 "$SYSTEMD/mark1-faceplate" /usr/local/sbin/mark1-faceplate
install -m 644 "$SYSTEMD/mark1-faceplate-boot.service" "$SYSTEMD/mark1-faceplate-up.service" \
	"$SYSTEMD/mark1-faceplate-shutdown.service" "$SYSTEMD/mark1-faceplate-stage@.service" /etc/systemd/system/
install -m 644 "$SYSTEMD/mark1-faceplate.conf" /etc/modprobe.d/mark1-faceplate.conf
# Audio: WM8731 codec on I2S and I2C1. The overlay enables both buses.
grep -qx 'dtoverlay=proto-codec' "$CONFIG" || echo 'dtoverlay=proto-codec' >> "$CONFIG"
install -m 755 ../audio/mark1-audio /usr/local/sbin/mark1-audio
install -m 644 ../audio/91-mark1-audio.rules /etc/udev/rules.d/91-mark1-audio.rules
[ -e /etc/asound.conf ] && ! grep -q sndrpiproto /etc/asound.conf && cp /etc/asound.conf /etc/asound.conf.mark1-orig
install -m 644 ../audio/asound.conf /etc/asound.conf
udevadm control --reload
systemctl daemon-reload
systemctl enable mark1-faceplate-boot.service mark1-faceplate-up.service mark1-faceplate-shutdown.service
# Boot progress on the eyes after each target.
for target in local-fs sysinit basic network-online multi-user; do
	systemctl add-wants "$target.target" "mark1-faceplate-stage@$target.service"
done
echo "installed; reboot to apply the overlay"
