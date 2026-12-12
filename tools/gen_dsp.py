#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Writes driver/mark1-dsp-coeffs.h: Q30 biquads (RBJ cookbook) and Q16 gains for mark1-audio."""
import math
import sys

RATES = (8000, 32000, 48000, 96000)
HUM_HZ = 200          # 4th-order Butterworth high-pass
VOICE_HP_HZ = 150     # 2nd-order Butterworth band edges
VOICE_LP_HZ = 7000
GAIN_DB = range(-48, 31)
Q30 = 1 << 30


def biquad(kind, f0, fs, q):
    """Normalised (b0, b1, b2, a1, a2), or identity when f0 is not below Nyquist."""
    if f0 >= fs / 2 * 0.95:
        return (1.0, 0.0, 0.0, 0.0, 0.0)
    w = 2 * math.pi * f0 / fs
    alpha = math.sin(w) / (2 * q)
    c = math.cos(w)
    if kind == "hp":
        b = ((1 + c) / 2, -(1 + c), (1 + c) / 2)
    else:
        b = ((1 - c) / 2, 1 - c, (1 - c) / 2)
    a0, a1, a2 = 1 + alpha, -2 * c, 1 - alpha
    return (b[0] / a0, b[1] / a0, b[2] / a0, a1 / a0, a2 / a0)


def stages(fs):
    """The four biquads in order: hum 1, hum 2, voice high-pass, voice low-pass."""
    q4 = (1 / (2 * math.cos(math.pi / 8)), 1 / (2 * math.cos(3 * math.pi / 8)))
    return (biquad("hp", HUM_HZ, fs, q4[0]), biquad("hp", HUM_HZ, fs, q4[1]),
            biquad("hp", VOICE_HP_HZ, fs, math.sqrt(0.5)), biquad("lp", VOICE_LP_HZ, fs, math.sqrt(0.5)))


def main():
    out = ["/* SPDX-License-Identifier: MIT OR GPL-2.0-only */",
           "/* Written by tools/gen_dsp.py. Do not edit. */",
           f"/* Hum: 4th-order Butterworth high-pass at {HUM_HZ} Hz. Voice band: 2nd-order {VOICE_HP_HZ} Hz to {VOICE_LP_HZ} Hz. */",
           f"static const int mk1_dsp_rates[] = {{ {', '.join(map(str, RATES))} }};",
           "static const struct mk1_bq mk1_dsp_coeffs[][MK1_NBQ] = {"]
    for fs in RATES:
        out.append(f"\t{{\t/* {fs} Hz */")
        for s in stages(fs):
            out.append("\t\t{ " + ", ".join(str(round(v * Q30)) for v in s) + " },")
        out.append("\t},")
    out.append("};")
    out.append(f"/* Capture Volume {GAIN_DB.start}..{GAIN_DB.stop - 1} dB in 1 dB steps, Q16 */")
    out.append("static const u32 mk1_dsp_gain[] = {")
    g = [str(round(10 ** (d / 20) * 65536)) for d in GAIN_DB]
    for i in range(0, len(g), 8):
        out.append("\t" + ", ".join(g[i:i + 8]) + ",")
    out.append("};")
    sys.stdout.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
