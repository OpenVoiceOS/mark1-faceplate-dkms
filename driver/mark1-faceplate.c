// SPDX-License-Identifier: MIT OR GPL-2.0-only
/*
 * Mycroft Mark 1 faceplate: an ATmega328 (firmware MycroftAI/enclosure-mark1)
 * on the PL011 UART that drives two rings of 12 NeoPixels (the eyes), an 8x32
 * HT1632 matrix (the mouth) and a click encoder.
 *
 * The link is 9600 baud 8N1, one ASCII command per line ("eyes.color=255\n").
 * The firmware echoes each command back as "Command: <cmd>\r\n" before it
 * runs it, and blocks while its 64-byte TX buffer is full. The echo is 10
 * bytes longer than the command, so the echo sets the sustained rate: a
 * command of n bytes costs (n + 11) * 10 / 9600 s. The driver paces every
 * write by that cost plus the time the firmware needs to redraw the eyes.
 *
 * Pixels 0..11 are the right eye and 12..23 the left eye. A pattern renders
 * one 12-LED ring and both eyes show it. A frame where all pixels are equal
 * goes out as one eyes.color command, other frames as eyes.set commands for
 * the changed pixels only, as many as the link carries in one frame time.
 *
 * At probe the driver asks for the firmware version and picks a firmware
 * table. The thalovant firmware (1.5 and later) can answer "ok <n>" in place
 * of the echo and run at 19200 baud. It falls back to 9600 baud with the echo
 * after 15 s without a command, so the driver sends system.ping every 10 s
 * and detects the firmware again when the answers stop.
 */
#include <linux/completion.h>
#include <linux/ctype.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/mod_devicetable.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/prandom.h>
#include <linux/random.h>
#include <linux/serdev.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/workqueue.h>

#define NUM_PIXELS	24
#define RING		12
#define DEFAULT_BAUD	9600
#define ECHO_EXTRA	10	/* "Command: " and "\r" around the echoed command and "\n" */
#define SET_ONE_MS	2	/* eyes.set: one show() and delay(1) */
#define CMD_MAX		96	/* the longest line of any firmware, with its '\n' */
#define TEXT_PREFIX	11	/* "mouth.text=" */
#define TEXT_MAX	(CMD_MAX - 1 - TEXT_PREFIX)
#define QUIET_BAUD	19200
#define VERSION_WAIT_MS	1500
#define ANSWER_WAIT_MS	1000
#define KEEPALIVE_MS	10000	/* the thalovant firmware falls back after 15 s */
#define IDLE_CHECK_MS	30000	/* stock firmware: ask for the version after this long without a line */
#define RESET_PULSE_MS	100
#define BOOT_WAIT_MS	3000	/* the firmware prints its banner about 2 s after reset */
#define FADE_MAX_MS	2000
#define ICON_SPLIT	31	/* the split point of mycroft-core mouth.py */
#define LINE_MAX	96
#define UEVENT_QUEUE	8
#define ECHO_QUEUE	8	/* commands that wait for their echo; the pacing keeps 2 or fewer */

#define PATTERN_FRAME_MS	100
#define PERIOD_MIN_MS		300
#define PERIOD_MAX_MS		20000
#define PERIOD_DEFAULT_MS	3000
#define PULSE_MIN_LEVEL		8
#define HUE_STEPS		1536
#define SPIN_TAIL		4
#define COMET_LEN		6
#define ARC_LEN			6
#define BOUNCE_LAST		6
#define BOUNCE_STEPS		(2 * BOUNCE_LAST)
#define STROBE_FLASH_MS		200	/* two frames, so the flash survives the frame rate */
#define CANDLE_MIN		96
#define TWINKLE_RISE		96
#define TWINKLE_FALL		48
#define TWINKLE_ODDS		12

/* 16x8 smile for mouth.icon: width 'Q', height 'I', then two 4-bit row groups per column. */
#define VERSION_PREFIX	"Mycroft Mark 1 v"
#define SMILE_ICON	"x=8,QICAEAIAABACACAEAEAEAEACACABIAEACA"

static bool boot_animation = true;
module_param(boot_animation, bool, 0444);
MODULE_PARM_DESC(boot_animation, "Breathe the eyes and animate the mouth from probe until userspace sets a pattern");
static uint boot_color = 0x0040ff;
module_param(boot_color, uint, 0444);
MODULE_PARM_DESC(boot_color, "Default pattern colour, 0xRRGGBB");
static char *boot_mouth = "random";
module_param(boot_mouth, charp, 0444);
MODULE_PARM_DESC(boot_mouth, "Boot mouth with boot_animation: random, think, or a mouth_anims name");
static uint boot_seed;
module_param(boot_seed, uint, 0444);
MODULE_PARM_DESC(boot_seed, "Seed of the boot mouth animation; 0 picks one at random");
static bool reset_on_hang = true;
module_param(reset_on_hang, bool, 0644);
MODULE_PARM_DESC(reset_on_hang, "Pulse the Arduino reset line (reset-gpios) when the firmware stops answering");
static uint watch_s;
module_param(watch_s, uint, 0444);
MODULE_PARM_DESC(watch_s, "Firmware with system.watch: the face sleeps after this many seconds without a command; 0 never");

enum {
	CAP_QUIET = BIT(0),		/* system.echo=0: "ok <n>" answers */
	CAP_BAUD19200 = BIT(1),		/* system.baud=19200 */
	CAP_PULSE = BIT(2),		/* eyes.pulse=<rgb>,<ms> */
	CAP_FLASH = BIT(3),		/* eyes.flash=<rgb>,<ms> */
	CAP_FADE = BIT(4),		/* eyes.fade=<ms> */
	CAP_MOUTH_LEVEL = BIT(5),	/* mouth.level=1..16 */
	CAP_LIPS = BIT(6),		/* mouth.lips=<w>,<h> */
	CAP_SPEED = BIT(7),		/* mouth.speed=<ms> */
	CAP_WATCH = BIT(8),		/* system.watch=<s>, "face.asleep" */
	CAP_MICMUTE = BIT(9),		/* "mic.mute.toggle" on a 3 s hold */
};
static const char * const cap_names[] = {
	"quiet_answers", "baud19200", "native_pulse", "native_flash", "fade",
	"mouth_level", "lips", "mouth_speed", "watch", "mic_mute",
};

/*
 * Mouth framebuffer. The icons (mouth-icons.h) and animations (mouth-anims.h)
 * come from OpenVoiceOS/ovos-mark1-utils, Apache-2.0.
 *
 * mouth_fb holds one byte per column, bit 0 = top row, 1 = lit. A frame goes
 * out as "mouth.icon=aI<64 chars>": width 'a' (32), height 'I' (8), then two
 * characters per column, 'A' + rows 0-3 and 'A' + rows 4-7. The stock firmware
 * takes 60 characters of one icon line, so the driver splits the line in two
 * parts joined with '$', as mycroft-core mouth.py does.
 */
#define MOUTH_W			32
#define MOUTH_H			8
#define MOUTH_ICON_CMD_LEN	(11 + 2 + 2 * MOUTH_W)	/* "mouth.icon=" "aI" data */
#define MOUTH_RENDER_MS		10	/* HT1632 clear and redraw on the Arduino, an estimate */
#define MOUTH_PERIOD_MIN_MS	40
#define MOUTH_PERIOD_MAX_MS	5000
#define VISEME_MAX		6
#define FALLING_DOTS		10
#define PARTICLES		5
#define GOL_SEED_CELLS		100
#define GOL_STALL_FRAMES	4

struct mk1_icon {
	const char *name;
	u8 cols[MOUTH_W];
};

#include "mouth-icons.h"

static const struct mk1_icon *mk1_find_icon(const char *name, size_t len)
{
	for (int i = 0; i < ARRAY_SIZE(mouth_icons); i++)
		if (strlen(mouth_icons[i].name) == len && !memcmp(mouth_icons[i].name, name, len))
			return &mouth_icons[i];
	return NULL;
}

enum mk1_mouth_anim {
	ANIM_NONE, ANIM_HSCROLL, ANIM_VSCROLL, ANIM_LEFTRIGHT, ANIM_UPDOWN,
	ANIM_COLLISION_BOX, ANIM_SQUARE_WAVE, ANIM_STRAY_DOT, ANIM_FALLING_DOTS,
	ANIM_PARTICLE_BOX, ANIM_PARTICLE_SHOOTER, ANIM_GAME_OF_LIFE,
	ANIM_LANGTONS_ANT, ANIM_LANGTONS_OSCILLATOR, ANIM_LANGTONS_TRAIL,
	ANIM_ELEMENTARY_AUTOMATON,
	ANIM_COUNT
};
static const char * const mouth_anim_names[] = {
	"none", "hscroll", "vscroll", "leftright", "updown",
	"collision_box", "square_wave", "stray_dot", "falling_dots",
	"particle_box", "particle_shooter", "game_of_life",
	"langtons_ant", "langtons_oscillator", "langtons_trail",
	"elementary_automaton",
};
static_assert(ARRAY_SIZE(mouth_anim_names) == ANIM_COUNT);

/*
 * Frame time of each animation when mouth_anim_period_ms is 0. A frame on the
 * stock link takes 127 ms. Each value leaves link time for the eye patterns.
 */
static const u16 mouth_anim_default_ms[] = {
	[ANIM_HSCROLL] = 150, [ANIM_VSCROLL] = 250, [ANIM_LEFTRIGHT] = 150,
	[ANIM_UPDOWN] = 250, [ANIM_COLLISION_BOX] = 150, [ANIM_SQUARE_WAVE] = 150,
	[ANIM_STRAY_DOT] = 150, [ANIM_FALLING_DOTS] = 200, [ANIM_PARTICLE_BOX] = 150,
	[ANIM_PARTICLE_SHOOTER] = 150, [ANIM_GAME_OF_LIFE] = 400,
	[ANIM_LANGTONS_ANT] = 150, [ANIM_LANGTONS_OSCILLATOR] = 150,
	[ANIM_LANGTONS_TRAIL] = 150, [ANIM_ELEMENTARY_AUTOMATON] = 300,
};
static_assert(ARRAY_SIZE(mouth_anim_default_ms) == ANIM_COUNT);

struct mk1_dot {
	s8 x, y, dx, dy;	/* an ant uses dx, dy as its heading */
	bool reverse;		/* an ant that turns the other way */
};

struct mk1_stats {
	u32 commands;
	u32 echoes;
	u32 matched;		/* echoes equal to a command that waits */
	u32 bad_echoes;		/* echoes that differ from the command, or are missing */
	u32 lag_max_ms;
	u64 lag_sum_ms;		/* write to echo, for the echoes that match */
	u32 eye_frames;		/* frames that sent at least one eye command */
	u32 mouth_frames;
};

struct mk1_fw {
	const char *name;
	u32 caps;
	unsigned int max_line;		/* characters before the '\n' */
	unsigned int set_all_ms;	/* firmware time for eyes.color and eyes.off */
};

/* MycroftAI/enclosure-mark1 1.4.2: a 64-byte RX buffer, 24 * (show() + delay(1)) for a colour. */
static const struct mk1_fw fw_stock = { "mycroft", 0, 63, 45 };
static const struct mk1_fw fw_thalovant_143 = { "thalovant", CAP_MICMUTE, 63, 45 };
static const struct mk1_fw fw_thalovant_15 = {
	"thalovant", CAP_QUIET | CAP_BAUD19200 | CAP_PULSE | CAP_FLASH | CAP_MOUTH_LEVEL | CAP_MICMUTE, 95, 2
};
static const struct mk1_fw fw_thalovant_16 = {
	"thalovant", CAP_QUIET | CAP_BAUD19200 | CAP_PULSE | CAP_FLASH | CAP_MOUTH_LEVEL | CAP_MICMUTE |
	CAP_FADE | CAP_LIPS | CAP_SPEED | CAP_WATCH, 95, 2
};

