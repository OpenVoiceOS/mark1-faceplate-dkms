#!/bin/sh
# SPDX-License-Identifier: MIT
# Run as a normal user in group audio, with no other program on the codec.
# Plays a tone, then records with the mic on and muted and prints the RMS of each recording.
set -eu
D=$(mktemp -d)
trap 'rm -rf "$D"' EXIT
amixer scontrols
speaker-test -D default -t sine -f 440 -l 1 -p 2 >/dev/null 2>&1 && echo "playback ok"
rms() {
	python3 -I - "$1" <<'PY'
import array, cmath, math, sys, wave
w = wave.open(sys.argv[1])
s = array.array("h", w.readframes(w.getnframes()))
n = len(s)
rms = math.sqrt(sum(x * x for x in s) / n)
# RMS of the 50 Hz component, from one DFT bin
k = 2j * math.pi * 50 / w.getframerate()
hum = abs(sum(x * cmath.exp(-k * i) for i, x in enumerate(s))) * math.sqrt(2) / n
print(f"{sys.argv[1].rsplit('/', 1)[1]}: rms {rms:.0f}, 50 Hz {hum:.0f}")
PY
}
amixer -q sset Capture cap
arecord -q -D default -d 3 -f S16_LE -r 16000 -c 1 "$D/mic-on.wav"
amixer -q sset Capture nocap
arecord -q -D default -d 3 -f S16_LE -r 16000 -c 1 "$D/mic-muted.wav"
amixer -q sset Capture cap
rms "$D/mic-on.wav"
rms "$D/mic-muted.wav"
