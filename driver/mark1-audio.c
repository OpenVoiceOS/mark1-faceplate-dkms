// SPDX-License-Identifier: MIT OR GPL-2.0-only
/*
 * Mycroft Mark 1 WM8731 codec, as the Mark 1 wires it: a 12.288 MHz crystal,
 * the codec as I2S clock provider, the mic on MICIN and the speaker amplifier
 * on the line output. The routing is fixed at probe. The controls are
 * "Master Playback Volume", "Capture Volume" and "Capture Switch", and the
 * capture filters "Hum Filter Switch" and "Voice Band Switch".
 * The I2C bus is write-only, so regmap keeps a cache of every register.
 *
 * The codec has no capture gain except a 20 dB mic boost, so the driver
 * applies the capture gain and the filters to the samples. The I2S DMA writes
 * the samples to the buffer. The component pointer callback asks the DMA
 * component for its position, and processes in place the frames that the DMA
 * finished since the last call, before ALSA reports them. Readers, mmap readers
 * too, see a frame only after the driver reports it, so each one sees
 * processed samples only.
 */
#include <linux/bitfield.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/unaligned.h>
#include <linux/regmap.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include <sound/tlv.h>

#include "mark1-dsp.h"

#define WM_LINVOL	0x00
#define WM_RINVOL	0x01
#define WM_LOUT1V	0x02
#define WM_ROUT1V	0x03
#define WM_APANA	0x04
#define WM_APDIGI	0x05
#define WM_PWR		0x06
#define WM_IFACE	0x07
#define WM_SRATE	0x08
#define WM_ACTIVE	0x09
#define WM_RESET	0x0f

#define LINMUTE		BIT(7)
#define LINVOL_0DB	0x17
#define OUT_ZCEN	BIT(7)
#define OUT_VOL		107		/* -20 dB, the value of ovos-i2csound */
#define MUTEMIC		BIT(1)
#define INSEL_MIC	BIT(2)
#define DACSEL		BIT(4)
#define DACMU		BIT(3)
#define HPOR		BIT(4)		/* keep the DC offset while the high-pass filter is off */
#define DEEMP_MASK	GENMASK(2, 1)
#define LINEINPD	BIT(0)
#define CLKOUTPD	BIT(6)
#define IFACE_I2S	0x02
#define IFACE_MS	BIT(6)		/* the codec makes BCLK and LRC */
#define IWL_SHIFT	2

static const struct reg_default mk1a_defaults[] = {
	{ WM_LINVOL, 0x097 }, { WM_RINVOL, 0x097 }, { WM_LOUT1V, 0x079 }, { WM_ROUT1V, 0x079 },
	{ WM_APANA, 0x00a }, { WM_APDIGI, 0x008 }, { WM_PWR, 0x09f }, { WM_IFACE, 0x00a },
	{ WM_SRATE, 0x000 }, { WM_ACTIVE, 0x000 },
};

static bool mk1a_volatile(struct device *dev, unsigned int reg)
{
	return reg == WM_RESET;
}

static const struct regmap_config mk1a_regmap = {
	.reg_bits = 7,
	.val_bits = 9,
	.max_register = WM_RESET,
	.volatile_reg = mk1a_volatile,
	.reg_defaults = mk1a_defaults,
	.num_reg_defaults = ARRAY_SIZE(mk1a_defaults),
	.cache_type = REGCACHE_MAPLE,
};

/* Register values after probe: line in muted, mic to the ADC, DAC to the output, line out and clock out off. */
static const struct reg_sequence mk1a_init[] = {
	{ WM_LINVOL, LINMUTE | LINVOL_0DB },
	{ WM_RINVOL, LINMUTE | LINVOL_0DB },
	{ WM_LOUT1V, OUT_ZCEN | OUT_VOL },
	{ WM_ROUT1V, OUT_ZCEN | OUT_VOL },
	{ WM_APANA, INSEL_MIC | DACSEL },
	{ WM_APDIGI, HPOR | 3 << 1 },	/* de-emphasis for 48 kHz */
	{ WM_PWR, LINEINPD | CLKOUTPD },
};

static const DECLARE_TLV_DB_SCALE(out_tlv, -12100, 100, 1);
static const DECLARE_TLV_DB_SCALE(gain_tlv, -4800, 100, 0);

