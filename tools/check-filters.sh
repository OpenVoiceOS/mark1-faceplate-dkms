#!/bin/sh
# SPDX-License-Identifier: MIT
# Capture only. Run as a normal user with no other program on the codec.
# Records 3 s for each filter setting and prints the RMS and the 50, 100 and 120 Hz components.
set -eu
D=$(mktemp -d)
trap 'rm -rf "$D"; amixer -q sset "Hum Filter" on; amixer -q sset "Voice Band" off' EXIT
amixer scontrols
for set in "off off" "on off" "off on" "on on"; do
	set -- $set
	amixer -q sset "Hum Filter" "$1"
	amixer -q sset "Voice Band" "$2"
	f="$D/hum-$1-voice-$2.wav"
	arecord -q -D default -d 3 -f S16_LE -r 48000 -c 1 "$f"
	python3 -I - "$f" <<'PY'
import array, cmath, math, sys, wave
w = wave.open(sys.argv[1])
s = array.array("h", w.readframes(w.getnframes()))[4800:]
n, fs = len(s), w.getframerate()
rms = math.sqrt(sum(x * x for x in s) / n)
def band(f):
    k = 2j * math.pi * f / fs
    return abs(sum(x * cmath.exp(-k * i) for i, x in enumerate(s))) * math.sqrt(2) / n
print(f"{sys.argv[1].rsplit('/', 1)[1]}: rms {rms:.0f}, 50 Hz {band(50):.0f}, 100 Hz {band(100):.0f}, 120 Hz {band(120):.0f}")
PY
done
