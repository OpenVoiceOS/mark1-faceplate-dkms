#!/bin/sh
# SPDX-License-Identifier: MIT
# Run as root. Removes everything that install.sh added. Reboot to release the UART.
set -eu
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
VER=$(sed -n 's/^PACKAGE_VERSION="\(.*\)"$/\1/p' "$(dirname "$0")/dkms.conf")
systemctl disable mark1-faceplate-boot.service mark1-faceplate-up.service mark1-faceplate-shutdown.service 2>/dev/null || true
rm -f /etc/systemd/system/*.target.wants/mark1-faceplate-stage@*.service /etc/systemd/system/mark1-faceplate-stage@.service
rm -f /etc/systemd/system/mark1-faceplate-boot.service /etc/systemd/system/mark1-faceplate-up.service \
	/etc/systemd/system/mark1-faceplate-shutdown.service /usr/local/sbin/mark1-faceplate \
	/etc/modprobe.d/mark1-faceplate.conf /etc/udev/rules.d/99-mark1-faceplate.rules \
	/boot/firmware/overlays/mark1-faceplate.dtbo \
	/usr/local/sbin/mark1-audio /etc/udev/rules.d/91-mark1-audio.rules
if grep -q sndrpiproto /etc/asound.conf 2>/dev/null; then
	rm -f /etc/asound.conf
	[ ! -e /etc/asound.conf.mark1-orig ] || mv /etc/asound.conf.mark1-orig /etc/asound.conf
fi
systemctl daemon-reload
udevadm control --reload
sed -i '/^dtoverlay=mark1-faceplate$/d; /^dtoverlay=proto-codec$/d' /boot/firmware/config.txt
if dkms status mark1-faceplate/"$VER" | grep -q .; then
	dkms remove mark1-faceplate/"$VER" --all
fi
rm -rf "/usr/src/mark1-faceplate-$VER"
echo "uninstalled; reboot to give /dev/ttyAMA0 back"
