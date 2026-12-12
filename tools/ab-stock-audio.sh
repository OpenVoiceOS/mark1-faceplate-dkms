#!/bin/sh
# SPDX-License-Identifier: MIT
# A/B test only. Run as root from the repository, then reboot.
# Switches the codec to the stock proto-codec card with the ovos-installer mixer values,
# and keeps the faceplate driver. tools/ab-our-audio.sh switches back.
set -eu
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
cd "$(dirname "$0")/../driver"
make mark1-faceplate.dtbo
install -m 644 mark1-faceplate.dtbo /boot/firmware/overlays/mark1-faceplate.dtbo
CONFIG=/boot/firmware/config.txt
sed -i 's/^dtoverlay=mark1-faceplate$/dtoverlay=mark1-faceplate,audio=off/' "$CONFIG"
grep -qx 'dtoverlay=proto-codec' "$CONFIG" || echo 'dtoverlay=proto-codec' >> "$CONFIG"
# the mixer values of the ovos-installer initialize.sh
cat > /etc/systemd/system/mark1-ab-mixer.service <<'UNIT'
[Unit]
Description=Mark 1 A/B test: ovos-installer mixer values on sndrpiproto
After=sound.target

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/bin/sh -c 'for i in $(seq 30); do grep -q sndrpiproto /proc/asound/cards && break; sleep 1; done; \
amixer -c sndrpiproto cset numid=1 100,100; amixer -c sndrpiproto cset numid=2 on; \
amixer -c sndrpiproto cset numid=6 on; amixer -c sndrpiproto cset numid=10 on; \
amixer -c sndrpiproto cset numid=14 1; amixer -c sndrpiproto cset numid=13 on; \
amixer -c sndrpiproto cset numid=9 on'

[Install]
WantedBy=multi-user.target
UNIT
systemctl daemon-reload
systemctl enable mark1-ab-mixer.service
grep -E 'mark1-faceplate|proto-codec|dtparam=audio' "$CONFIG"
echo "stock audio set; reboot"
