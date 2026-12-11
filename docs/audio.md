# Audio
<!-- agent-hint
covers: the codec driver mark1-audio, its fixed register values, its two controls, and the conflict with ovos-i2csound
source: driver/mark1-audio.c, driver/mark1-faceplate-overlay.dts, tools/check-audio.sh
generated: no
verify: grep -q '"Master Playback Volume"' driver/mark1-audio.c && grep -q 'simple-audio-card,name = "snd_rpi_proto"' driver/mark1-faceplate-overlay.dts
see: pins.md
-->

The module `mark1-audio` drives the WM8731 codec of the Mark 1. The kernel sets up the codec at probe. No userspace step sets the mixer.

## Example

```
$ amixer scontrols
Simple mixer control 'Master',0
Simple mixer control 'Capture',0
```

## Hardware

The WM8731 is on I2S, with control on I2C1 at address 0x1a. A 12.288 MHz crystal clocks the codec. The codec makes the bit clock and the frame clock. The overlay `mark1-faceplate` declares the codec and a `simple-audio-card` with the name `snd_rpi_proto`, so the ALSA card ID is `sndrpiproto`, as with `dtoverlay=proto-codec`.

The overlay also removes the HDMI sound card, and `install.sh` sets `dtparam=audio=off`. The codec is then the only card. It is card 0 and the ALSA default, with no `/etc/asound.conf`.

## Fixed values

At probe the driver resets the codec and writes these values. They are the values that `ovos-i2csound` sets.

| Function | Value |
| :--- | :--- |
| Output volume | 107 of 127 (-20 dB), zero-cross on |
| Input | mic; line in muted and powered down |
| Output mixer | DAC on; line bypass and mic sidetone off |
| ADC high-pass filter | on, DC offset stored |
| DAC de-emphasis | on, for the nearest of 32, 44.1 and 48 kHz |
| Sample rates | 8, 32, 48 and 96 kHz; the ALSA `plug` device converts other rates |

## Controls

| ALSA control | Range | Default |
| :--- | :--- | :--- |
| `Master Playback Volume` | 0..127, 1 dB steps; below 48 is mute | 107 |
| `Capture Volume` | mic boost 0 or 20 dB | 0 dB |
| `Capture Switch` | mic on or muted | on |

The driver has no other control. At shutdown it mutes the DAC and powers the codec down, so the speaker does not pop.

## Check

Run `sh tools/check-audio.sh` as a normal user. Stop all programs that use the codec first, for example the HiveMind satellite. The script plays a tone, then records 3 s with the mic on and 3 s with the mic muted, and prints the RMS of each recording and of the 50 Hz band.

If the 50 Hz hum stays when the mic is muted, the hum comes in after the mic input: the codec ground or the supply. If the hum goes away, it comes in through the mic or its cable. No codec setting removes 50 Hz: the high-pass filter of the ADC is for DC only, and the sidetone and the line input are off.

## Stock codec driver

`dtoverlay=mark1-faceplate,audio=off` leaves out the codec, its card and the HDMI change. Add `dtoverlay=proto-codec` to use the stock `snd-soc-rpi-proto` driver with the faceplate driver. `tools/ab-stock-audio.sh` makes this change and sets the mixer values of ovos-installer, for an A/B test. `tools/ab-our-audio.sh` undoes it.

## Conflict with ovos-i2csound

When the driver binds, the kernel does not make `/dev/ttyAMA0`. `ovos-i2csound` finds a Mark 1 through `/dev/ttyAMA0`, so its detection fails, and it does not set up the codec. Do not use `ovos-i2csound` on a Mark 1 with this package.

---
[← Prev](pins.md) · [Home](index.md)