enum mk1_pattern {
	PAT_OFF, PAT_SOLID, PAT_PULSE, PAT_SPIN, PAT_RAINBOW,
	PAT_BREATHE, PAT_HEARTBEAT, PAT_STROBE, PAT_COMET, PAT_BOUNCE, PAT_CHASE,
	PAT_DUAL_SPIN, PAT_WIPE, PAT_CANDLE, PAT_TWINKLE, PAT_RAINBOW_SPIN,
	PAT_GRADIENT, PAT_ALTERNATE, PAT_LEVEL, PAT_PROGRESS,
	PAT_COUNT
};
static const u8 spin_levels[SPIN_TAIL] = { 255, 110, 45, 16 };
static const u8 comet_levels[COMET_LEN] = { 255, 128, 64, 32, 16, 8 };
/* (1 - cos) / 2 rising from 0 to 255 */
static const u8 breathe_lut[64] = {
	0, 0, 1, 1, 3, 4, 6, 8, 10, 13, 16, 19, 22, 26, 30, 34,
	38, 43, 48, 53, 58, 64, 69, 75, 81, 87, 93, 99, 105, 112, 118, 124,
	131, 137, 143, 150, 156, 162, 168, 174, 180, 186, 191, 197, 202, 207, 212, 217,
	221, 225, 229, 233, 236, 239, 242, 245, 247, 249, 251, 252, 254, 254, 255, 255,
};

struct mk1;

struct mk1_pattern_desc {
	const char *name;
	void (*render)(struct mk1 *fp, u32 t, u32 period);
	bool animated;
};

static const char * const mouth_modes[] = { "reset", "talk", "think", "listen", "smile", "faketalk" };

struct mk1 {
	struct serdev_device *serdev;
	struct input_dev *input;
	struct mutex lock;		/* the state below and the TX path */
	struct delayed_work pattern_work;
	struct delayed_work keepalive_work;
	struct delayed_work stage_work;
	unsigned long stage_req;	/* bit i: stage i written and not shown yet */
	int stage_shown;		/* -1 before the first stage */
	unsigned long stage_at;		/* jiffies when stage_shown went on screen */
	struct gpio_desc *reset_gpio;	/* Arduino RESET; an input except during a pulse */
	unsigned long last_rx;		/* jiffies of the last line from the firmware */
	const struct mk1_fw *fw;
	bool quiet;			/* the firmware answers "ok <n>" and does not echo */
	bool eyes_open;			/* the firmware shows its open eyes, so eyes.fade works */
	u32 fade_ms;			/* the last eyes.fade sent */
	unsigned int missed_pings;
	struct completion version_done;
	struct completion answer_done;
	unsigned int baud;
	ktime_t tx_free_at;		/* when the firmware has drained the last command */
	enum mk1_pattern pattern;
	u32 color, color2;		/* 0xRRGGBB */
	u32 brightness;			/* 0..255 */
	u32 value;			/* 0..100 */
	u32 period_ms;
	u8 aux[RING];
	u16 rising;
	ktime_t pattern_start;
	u32 ring[RING];			/* the rendered frame */
	u32 sent[NUM_PIXELS];		/* what the eyes show */
	bool sent_valid;
	char fw_eyes[48];		/* the last command of the firmware animation while sent_valid is false */
	char eyes_last[24];		/* the last accepted write to eyes */
	char mouth_icon_last[CMD_MAX];
	int viseme_last;
	char raw_last[CMD_MAX];
	bool mic_muted;			/* flipped by each mic.mute.toggle since probe */
	bool asleep;			/* the firmware said face.asleep and no command has woken it */
	bool eyes_asleep;		/* the eyes show the dim sleep pulse */
	unsigned int next_pixel;	/* round-robin start of the eyes.set scan */
	int mouth;
	char mouth_text[TEXT_MAX + 1];
	u32 lips, speed_ms;
	struct delayed_work mouth_work;
	struct rnd_state rnd;		/* mouth animations: reproducible from boot_seed */
	int mouth_anim;
	u32 mouth_period_ms;
	u8 mouth_rule;
	bool mouth_static;		/* the firmware shows text or an icon and ignores visemes */
	u8 mouth_fb[MOUTH_W];
	u8 anim_prev[MOUTH_W];		/* game_of_life: the frame before mouth_fb */
	u8 mouth_shown[MOUTH_W];
	bool mouth_shown_valid;
	s8 anim_dx, anim_dy;
	int anim_count;
	struct mk1_dot dots[PARTICLES];
	int n_dots;

	spinlock_t rx_lock;		/* the fields below */
	char line[LINE_MAX];
	size_t line_len;
	char event[LINE_MAX];
	char uev[UEVENT_QUEUE][LINE_MAX];	/* lines that wait for a uevent */
	unsigned int uev_head, uev_len;
	struct work_struct uevent_work;
	char version[LINE_MAX];
	char pending[ECHO_QUEUE][CMD_MAX];
	ktime_t pending_at[ECHO_QUEUE];
	unsigned int pending_head, pending_len;
	struct mk1_stats stats;
};

static const struct mk1_fw *mk1_pick_fw(const char *version)
{
	unsigned int major, minor, rev;

	if (sscanf(version, "%u.%u.%u", &major, &minor, &rev) != 3 || major != 1)
		return NULL;
	if (minor < 4 || (minor == 4 && rev <= 2))
		return &fw_stock;
	if (minor == 4)
		return &fw_thalovant_143;
	return minor == 5 ? &fw_thalovant_15 : &fw_thalovant_16;
}

/* Count a command and, on the echo line, queue it for mk1_check_echo(). Called with fp->rx_lock held. */
static void mk1_expect_echo(struct mk1 *fp, const char *cmd, size_t len)
{
	unsigned int i;

	fp->stats.commands++;
	if (fp->quiet)
		return;
	if (fp->pending_len == ECHO_QUEUE) {
		fp->pending_head = (fp->pending_head + 1) % ECHO_QUEUE;
		fp->pending_len--;
		fp->stats.bad_echoes++;
	}
	i = (fp->pending_head + fp->pending_len++) % ECHO_QUEUE;
	memcpy(fp->pending[i], cmd, len);
	fp->pending[i][len] = 0;
	fp->pending_at[i] = ktime_get();
}

/*
 * Match an echo with the oldest command that waits for one. An echo that
 * matches a later command means that the firmware lost the ones before it;
 * an echo that matches none is a changed command. Called with fp->rx_lock held.
 */
static void mk1_check_echo(struct mk1 *fp, const char *echo)
{
	struct mk1_stats *st = &fp->stats;
	unsigned int n, i;
	u32 lag;

	st->echoes++;
	for (n = 0; n < fp->pending_len; n++)
		if (!strcmp(fp->pending[(fp->pending_head + n) % ECHO_QUEUE], echo))
			break;
	if (n == fp->pending_len) {
		st->bad_echoes++;
		n = min(n, 1u);
	} else {
		i = (fp->pending_head + n) % ECHO_QUEUE;
		lag = ktime_ms_delta(ktime_get(), fp->pending_at[i]);
		st->matched++;
		st->lag_sum_ms += lag;
		st->lag_max_ms = max(st->lag_max_ms, lag);
		st->bad_echoes += n;
		n++;
	}
	fp->pending_head = (fp->pending_head + n) % ECHO_QUEUE;
	fp->pending_len -= n;
}

/* Write one command. Called with fp->lock held; sleeps until the firmware can take it. */
static int mk1_send(struct mk1 *fp, const char *cmd, unsigned int busy_ms)
{
	char buf[CMD_MAX + 1];
	size_t len = strlen(cmd);
	ktime_t now = ktime_get();
	s64 wait_us = ktime_us_delta(fp->tx_free_at, now);
	int ret;

	if (len > fp->fw->max_line)
		return -EINVAL;
	memcpy(buf, cmd, len);
	buf[len++] = '\n';
	/* the firmware wakes on any command it knows */
	WRITE_ONCE(fp->asleep, false);
	if (str_has_prefix(cmd, "eyes."))
		WRITE_ONCE(fp->eyes_asleep, false);
	if (wait_us > 0)
		fsleep(wait_us);
	scoped_guard(spinlock_irqsave, &fp->rx_lock)
		mk1_expect_echo(fp, cmd, len - 1);
	ret = serdev_device_write(fp->serdev, buf, len, msecs_to_jiffies(1000));
	if (ret < 0)
		return ret;
	/* With quiet answers the RX side is the longer one: the command and its '\n'. */
	fp->tx_free_at = ktime_add_us(ktime_get(),
		div_u64((u64)(len + (fp->quiet ? 0 : ECHO_EXTRA)) * 10 * USEC_PER_SEC, fp->baud) +
		busy_ms * USEC_PER_MSEC);
	return 0;
}

static __printf(3, 4) int mk1_sendf(struct mk1 *fp, unsigned int busy_ms, const char *fmt, ...)
{
	char cmd[CMD_MAX];
	va_list args;
	int n;

	va_start(args, fmt);
	n = vsnprintf(cmd, sizeof(cmd), fmt, args);
	va_end(args);
	if (n >= sizeof(cmd))
		return -EINVAL;
	return mk1_send(fp, cmd, busy_ms);
}

static u32 mk1_scale(u32 rgb, u32 level, u32 brightness)
{
	u32 scale = level * brightness;
	u32 out = 0;

	for (int shift = 16; shift >= 0; shift -= 8)
		out |= (((rgb >> shift) & 0xff) * scale / 65025) << shift;
	return out;
}

static void mk1_put(struct mk1 *fp, int led, u32 rgb, u32 level)
{
	fp->ring[led] = mk1_scale(rgb, level, fp->brightness);
}

static void mk1_set_led(struct mk1 *fp, int led, u32 level)
{
	mk1_put(fp, led, fp->color, level);
}

/* Weight 0 gives a, 255 gives b. */
static u32 mk1_blend(u32 a, u32 b, u32 w)
{
	u32 out = 0;

	for (int shift = 16; shift >= 0; shift -= 8) {
		u32 ca = (a >> shift) & 0xff;
		u32 cb = (b >> shift) & 0xff;

		out |= ((ca * (255 - w) + cb * w) / 255) << shift;
	}
	return out;
}

static u32 mk1_hue_rgb(u32 hue)
{
	u32 f = hue % 256;

	switch (hue / 256) {
	case 0: return 0xff0000 | f << 8;
	case 1: return (255 - f) << 16 | 0xff00;
	case 2: return 0xff00 | f;
	case 3: return (255 - f) << 8 | 0xff;
	case 4: return f << 16 | 0xff;
	default: return 0xff0000 | (255 - f);
	}
}

static u32 mk1_ease(u32 t, u32 period)
{
	u32 half = period / 2;
	u32 p = min(t < half ? t : period - t, half);

	return div_u64((u64)p * p * 255, half * half);
}

static u32 mk1_beat(u32 x, u32 len)
{
	u32 rise = len / 6;

	if (x >= len)
		return 0;
	return x < rise ? x * 255 / rise : (len - x) * 255 / (len - rise);
}

