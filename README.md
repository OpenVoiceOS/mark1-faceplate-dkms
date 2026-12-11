# mark1-faceplate-dkms
<!-- agent-hint
covers: what the driver does and where each topic is documented
source: driver/mark1-faceplate.c, driver/install.sh
generated: no
verify: for f in $(grep -o 'docs/[a-z]*\.md' README.md); do test -f $f || exit 1; done
see: docs/index.md
-->

A Linux serdev driver for the faceplate of the Mycroft Mark 1. The faceplate is an Arduino on the PL011 UART of the Raspberry Pi 3. It drives the eyes (two rings of 12 NeoPixels), the mouth (an 8x32 LED matrix), the top button and the encoder.

The driver gives:

- The LED pattern API of `leds-sj201` for the eyes, with the same pattern names.
- Mouth control: firmware modes, text, icons, visemes, a 32x8 framebuffer and mouth animations.
- An input device for the button (`BTN_0`) and the encoder (`REL_DIAL`).
- Systemd units that show boot progress, an idle face and a goodbye face.
- The setup of the WM8731 codec (`proto-codec`) as the default ALSA card.

Install as root on the Mark 1: `sh mark1-root.sh install`, then reboot. See [docs/install.md](docs/install.md).

| Document | Contents |
| :--- | :--- |
| [docs/index.md](docs/index.md) | Reading order |
| [docs/patterns.md](docs/patterns.md) | The sysfs API |
| [docs/animations.md](docs/animations.md) | Mouth animations and frame rates |
| [docs/faces.md](docs/faces.md) | Boot, idle and shutdown faces |
| [docs/protocol.md](docs/protocol.md) | The firmware protocol and link budget |

## License

The kernel driver is MIT OR GPL-2.0-only. The scripts, units and documents are MIT. The icons and animations ported from OpenVoiceOS/ovos-mark1-utils are Apache-2.0. [NOTICE](NOTICE) credits the sources, and `LICENSES/` holds the texts.
