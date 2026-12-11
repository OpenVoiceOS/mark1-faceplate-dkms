#!/bin/sh
# SPDX-License-Identifier: MIT
# Run on the Mark 1 as a user in group gpio: sh measure-mouth.sh > docs/img/mouth-rate.csv
# Nothing else may write the faceplate attributes during the run.
# For each animation: mouth frames each second at the link limit (period 40 ms, eyes off),
# then at the default period with the eyes on "breathe". distinct counts different
# mouth_frame values in 20 samples over 4 s; a still animation gives 1.
cd /sys/bus/serial/drivers/mark1-faceplate/serial0-0
g() { awk -v k="$1" '$1==k{print $2}' stats; }
now() { date +%s.%N; }
# window SECONDS: zero the counters, wait, print "mouth_frames eye_frames bad_echoes echo_lag_max_ms seconds"
window() {
	echo 0 > stats; t0=$(now); sleep "$1"
	echo "$(g mouth_frames) $(g eye_frames) $(g bad_echoes) $(g echo_lag_max_ms) $(echo "$t0 $(now)" | awk '{print $2-$1}')"
}
distinct() { for i in $(seq 20); do cat mouth_frame; sleep 0.2; done | sort -u | wc -l; }
echo "anim,fast_fps,fast_distinct,fast_bad,fast_lag_max_ms,def_fps,def_eye_fps,def_bad,def_lag_max_ms"
for a in ${ANIMS:-$(cat mouth_anims)}; do
	[ "$a" = none ] && continue
	echo off > pattern; echo none > mouth_anim; echo reset > mouth; echo 40 > mouth_anim_period_ms
	echo "$a" > mouth_anim; sleep 1
	d=$(distinct); fast=$(window 8)
	echo none > mouth_anim; echo reset > mouth; echo 0 > mouth_anim_period_ms
	echo 0040ff > pattern_color; echo 3000 > pattern_period_ms; echo breathe > pattern
	echo "$a" > mouth_anim; sleep 1
	def=$(window 8)
	echo "$a $d $fast $def" | awk '{printf "%s,%.2f,%s,%s,%s,%.2f,%.2f,%s,%s\n",$1,$3/$7,$2,$5,$6,$8/$12,$9/$12,$10,$11}'
done
echo none > mouth_anim; echo reset > mouth
