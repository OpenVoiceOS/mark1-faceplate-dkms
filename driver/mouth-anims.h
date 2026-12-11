/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Mouth animations, ported from OpenVoiceOS/ovos-mark1-utils
 * (ovos_mark1/faceplate/animations.py and cellular_automaton.py, Apache-2.0)
 * to fixed-size integer code. Included once by mark1-faceplate.c after
 * struct mk1.
 */
static bool fb_get(const u8 *fb, int x, int y)
{
	return fb[x] >> y & 1;
}

static void fb_put(u8 *fb, int x, int y, bool on)
{
	if (on)
		fb[x] |= BIT(y);
	else
		fb[x] &= ~BIT(y);
}

/* Shift the picture by dx, dy. Wrap moves what leaves one side in at the other. */
static void fb_shift(u8 *fb, int dx, int dy, bool wrap)
{
	u8 old[MOUTH_W];

	memcpy(old, fb, MOUTH_W);
	for (int x = 0; x < MOUTH_W; x++) {
		int sx = x - dx;
		u8 col;

		if (sx < 0 || sx >= MOUTH_W) {
			if (!wrap) {
				fb[x] = 0;
				continue;
			}
			sx = (sx + MOUTH_W) % MOUTH_W;
		}
		col = old[sx];
		if (dy > 0)
			col = wrap ? (u8)(col << 1 | col >> 7) : (u8)(col << 1);
		else if (dy < 0)
			col = wrap ? (u8)(col >> 1 | col << 7) : (u8)(col >> 1);
		fb[x] = col;
	}
}

static bool fb_empty(const u8 *fb)
{
	return !memchr_inv(fb, 0, MOUTH_W);
}

/* Bounce the picture off the edges; the direction turns when the picture touches one. */
static void anim_bounce(struct mk1 *fp, bool horizontal, bool vertical)
{
	u8 rows = 0;
	bool left = fp->mouth_fb[0], right = fp->mouth_fb[MOUTH_W - 1];

	for (int x = 0; x < MOUTH_W; x++)
		rows |= fp->mouth_fb[x];
	if (horizontal) {
		if (left && right)
			fp->anim_dx = 0;
		else if (right)
			fp->anim_dx = -1;
		else if (left)
			fp->anim_dx = 1;
		else if (!fp->anim_dx)
			fp->anim_dx = 1;
	}
	if (vertical) {
		bool top = rows & BIT(0), bottom = rows & BIT(MOUTH_H - 1);

		if (top && bottom)
			fp->anim_dy = 0;
		else if (bottom)
			fp->anim_dy = -1;
		else if (top)
			fp->anim_dy = 1;
		else if (!fp->anim_dy)
			fp->anim_dy = 1;
	}
	fb_shift(fp->mouth_fb, horizontal ? fp->anim_dx : 0, vertical ? fp->anim_dy : 0, false);
}

static s8 random_step(struct mk1 *fp)
{
	return mk1_rand(fp, 2) ? 1 : -1;
}

static void anim_particle_box(struct mk1 *fp)
{
	memset(fp->mouth_fb, 0, MOUTH_W);
	for (int i = 0; i < PARTICLES; i++) {
		struct mk1_dot *p = &fp->dots[i];

		if (p->x + p->dx < 0 || p->x + p->dx >= MOUTH_W)
			p->dx = -p->dx;
		if (p->y + p->dy < 0 || p->y + p->dy >= MOUTH_H)
			p->dy = -p->dy;
		p->x += p->dx;
		p->y += p->dy;
		fb_put(fp->mouth_fb, p->x, p->y, true);
	}
}

/* A two-column shooter at the left edge goes up and down and fires dots to the right. */
static void anim_particle_shooter(struct mk1 *fp)
{
	struct mk1_dot *gun = &fp->dots[0];
	u8 shots = 0;

	for (int x = 2; x < MOUTH_W; x++)
		shots |= fp->mouth_fb[x];
	/* the shots move one column right and leave at the edge */
	memmove(fp->mouth_fb + 3, fp->mouth_fb + 2, MOUTH_W - 3);
	fp->mouth_fb[2] = 0;
	if (gun->y + gun->dy < 1 || gun->y + gun->dy > MOUTH_H - 2)
		gun->dy = -gun->dy;
	gun->y += gun->dy;
	fp->mouth_fb[0] = 7 << (gun->y - 1);
	fp->mouth_fb[1] = BIT(gun->y);
	if (!shots || ++fp->anim_count >= 1 + mk1_rand(fp, 20)) {
		fp->mouth_fb[2] = BIT(gun->y);
		fp->anim_count = 0;
	}
}