/* Each render function starts from a dark ring and draws only the lit LEDs. */
static void render_off(struct mk1 *fp, u32 t, u32 period)
{
}

static void render_solid(struct mk1 *fp, u32 t, u32 period)
{
	for (int i = 0; i < RING; i++)
		mk1_set_led(fp, i, 255);
}

static void render_pulse(struct mk1 *fp, u32 t, u32 period)
{
	u32 level = PULSE_MIN_LEVEL + mk1_ease(t, period) * (255 - PULSE_MIN_LEVEL) / 255;

	for (int i = 0; i < RING; i++)
		mk1_set_led(fp, i, level);
}

static void render_spin(struct mk1 *fp, u32 t, u32 period)
{
	u32 head = t * RING / period;

	for (int i = 0; i < RING; i++) {
		u32 d = (head + RING - i) % RING;

		if (d < SPIN_TAIL)
			mk1_set_led(fp, i, spin_levels[d]);
	}
}

static void render_rainbow(struct mk1 *fp, u32 t, u32 period)
{
	u32 base = t * HUE_STEPS / period;

	for (int i = 0; i < RING; i++)
		mk1_put(fp, i, mk1_hue_rgb((base + i * (HUE_STEPS / RING)) % HUE_STEPS), 255);
}

static void render_breathe(struct mk1 *fp, u32 t, u32 period)
{
	u32 idx = t * 128 / period;
	u32 level = breathe_lut[idx < 64 ? idx : 127 - idx];

	for (int i = 0; i < RING; i++)
		mk1_set_led(fp, i, level);
}

static void render_heartbeat(struct mk1 *fp, u32 t, u32 period)
{
	u32 pm = t * 1000 / period;
	u32 level = mk1_beat(pm, 150);

	if (pm >= 200)
		level = max(level, mk1_beat(pm - 200, 150) * 3 / 4);
	for (int i = 0; i < RING; i++)
		mk1_set_led(fp, i, level);
}

static void render_strobe(struct mk1 *fp, u32 t, u32 period)
{
	if (t >= STROBE_FLASH_MS)
		return;
	for (int i = 0; i < RING; i++)
		mk1_set_led(fp, i, 255);
}

static void render_comet(struct mk1 *fp, u32 t, u32 period)
{
	u32 head = t * RING / period;

	for (int d = 0; d < COMET_LEN; d++)
		mk1_set_led(fp, (head + RING - d) % RING, comet_levels[d]);
}

static void render_bounce(struct mk1 *fp, u32 t, u32 period)
{
	u32 step = t * BOUNCE_STEPS / period;

	mk1_set_led(fp, step <= BOUNCE_LAST ? step : BOUNCE_STEPS - step, 255);
}

static void render_chase(struct mk1 *fp, u32 t, u32 period)
{
	u32 offset = t * RING / period % 3;

	for (int i = 0; i < RING; i++)
		if ((i + offset) % 3 == 0)
			mk1_set_led(fp, i, 255);
}

static void render_dual_spin(struct mk1 *fp, u32 t, u32 period)
{
	u32 head = t * RING / period;

	for (int i = 0; i < RING; i++) {
		u32 d = (head + RING - i) % (RING / 2);

		if (d < SPIN_TAIL)
			mk1_set_led(fp, i, spin_levels[d]);
	}
}

static void render_wipe(struct mk1 *fp, u32 t, u32 period)
{
	u32 step = t * 2 * RING / period;

	for (int i = 0; i < RING; i++)
		if (step < RING ? i <= step : i >= step - RING + 1)
			mk1_set_led(fp, i, 255);
}

static void render_candle(struct mk1 *fp, u32 t, u32 period)
{
	for (int i = 0; i < RING; i++) {
		int target = CANDLE_MIN + get_random_u32_below(256 - CANDLE_MIN);

		fp->aux[i] += (target - (int)fp->aux[i]) / 4;
		mk1_set_led(fp, i, fp->aux[i]);
	}
}

static void render_twinkle(struct mk1 *fp, u32 t, u32 period)
{
	for (int i = 0; i < RING; i++) {
		if (fp->rising & BIT(i)) {
			fp->aux[i] = min(fp->aux[i] + TWINKLE_RISE, 255);
			if (fp->aux[i] == 255)
				fp->rising &= ~BIT(i);
		} else if (fp->aux[i]) {
			fp->aux[i] -= min_t(u32, fp->aux[i], TWINKLE_FALL);
		} else if (!get_random_u32_below(TWINKLE_ODDS)) {
			fp->rising |= BIT(i);
		}
		mk1_put(fp, i, mk1_blend(fp->color2, fp->color, fp->aux[i]), 255);
	}
}

static void render_rainbow_spin(struct mk1 *fp, u32 t, u32 period)
{
	u32 head = t * RING / period;

	for (int i = 0; i < RING; i++) {
		u32 d = (i + RING - head) % RING;

		if (d < ARC_LEN)
			mk1_put(fp, i, mk1_hue_rgb(d * (HUE_STEPS / ARC_LEN)), 255);
	}
}

static void render_gradient(struct mk1 *fp, u32 t, u32 period)
{
	for (int i = 0; i < RING; i++) {
		u32 q = (i * 256 / RING + t * 256 / period) % 256;
		u32 w = (q < 128 ? q : 255 - q) * 2;

		mk1_put(fp, i, mk1_blend(fp->color, fp->color2, w), 255);
	}
}

static void render_alternate(struct mk1 *fp, u32 t, u32 period)
{
	u32 swap = t >= period / 2;

	for (int i = 0; i < RING; i++)
		mk1_put(fp, i, (i & 1) == swap ? fp->color : fp->color2, 255);
}

static void render_level(struct mk1 *fp, u32 t, u32 period)
{
	u32 lit = (fp->value * RING + 50) / 100;

	for (int i = 0; i < RING; i++)
		mk1_put(fp, i, i < lit ? fp->color : fp->color2, 255);
}

static void render_progress(struct mk1 *fp, u32 t, u32 period)
{
	u32 lit = (fp->value * RING + 50) / 100;

	render_level(fp, t, period);
	if (lit < RING)
		mk1_put(fp, lit, mk1_blend(fp->color2, fp->color, mk1_ease(t, period)), 255);
}

static const struct mk1_pattern_desc patterns[] = {
	[PAT_OFF] = { "off", render_off, false },
	[PAT_SOLID] = { "solid", render_solid, false },
	[PAT_PULSE] = { "pulse", render_pulse, true },
	[PAT_SPIN] = { "spin", render_spin, true },
	[PAT_RAINBOW] = { "rainbow", render_rainbow, true },
	[PAT_BREATHE] = { "breathe", render_breathe, true },
	[PAT_HEARTBEAT] = { "heartbeat", render_heartbeat, true },
	[PAT_STROBE] = { "strobe", render_strobe, true },
	[PAT_COMET] = { "comet", render_comet, true },
	[PAT_BOUNCE] = { "bounce", render_bounce, true },
	[PAT_CHASE] = { "chase", render_chase, true },
	[PAT_DUAL_SPIN] = { "dual-spin", render_dual_spin, true },
	[PAT_WIPE] = { "wipe", render_wipe, true },
	[PAT_CANDLE] = { "candle", render_candle, true },
	[PAT_TWINKLE] = { "twinkle", render_twinkle, true },
	[PAT_RAINBOW_SPIN] = { "rainbow-spin", render_rainbow_spin, true },
	[PAT_GRADIENT] = { "gradient", render_gradient, true },
	[PAT_ALTERNATE] = { "alternate", render_alternate, true },
	[PAT_LEVEL] = { "level", render_level, false },
	[PAT_PROGRESS] = { "progress", render_progress, true },
};
static_assert(ARRAY_SIZE(patterns) == PAT_COUNT);

/*
 * Send the difference between the rendered ring and the eyes. Stops when the
 * link is booked for one frame time; the next frame sends what is left.
 * Called with fp->lock held.
 */
static int mk1_flush_frame(struct mk1 *fp)
{
	ktime_t deadline = ktime_add_ms(ktime_get(), PATTERN_FRAME_MS);
	bool uniform = true, sent = false;
	int n, ret;

	for (int i = 1; i < RING; i++)
		uniform &= fp->ring[i] == fp->ring[0];

	if (uniform) {
		bool same = fp->sent_valid;

		for (int i = 0; i < NUM_PIXELS && same; i++)
			same = fp->sent[i] == fp->ring[0];
		if (same)
			return 0;
		/* eyes.color also sets the colour the firmware animations use. */
		ret = mk1_sendf(fp, fp->fw->set_all_ms, "eyes.color=%u", fp->ring[0]);
		if (ret)
			return ret;
		fp->stats.eye_frames++;
		for (int i = 0; i < NUM_PIXELS; i++)
			fp->sent[i] = fp->ring[0];
		fp->sent_valid = true;
		fp->fw_eyes[0] = 0;
		return 0;
	}

	for (n = 0; n < NUM_PIXELS; n++) {
		unsigned int i = (fp->next_pixel + n) % NUM_PIXELS;
		u32 rgb = fp->ring[i % RING];

		if (fp->sent_valid && fp->sent[i] == rgb)
			continue;
		if (ktime_after(fp->tx_free_at, deadline)) {
			fp->next_pixel = i;
			break;
		}
		ret = mk1_sendf(fp, SET_ONE_MS, "eyes.set=%u,%u", i, rgb);
		if (ret)
			return ret;
		fp->sent[i] = rgb;
		sent = true;
	}
	if (n == NUM_PIXELS) {
		fp->sent_valid = true;
		fp->fw_eyes[0] = 0;
	}
	if (sent)
		fp->stats.eye_frames++;
	return 0;
}

/* Called with fp->lock held. */
static int mk1_render(struct mk1 *fp)
{
	u32 period = fp->period_ms;
	u32 t = ktime_ms_delta(ktime_get(), fp->pattern_start) % period;

	memset(fp->ring, 0, sizeof(fp->ring));
	patterns[fp->pattern].render(fp, t, period);
	return mk1_flush_frame(fp);
}

/*
 * Patterns that the firmware draws itself. Returns 1 when the firmware draws
 * fp->pattern, 0 when the driver renders it. Called with fp->lock held.
 */
static int mk1_native(struct mk1 *fp)
{
	u32 caps = fp->fw->caps;
	u32 rgb = mk1_scale(fp->color, 255, fp->brightness);
	char anim[sizeof(((struct mk1 *)0)->fw_eyes)];
	u32 fade;
	int ret;

	switch (fp->pattern) {
	case PAT_PULSE:
	case PAT_BREATHE:
		if (!(caps & CAP_PULSE))
			return 0;
		ret = mk1_sendf(fp, 0, "eyes.pulse=%u,%u", rgb, fp->period_ms);
		snprintf(anim, sizeof(anim), "pulse 0x%06X %u", rgb, fp->period_ms);
		break;
	case PAT_STROBE:
		if (!(caps & CAP_FLASH))
			return 0;
		ret = mk1_sendf(fp, 0, "eyes.flash=%u,%u", rgb, fp->period_ms / 2);
		snprintf(anim, sizeof(anim), "flash 0x%06X %u", rgb, fp->period_ms / 2);
		break;
	case PAT_SOLID:
		if (!(caps & CAP_FADE))
			return 0;
		/* eyes.fade works on the open eyes only, which eyes.reset gives */
		ret = fp->eyes_open ? 0 : mk1_send(fp, "eyes.reset", fp->fw->set_all_ms);
		fp->eyes_open = true;
		fade = min(fp->period_ms / 10, FADE_MAX_MS);
		if (!ret && fade != fp->fade_ms) {
			ret = mk1_sendf(fp, 0, "eyes.fade=%u", fade);
			fp->fade_ms = fade;
		}
		if (!ret)
			ret = mk1_sendf(fp, fp->fw->set_all_ms, "eyes.color=%u", rgb);
		snprintf(anim, sizeof(anim), "fade %u", fp->fade_ms);
		break;
	default:
		return 0;
	}
	/* the next rendered pattern starts with eyes.off */
	fp->sent_valid = false;
	if (ret)
		return ret;
	if (fp->pattern == PAT_SOLID)
		for (int i = 0; i < NUM_PIXELS; i++)
			fp->sent[i] = rgb;
	strscpy(fp->fw_eyes, anim);
	return 1;
}

