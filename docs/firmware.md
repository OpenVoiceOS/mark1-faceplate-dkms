# Firmware
<!-- agent-hint
covers: which firmware versions the driver detects and what it uses from each
source: driver/mark1-faceplate.c (mk1_pick_fw, fw_stock, fw_thalovant_*)
generated: no
verify: grep -q 'fw_stock = { "mycroft", 0, 63, 45 }' driver/mark1-faceplate.c
see: pins.md
-->

The driver works with the stock Mycroft firmware and with the thalovant firmware. This page tells how it finds the firmware and which features it uses.

At probe the driver sends `system.version` at 9600 baud and reads the answer `Mycroft Mark 1 v<version>`. The version selects a firmware table. An unknown version, or no answer in 1.5 s, selects the stock table, and the driver writes the version to the kernel log.

| Version | Table | Source |
| :--- | :--- | :--- |
| 1.4.2 and earlier | `mycroft` (stock) | [MycroftAI/enclosure-mark1](https://github.com/MycroftAI/enclosure-mark1), Apache-2.0, Copyright 2017 Mycroft AI, Inc. |
| 1.4.3 | `thalovant`, `mic_mute` only | [thalovant/thalovant-devices](https://github.com/thalovant/thalovant-devices) `firmware/mark1`, Apache-2.0 |
| 1.5.x | `thalovant` | same |
| 1.6 and later | `thalovant` with 1.6 features | same |

## Features

| Feature | Stock | Thalovant | Driver use |
| :--- | :--- | :--- | :--- |
| Line rate | 9600 | 9600 at start, 19200 on request | switches to 19200 |
| Answer to each command | echo `Command: <cmd>` | `ok <n>` after `system.echo=0` | quiet answers |
| Longest line | 63 characters | 95 characters | `mouth_text` limit |
| Time to change all eye pixels | about 45 ms | about 1 ms | link budget |
| `eyes.pulse=<rgb>,<ms>` | no | yes | `pulse`, `breathe` |
| `eyes.flash=<rgb>,<ms>` | no | yes | `strobe` (half the period lit) |
| `eyes.fade=<ms>` | no | 1.6 | `solid` colour changes fade over `pattern_period_ms` / 10, at most 2000 ms |
| `mouth.level=1..16` | no | yes | follows `pattern_brightness` |
| `mouth.lips`, `mouth.speed` | no | 1.6 | `mouth_lips`, `mouth_speed` |
| `system.watch=<s>` | no | 1.6 | `watch_s` module parameter |
| Knob hold | menu after 2 s | `mic.mute.toggle` after 3 s, menu after 7 s | `KEY_MICMUTE` |

## Keepalive

The thalovant firmware goes back to 9600 baud with the echo after 15 s without a command that it knows. The driver sends `system.ping` every 10 s. After two pings without an answer, it detects the firmware again and sends the current pattern again.

When the driver unbinds or the system stops, it sends `system.echo=1` and `system.baud=9600`, so that other programs find the stock line settings at once.

## Link budget

| Firmware | Cost of a command of n characters | `eyes.set=23,16711680` |
| :--- | :--- | :--- |
| Stock | (n + 11) / 960 s, because the echo is longer than the command | 32 ms + 2 ms |
| Thalovant, quiet, 19200 | (n + 1) / 1920 s | 11 ms + 2 ms |

---
[← Prev](protocol.md) · [Home](index.md) · [Next →](pins.md)
