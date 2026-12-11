#!/bin/sh
# Root steps for testing on the Mark 1. Usage: sudo sh mark1-root.sh deps|load|unload|install|uninstall
# load/unload apply the overlay at runtime with dtoverlay; install + reboot is the reliable path.
set -eu
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
cd "$(dirname "$0")/driver"
case ${1:-} in
	deps) apt-get install -y dkms device-tree-compiler alsa-utils "linux-headers-$(uname -r)" ;;
	load)
		make mark1-faceplate.ko mark1-faceplate.dtbo
		dtoverlay -d . mark1-faceplate
		insmod ./mark1-faceplate.ko boot_animation=1
		sleep 2
		dmesg | grep -i 'mark1\|serial0-0' | tail -5
		for f in /sys/bus/serial/drivers/mark1-faceplate/*/; do chgrp gpio "$f"pattern* "$f"eyes "$f"mouth* && chmod g+w "$f"pattern* "$f"eyes "$f"mouth*; done ;;
	unload)
		rmmod mark1_faceplate || true
		dtoverlay -r mark1-faceplate || true ;;
	install) sh ./install.sh ;;
	uninstall) sh ./uninstall.sh ;;
	*) echo "usage: $0 deps|load|unload|install|uninstall" >&2; exit 1 ;;
esac
