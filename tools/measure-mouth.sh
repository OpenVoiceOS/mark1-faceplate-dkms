#!/bin/sh
# SPDX-License-Identifier: MIT
# Run on the Mark 1 as a user in group gpio: sh tools/measure-mouth.sh > docs/img/mouth-rate.csv
# Per animation: mouth frames/s at the link limit (period 40, eyes off), and at the default period with the eyes breathing.
# distinct = distinct mouth_frame values in 20 samples over 4 s (a still animation gives 1).
cd /sys/bus/serial/drivers/mark1-faceplate/serial0-0
g() { awk -v k=$1 '$1==k{print $2}' stats; }
distinct() { for i in $(seq 20); do cat mouth_frame; sleep 0.2; done | sort -u | wc -l; }
echo "anim,fast_fps,fast_distinct,fast_bad,fast_lag_max_ms,def_fps,def_eye_fps,def_bad,def_lag_max_ms"
for a in ${ANIMS:-$(cat mouth_anims)}; do
  [ $a = none ] && continue
  echo off > pattern; echo none > mouth_anim; echo reset > mouth; echo 40 > mouth_anim_period_ms
  echo $a > mouth_anim; sleep 1; echo 0 > stats; d=$(distinct); sleep 6
  f=$(g mouth_frames); fb=$(g bad_echoes); fl=$(g echo_lag_max_ms)
  echo none > mouth_anim; echo reset > mouth; echo 0 > mouth_anim_period_ms; echo 0040ff > pattern_color; echo 3000 > pattern_period_ms; echo breathe > pattern
  echo $a > mouth_anim; sleep 1; echo 0 > stats; sleep 10
  echo "$a $f $d $fb $fl $(g mouth_frames) $(g eye_frames) $(g bad_echoes) $(g echo_lag_max_ms)" | awk '{printf "%s,%.1f,%s,%s,%s,%.1f,%.1f,%s,%s\n",$1,$2/10,$3,$4,$5,$6/10,$7/10,$8,$9}'
done
echo none > mouth_anim; echo reset > mouth
