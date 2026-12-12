# SPDX-License-Identifier: MIT
"""Mouth frames each second for each animation, from docs/img/mouth-rate.csv."""
import csv
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from plot_style import save  # noqa: E402

rows = list(csv.DictReader(open(Path(__file__).parent / "mouth-rate.csv")))
data = {r["anim"]: [float(r["fast_fps"]), float(r["def_fps"])] for r in rows}


def draw(fig, theme, data):
    ax = fig.add_subplot()
    names = sorted(data, key=lambda n: data[n][0])
    y = range(len(names))
    ax.barh([i + 0.2 for i in y], [data[n][0] for n in names], height=0.4,
            color=theme["series"][0], label="period 40 ms, eyes off")
    ax.barh([i - 0.2 for i in y], [data[n][1] for n in names], height=0.4,
            color=theme["series"][1], label="default period, eyes breathe")
    ax.set_yticks(list(y), names)
    ax.set_xlabel("mouth frames each second")
    ax.legend(loc="upper center", bbox_to_anchor=(0.5, -0.12), ncol=2, frameon=False)


save(str(Path(__file__).parent / "mouth-rate"), draw, data, height=5.0)