/* Called with fp->lock held. A running work instance rechecks the pattern under the lock. */
static int mk1_apply(struct mk1 *fp)
{
	int ret = mk1_native(fp);

	if (ret) {
		cancel_delayed_work(&fp->pattern_work);
		return ret < 0 ? ret : 0;
	}
	if (patterns[fp->pattern].animated) {
		mod_delayed_work(system_wq, &fp->pattern_work, 0);
		return 0;
	}
	cancel_delayed_work(&fp->pattern_work);
	return mk1_render(fp);
}

/* Run the next frame period_ms after the start of this one; the send time counts as part of it. */
static void mk1_schedule_frame(struct delayed_work *work, unsigned long start, unsigned int period_ms)
{
	unsigned long next = start + msecs_to_jiffies(period_ms);

	schedule_delayed_work(work, time_after(next, jiffies) ? next - jiffies : 0);
}

static void mk1_pattern_frame(struct work_struct *work)
{
	struct mk1 *fp = container_of(to_delayed_work(work), struct mk1, pattern_work);
	unsigned long start = jiffies;

	guard(mutex)(&fp->lock);
	if (!patterns[fp->pattern].animated)
		return;
	mk1_render(fp);
	mk1_schedule_frame(&fp->pattern_work, start, PATTERN_FRAME_MS);
}

/* Stop the firmware animations, so that they do not draw over the driver frames. */
static int mk1_take_eyes(struct mk1 *fp)
{
	if (fp->sent_valid)
		return 0;
	memset(fp->sent, 0, sizeof(fp->sent));
	fp->sent_valid = true;
	fp->fw_eyes[0] = 0;
	fp->eyes_open = false;
	return mk1_send(fp, "eyes.off", fp->fw->set_all_ms);
}

static int mk1_set_pattern(struct mk1 *fp, enum mk1_pattern pat)
{
	int ret;

	if (pat != fp->pattern) {
		fp->pattern = pat;
		fp->pattern_start = ktime_get();
		memset(fp->aux, 0, sizeof(fp->aux));
		fp->rising = 0;
	}
	ret = mk1_take_eyes(fp);
	return ret ?: mk1_apply(fp);
}

static u32 mk1_rand(struct mk1 *fp, u32 n)
{
	return prandom_u32_state(&fp->rnd) % n;
}

#include "mouth-anims.h"

/* Shortest time between two mouth frames that the link carries. */
static unsigned int mk1_mouth_frame_ms(const struct mk1 *fp)
{
	unsigned int bytes = MOUTH_ICON_CMD_LEN + 1;

	if (fp->quiet)
		return DIV_ROUND_UP(bytes * 10 * MSEC_PER_SEC, fp->baud) + MOUTH_RENDER_MS;
	/* two lines, each echoed with ECHO_EXTRA more bytes, and the "$" and "mouth.icon=$" of the split */
	if (MOUTH_ICON_CMD_LEN > fp->fw->max_line)
		bytes += 1 + 12 + 1;
	return DIV_ROUND_UP((bytes + 2 * ECHO_EXTRA) * 10 * MSEC_PER_SEC, fp->baud) + MOUTH_RENDER_MS;
}

/* Send mouth_fb when it differs from what the mouth shows. Called with fp->lock held. */
static int mk1_mouth_flush(struct mk1 *fp)
{
	char cmd[MOUTH_ICON_CMD_LEN + 1];
	char *p = cmd + sprintf(cmd, "mouth.icon=%c%c", 'A' + MOUTH_W, 'A' + MOUTH_H);
	int ret;

	if (fp->mouth_shown_valid && !memcmp(fp->mouth_shown, fp->mouth_fb, MOUTH_W))
		return 0;
	for (int x = 0; x < MOUTH_W; x++) {
		*p++ = 'A' + (fp->mouth_fb[x] & 0xf);
		*p++ = 'A' + (fp->mouth_fb[x] >> 4);
	}
	*p = 0;
	if (MOUTH_ICON_CMD_LEN <= fp->fw->max_line) {
		ret = mk1_send(fp, cmd, MOUTH_RENDER_MS);
	} else {
		ret = mk1_sendf(fp, 0, "%.*s$", ICON_SPLIT, cmd);
		if (!ret)
			ret = mk1_sendf(fp, MOUTH_RENDER_MS, "mouth.icon=$%s", cmd + ICON_SPLIT);
	}
	if (ret)
		return ret;
	memcpy(fp->mouth_shown, fp->mouth_fb, MOUTH_W);
	fp->mouth_shown_valid = true;
	fp->mouth_static = true;
	fp->stats.mouth_frames++;
	return 0;
}

static void mk1_mouth_frame(struct work_struct *work)
{
	struct mk1 *fp = container_of(to_delayed_work(work), struct mk1, mouth_work);
	unsigned long start = jiffies;
	unsigned int period;

	guard(mutex)(&fp->lock);
	if (fp->mouth_anim == ANIM_NONE)
		return;
	anim_step(fp);
	mk1_mouth_flush(fp);
	period = max(fp->mouth_period_ms ?: mouth_anim_default_ms[fp->mouth_anim],
		     mk1_mouth_frame_ms(fp));
	mk1_schedule_frame(&fp->mouth_work, start, period);
}

/* A firmware mouth command takes the mouth over: stop the animation. Called with fp->lock held. */
static void mk1_mouth_release(struct mk1 *fp)
{
	fp->mouth_anim = ANIM_NONE;
	cancel_delayed_work(&fp->mouth_work);
	fp->mouth_shown_valid = false;
}

/* Read "<key>=<number>," at *s. */
static bool icon_field(const char **s, const char *end, const char *key, u32 *val)
{
	size_t k = strlen(key);
	const char *p = *s + k;

	if (end - *s <= k || memcmp(*s, key, k) || !isdigit(*p))
		return false;
	for (*val = 0; p < end && isdigit(*p) && *val < 1000; p++)
		*val = *val * 10 + *p - '0';
	if (p == end || *p != ',')
		return false;
	*s = p + 1;
	return true;
}

/*
 * Draw a firmware icon string, "[x=N,][y=N,][cP=0|1,][cT=N,]WHdata", into fb
 * as the firmware draws it (MycroftMouth::showIcon): W columns of H rows from
 * column x and row y; cP=1 (the default) clears the mouth first. Each column
 * is two characters 'A' + 4 bits, rows 0-3 then rows 4-7.
 */
static int mk1_draw_icon(u8 *fb, const char *s, size_t len)
{
	const char *end = s + len;
	u32 x = 0, y = 0, clear = 1, unused, w, h, mask;

	icon_field(&s, end, "x=", &x);
	icon_field(&s, end, "y=", &y);
	if (icon_field(&s, end, "cP=", &clear) && clear > 1)
		return -EINVAL;
	icon_field(&s, end, "cT=", &unused);
	if (end - s < 2)
		return -EINVAL;
	w = s[0] - 'A';
	h = s[1] - 'A';
	s += 2;
	if (s[-2] < 'A' || s[-1] < 'A' || !w || !h || h > MOUTH_H || end - s != 2 * w)
		return -EINVAL;
	for (const char *p = s; p < end; p++)
		if (*p < 'A' || *p > 'P')
			return -EINVAL;
	if (clear)
		memset(fb, 0, MOUTH_W);
	mask = GENMASK(h - 1, 0);
	for (u32 c = 0; c < w && x + c < MOUTH_W && y < MOUTH_H; c++) {
		u32 col = (s[2 * c] - 'A') | (s[2 * c + 1] - 'A') << 4;

		fb[x + c] = (fb[x + c] & ~(mask << y)) | (col & mask) << y;
	}
	return 0;
}

static int mk1_send_mouth(struct mk1 *fp, int mode)
{
	mk1_mouth_release(fp);
	fp->mouth = mode;
	fp->mouth_text[0] = 0;
	if (!strcmp(mouth_modes[mode], "smile")) {
		mk1_draw_icon(fp->mouth_fb, SMILE_ICON, strlen(SMILE_ICON));
		return mk1_mouth_flush(fp);
	}
	fp->mouth_static = false;
	/* the next animation starts from an empty mouth */
	memset(fp->mouth_fb, 0, MOUTH_W);
	return mk1_sendf(fp, 0, "mouth.%s", mouth_modes[mode]);
}

static struct mk1 *mk1_from_dev(struct device *dev)
{
	return serdev_device_get_drvdata(to_serdev_device(dev));
}

static ssize_t pattern_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%s\n", patterns[fp->pattern].name);
}

static ssize_t pattern_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	int pat;
	int ret;

	for (pat = 0; pat < PAT_COUNT; pat++)
		if (sysfs_streq(buf, patterns[pat].name))
			break;
	if (pat == PAT_COUNT)
		return -EINVAL;
	guard(mutex)(&fp->lock);
	ret = mk1_set_pattern(fp, pat);
	return ret ?: count;
}

static ssize_t patterns_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	int len = 0;

	for (int i = 0; i < PAT_COUNT; i++)
		len += sysfs_emit_at(buf, len, "%s%s", i ? " " : "", patterns[i].name);
	return len + sysfs_emit_at(buf, len, "\n");
}

static int mk1_parse_rgb(const char *buf, size_t count, u32 *rgb)
{
	char tmp[16];
	char *s;

	if (count >= sizeof(tmp))
		return -EINVAL;
	memcpy(tmp, buf, count);
	tmp[count] = 0;
	s = strim(tmp);
	if (s[0] == '#')
		s++;
	else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
		s += 2;
	if (strlen(s) != 6)
		return -EINVAL;
	for (int i = 0; i < 6; i++)
		if (!isxdigit(s[i]))
			return -EINVAL;
	return kstrtou32(s, 16, rgb);
}

/* Redraw at once after a setting changed, keeping the phase. */
static ssize_t mk1_refresh(struct mk1 *fp, size_t count)
{
	int ret = fp->pattern == PAT_OFF ? 0 : mk1_apply(fp);

	return ret ?: count;
}

static ssize_t mk1_color_store(struct device *dev, const char *buf, size_t count, bool second)
{
	struct mk1 *fp = mk1_from_dev(dev);
	u32 color;
	int ret;

	ret = mk1_parse_rgb(buf, count, &color);
	if (ret)
		return ret;
	guard(mutex)(&fp->lock);
	*(second ? &fp->color2 : &fp->color) = color;
	return mk1_refresh(fp, count);
}

static ssize_t pattern_color_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%06x\n", fp->color);
}

static ssize_t pattern_color_store(struct device *dev, struct device_attribute *attr,
				   const char *buf, size_t count)
{
	return mk1_color_store(dev, buf, count, false);
}

