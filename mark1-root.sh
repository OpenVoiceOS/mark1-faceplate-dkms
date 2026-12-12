#!/bin/sh
# SPDX-License-Identifier: MIT
# Root steps for testing on the Mark 1. Usage: sh mark1-root.sh deps|load|unload|install|reload|journal|uninstall (as root)
# load/unload apply the overlay at runtime with dtoverlay; install + reboot is the reliable path.
# reload installs the module again and binds the new build without a reboot.
# journal keeps the journal on disk, so that journalctl -b -1 shows the last shutdown.
set -eu
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
cd "$(dirname "$0")/driver"
case ${1:-} in
	deps) apt-get install -y dkms device-tree-compiler alsa-utils "linux-headers-$(uname -r)" ;;
	load)
		make modules mark1-faceplate.dtbo
		dtoverlay -d . mark1-faceplate
		insmod ./mark1-faceplate.ko
		insmod ./mark1-audio.ko
		sleep 2
		dmesg | grep -i 'mark1\|serial0-0' | tail -5
		for f in /sys/bus/serial/drivers/mark1-faceplate/*/; do chgrp gpio "$f"pattern* "$f"eyes "$f"mouth* && chmod g+w "$f"pattern* "$f"eyes "$f"mouth*; done ;;
	unload)
		rmmod mark1_faceplate mark1_audio || true
		dtoverlay -r mark1-faceplate || true ;;
	install)
		make mark1-faceplate.dtbo
		sh ./install.sh ;;
	reload)
		make mark1-faceplate.dtbo
		sh ./install.sh
		modprobe -r mark1_faceplate
		modprobe mark1_faceplate
		sleep 4
		dmesg | grep mark1 | tail -5 ;;
	journal)
		mkdir -p /var/log/journal
		systemd-tmpfiles --create --prefix /var/log/journal
		systemctl restart systemd-journald
		journalctl --list-boots | tail -2 ;;
	uninstall) sh ./uninstall.sh ;;
	*) echo "usage: $0 deps|load|unload|install|reload|journal|uninstall" >&2; exit 1 ;;
esac
