# Audio
<!-- agent-hint
covers: how the package sets up the WM8731 codec, and why ovos-i2csound must not run
source: audio/mark1-audio, audio/asound.conf, audio/91-mark1-audio.rules
generated: no
verify: grep -q sndrpiproto audio/asound.conf
see: pins.md
-->

The package also sets up the Mark 1 sound card. This page lists the steps and the conflict with ovos-i2csound.

The Mark 1 has a WM8731 codec on I2S, with control on I2C1 at address 0x1a. The overlay `proto-codec` enables I2S and I2C1 and adds the card `sndrpiproto`.

`install.sh` does these steps:

1. Adds `dtoverlay=proto-codec` to `/boot/firmware/config.txt`.
2. Installs `/usr/local/sbin/mark1-audio`, which sets the mixer as `ovos-i2csound` does (numid 1 = 107,107; numid 2, 6, 9, 10, 13 on; numid 14 = 1).
3. Installs the udev rule `91-mark1-audio.rules`, which runs `mark1-audio` when the card appears.
4. Installs `/etc/asound.conf`, which makes `sndrpiproto` the default card. It keeps an earlier file as `/etc/asound.conf.mark1-orig`.

Check after reboot:

```
arecord -l
arecord -d 3 -f S16_LE -r 48000 -c 2 /tmp/t.wav && aplay /tmp/t.wav
```

## Conflict with ovos-i2csound

When the driver binds, the kernel does not make `/dev/ttyAMA0`. `ovos-i2csound` finds a Mark 1 through `/dev/ttyAMA0` and resets the face through it. With this driver installed, that detection fails and `ovos-i2csound` does not set up the codec. This package sets up the codec itself, so do not use `ovos-i2csound` on a Mark 1 with this driver. A Mark 1 with this driver has the directory `/sys/bus/serial/drivers/mark1-faceplate/serial*-0`.

---
[← Prev](pins.md) · [Home](index.md)
