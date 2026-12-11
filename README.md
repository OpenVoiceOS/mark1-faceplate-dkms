# mark1-faceplate-dkms

A Linux serdev driver for the faceplate of the Mycroft Mark 1. The faceplate is an Arduino on the PL011 UART of the Raspberry Pi 3. It drives the eyes (two rings of 12 NeoPixels), the mouth (an 8x32 LED matrix) and the top button and encoder.

The driver gives:

- The LED pattern API of `leds-sj201` for the eyes, with the same pattern names.
- The `mouth`, `mouth_text` and `mouth_icon` attributes for the mouth, a 32x8 mouth framebuffer, named icons and mouth animations.
- An input device for the button (`BTN_0`) and the encoder (`REL_DIAL`).
- Systemd units that show the boot, idle and shutdown faces.
- The setup of the WM8731 codec (`proto-codec`) as the default ALSA card. See [docs/audio.md](docs/audio.md).
- The setup of the WM8731 codec (`proto-codec`), as the default ALSA card.

Install: see [docs/install.md](docs/install.md). All documents: [docs/index.md](docs/index.md).

## Credit

The serial protocol comes from the Mark 1 Arduino firmware, [MycroftAI/enclosure-mark1](https://github.com/MycroftAI/enclosure-mark1), "Copyright 2017, Mycroft AI, Inc.", "Licensed under the Apache License, Version 2.0". The driver also supports the thalovant firmware, [thalovant/thalovant-devices](https://github.com/thalovant/thalovant-devices) `firmware/mark1`, Apache-2.0, which is based on the same firmware. The mouth icons and animations are ported from [OpenVoiceOS/ovos-mark1-utils](https://github.com/OpenVoiceOS/ovos-mark1-utils), Apache-2.0. This repository has no firmware code. The driver is GPL-2.0.
