#!/bin/sh
# SPDX-License-Identifier: MIT
# Run as root. Removes the package and the files of earlier versions. Reboot to release the UART.
# --keep-config leaves config.txt as it is (install.sh uses it).
set -eu
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
# Earlier versions installed systemd units, a helper, a mixer script, a udev rule and asound.conf.
systemctl disable mark1-stage-ready.service 2>/dev/null || true
rm -f /etc/systemd/system/mark1-stage-ready.service
systemctl disable mark1-faceplate-boot.service mark1-faceplate-up.service mark1-faceplate-shutdown.service 2>/dev/null || true
rm -f /etc/systemd/system/*.target.wants/mark1-faceplate-stage@*.service /etc/systemd/system/mark1-faceplate-stage@.service \
	/etc/systemd/system/mark1-faceplate-boot.service /etc/systemd/system/mark1-faceplate-up.service \
	/etc/systemd/system/mark1-faceplate-shutdown.service /usr/local/sbin/mark1-faceplate \
	/etc/systemd/system/*.target.wants/mark1-stage@*.service /etc/systemd/system/mark1-stage@.service \
	/etc/modprobe.d/mark1-faceplate.conf /usr/local/sbin/mark1-audio /etc/udev/rules.d/91-mark1-audio.rules
if grep -q sndrpiproto /etc/asound.conf 2>/dev/null; then
	rm -f /etc/asound.conf
	[ ! -e /etc/asound.conf.mark1-orig ] || mv /etc/asound.conf.mark1-orig /etc/asound.conf
fi
rm -rf "/etc/systemd/system/mark1-stage@ready.service.d"
systemctl daemon-reload
for v in $(dkms status mark1-faceplate | sed -n 's|^mark1-faceplate/\([^,:]*\).*|\1|p' | sort -u); do
	dkms remove mark1-faceplate/"$v" --all
	rm -rf "/usr/src/mark1-faceplate-$v"
done
[ "${1:-}" = --keep-config ] && exit 0
rm -rf /etc/systemd/system/mark1-stage-ready.service.d
rm -f /etc/udev/rules.d/99-mark1-faceplate.rules /boot/firmware/overlays/mark1-faceplate.dtbo /usr/share/alsa/cards/mark1-audio.conf
udevadm control --reload
sed -i '/^dtoverlay=mark1-faceplate$/d' /boot/firmware/config.txt
echo "uninstalled; reboot to give /dev/ttyAMA0 back; add dtoverlay=proto-codec for the stock codec driver"