static ssize_t pattern_color2_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%06x\n", fp->color2);
}

static ssize_t pattern_color2_store(struct device *dev, struct device_attribute *attr,
				    const char *buf, size_t count)
{
	return mk1_color_store(dev, buf, count, true);
}

static ssize_t mk1_u32_store(struct device *dev, const char *buf, size_t count, u32 *field, u32 max)
{
	struct mk1 *fp = mk1_from_dev(dev);
	u32 v;
	int ret;

	ret = kstrtou32(buf, 10, &v);
	if (ret)
		return ret;
	if (v > max)
		return -EINVAL;
	guard(mutex)(&fp->lock);
	*field = v;
	return mk1_refresh(fp, count);
}

static ssize_t pattern_brightness_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%u\n", fp->brightness);
}

static ssize_t pattern_brightness_store(struct device *dev, struct device_attribute *attr,
					const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	ssize_t ret = mk1_u32_store(dev, buf, count, &fp->brightness, 255);

	if (ret < 0 || !(fp->fw->caps & CAP_MOUTH_LEVEL))
		return ret;
	guard(mutex)(&fp->lock);
	return mk1_sendf(fp, 0, "mouth.level=%u", 1 + fp->brightness * 15 / 255) ?: ret;
}

static ssize_t pattern_value_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%u\n", fp->value);
}

static ssize_t pattern_value_store(struct device *dev, struct device_attribute *attr,
				   const char *buf, size_t count)
{
	return mk1_u32_store(dev, buf, count, &mk1_from_dev(dev)->value, 100);
}

static ssize_t pattern_period_ms_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%u\n", fp->period_ms);
}

static ssize_t pattern_period_ms_store(struct device *dev, struct device_attribute *attr,
				       const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	u32 period;
	int ret;

	ret = kstrtou32(buf, 10, &period);
	if (ret)
		return ret;
	guard(mutex)(&fp->lock);
	fp->period_ms = clamp(period, PERIOD_MIN_MS, PERIOD_MAX_MS);
	fp->pattern_start = ktime_get();
	/* a pattern that the firmware draws needs the new period */
	if (fp->fw->caps & (CAP_PULSE | CAP_FLASH | CAP_FADE))
		return mk1_refresh(fp, count);
	return count;
}

/*
 * Firmware eye commands, all in pattern_color:
 *   "blink|narrow|widen [l|r|b]", "look|unlook [l|r|u|d|c]": an animation
 *   that ends with the eyes open, so the pattern becomes "solid".
 *   "fill N": pixels 0..N lit, the others dark (N 0..23; 23 opens the eyes).
 *   "volume N": pixels 0..N of each eye lit for 3 s (N 0..11).
 *   "spin [MS]": a firmware spin, forever or for MS ms and then dark.
 * fill, volume and spin set the pattern to "off".
 */
static ssize_t eyes_store(struct device *dev, struct device_attribute *attr,
			  const char *buf, size_t count)
{
	static const char * const anims[] = { "blink", "narrow", "widen", "look", "unlook" };
	struct mk1 *fp = mk1_from_dev(dev);
	char tmp[24], in[24], cmd[32];
	char *s, *name;
	bool open_end;
	u32 n = 0;
	int ret;

	if (count >= sizeof(tmp))
		return -EINVAL;
	memcpy(tmp, buf, count);
	tmp[count] = 0;
	s = strim(tmp);
	strscpy(in, s);
	name = strsep(&s, " ");
	open_end = match_string(anims, ARRAY_SIZE(anims), name) >= 0;
	if (open_end) {
		bool look = !strcmp(name, "look") || !strcmp(name, "unlook");
		char side = 'b';

		if (s && *s) {
			if (s[1] || !strchr(look ? "lrudc" : "lrb", s[0]))
				return -EINVAL;
			side = s[0];
		}
		snprintf(cmd, sizeof(cmd), "eyes.%s=%c", name, side);
	} else if (!strcmp(name, "spin")) {
		if (s && *s && (kstrtou32(s, 10, &n) || !n || n > 600000))
			return -EINVAL;
		if (n)
			snprintf(cmd, sizeof(cmd), "eyes.spin=%u", n);
		else
			strscpy(cmd, "eyes.spin");
	} else if (!strcmp(name, "fill") || !strcmp(name, "volume")) {
		if (!s || kstrtou32(s, 10, &n) || n >= (name[0] == 'f' ? NUM_PIXELS : RING))
			return -EINVAL;
		snprintf(cmd, sizeof(cmd), "eyes.%s=%u", name, n);
	} else {
		return -EINVAL;
	}

	guard(mutex)(&fp->lock);
	fp->pattern = open_end ? PAT_SOLID : PAT_OFF;
	cancel_delayed_work(&fp->pattern_work);
	ret = mk1_sendf(fp, fp->fw->set_all_ms, "eyes.color=%u", mk1_scale(fp->color, 255, fp->brightness));
	if (!ret)
		ret = mk1_send(fp, cmd, fp->fw->set_all_ms);
	/* The firmware redraws the eyes on its own. */
	if (!ret)
		strscpy(fp->eyes_last, in);
	fp->sent_valid = false;
	if (ret)
		return ret;
	strscpy(fp->fw_eyes, fp->eyes_last);
	fp->eyes_open = open_end;
	return count;
}

/* "<index> <RRGGBB>": one pixel, 0..23. The pattern becomes "off" and the other pixels keep their colour. */
static ssize_t pixel_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	char tmp[16];
	char *s, *idx;
	unsigned int i;
	u32 rgb;
	int ret;

	if (count >= sizeof(tmp))
		return -EINVAL;
	memcpy(tmp, buf, count);
	tmp[count] = 0;
	s = strim(tmp);
	idx = strsep(&s, " ");
	if (!s || kstrtouint(idx, 10, &i) || i >= NUM_PIXELS)
		return -EINVAL;
	ret = mk1_parse_rgb(s, strlen(s), &rgb);
	if (ret)
		return ret;

	guard(mutex)(&fp->lock);
	fp->pattern = PAT_OFF;
	cancel_delayed_work(&fp->pattern_work);
	ret = mk1_take_eyes(fp);
	if (!ret)
		ret = mk1_sendf(fp, SET_ONE_MS, "eyes.set=%u,%u", i, rgb);
	if (!ret)
		fp->sent[i] = rgb;
	return ret ?: count;
}

static ssize_t mouth_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%s\n", fp->mouth_text[0] ? "text" : mouth_modes[fp->mouth]);
}

static ssize_t mouth_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	int mode = __sysfs_match_string(mouth_modes, ARRAY_SIZE(mouth_modes), buf);
	int ret;

	if (mode < 0)
		return mode;
	guard(mutex)(&fp->lock);
	ret = mk1_send_mouth(fp, mode);
	return ret ?: count;
}

static ssize_t mouth_text_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%s\n", fp->mouth_text);
}

static ssize_t mouth_text_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	size_t len = count;
	int ret;

	if (len && buf[len - 1] == '\n')
		len--;
	if (!len || len > fp->fw->max_line - TEXT_PREFIX)
		return -EINVAL;
	for (size_t i = 0; i < len; i++)
		if (buf[i] < 0x20 || buf[i] > 0x7e)
			return -EINVAL;

	guard(mutex)(&fp->lock);
	mk1_mouth_release(fp);
	memcpy(fp->mouth_text, buf, len);
	fp->mouth_text[len] = 0;
	fp->mouth_static = true;
	ret = mk1_sendf(fp, 0, "mouth.text=%s", fp->mouth_text);
	return ret ?: count;
}

/*
 * An icon name from the table, or a firmware icon string of at most CMD_MAX - 1 characters. The
 * driver draws the icon into mouth_fb and sends the whole mouth.
 */
static ssize_t mouth_icon_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	const struct mk1_icon *icon;
	size_t len = count;
	u8 fb[MOUTH_W];
	int ret;

	if (len && buf[len - 1] == '\n')
		len--;
	if (len >= sizeof(fp->mouth_icon_last))
		return -EINVAL;
	icon = mk1_find_icon(buf, len);
	guard(mutex)(&fp->lock);
	if (icon) {
		memcpy(fb, icon->cols, MOUTH_W);
	} else {
		memcpy(fb, fp->mouth_fb, MOUTH_W);
		ret = mk1_draw_icon(fb, buf, len);
		if (ret)
			return ret;
	}
	mk1_mouth_release(fp);
	fp->mouth_text[0] = 0;
	memcpy(fp->mouth_fb, fb, MOUTH_W);
	ret = mk1_mouth_flush(fp);
	if (!ret)
		strscpy(fp->mouth_icon_last, buf, len + 1);
	return ret ?: count;
}

static ssize_t event_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(spinlock_irqsave)(&fp->rx_lock);
	return sysfs_emit(buf, "%s\n", fp->event);
}

static ssize_t asleep_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(fp->asleep));
}

/* Called with fp->lock held. */
static int mk1_emit_pixels(struct mk1 *fp, char *buf)
{
	int len = 0;

	for (int i = 0; i < NUM_PIXELS; i++)
		len += sysfs_emit_at(buf, len, "%s%06X", i ? " " : "", fp->sent[i]);
	return len + sysfs_emit_at(buf, len, "\n");
}

/* One RRGGBB per pixel. A second line names the firmware animation when the colours are not known. */
static ssize_t frame_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);
	int len;

	guard(mutex)(&fp->lock);
	len = mk1_emit_pixels(fp, buf);
	if (READ_ONCE(fp->eyes_asleep))
		len += sysfs_emit_at(buf, len, "firmware asleep\n");
	else if (fp->fw_eyes[0])
		len += sysfs_emit_at(buf, len, "firmware %s\n", fp->fw_eyes);
	return len;
}

static ssize_t mouth_frame_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%*phN\n", MOUTH_W, fp->mouth_fb);
}

/* 64 hex digits: 32 columns from the left, one byte each, bit 0 = top row. */
static ssize_t mouth_frame_store(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	u8 fb[MOUTH_W];
	size_t len = count;

	if (len && buf[len - 1] == '\n')
		len--;
	if (len != 2 * MOUTH_W || hex2bin(fb, buf, MOUTH_W))
		return -EINVAL;
	guard(mutex)(&fp->lock);
	/* an animation keeps running from the new picture */
	fp->mouth_text[0] = 0;
	memcpy(fp->mouth_fb, fb, MOUTH_W);
	return mk1_mouth_flush(fp) ?: count;
}

static int mk1_start_mouth_anim(struct mk1 *fp, int anim)
{
	if (anim == ANIM_NONE) {
		mk1_mouth_release(fp);
		return 0;
	}
	fp->mouth_text[0] = 0;
	fp->mouth_anim = anim;
	anim_start(fp);
	mod_delayed_work(system_wq, &fp->mouth_work, 0);
	return 0;
}

static ssize_t mouth_anim_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%s\n", mouth_anim_names[fp->mouth_anim]);
}

static ssize_t mouth_anim_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	int anim = __sysfs_match_string(mouth_anim_names, ARRAY_SIZE(mouth_anim_names), buf);

	if (anim < 0)
		return anim;
	guard(mutex)(&fp->lock);
	return mk1_start_mouth_anim(fp, anim) ?: count;
}

static ssize_t mouth_anims_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	int len = 0;

	for (int i = 0; i < ANIM_COUNT; i++)
		len += sysfs_emit_at(buf, len, "%s%s", i ? " " : "", mouth_anim_names[i]);
	return len + sysfs_emit_at(buf, len, "\n");
}

