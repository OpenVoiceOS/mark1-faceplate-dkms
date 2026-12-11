// SPDX-License-Identifier: MIT
// Frequency response of the fixed-point capture filters against a double reference.
// Build and run: cc -O2 -o /tmp/t tests/test_dsp.c -lm && /tmp/t (exit 1 on a mismatch)
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int32_t s32;
typedef int64_t s64;
typedef uint32_t u32;
#include "../driver/mark1-dsp.h"

static double ref_gain(const struct mk1_bq *c, unsigned int mask, double f, double fs)
{
	double w = 2 * M_PI * f / fs, g = 1;

	for (int i = 0; i < MK1_NBQ; i++) {
		double b0 = c[i].b0 / 1073741824.0, b1 = c[i].b1 / 1073741824.0, b2 = c[i].b2 / 1073741824.0;
		double a1 = c[i].a1 / 1073741824.0, a2 = c[i].a2 / 1073741824.0;
		double nr = b0 + b1 * cos(w) + b2 * cos(2 * w), ni = -b1 * sin(w) - b2 * sin(2 * w);
		double dr = 1 + a1 * cos(w) + a2 * cos(2 * w), di = -a1 * sin(w) - a2 * sin(2 * w);

		if (mask & (1u << i))
			g *= sqrt((nr * nr + ni * ni) / (dr * dr + di * di));
	}
	return 20 * log10(g);
}

static double fixed_gain(const struct mk1_bq *c, unsigned int mask, u32 gain, double f, int fs)
{
	struct mk1_bq_state st[MK1_NBQ];
	double in = 0, out = 0, amp = 0.1 * MK1_Q23_MAX;
	int n = fs * 4, settle = fs * 2;

	memset(st, 0, sizeof(st));
	for (int i = 0; i < n; i++) {
		s32 x = (s32)lround(amp * sin(2 * M_PI * f * i / fs));
		s32 y = mk1_dsp_sample(c, st, mask, gain, x);

		if (i >= settle) {
			in += (double)x * x;
			out += (double)y * y;
		}
	}
	return 10 * log10(out / in);
}

int main(void)
{
	static const double freqs[] = { 50, 120, 300, 1000, 4000, 8000 };
	static const struct { const char *name; unsigned int mask; } sets[] = {
		{ "hum", MK1_HUM }, { "voice", MK1_VOICE }, { "both", MK1_HUM | MK1_VOICE },
	};
	int bad = 0;

	for (unsigned int r = 0; r < sizeof(mk1_dsp_rates) / sizeof(mk1_dsp_rates[0]); r++) {
		int fs = mk1_dsp_rates[r];

		for (unsigned int s = 0; s < 3; s++) {
			printf("%5d Hz %-5s", fs, sets[s].name);
			for (unsigned int k = 0; k < 6; k++) {
				double f = freqs[k];
				double want, got;

				if (f >= fs / 2.0)
					continue;
				want = ref_gain(mk1_dsp_coeffs[r], sets[s].mask, f, fs);
				got = fixed_gain(mk1_dsp_coeffs[r], sets[s].mask, mk1_dsp_gain[MK1_GAIN_0DB], f, fs);
				/* below -60 dB the Q23 rounding noise of a 0.1 FS tone limits the measurement */
				if (fabs(got - want) > 0.1 && !(want < -60 && got < -55))
					bad++, printf(" !");
				printf(" %g:%.2f/%.2f", f, got, want);
			}
			printf("\n");
		}
	}
	/* gain and saturation: +30 dB on 0.5 FS clips to full scale, never wraps */
	{
		struct mk1_bq_state st[MK1_NBQ] = { 0 };
		s32 y = mk1_dsp_sample(mk1_dsp_coeffs[2], st, 0, mk1_dsp_gain[78], MK1_Q23_MAX / 2);
		s32 z = mk1_dsp_sample(mk1_dsp_coeffs[2], st, 0, mk1_dsp_gain[78], -MK1_Q23_MAX / 2);
		s32 u = mk1_dsp_sample(mk1_dsp_coeffs[2], st, 0, mk1_dsp_gain[MK1_GAIN_0DB], 12345);

		printf("saturate %d %d, unity %d\n", y, z, u);
		bad += y != MK1_Q23_MAX || z != -MK1_Q23_MAX - 1 || u != 12345;
	}
	/* gain table: 79 steps, -48..+30 dB, each within 0.05 dB of its nominal value */
	if (sizeof(mk1_dsp_gain) / sizeof(mk1_dsp_gain[0]) != 79 || mk1_dsp_gain[MK1_GAIN_0DB] != 65536)
		bad++, printf("gain table size or 0 dB index wrong\n");
	for (int i = 0; i < 79; i++) {
		double db = 20 * log10(mk1_dsp_gain[i] / 65536.0);

		if (fabs(db - (i - 48)) > 0.05)
			bad++, printf("gain %d: %.3f dB\n", i - 48, db);
	}
	/* -41 dB, the working level on the Mark 1: 0.1 FS becomes 0.1 FS * 10^(-41/20) */
	{
		struct mk1_bq_state st[MK1_NBQ] = { 0 };
		s32 x = MK1_Q23_MAX / 10, y = mk1_dsp_sample(mk1_dsp_coeffs[2], st, 0, mk1_dsp_gain[48 - 41], x);
		double want = x * pow(10, -41 / 20.0);

		printf("-41 dB: %d -> %d (want %.1f)\n", x, y, want);
		bad += fabs(y - want) > want * 0.01;
	}
	printf("%s\n", bad ? "FAIL" : "PASS");
	return !!bad;
}
