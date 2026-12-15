# Attributes
<!-- agent-hint
covers: every sysfs attribute, module parameter and input event of the driver
source: driver/mark1-faceplate.c (mk1_attrs, module_param, mk1_line)
generated: no
verify: for a in $(grep -oE '^\| `[a-z_0-9]+` \| (read|write)' docs/patterns.md | cut -d'`' -f2); do grep -q "DEVICE_ATTR_[RWO]*($a)" driver/mark1-faceplate.c || exit 1; done; for p in boot_animation boot_color boot_mouth boot_seed reset_on_hang watch_s; do grep -q "module_param($p," driver/mark1-faceplate.c || exit 1; done
see: animations.md
-->

This page lists the sysfs interface of the driver: the eyes, the mouth, the events and the module parameters.

## Example

```
cd /sys/bus/serial/drivers/mark1-faceplate/serial0-0
echo 00c0c0 > pattern_color
echo spin > pattern
echo "look u" > eyes
echo hello > mouth_text
```

The directory is `/sys/bus/serial/drivers/mark1-faceplate/serialN-0`. N depends on the order in which the kernel finds the UARTs. On a Pi 3 with `miniuart-bt`, N is 0. Users in group `gpio` can write the attributes.

## Eyes

The eye attributes are the same as in `leds-sj201`.

| Attribute | Access | Values |
| :--- | :--- | :--- |
| `pattern` | read, write | a name from `patterns` |
| `patterns` | read | `off solid pulse spin rainbow breathe heartbeat strobe comet bounce chase dual-spin wipe candle twinkle rainbow-spin gradient alternate level progress` |
| `pattern_color` | read, write | `RRGGBB`, `#RRGGBB` or `0xRRGGBB` |
| `pattern_color2` | read, write | the second colour of `gradient`, `alternate`, `level`, `progress` and `twinkle` |
| `pattern_brightness` | read, write | 0 to 255; scales the colours |
| `pattern_period_ms` | read, write | 300 to 20000 |
| `pattern_value` | read, write | 0 to 100, for `level` and `progress` |
| `pixel` | read, write | write `<index> <RRGGBB>`, index 0 to 23; the pattern becomes `off` and the other pixels keep their colour. A read gives the 24 pixels, as `frame` does |
| `eyes` | read, write | a firmware eye command, see below. A read gives the last command that the firmware took |

The driver renders one ring of 12 pixels, and both eyes show it: pixel i and pixel i + 12 get the same colour. The firmware does the same for its own spin (`MycroftEyes.cpp`, `renderSpin`), so `spin` and `comet` turn in the same direction as the firmware spin. Pixels 0 to 11 are the firmware side `r`, and pixels 12 to 23 are side `l` (`MycroftEyes::set`).

The driver renders a frame each 100 ms. When all pixels have the same colour, it sends one `eyes.color` command. Otherwise it sends `eyes.set` for each changed pixel, as many as the link carries in 100 ms, and the next frame sends the rest. See [protocol.md](protocol.md).

The firmware applies its own brightness on top, 30 of 255 at start (`MycroftEyes::setup`).

`eyes` takes these commands. Each one draws in `pattern_color`.

| Command | Effect | Pattern after it |
| :--- | :--- | :--- |
| `blink`, `narrow`, `widen` with side `l`, `r` or `b` | a firmware animation | `solid` |
| `look`, `unlook` with side `l`, `r`, `u`, `d` or `c` | a firmware animation | `solid` |
| `fill N`, N 0 to 23 | pixels 0 to N lit, the others dark; 23 opens the eyes | `off` |
| `volume N`, N 0 to 11 | pixels 0 to N of each eye lit for 3 s | `off` |
| `spin`, `spin MS` | the firmware spin, without end or for MS ms (1 to 600000), then dark | `off` |

The side is optional and is `b` when you do not give it.

## Mouth

| Attribute | Access | Values |
| :--- | :--- | :--- |
| `mouth` | read, write | `reset talk think listen smile faketalk`; reads `text` while text shows |
| `mouth_text` | read, write | printable ASCII; 52 characters on the stock firmware, 84 on the thalovant firmware |
| `mouth_icon` | read, write | an icon name, or a firmware icon string of at most 95 characters. A read gives the last value that the driver showed |
| `mouth_viseme` | read, write | 0 to 6, a mouth shape for lip sync. A read gives the last viseme that the driver sent |
| `mouth_frame` | read, write | the 32x8 framebuffer as 64 hex digits |
| `mouth_anim` | read, write | a name from `mouth_anims`, or `none` |
| `mouth_anims` | read | the animation names |
| `mouth_anim_period_ms` | read, write | 0 (the default of each animation), or 40 to 5000 |
| `mouth_anim_rule` | read, write | 0 to 255, the rule of `elementary_automaton` |

The text limit is the firmware line limit minus the 11 characters of `mouth.text=`. The firmware scrolls long text.

A firmware icon string is `[x=N,][y=N,][cP=0|1,][cT=N,]WHdata`. The driver draws it into the framebuffer as the firmware does, and sends the full mouth. So any valid string works, up to 95 characters. `cP=0` draws over the shown picture.

`mouth_viseme` sends `mouth.viseme`. The firmware draws no viseme while it shows text or an icon, so the driver sends `mouth.reset` first in that case. `mouth reset` also clears the framebuffer.

Firmware 1.4.2 has no `mouth.smile` command. For `smile` the driver draws a 16x8 smile icon.

[animations.md](animations.md) tells more about the framebuffer, the icons and the animations.

With the thalovant firmware 1.6, two more attributes exist:

| Attribute | Access | Values |
| :--- | :--- | :--- |
| `mouth_lips` | read, write | `<width>,<height>`: 2 to 32 LEDs wide, 0 (closed) to 6 rows open |
| `mouth_speed` | read, write | 40 to 400 ms for scrolling text to move one LED |