/*
 * The "Capture Volume" value is the gain in dB + 12, from -36 to 42. An
 * earlier range was 0..42 for -12..+30 dB, so a value that alsactl stored
 * then gives the same gain.
 */
#define GAIN_CTL_MIN	(12 - MK1_GAIN_0DB)

struct mk1a {
	/* controls; the stream reads them with READ_ONCE */
	unsigned int gain;		/* index in mk1_dsp_gain */
	atomic_t filters;		/* MK1_HUM, MK1_VOICE */
	/* capture state, under the stream lock */
	const struct mk1_bq *coeffs;
	unsigned int active;		/* the filter stages that ran in the last frame */
	snd_pcm_uframes_t done;		/* buffer position up to which the frames are processed */
	struct mk1_bq_state st[2][MK1_NBQ];
};

static int mk1a_gain_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uc)
{
	struct mk1a *a = snd_soc_component_get_drvdata(snd_kcontrol_chip(kc));

	uc->value.integer.value[0] = (long)READ_ONCE(a->gain) + GAIN_CTL_MIN;
	return 0;
}

static int mk1a_gain_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *ui)
{
	ui->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	ui->count = 1;
	ui->value.integer.min = GAIN_CTL_MIN;
	ui->value.integer.max = GAIN_CTL_MIN + ARRAY_SIZE(mk1_dsp_gain) - 1;
	return 0;
}

static int mk1a_gain_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uc)
{
	struct mk1a *a = snd_soc_component_get_drvdata(snd_kcontrol_chip(kc));
	long v = uc->value.integer.value[0] - GAIN_CTL_MIN;

	if (v < 0 || v >= ARRAY_SIZE(mk1_dsp_gain))
		return -EINVAL;
	if (v == READ_ONCE(a->gain))
		return 0;
	WRITE_ONCE(a->gain, v);
	return 1;
}

/* private_value: the filter stages of the switch */
static int mk1a_filter_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uc)
{
	struct mk1a *a = snd_soc_component_get_drvdata(snd_kcontrol_chip(kc));

	uc->value.integer.value[0] = !!(atomic_read(&a->filters) & kc->private_value);
	return 0;
}

static int mk1a_filter_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uc)
{
	struct mk1a *a = snd_soc_component_get_drvdata(snd_kcontrol_chip(kc));
	unsigned int old;

	if (uc->value.integer.value[0] > 1)
		return -EINVAL;
	if (uc->value.integer.value[0])
		old = atomic_fetch_or(kc->private_value, &a->filters);
	else
		old = atomic_fetch_andnot(kc->private_value, &a->filters);
	return (old & kc->private_value) != (uc->value.integer.value[0] ? kc->private_value : 0);
}

#define MK1A_FILTER(xname, stages) { .iface = SNDRV_CTL_ELEM_IFACE_MIXER, .name = xname, \
	.info = snd_ctl_boolean_mono_info, .get = mk1a_filter_get, .put = mk1a_filter_put, \
	.private_value = stages }

static const struct snd_kcontrol_new mk1a_controls[] = {
	SOC_DOUBLE_R_TLV("Master Playback Volume", WM_LOUT1V, WM_ROUT1V, 0, 127, 0, out_tlv),
	{
		.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
		.name = "Capture Volume",
		.access = SNDRV_CTL_ELEM_ACCESS_READWRITE | SNDRV_CTL_ELEM_ACCESS_TLV_READ,
		.info = mk1a_gain_info,
		.get = mk1a_gain_get,
		.put = mk1a_gain_put,
		.tlv.p = gain_tlv,
	},
	SOC_SINGLE("Capture Switch", WM_APANA, 1, 1, 1),
	MK1A_FILTER("Hum Filter Switch", MK1_HUM),
	MK1A_FILTER("Voice Band Switch", MK1_VOICE),
};

