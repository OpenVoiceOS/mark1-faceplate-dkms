# SPDX-License-Identifier: MIT
"""Exit 1 when a row of the frame-rate table in docs/animations.md differs from docs/img/mouth-rate.csv."""
import csv
import sys

doc = open("docs/animations.md").read()
rows = list(csv.DictReader(open("docs/img/mouth-rate.csv")))
bad = [r["anim"] for r in rows
       if f"| {r['fast_fps']} | {r['fast_distinct']} | {r['def_fps']} | {r['def_eye_fps']} |" not in doc.split(f"`{r['anim']}` |", 2)[-1].split("\n")[0] + "|"]
print(f"{len(rows)} rows, {len(bad)} differ {bad}")
sys.exit(1 if bad else 0)
