#!/bin/sh
# SPDX-License-Identifier: MIT
# Run as root, then reboot. Undoes tools/ab-stock-audio.sh: the mark1-audio driver owns the codec again.
set -eu
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
CONFIG=/boot/firmware/config.txt
systemctl disable mark1-ab-mixer.service 2>/dev/null || true
rm -f /etc/systemd/system/mark1-ab-mixer.service
systemctl daemon-reload
sed -i 's/^dtoverlay=mark1-faceplate,audio=off$/dtoverlay=mark1-faceplate/; /^dtoverlay=proto-codec$/d' "$CONFIG"
grep -E 'mark1-faceplate|proto-codec|dtparam=audio' "$CONFIG"
echo "our audio set; reboot"