/* Process the frames from a->done to pos in place. Called under the stream lock. */
static void mk1a_process(struct mk1a *a, struct snd_pcm_runtime *rt, snd_pcm_uframes_t pos)
{
	unsigned int filters = atomic_read(&a->filters);
	u32 gain = mk1_dsp_gain[READ_ONCE(a->gain)];
	unsigned int ch, channels = rt->channels;

	if (pos >= rt->buffer_size)
		return;
	/* a stage that comes on starts from rest */
	for (ch = 0; ch < channels; ch++)
		for (int i = 0; i < MK1_NBQ; i++)
			if (filters & ~a->active & BIT(i))
				a->st[ch][i] = (struct mk1_bq_state){};
	a->active = filters;

	for (; a->done != pos; a->done = (a->done + 1) % rt->buffer_size) {
		if (!filters && gain == mk1_dsp_gain[MK1_GAIN_0DB])
			continue;
		for (ch = 0; ch < channels; ch++) {
			void *p = rt->dma_area + frames_to_bytes(rt, a->done) +
				  ch * snd_pcm_format_physical_width(rt->format) / 8;
			s32 x, y;

			switch (rt->format) {
			case SNDRV_PCM_FORMAT_S16_LE:
				x = (s16)get_unaligned_le16(p) * 256;
				y = mk1_dsp_sample(a->coeffs, a->st[ch], filters, gain, x);
				put_unaligned_le16(y >> 8, p);
				break;
			case SNDRV_PCM_FORMAT_S24_LE:
				x = sign_extend32(get_unaligned_le32(p), 23);
				y = mk1_dsp_sample(a->coeffs, a->st[ch], filters, gain, x);
				put_unaligned_le32(y, p);
				break;
			default:	/* S32_LE */
				x = (s32)get_unaligned_le32(p) >> 8;
				y = mk1_dsp_sample(a->coeffs, a->st[ch], filters, gain, x);
				put_unaligned_le32((u32)y << 8, p);
				break;
			}
		}
	}
}

/* The position of the DMA component; capture frames up to it are processed first. */
static snd_pcm_uframes_t mk1a_pointer(struct snd_soc_component *component,
				      struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_component *c;
	snd_pcm_uframes_t pos = 0;
	int i;

	for_each_rtd_components(rtd, i, c) {
		if (c != component && c->driver->pointer) {
			pos = c->driver->pointer(c, substream);
			break;
		}
	}
	if (substream->stream == SNDRV_PCM_STREAM_CAPTURE)
		mk1a_process(snd_soc_component_get_drvdata(component), substream->runtime, pos);
	return pos;
}

static int mk1a_prepare(struct snd_soc_component *component, struct snd_pcm_substream *substream)
{
	struct mk1a *a = snd_soc_component_get_drvdata(component);
	unsigned int r;

	if (substream->stream != SNDRV_PCM_STREAM_CAPTURE)
		return 0;
	for (r = 0; r < ARRAY_SIZE(mk1_dsp_rates); r++)
		if (mk1_dsp_rates[r] == substream->runtime->rate)
			break;
	if (r == ARRAY_SIZE(mk1_dsp_rates))
		return -EINVAL;
	a->coeffs = mk1_dsp_coeffs[r];
	a->done = 0;
	a->active = 0;
	return 0;
}

static const struct snd_soc_dapm_widget mk1a_widgets[] = {
	SND_SOC_DAPM_OUTPUT("LOUT"),
	SND_SOC_DAPM_INPUT("MICIN"),
};

static const struct snd_soc_dapm_route mk1a_routes[] = {
	{ "LOUT", NULL, "Playback" },
	{ "Capture", NULL, "MICIN" },
};

/* SR field of the sample rate register for a 12.288 MHz crystal, normal mode, BOSR 0. */
static int mk1a_sr(unsigned int rate)
{
	switch (rate) {
	case 8000: return 0x3;
	case 32000: return 0x6;
	case 48000: return 0x0;
	case 96000: return 0x7;
	}
	return -EINVAL;
}

static int mk1a_hw_params(struct snd_pcm_substream *substream, struct snd_pcm_hw_params *params,
			  struct snd_soc_dai *dai)
{
	struct snd_soc_component *c = dai->component;
	unsigned int rate = params_rate(params);
	/* de-emphasis for the nearest of 32, 44.1 and 48 kHz, as the stock driver picks it */
	unsigned int deemp = rate < 38050 ? 1 : 3;
	int sr = mk1a_sr(rate);
	unsigned int iface, srate;