static ssize_t mouth_anim_period_ms_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%u\n", fp->mouth_period_ms);
}

/*
 * 0 selects the default of each animation. The driver uses the longer of this
 * and the time the link needs for one frame.
 */
static ssize_t mouth_anim_period_ms_store(struct device *dev, struct device_attribute *attr,
					  const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	u32 ms;
	int ret;

	ret = kstrtou32(buf, 10, &ms);
	if (ret)
		return ret;
	guard(mutex)(&fp->lock);
	fp->mouth_period_ms = ms ? clamp(ms, MOUTH_PERIOD_MIN_MS, MOUTH_PERIOD_MAX_MS) : 0;
	return count;
}

static ssize_t mouth_anim_rule_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%u\n", fp->mouth_rule);
}

static ssize_t mouth_anim_rule_store(struct device *dev, struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	u8 rule;
	int ret;

	ret = kstrtou8(buf, 10, &rule);
	if (ret)
		return ret;
	guard(mutex)(&fp->lock);
	fp->mouth_rule = rule;
	return count;
}

/* 0..6: the firmware mouth shape for a speech sound, for lip sync */
static ssize_t mouth_viseme_store(struct device *dev, struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	u32 v;
	int ret;

	ret = kstrtou32(buf, 10, &v);
	if (ret)
		return ret;
	if (v > VISEME_MAX)
		return -EINVAL;
	guard(mutex)(&fp->lock);
	mk1_mouth_release(fp);
	fp->mouth_text[0] = 0;
	/* the firmware draws no viseme over text or an icon */
	if (fp->mouth_static) {
		ret = mk1_send(fp, "mouth.reset", 0);
		if (ret)
			return ret;
		fp->mouth_static = false;
	}
	ret = mk1_sendf(fp, 0, "mouth.viseme=%u", v);
	if (!ret)
		fp->viseme_last = v;
	return ret ?: count;
}

static ssize_t stats_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);
	struct mk1_stats st;

	scoped_guard(spinlock_irqsave, &fp->rx_lock)
		st = fp->stats;
	return sysfs_emit(buf,
			  "commands %u\nechoes %u\nbad_echoes %u\necho_lag_avg_ms %u\necho_lag_max_ms %u\neye_frames %u\nmouth_frames %u\n",
			  st.commands, st.echoes, st.bad_echoes,
			  st.matched ? (u32)div_u64(st.lag_sum_ms, st.matched) : 0,
			  st.lag_max_ms, st.eye_frames, st.mouth_frames);
}

/* Any write sets the counters to zero. */
static ssize_t stats_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(spinlock_irqsave)(&fp->rx_lock);
	memset(&fp->stats, 0, sizeof(fp->stats));
	return count;
}

/*
 * One protocol line for tools that spoke to /dev/ttyAMA0. An "eyes." line
 * stops the eye pattern and a "mouth." line stops the mouth animation, so
 * that the driver does not draw over it.
 */
static ssize_t raw_store(struct device *dev, struct device_attribute *attr,
			 const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	char cmd[CMD_MAX];
	size_t len = count;
	int ret;

	if (len && buf[len - 1] == '\n')
		len--;
	if (!len || len >= sizeof(cmd))
		return -EINVAL;
	for (size_t i = 0; i < len; i++)
		if (buf[i] < 0x20 || buf[i] > 0x7e)
			return -EINVAL;
	memcpy(cmd, buf, len);
	cmd[len] = 0;

	guard(mutex)(&fp->lock);
	if (len > fp->fw->max_line)
		return -EINVAL;
	if (str_has_prefix(cmd, "eyes.")) {
		fp->pattern = PAT_OFF;
		cancel_delayed_work(&fp->pattern_work);
		fp->sent_valid = false;
	} else if (str_has_prefix(cmd, "mouth.")) {
		mk1_mouth_release(fp);
		fp->mouth_text[0] = 0;
		fp->mouth_static = true;
	}
	ret = mk1_send(fp, cmd, fp->fw->set_all_ms);
	if (!ret) {
		strscpy(fp->raw_last, cmd);
		if (str_has_prefix(cmd, "eyes.")) {
			strscpy(fp->fw_eyes, cmd + strlen("eyes."));
			fp->eyes_open = false;
		}
	}
	return ret ?: count;
}

static int mk1_detect(struct mk1 *fp, unsigned int stock_baud);
static int mk1_reset(struct mk1 *fp);
static unsigned int mk1_stock_baud(struct mk1 *fp);

static ssize_t reset_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	int ret;

	guard(mutex)(&fp->lock);
	ret = mk1_reset(fp);
	if (!ret)
		ret = mk1_detect(fp, mk1_stock_baud(fp));
	if (!ret && fp->pattern != PAT_OFF)
		ret = mk1_apply(fp);
	return ret ?: count;
}

static ssize_t firmware_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	guard(spinlock_irqsave)(&fp->rx_lock);
	return sysfs_emit(buf, "%s %s\n", fp->fw->name, fp->version[0] ? fp->version : "unknown");
}

static ssize_t capabilities_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);
	int len = 0;

	guard(mutex)(&fp->lock);
	for (int i = 0; i < ARRAY_SIZE(cap_names); i++)
		if (fp->fw->caps & BIT(i))
			len += sysfs_emit_at(buf, len, "%s ", cap_names[i]);
	len += sysfs_emit_at(buf, len, "max_line=%u baud=%u\n", fp->fw->max_line, fp->baud);
	return len;
}

static ssize_t mouth_lips_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%u,%u\n", fp->lips >> 8, fp->lips & 0xff);
}

/* "<width>,<height>": 2 to 32 LEDs wide, 0 (closed) to 6 rows open */
static ssize_t mouth_lips_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	unsigned int w, h;

	if (sscanf(buf, "%u,%u", &w, &h) != 2)
		return -EINVAL;
	if (w < 2 || w > 32 || h > 6)
		return -EINVAL;
	guard(mutex)(&fp->lock);
	if (!(fp->fw->caps & CAP_LIPS))
		return -EOPNOTSUPP;
	fp->lips = w << 8 | h;
	mk1_mouth_release(fp);
	fp->mouth_text[0] = 0;
	return mk1_sendf(fp, 0, "mouth.lips=%u,%u", w, h) ?: count;
}

static ssize_t mouth_speed_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%u\n", fp->speed_ms);
}

/* milliseconds for scrolling text to move one LED, 40 to 400 */
static ssize_t mouth_speed_store(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	u32 ms;
	int ret;

	ret = kstrtou32(buf, 10, &ms);
	if (ret)
		return ret;
	if (ms < 40 || ms > 400)
		return -EINVAL;
	guard(mutex)(&fp->lock);
	if (!(fp->fw->caps & CAP_SPEED))
		return -EOPNOTSUPP;
	fp->speed_ms = ms;
	return mk1_sendf(fp, 0, "mouth.speed=%u", ms) ?: count;
}

/* Boot stages that systemd units write; "ready" ends the boot face. */
static const struct {
	const char *name;
	u32 color, value;
} mk1_stages[] = {
	{ "local-fs", 0x0040ff, 20 },
	{ "sysinit", 0x0040ff, 40 },
	{ "basic", 0x0040ff, 55 },
	{ "network-online", 0x00c0c0, 75 },
	{ "multi-user", 0x00c0c0, 90 },
	{ "ready", 0x706569, 0 },
};

#define STAGE_HOLD_MS		1500
#define STAGE_READY		(ARRAY_SIZE(mk1_stages) - 1)

/*
 * Show the next written stage after the one on screen. Each stage stays at
 * least STAGE_HOLD_MS, and the face only moves forward.
 */
static void mk1_stage_frame(struct work_struct *work)
{
	struct mk1 *fp = container_of(to_delayed_work(work), struct mk1, stage_work);
	size_t i;

	guard(mutex)(&fp->lock);
	if (!fp->stage_req)
		return;
	i = __ffs(fp->stage_req);
	fp->stage_req &= ~(BIT(i + 1) - 1);
	fp->stage_shown = i;
	fp->stage_at = jiffies;
	/* once userspace has set another face, a stage leaves it alone */
	if (fp->pattern != PAT_BREATHE && fp->pattern != PAT_PROGRESS)
		return;
	fp->color = mk1_stages[i].color;
	if (i == STAGE_READY) {
		/* mouth reset also stops the boot animation */
		mk1_mouth_release(fp);
		mk1_send_mouth(fp, 0);
		mk1_set_pattern(fp, PAT_SOLID);
		return;
	}
	fp->color2 = 0x000010;
	fp->value = mk1_stages[i].value;
	fp->period_ms = 1500;
	mk1_set_pattern(fp, PAT_PROGRESS);
	if (fp->stage_req)
		schedule_delayed_work(&fp->stage_work, msecs_to_jiffies(STAGE_HOLD_MS));
}

static ssize_t stage_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	size_t i;

	for (i = 0; i < ARRAY_SIZE(mk1_stages); i++)
		if (sysfs_streq(buf, mk1_stages[i].name))
			break;
	if (i == ARRAY_SIZE(mk1_stages))
		return -EINVAL;

	guard(mutex)(&fp->lock);
	if ((int)i <= fp->stage_shown)
		return count;
	if (!delayed_work_pending(&fp->stage_work)) {
		unsigned long next = fp->stage_at + msecs_to_jiffies(STAGE_HOLD_MS);

		mod_delayed_work(system_wq, &fp->stage_work,
				 fp->stage_shown >= 0 && time_after(next, jiffies) ? next - jiffies : 0);
	}
	fp->stage_req |= BIT(i);
	return count;
}

static ssize_t eyes_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%s\n", fp->eyes_last);
}

static ssize_t pixel_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return mk1_emit_pixels(fp, buf);
}

static ssize_t mouth_icon_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%s\n", fp->mouth_icon_last);
}

static ssize_t mouth_viseme_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%d\n", fp->viseme_last);
}

static ssize_t raw_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%s\n", fp->raw_last);
}

static ssize_t stage_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(mutex)(&fp->lock);
	return sysfs_emit(buf, "%s\n", fp->stage_shown < 0 ? "" : mk1_stages[fp->stage_shown].name);
}

static ssize_t mic_muted_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(fp->mic_muted));
}

static DEVICE_ATTR_RW(pattern);
static DEVICE_ATTR_RO(patterns);
static DEVICE_ATTR_RW(pattern_color);
static DEVICE_ATTR_RW(pattern_color2);
static DEVICE_ATTR_RW(pattern_brightness);
static DEVICE_ATTR_RW(pattern_value);
static DEVICE_ATTR_RW(pattern_period_ms);
static DEVICE_ATTR_RW(eyes);
static DEVICE_ATTR_RW(pixel);
static DEVICE_ATTR_RW(mouth);
static DEVICE_ATTR_RW(mouth_text);
static DEVICE_ATTR_RW(mouth_icon);
static DEVICE_ATTR_RO(event);
static DEVICE_ATTR_WO(reset);
static DEVICE_ATTR_RO(firmware);
static DEVICE_ATTR_RO(capabilities);
static DEVICE_ATTR_RO(asleep);
static DEVICE_ATTR_RO(mic_muted);
static DEVICE_ATTR_RO(frame);
static DEVICE_ATTR_RW(mouth_lips);
static DEVICE_ATTR_RW(mouth_speed);
static DEVICE_ATTR_RW(mouth_frame);
static DEVICE_ATTR_RW(mouth_anim);
static DEVICE_ATTR_RO(mouth_anims);
static DEVICE_ATTR_RW(mouth_anim_period_ms);
static DEVICE_ATTR_RW(mouth_anim_rule);
static DEVICE_ATTR_RW(mouth_viseme);
static DEVICE_ATTR_RW(stats);
static DEVICE_ATTR_RW(raw);
static DEVICE_ATTR_RW(stage);