## Status and events

| Attribute | Access | Values |
| :--- | :--- | :--- |
| `event` | read, pollable | the last line from the firmware that is not a command echo, for example `unit.shutdown` |
| `asleep` | read | `1` after the firmware sent `face.asleep` (see `watch_s`), `0` again after the next command that the driver sends |
| `mic_muted` | read | `1` or `0`: flips at each `mic.mute.toggle` line since the probe, and starts at `0` |
| `frame` | read | the 24 pixels that the driver last sent to the eyes, as `RRGGBB` values separated by spaces, one line. The two rings of 12 show the same colours unless `pixel` set them apart. When the firmware animates the eyes (`pulse`, `flash`, `fade`, `eyes` commands, `raw` eyes lines, the sleep pulse), a second line `firmware <what>` follows and the colours are the last that the driver knew |
| `firmware` | read | the firmware family and version, for example `mycroft 1.4.2` |
| `capabilities` | read | the features of the firmware, the line limit and the baud rate; see [firmware.md](firmware.md) |
| `stats` | read, write | link counters; a write sets them to 0 |
| `raw` | read, write | a read gives the last line that the firmware took. A write sends one protocol line, for example `eyes.spin`: printable ASCII up to the firmware line limit; an `eyes.` line sets the pattern to `off`, a `mouth.` line stops the mouth animation |
| `stage` | read, write | a read gives the stage on screen; a write names a boot stage: `local-fs`, `sysinit`, `basic`, `network-online`, `multi-user` or `ready`; see [faces.md](faces.md) |
| `reset` | write | pulses the Arduino RESET line for 100 ms, waits for the firmware banner and detects the firmware again |

`stats` holds one `name value` pair on each line:

| Counter | Meaning |
| :--- | :--- |
| `commands` | commands sent |
| `echoes` | echo lines received (stock firmware) |
| `bad_echoes` | echoes that differ from the command, and commands without an echo |
| `echo_lag_avg_ms`, `echo_lag_max_ms` | time from the write of a command to its echo |
| `eye_frames` | eye frames that sent at least one command |
| `mouth_frames` | mouth pictures sent |

## Input events and uevents

The input device "Mycroft Mark 1 faceplate" sends a key press and a key release for each firmware event in this table. A knob turn is one `KEY_VOLUMEUP` or `KEY_VOLUMEDOWN` tap for each encoder step. On the stock firmware a hold of 2 s opens the firmware menu.

| Firmware line | Key | Source |
| :--- | :--- | :--- |
| `mycroft.stop` | `KEY_VOICECOMMAND` | knob click, sent after the release |
| `volume.up` | `KEY_VOLUMEUP` | knob turn clockwise |
| `volume.down` | `KEY_VOLUMEDOWN` | knob turn counter-clockwise |
| `mic.mute.toggle` | `KEY_MICMUTE` | thalovant firmware: knob hold for 3 s |
| `unit.shutdown` | `KEY_POWER` | menu item; systemd-logind powers off by default (`HandlePowerKey=`) |
| `unit.reboot` | `KEY_RESTART` | menu item; systemd-logind reboots by default (`HandleRebootKey=`) |
| `unit.setwifi` | `KEY_WPS_BUTTON` | menu item |
| `unit.enable-ssh`, `unit.disable-ssh`, `unit.factory-reset`, `mycroft.mark1.demo`, `face.asleep` | none | uevent only |

For each line from the firmware that is not a command echo, the driver also sends a `change` uevent for the serial device with the property `MARK1_EVENT=<line>`. Watch the events with `udevadm monitor --udev --property`. The attribute `event` holds the last line.

A udev rule can act on an event. This rule starts `ssh.service` on `unit.enable-ssh` and stops it on `unit.disable-ssh`:

```
# /etc/udev/rules.d/98-mark1-events.rules
SUBSYSTEM=="serial", DRIVER=="mark1-faceplate", ENV{MARK1_EVENT}=="unit.enable-ssh", TAG+="systemd", ENV{SYSTEMD_WANTS}="mark1-ssh-on.service"
SUBSYSTEM=="serial", DRIVER=="mark1-faceplate", ENV{MARK1_EVENT}=="unit.disable-ssh", TAG+="systemd", ENV{SYSTEMD_WANTS}="mark1-ssh-off.service"
```

```
# /etc/systemd/system/mark1-ssh-on.service
[Unit]
Description=Start SSH after the Mark 1 menu item

[Service]
Type=oneshot
ExecStart=/usr/bin/systemctl start ssh.service
```

`mark1-ssh-off.service` is the same unit with `systemctl stop ssh.service`. Run `udevadm control --reload` after you add the rule.

The driver checks that the firmware answers. On the thalovant quiet line it sends `system.ping` every 10 s. On the stock line it sends `system.version` after 30 s without a line from the firmware. After two missed checks it resets the firmware (`reset_on_hang`) and detects it again.

## Module parameters

| Parameter | Default | Use |
| :--- | :--- | :--- |
| `boot_animation` | 1 | at probe, eyes `breathe` and a mouth animation |
| `boot_color` | 0x0040ff | the first `pattern_color` |
| `boot_mouth` | random | with `boot_animation`: `random`, `think` or a name from `mouth_anims` |
| `boot_seed` | 0 | the seed of the boot mouth; 0 picks one at random |
| `reset_on_hang` | 1 | pulse the Arduino RESET (GPIO22) when the firmware does not answer |
| `watch_s` | 0 | thalovant 1.6: the face sleeps after this many seconds without a command; 0 never |

---
[← Prev](install.md) · [Home](index.md) · [Next →](animations.md)
