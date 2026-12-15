# mark1-faceplate-dkms
<!-- agent-hint
covers: what the driver does and where each topic is documented
source: driver/mark1-faceplate.c, driver/install.sh
generated: no
verify: for f in $(grep -o 'docs/[a-z]*\.md' README.md); do test -f $f || exit 1; done
see: docs/index.md
-->

Linux drivers for the hardware of the Mycroft Mark 1: a serdev driver for the faceplate and a codec driver for the sound card. The kernel does all of the hardware setup. The only userspace is two systemd units that tell the driver the boot stage.

The faceplate is an Arduino on the PL011 UART of the Raspberry Pi 3. It drives the eyes (two rings of 12 NeoPixels), the mouth (an 8x32 LED matrix), the top button and the encoder.

The driver gives:

- The LED pattern API of `leds-sj201` for the eyes, with the same pattern names.
- Mouth control: firmware modes, text, icons, visemes, a 32x8 framebuffer and mouth animations.
- An input device with standard keys for the knob and the menu items, and a uevent for each firmware event.
- A boot face at probe, boot stage faces and a goodbye face at shutdown.
- The WM8731 codec as ALSA card 0, with the controls `Master`, `Capture`, `Hum Filter` and `Voice Band`.

Install as root on the Mark 1: `sh mark1-root.sh install`, then reboot. See [docs/install.md](docs/install.md).

| Document | Contents |
| :--- | :--- |
| [docs/index.md](docs/index.md) | Reading order |
| [docs/patterns.md](docs/patterns.md) | The sysfs API |
| [docs/animations.md](docs/animations.md) | Mouth animations and frame rates |
| [docs/faces.md](docs/faces.md) | Boot and shutdown faces |
| [docs/audio.md](docs/audio.md) | The codec driver and its controls |
| [docs/protocol.md](docs/protocol.md) | The firmware protocol and link budget |
| [docs/mark1-utils.md](docs/mark1-utils.md) | Python scripts with ovos-mark1-utils and their limits |

## License

The kernel drivers are MIT OR GPL-2.0-only. The scripts and documents are MIT. The icons and animations ported from OpenVoiceOS/ovos-mark1-utils are Apache-2.0. [NOTICE](NOTICE) credits the sources, and `LICENSES/` holds the texts.