static struct attribute *mk1_attrs[] = {
	&dev_attr_pattern.attr,
	&dev_attr_patterns.attr,
	&dev_attr_pattern_color.attr,
	&dev_attr_pattern_color2.attr,
	&dev_attr_pattern_brightness.attr,
	&dev_attr_pattern_value.attr,
	&dev_attr_pattern_period_ms.attr,
	&dev_attr_eyes.attr,
	&dev_attr_pixel.attr,
	&dev_attr_mouth.attr,
	&dev_attr_mouth_text.attr,
	&dev_attr_mouth_icon.attr,
	&dev_attr_event.attr,
	&dev_attr_reset.attr,
	&dev_attr_firmware.attr,
	&dev_attr_capabilities.attr,
	&dev_attr_asleep.attr,
	&dev_attr_mic_muted.attr,
	&dev_attr_frame.attr,
	&dev_attr_mouth_lips.attr,
	&dev_attr_mouth_speed.attr,
	&dev_attr_mouth_frame.attr,
	&dev_attr_mouth_anim.attr,
	&dev_attr_mouth_anims.attr,
	&dev_attr_mouth_anim_period_ms.attr,
	&dev_attr_mouth_anim_rule.attr,
	&dev_attr_mouth_viseme.attr,
	&dev_attr_stats.attr,
	&dev_attr_raw.attr,
	&dev_attr_stage.attr,
	NULL
};

/* The driver core adds the groups after probe, so fp->fw is known here. */
static umode_t mk1_attr_visible(struct kobject *kobj, struct attribute *attr, int n)
{
	struct mk1 *fp = mk1_from_dev(kobj_to_dev(kobj));

	if (attr == &dev_attr_mouth_lips.attr && !(fp->fw->caps & CAP_LIPS))
		return 0;
	if (attr == &dev_attr_mouth_speed.attr && !(fp->fw->caps & CAP_SPEED))
		return 0;
	return attr->mode;
}

static const struct attribute_group mk1_group = {
	.attrs = mk1_attrs,
	.is_visible = mk1_attr_visible,
};
__ATTRIBUTE_GROUPS(mk1);

static const struct {
	const char *line;
	unsigned int code;
} mk1_keys[] = {
	{ "mycroft.stop", KEY_VOICECOMMAND },
	{ "volume.up", KEY_VOLUMEUP },
	{ "volume.down", KEY_VOLUMEDOWN },
	{ "mic.mute.toggle", KEY_MICMUTE },
	{ "unit.shutdown", KEY_POWER },
	{ "unit.reboot", KEY_RESTART },
	{ "unit.setwifi", KEY_WPS_BUTTON },
};

/*
 * A uevent allocates memory, so the work sends it. A full queue drops the newest
 * line, and so does a line with bytes that are not printable ASCII: line noise at a baud change.
 */
static void mk1_queue_uevent(struct mk1 *fp, const char *line)
{
	if (fp->uev_len == UEVENT_QUEUE)
		return;
	for (const char *c = line; *c; c++)
		if (*c < 0x20 || *c > 0x7e)
			return;
	strscpy(fp->uev[(fp->uev_head + fp->uev_len++) % UEVENT_QUEUE], line, LINE_MAX);
	schedule_work(&fp->uevent_work);
}

/* Every firmware event line becomes a uevent with MARK1_EVENT=<line>, for udev rules. */
static void mk1_uevent_frame(struct work_struct *work)
{
	struct mk1 *fp = container_of(work, struct mk1, uevent_work);
	char env[LINE_MAX + 16];
	char *envp[] = { env, NULL };

	for (;;) {
		scoped_guard(spinlock_irqsave, &fp->rx_lock) {
			if (!fp->uev_len)
				return;
			snprintf(env, sizeof(env), "MARK1_EVENT=%s", fp->uev[fp->uev_head]);
			fp->uev_head = (fp->uev_head + 1) % UEVENT_QUEUE;
			fp->uev_len--;
		}
		kobject_uevent_env(&fp->serdev->dev.kobj, KOBJ_CHANGE, envp);
	}
}

/* One line from the firmware, without the line end. Called with fp->rx_lock held. */
static bool mk1_line(struct mk1 *fp, const char *line)
{
	if (str_has_prefix(line, "Command: ")) {
		mk1_check_echo(fp, line + strlen("Command: "));
		return false;
	}
	if (!line[0])
		return false;
	/* the quiet answer of a command */
	if (str_has_prefix(line, "ok ")) {
		complete(&fp->answer_done);
		return false;
	}
	if (!strcmp(line, "mic.mute.toggle"))
		WRITE_ONCE(fp->mic_muted, !fp->mic_muted);
	if (!strcmp(line, "face.asleep")) {
		WRITE_ONCE(fp->asleep, true);
		WRITE_ONCE(fp->eyes_asleep, true);
	} else if (str_has_prefix(line, VERSION_PREFIX)) {
		strscpy(fp->version, line + strlen(VERSION_PREFIX));
		/* the boot banner ends in " - Connected" */
		strreplace(fp->version, ' ', '\0');
		complete(&fp->version_done);
	}
	for (size_t i = 0; i < ARRAY_SIZE(mk1_keys); i++)
		if (!strcmp(line, mk1_keys[i].line)) {
			input_report_key(fp->input, mk1_keys[i].code, 1);
			input_sync(fp->input);
			input_report_key(fp->input, mk1_keys[i].code, 0);
			input_sync(fp->input);
		}
	strscpy(fp->event, line);
	mk1_queue_uevent(fp, line);
	return true;
}

static size_t mk1_receive_buf(struct serdev_device *serdev, const u8 *data, size_t count)
{
	struct mk1 *fp = serdev_device_get_drvdata(serdev);
	bool notify = false;

	WRITE_ONCE(fp->last_rx, jiffies);
	scoped_guard(spinlock_irqsave, &fp->rx_lock) {
		for (size_t i = 0; i < count; i++) {
			char c = data[i];

			if (c == '\n') {
				fp->line[fp->line_len] = 0;
				notify |= mk1_line(fp, fp->line);
				fp->line_len = 0;
			} else if (c != '\r' && fp->line_len < LINE_MAX - 1) {
				fp->line[fp->line_len++] = c;
			}
		}
	}
	if (notify)
		sysfs_notify(&serdev->dev.kobj, NULL, "event");
	return count;
}

static const struct serdev_device_ops mk1_serdev_ops = {
	.receive_buf = mk1_receive_buf,
	.write_wakeup = serdev_device_write_wakeup,
};

/* Leave the face dark: eyes off, mouth clear. */
static void mk1_blank(struct mk1 *fp)
{
	scoped_guard(mutex, &fp->lock) {
		fp->pattern = PAT_OFF;
		fp->mouth_anim = ANIM_NONE;
	}
	cancel_delayed_work_sync(&fp->stage_work);
	cancel_delayed_work_sync(&fp->pattern_work);
	cancel_delayed_work_sync(&fp->mouth_work);
	cancel_delayed_work_sync(&fp->keepalive_work);
	guard(mutex)(&fp->lock);
	mk1_send(fp, "eyes.off", fp->fw->set_all_ms);
	mk1_send(fp, "mouth.reset", 0);
	/* give the stock line back at once, not after the 15 s fallback */
	if (fp->quiet) {
		mk1_send(fp, "system.echo=1", 0);
		mk1_send(fp, "system.baud=9600", 0);
	}
	serdev_device_wait_until_sent(fp->serdev, msecs_to_jiffies(500));
}

static bool mk1_wait(struct completion *done, unsigned int ms)
{
	return wait_for_completion_timeout(done, msecs_to_jiffies(ms));
}

static int mk1_set_baud(struct mk1 *fp, unsigned int baud)
{
	serdev_device_wait_until_sent(fp->serdev, msecs_to_jiffies(500));
	fp->baud = serdev_device_set_baudrate(fp->serdev, baud);
	return fp->baud == baud ? 0 : -EINVAL;
}

/* system.echo=0, then system.baud=19200 and a ping at the new rate. Called with fp->lock held. */
static int mk1_go_quiet(struct mk1 *fp)
{
	int ret;

	reinit_completion(&fp->answer_done);
	ret = mk1_send(fp, "system.echo=0", 0);
	if (ret)
		return ret;
	if (!mk1_wait(&fp->answer_done, ANSWER_WAIT_MS))
		return -ETIMEDOUT;
	fp->quiet = true;
	scoped_guard(spinlock_irqsave, &fp->rx_lock)
		fp->pending_len = 0;
	if (!(fp->fw->caps & CAP_BAUD19200))
		return 0;
	reinit_completion(&fp->answer_done);
	ret = mk1_send(fp, "system.baud=" __stringify(QUIET_BAUD), 0);
	if (ret)
		return ret;
	/* the firmware answers at the old rate and changes rate after it */
	if (!mk1_wait(&fp->answer_done, ANSWER_WAIT_MS))
		return -ETIMEDOUT;
	ret = mk1_set_baud(fp, QUIET_BAUD);
	if (ret)
		return ret;
	reinit_completion(&fp->answer_done);
	ret = mk1_send(fp, "system.ping", 0);
	if (ret)
		return ret;
	return mk1_wait(&fp->answer_done, ANSWER_WAIT_MS) ? 0 : -ETIMEDOUT;
}

/*
 * Ask for the version at the stock line settings and pick the firmware table.
 * The bytes on the stock path are the same as with no detection. Called with fp->lock held.
 */
static int mk1_detect(struct mk1 *fp, unsigned int stock_baud)
{
	const struct mk1_fw *fw;
	int ret;

	fp->fw = &fw_stock;
	fp->quiet = false;
	fp->sent_valid = false;
	strscpy(fp->fw_eyes, "default");
	WRITE_ONCE(fp->eyes_asleep, false);
	fp->eyes_open = false;
	fp->fade_ms = 0;
	if (fp->baud != stock_baud) {
		ret = mk1_set_baud(fp, stock_baud);
		if (ret)
			return ret;
	}
	scoped_guard(spinlock_irqsave, &fp->rx_lock)
		fp->version[0] = 0;
	reinit_completion(&fp->version_done);
	/* a newline ends any partial line that the firmware holds */
	ret = mk1_send(fp, "", 0);
	if (!ret)
		ret = mk1_send(fp, "system.version", 0);
	if (ret)
		return ret;
	if (!mk1_wait(&fp->version_done, VERSION_WAIT_MS)) {
		dev_warn(&fp->serdev->dev, "no version answer; using the stock 1.4.2 table\n");
		return 0;
	}
	fw = mk1_pick_fw(fp->version);
	if (!fw) {
		dev_warn(&fp->serdev->dev, "unknown firmware \"%s\"; using the stock 1.4.2 table\n", fp->version);
		return 0;
	}
	fp->fw = fw;
	if (fw->caps & CAP_QUIET) {
		ret = mk1_go_quiet(fp);
		if (ret) {
			dev_warn(&fp->serdev->dev, "quiet answers failed (%d); stock line settings\n", ret);
			fp->quiet = false;
			return mk1_set_baud(fp, stock_baud);
		}
	}
	if ((fw->caps & CAP_WATCH) && watch_s)
		ret = mk1_sendf(fp, 0, "system.watch=%u", watch_s);
	return ret;
}

