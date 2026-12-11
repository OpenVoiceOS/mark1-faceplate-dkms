// SPDX-License-Identifier: GPL-2.0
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
#include <linux/input.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/mod_devicetable.h>
#include <linux/mutex.h>
#include <linux/of.h>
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
#define FADE_MAX_MS	2000
#define ICON_SPLIT	31	/* the split point of mycroft-core mouth.py */
#define LINE_MAX	96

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

static bool boot_animation;
module_param(boot_animation, bool, 0444);
MODULE_PARM_DESC(boot_animation, "Breathe the eyes and animate the mouth from probe until userspace sets a pattern");
static uint boot_color = 0x0040ff;
module_param(boot_color, uint, 0444);
MODULE_PARM_DESC(boot_color, "Default pattern colour, 0xRRGGBB");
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
	unsigned int next_pixel;	/* round-robin start of the eyes.set scan */
	int mouth;
	char mouth_text[TEXT_MAX + 1];
	u32 lips, speed_ms;

	spinlock_t rx_lock;		/* the fields below */
	char line[LINE_MAX];
	size_t line_len;
	char event[LINE_MAX];
	char version[LINE_MAX];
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
	if (wait_us > 0)
		fsleep(wait_us);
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
	bool uniform = true;
	int ret;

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
		for (int i = 0; i < NUM_PIXELS; i++)
			fp->sent[i] = fp->ring[0];
		fp->sent_valid = true;
		return 0;
	}

	for (int n = 0; n < NUM_PIXELS; n++) {
		unsigned int i = (fp->next_pixel + n) % NUM_PIXELS;
		u32 rgb = fp->ring[i % RING];

		if (fp->sent_valid && fp->sent[i] == rgb)
			continue;
		if (ktime_after(fp->tx_free_at, deadline)) {
			fp->next_pixel = i;
			return 0;
		}
		ret = mk1_sendf(fp, SET_ONE_MS, "eyes.set=%u,%u", i, rgb);
		if (ret)
			return ret;
		fp->sent[i] = rgb;
	}
	fp->sent_valid = true;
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
	u32 fade;
	int ret;

	switch (fp->pattern) {
	case PAT_PULSE:
	case PAT_BREATHE:
		if (!(caps & CAP_PULSE))
			return 0;
		ret = mk1_sendf(fp, 0, "eyes.pulse=%u,%u", rgb, fp->period_ms);
		break;
	case PAT_STROBE:
		if (!(caps & CAP_FLASH))
			return 0;
		ret = mk1_sendf(fp, 0, "eyes.flash=%u,%u", rgb, fp->period_ms / 2);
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
		break;
	default:
		return 0;
	}
	/* the next rendered pattern starts with eyes.off */
	fp->sent_valid = false;
	return ret ?: 1;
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

static void mk1_pattern_frame(struct work_struct *work)
{
	struct mk1 *fp = container_of(to_delayed_work(work), struct mk1, pattern_work);

	guard(mutex)(&fp->lock);
	if (!patterns[fp->pattern].animated)
		return;
	mk1_render(fp);
	schedule_delayed_work(&fp->pattern_work, msecs_to_jiffies(PATTERN_FRAME_MS));
}

