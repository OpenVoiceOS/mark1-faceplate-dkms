# Serial protocol
<!-- agent-hint
covers: the serial protocol of the stock firmware and the cost of each command on the link
source: driver/mark1-faceplate.c (mk1_send, mk1_flush_frame); MycroftAI/enclosure-mark1 at 8f4dd29
generated: no
verify: grep -q 'ECHO_EXTRA	10' driver/mark1-faceplate.c && grep -q 'SET_ONE_MS	2' driver/mark1-faceplate.c
see: firmware.md
-->

The driver speaks the serial protocol of the Mark 1 Arduino firmware. This page lists the commands and the time that each one takes on the link.

Source: MycroftAI/enclosure-mark1 at commit 8f4dd29 (firmware 1.4.2).

## Line format

- 9600 baud, 8N1 (`src/enclosure.ino:77`).
- One command per line, `class.command[=param]`, ended by `\n` (`src/enclosure.ino:212-219`).
- The firmware echoes each command as `Command: <cmd>\r\n` (`src/enclosure.ino:221-222`).
- The firmware reads one command, then runs animations until the next byte comes (`src/enclosure.ino:238`).
- The serial RX buffer holds 64 bytes (`lib/MycroftMouth/MycroftMouth.cpp:182`).

## Commands to the faceplate

| Command | Effect | Source |
| :--- | :--- | :--- |
| `eyes.color=N` | N = 0xRRGGBB as a decimal number; all pixels, also the animation colour | `lib/EyesProcessor/EyesProcessor.cpp:38-40` |
| `eyes.set=I,N` | pixel I (0-23) to colour N; stops animations | `EyesProcessor.cpp:56-72`, `lib/MycroftEyes/MycroftEyes.cpp:68-76` |
| `eyes.fill=N`, `eyes.level=N`, `eyes.volume=N` | fill, brightness, volume ring | `EyesProcessor.cpp:41-49` |
| `eyes.spin`, `eyes.spin=MS` | spin forever, or for MS ms | `EyesProcessor.cpp:50-51, 85` |
| `eyes.on`, `eyes.off`, `eyes.reset` | | `EyesProcessor.cpp:52-55, 73` |
| `eyes.blink=S`, `narrow`, `widen`, `look`, `unlook` | S in `l r b u d c` | `EyesProcessor.cpp:75-118` |
| `mouth.reset`, `talk`, `faketalk`, `listen`, `think` | | `lib/MouthProcessor/MouthProcessor.cpp:20-37` |
| `mouth.text=STR` | scrolls text | `MouthProcessor.cpp:38-40` |
| `mouth.icon=...` | 2-colour image, split with `$` when long | `lib/MycroftMouth/MycroftMouth.cpp:179-325` |
| `mouth.viseme=N` | mouth shape 0-6 | `MouthProcessor.cpp:44-46` |
| `system.version` | replies `Mycroft Mark 1 v1.4.2` | `lib/ArduinoProcessor/ArduinoProcessor.cpp:37-38` |
| `system.reset`, `mute`, `unmute`, `blink=N` | | `ArduinoProcessor.cpp:29-36` |

`mouth.smile` is in `protocols.txt:29` but the firmware does not implement it (`MouthProcessor.cpp` has no `smile` case). The bare `version` command of `protocols.txt` matches no processor; the host sends `system.version`.

Pixels 0-11 are one eye and 12-23 the other (`MycroftEyes.cpp:102-121`). The firmware brightness starts at 30 (`MycroftEyes.cpp:50`).

## Lines from the faceplate

| Line | When | Source |
| :--- | :--- | :--- |
| `Mycroft Mark 1 v1.4.2 - Connected` | firmware start | `src/enclosure.ino:81` |
| `mycroft.stop` | short click of the button, at release | `src/enclosure.ino:198-205` |
| `volume.up`, `volume.down` | encoder step | `src/enclosure.ino:92-97` |
| `update` and a number | brightness change | `MycroftEyes.cpp:170-175` |
| `unit.reboot`, `unit.shutdown`, `unit.setwifi`, `unit.factory-reset`, `unit.enable-ssh`, ... | menu items | `protocols.txt:55-66` |

## Link budget

At 9600 baud 8N1 the link carries 960 bytes each second in each direction. The echo is 10 bytes longer than the command, and the firmware waits while its TX buffer is full. So a command of n bytes costs (n + 11) / 960 s. The driver adds the firmware work: 45 ms for `eyes.color` and `eyes.off` (24 pixel updates, each with a 1 ms delay, `MycroftEyes.cpp:112-115`) and 2 ms for `eyes.set`.

| Command | Bytes | Cost | Rate |
| :--- | :--- | :--- | :--- |
| `eyes.color=16711680` | 19 | 31 ms + 45 ms | 13 each second |
| `eyes.set=23,16711680` | 20 | 32 ms + 2 ms | 29 each second |

A frame of 24 different pixels takes 0.8 s. The driver sends at most one frame time (100 ms) of commands each frame and sends the rest in the next frames.

---
[← Prev](faces.md) · [Home](index.md) · [Next →](firmware.md)