/*
 * Pulse the Arduino RESET low and wait for the boot banner. The line is an
 * input again after the pulse, so that avrdude can use it when the driver is
 * not bound. Called with fp->lock held.
 */
static int mk1_reset(struct mk1 *fp)
{
	bool banner;

	if (!fp->reset_gpio)
		return -ENODEV;
	reinit_completion(&fp->version_done);
	gpiod_direction_output(fp->reset_gpio, 1);
	msleep(RESET_PULSE_MS);
	gpiod_direction_input(fp->reset_gpio);
	banner = mk1_wait(&fp->version_done, BOOT_WAIT_MS);
	dev_info(&fp->serdev->dev, "reset the faceplate: %s\n", banner ? "banner seen" : "no banner");
	return 0;
}

static unsigned int mk1_stock_baud(struct mk1 *fp)
{
	u32 speed = DEFAULT_BAUD;

	of_property_read_u32(fp->serdev->dev.of_node, "current-speed", &speed);
	return speed;
}

/* Detect the firmware; when it does not answer, reset it once and detect again. Called with fp->lock held. */
static int mk1_detect_or_reset(struct mk1 *fp)
{
	int ret = mk1_detect(fp, mk1_stock_baud(fp));

	if (ret || fp->version[0] || !reset_on_hang || !fp->reset_gpio)
		return ret;
	mk1_reset(fp);
	ret = mk1_detect(fp, mk1_stock_baud(fp));
	dev_info(&fp->serdev->dev, "after reset: %s\n", fp->version[0] ? fp->version : "still no answer");
	return ret;
}

/*
 * Checks that the firmware answers: a ping every 10 s on the quiet line, which
 * also keeps the thalovant firmware from falling back, or a version query on
 * the stock line after 30 s without a line. After two misses the driver resets
 * the firmware (reset_on_hang) and detects it again.
 */
static void mk1_keepalive(struct work_struct *work)
{
	struct mk1 *fp = container_of(to_delayed_work(work), struct mk1, keepalive_work);
	bool ok;

	scoped_guard(mutex, &fp->lock) {
		if (!fp->quiet && time_before(jiffies, READ_ONCE(fp->last_rx) + msecs_to_jiffies(IDLE_CHECK_MS))) {
			ok = true;
		} else if (fp->quiet) {
			reinit_completion(&fp->answer_done);
			ok = !mk1_send(fp, "system.ping", 0) && mk1_wait(&fp->answer_done, ANSWER_WAIT_MS);
		} else {
			reinit_completion(&fp->version_done);
			ok = !mk1_send(fp, "system.version", 0) && mk1_wait(&fp->version_done, VERSION_WAIT_MS);
		}
		if (ok) {
			fp->missed_pings = 0;
		} else if (++fp->missed_pings >= 2) {
			dev_warn(&fp->serdev->dev, "no answers; detecting the firmware again\n");
			fp->missed_pings = 0;
			if (reset_on_hang)
				mk1_reset(fp);
			if (!mk1_detect(fp, mk1_stock_baud(fp)) && fp->pattern != PAT_OFF)
				mk1_apply(fp);
		}
	}
	schedule_delayed_work(&fp->keepalive_work, msecs_to_jiffies(fp->quiet ? KEEPALIVE_MS : IDLE_CHECK_MS));
}

/*
 * The mouth from probe until userspace takes over: "think", a named
 * animation, or a random cellular automaton. The log line holds the seed, so
 * boot_seed can show the same one again. Called with fp->lock held.
 */
static int mk1_boot_mouth(struct mk1 *fp)
{
	static const u8 rules[] = { 30, 45, 73, 90, 105, 110, 150, 182 };
	static const int randoms[] = { ANIM_GAME_OF_LIFE, ANIM_ELEMENTARY_AUTOMATON, ANIM_LANGTONS_ANT };
	u32 seed = boot_seed ?: get_random_u32() ?: 1;
	int anim;

	if (sysfs_streq(boot_mouth, "think"))
		return mk1_send_mouth(fp, 2);
	prandom_seed_state(&fp->rnd, seed);
	if (sysfs_streq(boot_mouth, "random")) {
		anim = randoms[mk1_rand(fp, ARRAY_SIZE(randoms))];
		fp->mouth_rule = rules[mk1_rand(fp, ARRAY_SIZE(rules))];
	} else {
		anim = match_string(mouth_anim_names, ARRAY_SIZE(mouth_anim_names), boot_mouth);
		if (anim < 0)
			anim = ANIM_GAME_OF_LIFE;
	}
	memset(fp->mouth_fb, 0, MOUTH_W);
	dev_info(&fp->serdev->dev, "boot mouth %s, rule %u, boot_seed=%u\n",
		 mouth_anim_names[anim], fp->mouth_rule, seed);
	return mk1_start_mouth_anim(fp, anim);
}

/* These works write to the UART, so they stop before it closes. */
static void mk1_cancel_tx_works(void *data)
{
	struct mk1 *fp = data;

	cancel_delayed_work_sync(&fp->stage_work);
	cancel_delayed_work_sync(&fp->pattern_work);
	cancel_delayed_work_sync(&fp->mouth_work);
	cancel_delayed_work_sync(&fp->keepalive_work);
}

/* Only the receive path queues this work, and it stops when the UART closes. */
static void mk1_cancel_uevent(void *data)
{
	struct mk1 *fp = data;

	cancel_work_sync(&fp->uevent_work);
}

static int mk1_probe(struct serdev_device *serdev)
{
	struct device *dev = &serdev->dev;
	struct mk1 *fp;
	u32 speed = DEFAULT_BAUD;
	int ret;

	fp = devm_kzalloc(dev, sizeof(*fp), GFP_KERNEL);
	if (!fp)
		return -ENOMEM;
	fp->serdev = serdev;
	mutex_init(&fp->lock);
	spin_lock_init(&fp->rx_lock);
	INIT_WORK(&fp->uevent_work, mk1_uevent_frame);
	INIT_DELAYED_WORK(&fp->pattern_work, mk1_pattern_frame);
	INIT_DELAYED_WORK(&fp->keepalive_work, mk1_keepalive);
	INIT_DELAYED_WORK(&fp->mouth_work, mk1_mouth_frame);
	INIT_DELAYED_WORK(&fp->stage_work, mk1_stage_frame);
	fp->stage_shown = -1;
	fp->mouth_rule = 90;
	init_completion(&fp->version_done);
	prandom_seed_state(&fp->rnd, get_random_u64());
	init_completion(&fp->answer_done);
	fp->fw = &fw_stock;
	fp->color = boot_color & 0xffffff;
	fp->brightness = 255;
	fp->period_ms = PERIOD_DEFAULT_MS;
	serdev_device_set_drvdata(serdev, fp);

	fp->input = devm_input_allocate_device(dev);
	if (!fp->input)
		return -ENOMEM;
	fp->input->name = "Mycroft Mark 1 faceplate";
	fp->input->phys = "mark1-faceplate/input0";
	fp->input->id.bustype = BUS_RS232;
	for (size_t i = 0; i < ARRAY_SIZE(mk1_keys); i++)
		input_set_capability(fp->input, EV_KEY, mk1_keys[i].code);
	ret = input_register_device(fp->input);
	if (ret)
		return ret;

	of_property_read_u32(dev->of_node, "current-speed", &speed);
	/* GPIOD_ASIS: the line stays an input until a reset pulse */
	fp->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_ASIS);
	if (IS_ERR(fp->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(fp->reset_gpio), "reset GPIO\n");
	serdev_device_set_client_ops(serdev, &mk1_serdev_ops);
	/*
	 * devm actions run in reverse order: this one runs after the UART
	 * closes, when no received line can queue the work, and before fp is freed.
	 */
	ret = devm_add_action_or_reset(dev, mk1_cancel_uevent, fp);
	if (ret)
		return ret;
	ret = devm_serdev_device_open(dev, serdev);
	if (ret)
		return dev_err_probe(dev, ret, "cannot open the UART\n");
	/* this one runs before the UART closes */
	ret = devm_add_action_or_reset(dev, mk1_cancel_tx_works, fp);
	if (ret)
		return ret;
	fp->baud = serdev_device_set_baudrate(serdev, speed);
	if (fp->baud != speed)
		return dev_err_probe(dev, -EINVAL, "UART runs at %u baud, need %u\n", fp->baud, speed);
	serdev_device_set_flow_control(serdev, false);
	ret = serdev_device_set_parity(serdev, SERDEV_PARITY_NONE);
	if (ret)
		return dev_err_probe(dev, ret, "cannot set parity\n");

	scoped_guard(mutex, &fp->lock) {
		ret = mk1_detect_or_reset(fp);
		if (!ret && boot_animation) {
			ret = mk1_boot_mouth(fp);
			if (!ret)
				ret = mk1_set_pattern(fp, PAT_BREATHE);
		}
	}
	if (ret)
		return dev_err_probe(dev, ret, "cannot write to the faceplate\n");
	schedule_delayed_work(&fp->keepalive_work, msecs_to_jiffies(fp->quiet ? KEEPALIVE_MS : IDLE_CHECK_MS));
	dev_info(dev, "Mark 1 faceplate, firmware %s %s, %u baud\n", fp->fw->name,
		 fp->version[0] ? fp->version : "unknown", fp->baud);
	return 0;
}

static void mk1_remove(struct serdev_device *serdev)
{
	mk1_blank(serdev_device_get_drvdata(serdev));
}

/*
 * At reboot and power-off the kernel calls no remove. Say goodbye: "bye" on
 * the mouth while the eyes fade out from amber in 2 s. The Arduino stays
 * powered, so blank the face at the end.
 */
static void mk1_shutdown(struct serdev_device *serdev)
{
	static const u8 fade[] = { 255, 230, 200, 170, 140, 110, 85, 60, 40, 20 };
	struct mk1 *fp = serdev_device_get_drvdata(serdev);

	scoped_guard(mutex, &fp->lock) {
		mk1_mouth_release(fp);
		strscpy(fp->mouth_text, "bye");
		fp->mouth_static = true;
		mk1_sendf(fp, 0, "mouth.text=%s", fp->mouth_text);
		fp->color = 0xffa000;
	}
	for (size_t i = 0; i < ARRAY_SIZE(fade); i++) {
		scoped_guard(mutex, &fp->lock) {
			fp->brightness = fade[i];
			mk1_set_pattern(fp, PAT_SOLID);
		}
		msleep(200);
	}
	mk1_blank(fp);
}

static const struct of_device_id mk1_of_match[] = {
	{ .compatible = "mycroft,mark1-faceplate" },
	{ }
};
MODULE_DEVICE_TABLE(of, mk1_of_match);

static struct serdev_device_driver mk1_driver = {
	.probe = mk1_probe,
	.remove = mk1_remove,
	.shutdown = mk1_shutdown,
	.driver = {
		.name = "mark1-faceplate",
		.of_match_table = mk1_of_match,
		.dev_groups = mk1_groups,
	},
};
module_serdev_device_driver(mk1_driver);

MODULE_DESCRIPTION("Mycroft Mark 1 faceplate (eyes, mouth, button) on the PL011 UART");
MODULE_LICENSE("Dual MIT/GPL");
