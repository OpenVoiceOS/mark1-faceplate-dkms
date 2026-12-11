/* SPDX-License-Identifier: MIT OR GPL-2.0-only */
/*
 * Fixed-point capture processing of mark1-audio. Samples are Q23 in an s32.
 * Biquads have Q30 coefficients and a 64-bit accumulator in direct form I,
 * with error feedback: the poles of a low high-pass corner are close to 1 and
 * amplify plain rounding noise by more than 40 dB.
 * The file has no kernel include, so tests/test_dsp.c builds it in userspace.
 */
#ifndef MARK1_DSP_H
#define MARK1_DSP_H

#define MK1_NBQ		4	/* hum 1, hum 2, voice high-pass, voice low-pass */
#define MK1_HUM		0x3	/* the stages of "Hum Filter" */
#define MK1_VOICE	0xc	/* the stages of "Voice Band" */
#define MK1_Q23_MAX	0x7fffff
#define MK1_GAIN_0DB	12	/* index of 0 dB in mk1_dsp_gain */

struct mk1_bq {
	s32 b0, b1, b2, a1, a2;
};

struct mk1_bq_state {
	s32 x1, x2, y1, y2;
	s64 err;	/* the bits that the last shift dropped */
};

#include "mark1-dsp-coeffs.h"

static inline s32 mk1_bq_run(const struct mk1_bq *c, struct mk1_bq_state *s, s32 x)
{
	s64 acc = (s64)c->b0 * x + (s64)c->b1 * s->x1 + (s64)c->b2 * s->x2 -
		  (s64)c->a1 * s->y1 - (s64)c->a2 * s->y2 + s->err;
	s32 y = (s32)(acc >> 30);

	s->err = acc - ((s64)y << 30);

	s->x2 = s->x1;
	s->x1 = x;
	s->y2 = s->y1;
	s->y1 = y;
	return y;
}

/* One sample of one channel: the stages in mask, then the gain, saturated to Q23. */
static inline s32 mk1_dsp_sample(const struct mk1_bq *coeffs, struct mk1_bq_state *st,
				 unsigned int mask, u32 gain, s32 x)
{
	s64 v;

	for (int i = 0; i < MK1_NBQ; i++)
		if (mask & (1u << i))
			x = mk1_bq_run(&coeffs[i], &st[i], x);
	v = ((s64)x * gain + (1 << 15)) >> 16;
	if (v > MK1_Q23_MAX)
		return MK1_Q23_MAX;
	if (v < -MK1_Q23_MAX - 1)
		return -MK1_Q23_MAX - 1;
	return (s32)v;
}

#endif