/* Stop the firmware animations, so that they do not draw over the driver frames. */
static int mk1_take_eyes(struct mk1 *fp)
{
	if (fp->sent_valid)
		return 0;
	memset(fp->sent, 0, sizeof(fp->sent));
	fp->sent_valid = true;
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

static int mk1_send_mouth(struct mk1 *fp, int mode)
{
	fp->mouth = mode;
	fp->mouth_text[0] = 0;
	if (!strcmp(mouth_modes[mode], "smile"))
		return mk1_send(fp, "mouth.icon=" SMILE_ICON, 0);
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
 * Firmware eye animations: "blink|narrow|widen [l|r|b]" and
 * "look|unlook [l|r|u|d|c]". They end with the eyes open in pattern_color,
 * so the pattern becomes "solid".
 */
static ssize_t eyes_store(struct device *dev, struct device_attribute *attr,
			  const char *buf, size_t count)
{
	static const char * const anims[] = { "blink", "narrow", "widen", "look", "unlook" };
	struct mk1 *fp = mk1_from_dev(dev);
	char tmp[16];
	char *s, *name;
	char side = 'b';
	int ret;

	if (count >= sizeof(tmp))
		return -EINVAL;
	memcpy(tmp, buf, count);
	tmp[count] = 0;
	s = strim(tmp);
	name = strsep(&s, " ");
	if (s && *s) {
		if (s[1] || !strchr(strcmp(name, "look") && strcmp(name, "unlook") ? "lrb" : "lrudc", s[0]))
			return -EINVAL;
		side = s[0];
	}
	if (match_string(anims, ARRAY_SIZE(anims), name) < 0)
		return -EINVAL;

	guard(mutex)(&fp->lock);
	fp->pattern = PAT_SOLID;
	cancel_delayed_work(&fp->pattern_work);
	ret = mk1_sendf(fp, fp->fw->set_all_ms, "eyes.color=%u", mk1_scale(fp->color, 255, fp->brightness));
	if (!ret)
		ret = mk1_sendf(fp, 0, "eyes.%s=%c", name, side);
	/* The animation redraws the eyes on its own and ends with them open. */
	fp->sent_valid = false;
	fp->eyes_open = true;
	return ret ?: count;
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
	memcpy(fp->mouth_text, buf, len);
	fp->mouth_text[len] = 0;
	ret = mk1_sendf(fp, 0, "mouth.text=%s", fp->mouth_text);
	return ret ?: count;
}

/*
 * The firmware icon string: "[x=N,][y=N,][cP=0|1,]WHdata". The firmware RX
 * buffer holds 64 bytes, so a long command goes out in two parts joined with
 * '$', as mycroft-core mouth.py does.
 */
static ssize_t mouth_icon_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct mk1 *fp = mk1_from_dev(dev);
	char cmd[96];
	size_t len = count;
	int n, ret;

	if (len && buf[len - 1] == '\n')
		len--;
	if (len < 2 || len > 58)	/* the firmware joins parts into 61 bytes */
		return -EINVAL;
	for (size_t i = 0; i < len; i++)
		if (!isalnum(buf[i]) && buf[i] != '=' && buf[i] != ',')
			return -EINVAL;

	n = snprintf(cmd, sizeof(cmd), "mouth.icon=%.*s", (int)len, buf);
	guard(mutex)(&fp->lock);
	fp->mouth_text[0] = 0;
	if (n <= 60)
		return mk1_send(fp, cmd, 0) ?: count;
	ret = mk1_sendf(fp, 0, "%.*s$", ICON_SPLIT, cmd);
	if (!ret)
		ret = mk1_sendf(fp, 0, "mouth.icon=$%s", cmd + ICON_SPLIT);
	return ret ?: count;
}

static ssize_t event_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mk1 *fp = mk1_from_dev(dev);

	guard(spinlock_irqsave)(&fp->rx_lock);
	return sysfs_emit(buf, "%s\n", fp->event);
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

static DEVICE_ATTR_RW(pattern);
static DEVICE_ATTR_RO(patterns);
static DEVICE_ATTR_RW(pattern_color);
static DEVICE_ATTR_RW(pattern_color2);
static DEVICE_ATTR_RW(pattern_brightness);
static DEVICE_ATTR_RW(pattern_value);
static DEVICE_ATTR_RW(pattern_period_ms);
static DEVICE_ATTR_WO(eyes);
static DEVICE_ATTR_WO(pixel);
static DEVICE_ATTR_RW(mouth);
static DEVICE_ATTR_RW(mouth_text);
static DEVICE_ATTR_WO(mouth_icon);
static DEVICE_ATTR_RO(event);
static DEVICE_ATTR_RO(firmware);
static DEVICE_ATTR_RO(capabilities);
static DEVICE_ATTR_RW(mouth_lips);
static DEVICE_ATTR_RW(mouth_speed);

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
	&dev_attr_firmware.attr,
	&dev_attr_capabilities.attr,
	&dev_attr_mouth_lips.attr,
	&dev_attr_mouth_speed.attr,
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

/* One line from the firmware, without the line end. Called with fp->rx_lock held. */
static bool mk1_line(struct mk1 *fp, const char *line)
{
	/* the echo of a command */
	if (str_has_prefix(line, "Command: ") || !line[0])
		return false;
	/* the quiet answer of a command */
	if (str_has_prefix(line, "ok ")) {
		complete(&fp->answer_done);
		return false;
	}
	if (!strcmp(line, "mycroft.stop")) {
		input_report_key(fp->input, BTN_0, 1);
		input_sync(fp->input);
		input_report_key(fp->input, BTN_0, 0);
		input_sync(fp->input);
	} else if (!strcmp(line, "volume.up")) {
		input_report_rel(fp->input, REL_DIAL, 1);
		input_sync(fp->input);
	} else if (!strcmp(line, "volume.down")) {
		input_report_rel(fp->input, REL_DIAL, -1);
		input_sync(fp->input);
	} else if (!strcmp(line, "mic.mute.toggle")) {
		input_report_key(fp->input, KEY_MICMUTE, 1);
		input_sync(fp->input);
		input_report_key(fp->input, KEY_MICMUTE, 0);
		input_sync(fp->input);
	} else if (str_has_prefix(line, VERSION_PREFIX)) {
		strscpy(fp->version, line + strlen(VERSION_PREFIX));
		/* the boot banner ends in " - Connected" */
		strreplace(fp->version, ' ', '\0');
		complete(&fp->version_done);
	}
	strscpy(fp->event, line);
	return true;
}

static size_t mk1_receive_buf(struct serdev_device *serdev, const u8 *data, size_t count)
{
	struct mk1 *fp = serdev_device_get_drvdata(serdev);
	bool notify = false;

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
	scoped_guard(mutex, &fp->lock)
		fp->pattern = PAT_OFF;
	cancel_delayed_work_sync(&fp->pattern_work);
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

/* Keeps the thalovant firmware on the quiet line, and detects it again when the answers stop. */
static void mk1_keepalive(struct work_struct *work)
{
	struct mk1 *fp = container_of(to_delayed_work(work), struct mk1, keepalive_work);
	unsigned int stock_baud = DEFAULT_BAUD;

	guard(mutex)(&fp->lock);
	if (!fp->quiet)
		return;
	reinit_completion(&fp->answer_done);
	if (!mk1_send(fp, "system.ping", 0) && mk1_wait(&fp->answer_done, ANSWER_WAIT_MS))
		fp->missed_pings = 0;
	else if (++fp->missed_pings >= 2) {
		dev_warn(&fp->serdev->dev, "no answers; detecting the firmware again\n");
		fp->missed_pings = 0;
		of_property_read_u32(fp->serdev->dev.of_node, "current-speed", &stock_baud);
		if (!mk1_detect(fp, stock_baud) && fp->pattern != PAT_OFF)
			mk1_apply(fp);
	}
	if (fp->quiet || fp->missed_pings)
		schedule_delayed_work(&fp->keepalive_work, msecs_to_jiffies(KEEPALIVE_MS));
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
	INIT_DELAYED_WORK(&fp->pattern_work, mk1_pattern_frame);
	INIT_DELAYED_WORK(&fp->keepalive_work, mk1_keepalive);
	init_completion(&fp->version_done);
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
	input_set_capability(fp->input, EV_KEY, BTN_0);
	input_set_capability(fp->input, EV_KEY, KEY_MICMUTE);
	input_set_capability(fp->input, EV_REL, REL_DIAL);
	ret = input_register_device(fp->input);
	if (ret)
		return ret;

	of_property_read_u32(dev->of_node, "current-speed", &speed);
	serdev_device_set_client_ops(serdev, &mk1_serdev_ops);
	ret = devm_serdev_device_open(dev, serdev);
	if (ret)
		return dev_err_probe(dev, ret, "cannot open the UART\n");
	fp->baud = serdev_device_set_baudrate(serdev, speed);
	if (fp->baud != speed)
		return dev_err_probe(dev, -EINVAL, "UART runs at %u baud, need %u\n", fp->baud, speed);
	serdev_device_set_flow_control(serdev, false);
	ret = serdev_device_set_parity(serdev, SERDEV_PARITY_NONE);
	if (ret)
		return dev_err_probe(dev, ret, "cannot set parity\n");

	scoped_guard(mutex, &fp->lock) {
		ret = mk1_detect(fp, speed);
		if (!ret && boot_animation) {
			ret = mk1_send_mouth(fp, 2);	/* think */
			if (!ret)
				ret = mk1_set_pattern(fp, PAT_BREATHE);
		}
	}
	if (ret)
		return dev_err_probe(dev, ret, "cannot write to the faceplate\n");
	if (fp->quiet)
		schedule_delayed_work(&fp->keepalive_work, msecs_to_jiffies(KEEPALIVE_MS));
	dev_info(dev, "Mark 1 faceplate, firmware %s %s, %u baud\n", fp->fw->name,
		 fp->version[0] ? fp->version : "unknown", fp->baud);
	return 0;
}

static void mk1_remove(struct serdev_device *serdev)
{
	mk1_blank(serdev_device_get_drvdata(serdev));
}

/* At reboot and power-off the kernel calls no remove. The Arduino stays powered, so blank the face here. */
static void mk1_shutdown(struct serdev_device *serdev)
{
	mk1_blank(serdev_device_get_drvdata(serdev));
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
MODULE_LICENSE("GPL");
