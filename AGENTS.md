# AGENTS.md

Linux drivers for the Mycroft Mark 1: the faceplate (Arduino on the Pi 3 PL011 UART) and the WM8731 sound card. The kernel does all of the hardware setup and draws every face. The only userspace is `systemd/mark1-stage@.service` and `systemd/mark1-stage-ready.service`, which write the boot stage name to the `stage` attribute: add no other unit or script.

## Map

- `driver/mark1-faceplate.c`: the faceplate driver (MIT OR GPL-2.0-only).
- `driver/mark1-audio.c`: the codec driver, with fixed routing, a digital capture gain and capture filters (MIT OR GPL-2.0-only).
- `alsa/mark1-audio.conf`: the shared default PCM of the card (dmix, dsnoop).
- `driver/mark1-dsp.h`: the fixed-point filters; `driver/mark1-dsp-coeffs.h` is written by `tools/gen_dsp.py`. Test: `cc -O2 -o /tmp/t tests/test_dsp.c -lm && /tmp/t`.
- `driver/mouth-icons.h`, `driver/mouth-anims.h`: ported from ovos-mark1-utils, Apache-2.0. Keep ported code in these files.
- `driver/mark1-faceplate-overlay.dts`, `driver/99-mark1-faceplate.rules`, `driver/install.sh`, `driver/uninstall.sh`.
- `tools/check-audio.sh`: plays a tone and prints the record RMS with the mic on and muted.
- `tools/measure-mouth.sh`: writes `docs/img/mouth-rate.csv` on the device.
- `mark1-root.sh`: each step that needs root.
- `docs/`: start at `docs/index.md`.

## Build and test

- Build on the Pi as a normal user: `make -C driver`. The build uses `W=1` and must have zero warnings.
- Install and load a build: as root, `sh mark1-root.sh reload`.
- Test as a user in group `gpio` through `/sys/bus/serial/drivers/mark1-faceplate/serial0-0/`. Read `stats` for objective checks: `bad_echoes` must stay 0.
- Do not drive GPIO22 with `gpioset`: it holds the Arduino in reset. Use the `reset` attribute, or `pinctrl set 22 ip pu`.

## Rules

- The drivers and units depend on the OS only. Do not make a boot step wait for OVOS.
- The attribute names and meanings are an API for ovos-PHAL-plugin-mk1, an optional user. Do not change them without a change in the plugin.
- Every number in `docs/` comes from the code or from `docs/img/mouth-rate.csv`.
- Lint the docs: `python3 ~/AgentWorkspaces/shared/skills/ste-writing/scripts/ste_lint.py --nav README.md docs/*.md` (SLOP 0).
