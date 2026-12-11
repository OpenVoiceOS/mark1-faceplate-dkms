// SPDX-License-Identifier: MIT OR GPL-2.0-only
/*
 * Mycroft Mark 1 WM8731 codec, as the Mark 1 wires it: a 12.288 MHz crystal,
 * the codec as I2S clock provider, the mic on MICIN and the speaker amplifier
 * on the line output. The routing is fixed at probe. Users get two controls:
 * "Master Playback Volume" and "Capture" (mic boost 0 or 20 dB, and mute).
 * The I2C bus is write-only, so regmap keeps a cache of every register.
 */
#include <linux/bitfield.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/regmap.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include <sound/tlv.h>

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
#define MICBOOST	BIT(0)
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
static const DECLARE_TLV_DB_SCALE(boost_tlv, 0, 2000, 0);

static const struct snd_kcontrol_new mk1a_controls[] = {
	SOC_DOUBLE_R_TLV("Master Playback Volume", WM_LOUT1V, WM_ROUT1V, 0, 127, 0, out_tlv),
	SOC_SINGLE_TLV("Capture Volume", WM_APANA, 0, 1, 0, boost_tlv),
	SOC_SINGLE("Capture Switch", WM_APANA, 1, 1, 1),
};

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
	case 20: iface = 1; break;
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
#define MK1A_FORMATS (SNDRV_PCM_FMTBIT_S16_LE | SNDRV_PCM_FMTBIT_S20_3LE | SNDRV_PCM_FMTBIT_S24_LE | \
		      SNDRV_PCM_FMTBIT_S32_LE)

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
	.endianness = 1,
};

static int mk1a_probe(struct i2c_client *i2c)
{
	struct regmap *map = devm_regmap_init_i2c(i2c, &mk1a_regmap);
	int ret;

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
module_i2c_driver(mk1a_driver);

MODULE_DESCRIPTION("Mycroft Mark 1 WM8731 codec with fixed routing");
MODULE_LICENSE("Dual MIT/GPL");
