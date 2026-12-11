# AGENTS.md

A Linux serdev driver for the Mycroft Mark 1 faceplate (Arduino on the Pi 3 PL011 UART), with systemd face units and the audio setup.

## Map

- `driver/mark1-faceplate.c`: the driver (MIT OR GPL-2.0-only).
- `driver/mouth-icons.h`, `driver/mouth-anims.h`: ported from ovos-mark1-utils, Apache-2.0. Keep ported code in these files.
- `driver/mark1-faceplate-overlay.dts`, `driver/99-mark1-faceplate.rules`, `driver/install.sh`, `driver/uninstall.sh`.
- `systemd/`: the helper `mark1-faceplate` and the boot, stage, up and shutdown units.
- `audio/`: the WM8731 mixer script, udev rule and `asound.conf`.
- `tools/measure-mouth.sh`: writes `docs/img/mouth-rate.csv` on the device.
- `mark1-root.sh`: each step that needs root.
- `docs/`: start at `docs/index.md`.

## Build and test

- Build on the Pi as a normal user: `make -C driver`. The build uses `W=1` and must have zero warnings.
- Install and load a build: as root, `sh mark1-root.sh reload`.
- Test as a user in group `gpio` through `/sys/bus/serial/drivers/mark1-faceplate/serial0-0/`. Read `stats` for objective checks: `bad_echoes` must stay 0.
- Do not drive GPIO22 with `gpioset`: it holds the Arduino in reset. Use the `reset` attribute, or `pinctrl set 22 ip pu`.

## Rules

- The attribute names and meanings are an API for ovos-PHAL-plugin-mk1. Do not change them without a change in the plugin.
- Every number in `docs/` comes from the code or from `docs/img/mouth-rate.csv`.
- Lint the docs: `python3 ~/AgentWorkspaces/shared/skills/ste-writing/scripts/ste_lint.py --nav README.md docs/*.md` (SLOP 0).