static void anim_falling_dots(struct mk1 *fp)
{
	int n = 0;

	fb_shift(fp->mouth_fb, 0, 1, false);
	for (int x = 0; x < MOUTH_W; x++)
		n += hweight8(fp->mouth_fb[x]);
	if (n < FALLING_DOTS && mk1_rand(fp, 2))
		fb_put(fp->mouth_fb, mk1_rand(fp, MOUTH_W), 0, true);
}

static void fb_randomize(struct mk1 *fp, u8 *fb, int cells)
{
	for (int i = 0; i < cells; i++)
		fb_put(fb, mk1_rand(fp, MOUTH_W), mk1_rand(fp, MOUTH_H),
		       mk1_rand(fp, 2));
}

/* Conway's game of life without wrap at the edges. A dead, still or blinking board starts again. */
static void anim_game_of_life(struct mk1 *fp)
{
	u8 next[MOUTH_W];

	for (int x = 0; x < MOUTH_W; x++) {
		next[x] = 0;
		for (int y = 0; y < MOUTH_H; y++) {
			int n = 0;

			for (int i = max(x - 1, 0); i <= min(x + 1, MOUTH_W - 1); i++)
				for (int j = max(y - 1, 0); j <= min(y + 1, MOUTH_H - 1); j++)
					n += (i != x || j != y) && fb_get(fp->mouth_fb, i, j);
			if (n == 3 || (n == 2 && fb_get(fp->mouth_fb, x, y)))
				next[x] |= BIT(y);
		}
	}
	/* a still life, or a blinker that repeats every second frame */
	if (!memcmp(next, fp->mouth_fb, MOUTH_W) || !memcmp(next, fp->anim_prev, MOUTH_W))
		fp->anim_count++;
	else
		fp->anim_count = 0;
	memcpy(fp->anim_prev, fp->mouth_fb, MOUTH_W);
	memcpy(fp->mouth_fb, next, MOUTH_W);
	if (fb_empty(next) || fp->anim_count > GOL_STALL_FRAMES) {
		fb_randomize(fp, fp->mouth_fb, GOL_SEED_CELLS);
		fp->anim_count = 0;
	}
}

/* Langton's ant on a torus: turn right on a dark cell, left on a lit one, flip the cell, step. */
static void anim_langton(struct mk1 *fp)
{
	for (int i = 0; i < fp->n_dots; i++) {
		struct mk1_dot *a = &fp->dots[i];
		bool lit = fb_get(fp->mouth_fb, a->x, a->y);
		s8 dx = a->dx;

		if (lit != a->reverse) {	/* left: (dx, dy) -> (dy, -dx) */
			a->dx = a->dy;
			a->dy = -dx;
		} else {			/* right: (dx, dy) -> (-dy, dx) */
			a->dx = -a->dy;
			a->dy = dx;
		}
		fb_put(fp->mouth_fb, a->x, a->y, !lit);
		a->x = (a->x + a->dx + MOUTH_W) % MOUTH_W;
		a->y = (a->y + a->dy + MOUTH_H) % MOUTH_H;
	}
}

/* A one-dimensional automaton with Wolfram rule mouth_rule: each new row enters at the bottom. */
static void anim_elementary(struct mk1 *fp)
{
	u8 last = MOUTH_H - 1;
	bool row[MOUTH_W], same = true;

	for (int x = 0; x < MOUTH_W; x++) {
		int l = x > 0 && fb_get(fp->mouth_fb, x - 1, last);
		int c = fb_get(fp->mouth_fb, x, last);
		int r = x < MOUTH_W - 1 && fb_get(fp->mouth_fb, x + 1, last);

		row[x] = fp->mouth_rule >> (l << 2 | c << 1 | r) & 1;
		same &= row[x] == c;
	}
	fb_shift(fp->mouth_fb, 0, -1, false);
	for (int x = 0; x < MOUTH_W; x++)
		fb_put(fp->mouth_fb, x, last, row[x]);
	/* a row that stays the same, or a dark one, starts again from one lit cell */
	if (same || !memchr_inv(row, 0, sizeof(row))) {
		if (++fp->anim_count > MOUTH_H) {
			memset(fp->mouth_fb, 0, MOUTH_W);
			fb_put(fp->mouth_fb, MOUTH_W / 2, last, true);
			fp->anim_count = 0;
		}
	} else {
		fp->anim_count = 0;
	}
}