	if (sr < 0)
		return sr;
	srate = sr << 2;
	switch (params_width(params)) {
	case 16: iface = 0; break;
	case 24: iface = 2; break;
	case 32: iface = 3; break;
	default: return -EINVAL;
	}
	iface = IFACE_MS | IFACE_I2S | iface << IWL_SHIFT;

	snd_soc_component_update_bits(c, WM_APDIGI, DEEMP_MASK, FIELD_PREP(DEEMP_MASK, deemp));
	/* The other stream can run already: symmetric_rate and symmetric_sample_bits give it the same values. */
	if (snd_soc_component_read(c, WM_IFACE) == iface && snd_soc_component_read(c, WM_SRATE) == srate &&
	    snd_soc_component_read(c, WM_ACTIVE))
		return 0;
	/* The codec takes interface and rate changes only while it is inactive. */
	snd_soc_component_write(c, WM_ACTIVE, 0);
	snd_soc_component_write(c, WM_IFACE, iface);
	snd_soc_component_write(c, WM_SRATE, srate);
	return snd_soc_component_write(c, WM_ACTIVE, 1);
}

static int mk1a_set_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	return fmt == (SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_CBP_CFP) ? 0 : -EINVAL;
}

static const struct snd_soc_dai_ops mk1a_dai_ops = {
	.hw_params = mk1a_hw_params,
	.set_fmt = mk1a_set_fmt,
};

#define MK1A_RATES (SNDRV_PCM_RATE_8000 | SNDRV_PCM_RATE_32000 | SNDRV_PCM_RATE_48000 | SNDRV_PCM_RATE_96000)
#define MK1A_FORMATS (SNDRV_PCM_FMTBIT_S16_LE | SNDRV_PCM_FMTBIT_S24_LE | SNDRV_PCM_FMTBIT_S32_LE)

static struct snd_soc_dai_driver mk1a_dai = {
	.name = "mark1-hifi",
	.playback = {
		.stream_name = "Playback",
		.channels_min = 1,
		.channels_max = 2,
		.rates = MK1A_RATES,
		.formats = MK1A_FORMATS,
	},
	.capture = {
		.stream_name = "Capture",
		.channels_min = 1,
		.channels_max = 2,
		.rates = MK1A_RATES,
		.formats = MK1A_FORMATS,
	},
	.ops = &mk1a_dai_ops,
	.symmetric_rate = 1,
	.symmetric_sample_bits = 1,
};

static const struct snd_soc_component_driver mk1a_component = {
	.controls = mk1a_controls,
	.num_controls = ARRAY_SIZE(mk1a_controls),
	.dapm_widgets = mk1a_widgets,
	.num_dapm_widgets = ARRAY_SIZE(mk1a_widgets),
	.dapm_routes = mk1a_routes,
	.num_dapm_routes = ARRAY_SIZE(mk1a_routes),
	.pointer = mk1a_pointer,
	.prepare = mk1a_prepare,
	.endianness = 1,
};

static int mk1a_probe(struct i2c_client *i2c)
{
	struct regmap *map = devm_regmap_init_i2c(i2c, &mk1a_regmap);
	struct mk1a *a = devm_kzalloc(&i2c->dev, sizeof(*a), GFP_KERNEL);
	int ret;

	if (!a)
		return -ENOMEM;
	a->gain = MK1_GAIN_0DB;
	atomic_set(&a->filters, MK1_HUM);
	i2c_set_clientdata(i2c, a);
	if (IS_ERR(map))
		return dev_err_probe(&i2c->dev, PTR_ERR(map), "regmap\n");
	ret = regmap_write(map, WM_RESET, 0);
	if (ret)
		return dev_err_probe(&i2c->dev, ret, "no WM8731 at 0x%02x\n", i2c->addr);
	ret = regmap_multi_reg_write(map, mk1a_init, ARRAY_SIZE(mk1a_init));
	if (ret)
		return ret;
	return devm_snd_soc_register_component(&i2c->dev, &mk1a_component, &mk1a_dai, 1);
}

/* Mute and power down before the Pi stops, so that the speaker does not pop. */
static void mk1a_shutdown(struct i2c_client *i2c)
{
	struct regmap *map = dev_get_regmap(&i2c->dev, NULL);

	regmap_update_bits(map, WM_APDIGI, DACMU, DACMU);
	regmap_write(map, WM_PWR, 0xff);
}

