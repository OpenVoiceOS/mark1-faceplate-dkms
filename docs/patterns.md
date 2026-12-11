# Attributes

[Index](index.md)

The attributes are in `/sys/bus/serial/drivers/mark1-faceplate/serialN-0/`. N depends on the order in which the kernel finds the UARTs; on a Pi 3 with `miniuart-bt` it is `serial1-0`, and Bluetooth is `serial0-0`.

## Eyes

The eye attributes are the same as in `leds-sj201`:

| Attribute | Values |
| :--- | :--- |
| `pattern` | a name from `patterns` |
| `patterns` | read only, the list of names |
| `pattern_color`, `pattern_color2` | `RRGGBB`, `#RRGGBB` or `0xRRGGBB` |
| `pattern_brightness` | 0 to 255, scales the colours |
| `pattern_period_ms` | 300 to 20000 |
| `pattern_value` | 0 to 100, for `level` and `progress` |

Patterns: `off solid pulse spin rainbow breathe heartbeat strobe comet bounce chase dual-spin wipe candle twinkle rainbow-spin gradient alternate level progress`.

The driver renders one ring of 12 pixels and both eyes show it. It renders 10 frames each second. When all pixels have the same colour, the driver sends one `eyes.color` command. Then `pulse`, `breathe`, `heartbeat`, `strobe` and `solid` are smooth. In other frames it sends `eyes.set` for each changed pixel. The link carries approximately 30 `eyes.set` commands each second, so patterns that move pixels (`spin`, `comet`, `rainbow`) update slowly. See [protocol.md](protocol.md).

The firmware applies its own brightness on top (default 30 of 255, set with the ILLUM menu).

`pixel` (write only) sets one pixel: `echo "5 ff0000" > pixel`. The pattern becomes `off`, and the other pixels keep their colour. `mark1-faceplate pixeltest` shows all pixels white, red, green and blue, then each pixel alone.

`eyes` (write only) starts a firmware animation: `blink`, `narrow`, `widen` with side `l`, `r` or `b`; `look`, `unlook` with side `l`, `r`, `u`, `d` or `c`. Example: `echo "look u" > eyes`. The pattern changes to `solid`.

## Mouth

| Attribute | Values |
| :--- | :--- |
| `mouth` | `reset talk think listen smile faketalk` |
| `mouth_text` | up to 48 printable ASCII characters; the firmware scrolls long text |
| `mouth_icon` | an icon name (see [animations.md](animations.md)), or a firmware icon string, `[x=N,][y=N,][cP=0,]WHdata`, up to 58 characters |

Firmware 1.4.2 has no `mouth.smile` command. The driver shows a 16x8 smile icon.

With the thalovant firmware 1.6, two more attributes exist:

| Attribute | Values |
| :--- | :--- |
| `mouth_lips` | `<width>,<height>`: 2 to 32 LEDs wide, 0 (closed) to 6 rows open |
| `mouth_speed` | 40 to 400 ms for scrolling text to move one LED |

The input device also sends `KEY_MICMUTE` when the knob is held for 3 s on the thalovant firmware.

## Input and events

The input device "Mycroft Mark 1 faceplate" sends `BTN_0` (press and release) for a short click, and `REL_DIAL` +1 or -1 for each encoder step. A hold of 2 s opens the firmware menu.

`event` (read only, pollable) holds the last line from the firmware that is not a command echo, for example `unit.shutdown` from the menu. `firmware` holds the firmware family and version, for example `mycroft 1.4.2`. `capabilities` lists the features of that firmware, the line limit and the baud rate. See [firmware.md](firmware.md).

`reset` (write only) pulses the Arduino RESET line for 100 ms, waits for the firmware banner and detects the firmware again. The driver checks the firmware: a `system.ping` every 10 s on the thalovant quiet line, or `system.version` after 30 s without a line from the stock firmware.

## Module parameters

| Parameter | Default | Use |
| :--- | :--- | :--- |
| `boot_animation` | 0 | at probe, eyes `breathe` and mouth `think` |
| `boot_color` | 0x0040ff | the first `pattern_color` |
| `boot_mouth` | random | with `boot_animation`: `random`, `think` or a name from `mouth_anims` |
| `boot_seed` | 0 | the seed of the boot mouth; 0 picks one at random |
| `reset_on_hang` | 1 | pulse the Arduino RESET (GPIO22) when the firmware does not answer at probe, or misses two keepalive checks |
| `watch_s` | 0 | thalovant 1.6: the face sleeps after this many seconds without a command; 0 never |