static void anim_step(struct mk1 *fp)
{
	switch (fp->mouth_anim) {
	case ANIM_HSCROLL:
	case ANIM_SQUARE_WAVE:
		fb_shift(fp->mouth_fb, 1, 0, true);
		break;
	case ANIM_VSCROLL:
		fb_shift(fp->mouth_fb, 0, 1, true);
		break;
	case ANIM_LEFTRIGHT:
		anim_bounce(fp, true, false);
		break;
	case ANIM_UPDOWN:
		anim_bounce(fp, false, true);
		break;
	case ANIM_COLLISION_BOX:
	case ANIM_STRAY_DOT:
		anim_bounce(fp, true, true);
		break;
	case ANIM_FALLING_DOTS:
		anim_falling_dots(fp);
		break;
	case ANIM_PARTICLE_BOX:
		anim_particle_box(fp);
		break;
	case ANIM_PARTICLE_SHOOTER:
		anim_particle_shooter(fp);
		break;
	case ANIM_GAME_OF_LIFE:
		anim_game_of_life(fp);
		break;
	case ANIM_LANGTONS_ANT:
	case ANIM_LANGTONS_OSCILLATOR:
	case ANIM_LANGTONS_TRAIL:
		anim_langton(fp);
		break;
	case ANIM_ELEMENTARY_AUTOMATON:
		anim_elementary(fp);
		break;
	default:
		break;
	}
}

static void anim_add_ant(struct mk1 *fp, int x, int y, int dx, int dy, bool reverse)
{
	fp->dots[fp->n_dots++] = (struct mk1_dot){ x, y, dx, dy, reverse };
}

/* The first frame of an animation. The scroll and bounce animations move the picture that is shown. */
static void anim_start(struct mk1 *fp)
{
	u8 *fb = fp->mouth_fb;

	fp->anim_dx = 0;
	fp->anim_dy = 0;
	fp->anim_count = 0;
	fp->n_dots = 0;
	switch (fp->mouth_anim) {
	case ANIM_HSCROLL:
	case ANIM_VSCROLL:
		/* an empty mouth gives a still animation: scroll an icon */
		if (fb_empty(fb))
			memcpy(fb, mk1_find_icon("space_invader1", 14)->cols, MOUTH_W);
		break;
	case ANIM_LEFTRIGHT:
	case ANIM_UPDOWN:
	case ANIM_COLLISION_BOX:
		/* a 3x3 block that has room to move both ways */
		if (fb_empty(fb))
			fb[1] = fb[2] = fb[3] = 0x0e;
		break;
	case ANIM_SQUARE_WAVE:
		/* a square wave between rows 2 and 5, with an edge every 4 columns */
		for (int x = 0; x < MOUTH_W; x++)
			fb[x] = x % 4 == 0 ? 0x3c : (x / 4) % 2 ? BIT(5) : BIT(2);
		break;
	case ANIM_STRAY_DOT:
		memset(fb, 0, MOUTH_W);
		fb_put(fb, mk1_rand(fp, MOUTH_W), mk1_rand(fp, MOUTH_H), true);
		fp->anim_dx = random_step(fp);
		fp->anim_dy = random_step(fp);
		break;
	case ANIM_FALLING_DOTS:
		memset(fb, 0, MOUTH_W);
		break;
	case ANIM_PARTICLE_BOX:
		for (int i = 0; i < PARTICLES; i++)
			fp->dots[i] = (struct mk1_dot){
				mk1_rand(fp, MOUTH_W), mk1_rand(fp, MOUTH_H),
				random_step(fp), random_step(fp), false };
		fp->n_dots = PARTICLES;
		break;
	case ANIM_PARTICLE_SHOOTER:
		memset(fb, 0, MOUTH_W);
		fp->dots[0] = (struct mk1_dot){ 0, 1, 0, 1, false };
		fp->n_dots = 1;
		break;
	case ANIM_GAME_OF_LIFE:
		if (fb_empty(fb))
			fb_randomize(fp, fb, GOL_SEED_CELLS);
		break;
	case ANIM_LANGTONS_ANT:
		anim_add_ant(fp, mk1_rand(fp, MOUTH_W), mk1_rand(fp, MOUTH_H),
			     1, 0, false);
		break;
	case ANIM_LANGTONS_OSCILLATOR:
		/* two ants on one column, the lower one heading down, the upper one up */
		memset(fb, 0, MOUTH_W);
		anim_add_ant(fp, MOUTH_W / 2, MOUTH_H / 2, 0, 1, false);
		anim_add_ant(fp, MOUTH_W / 2, MOUTH_H / 2 - 1, 0, -1, false);
		break;
	case ANIM_LANGTONS_TRAIL:
		/* an ant and a reversed ant, back to back */
		memset(fb, 0, MOUTH_W);
		anim_add_ant(fp, MOUTH_W / 2, MOUTH_H / 2 - 1, 0, -1, false);
		anim_add_ant(fp, MOUTH_W / 2, MOUTH_H / 2, 0, 1, true);
		break;
	case ANIM_ELEMENTARY_AUTOMATON:
		memset(fb, 0, MOUTH_W);
		fb_put(fb, MOUTH_W / 2, MOUTH_H - 1, true);
		break;
	default:
		break;
	}
}