static const struct of_device_id mk1a_of_match[] = {
	{ .compatible = "mycroft,mark1-wm8731" },
	{ }
};
MODULE_DEVICE_TABLE(of, mk1a_of_match);

static struct i2c_driver mk1a_driver = {
	.driver = {
		.name = "mark1-audio",
		.of_match_table = mk1a_of_match,
	},
	.probe = mk1a_probe,
	.shutdown = mk1a_shutdown,
};

/*
 * The card. Its own driver name, "mark1-audio", makes alsa-lib load
 * cards/mark1-audio.conf, which shares the card through dmix and dsnoop.
 */
static int mk1s_hw_params(struct snd_pcm_substream *substream, struct snd_pcm_hw_params *params)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);

	/* the codec sends 64 bit clocks in each frame */
	return snd_soc_dai_set_bclk_ratio(snd_soc_rtd_to_cpu(rtd, 0), 64);
}

static const struct snd_soc_ops mk1s_ops = {
	.hw_params = mk1s_hw_params,
};

/* ASoC matches components by these nodes while the card exists. */
static void mk1s_put_nodes(void *data)
{
	struct snd_soc_dai_link_component *comp = data;

	of_node_put(comp[0].of_node);
	of_node_put(comp[1].of_node);
}

static int mk1s_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct snd_soc_dai_link_component *comp;
	struct snd_soc_dai_link *link;
	struct snd_soc_card *card;
	int ret;

	card = devm_kzalloc(dev, sizeof(*card), GFP_KERNEL);
	link = devm_kzalloc(dev, sizeof(*link), GFP_KERNEL);
	comp = devm_kcalloc(dev, 3, sizeof(*comp), GFP_KERNEL);
	if (!card || !link || !comp)
		return -ENOMEM;

	comp[0].of_node = of_parse_phandle(dev->of_node, "i2s-controller", 0);
	comp[1].of_node = of_parse_phandle(dev->of_node, "audio-codec", 0);
	comp[1].dai_name = "mark1-hifi";
	comp[2].of_node = comp[0].of_node;
	ret = devm_add_action_or_reset(dev, mk1s_put_nodes, comp);
	if (ret)
		return ret;
	if (!comp[0].of_node || !comp[1].of_node)
		return dev_err_probe(dev, -EINVAL, "need i2s-controller and audio-codec\n");

	link->name = "WM8731";
	link->stream_name = "WM8731 HiFi";
	link->cpus = &comp[0];
	link->num_cpus = 1;
	link->codecs = &comp[1];
	link->num_codecs = 1;
	link->platforms = &comp[2];
	link->num_platforms = 1;
	link->dai_fmt = SND_SOC_DAIFMT_I2S | SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_CBP_CFP;
	link->ops = &mk1s_ops;

	/* the name gives the card ID sndrpiproto, as with dtoverlay=proto-codec */
	card->name = "snd_rpi_proto";
	card->driver_name = "mark1-audio";
	card->owner = THIS_MODULE;
	card->dev = dev;
	card->dai_link = link;
	card->num_links = 1;
	return devm_snd_soc_register_card(dev, card);
}

static const struct of_device_id mk1s_of_match[] = {
	{ .compatible = "mycroft,mark1-sound" },
	{ }
};
MODULE_DEVICE_TABLE(of, mk1s_of_match);

static struct platform_driver mk1s_driver = {
	.driver = {
		.name = "mark1-sound",
		.of_match_table = mk1s_of_match,
	},
	.probe = mk1s_probe,
};

static int __init mk1a_module_init(void)
{
	int ret = i2c_add_driver(&mk1a_driver);

	if (ret)
		return ret;
	ret = platform_driver_register(&mk1s_driver);
	if (ret)
		i2c_del_driver(&mk1a_driver);
	return ret;
}
module_init(mk1a_module_init);

static void __exit mk1a_module_exit(void)
{
	platform_driver_unregister(&mk1s_driver);
	i2c_del_driver(&mk1a_driver);
}
module_exit(mk1a_module_exit);

MODULE_DESCRIPTION("Mycroft Mark 1 WM8731 codec with fixed routing");
MODULE_LICENSE("Dual MIT/GPL");
