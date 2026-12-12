# mark1-faceplate documents
<!-- agent-hint
covers: the reading order of the documents and the main numbers of the driver
source: driver/mark1-faceplate.c
generated: no
verify: for f in install patterns animations faces protocol firmware pins audio mark1-utils; do test -f docs/$f.md || exit 1; done
see: install.md
-->

The package gives Linux control of the Mycroft Mark 1 face (two eye rings, the 8x32 mouth and the top button) and of its WM8731 sound card. The kernel does all of the hardware setup.

On the stock firmware the link carries about 7 full mouth pictures each second: 112 bytes at 9600 baud for each one. [animations.md](animations.md) has the measured rate of each animation.

## Quickstart

```
cd /sys/bus/serial/drivers/mark1-faceplate/serial0-0
echo rainbow > pattern
echo game_of_life > mouth_anim
cat stats
```

## Pages in reading order

| Page | What you get |
| :--- | :--- |
| [install.md](install.md) | Install, test and remove the driver, and the root steps |
| [patterns.md](patterns.md) | Every sysfs attribute, module parameter and input event |
| [animations.md](animations.md) | The mouth framebuffer, icons, animations, their frame rates and the boot mouth |
| [faces.md](faces.md) | The boot and shutdown faces that the driver shows |
| [protocol.md](protocol.md) | The serial protocol of the firmware and the cost of each command |
| [firmware.md](firmware.md) | The firmware families and what the driver uses from each |
| [pins.md](pins.md) | The UART pins and the device tree overlay |
| [audio.md](audio.md) | The WM8731 codec driver, its two controls and the conflict with ovos-i2csound |
| [mark1-utils.md](mark1-utils.md) | Python scripts over the messagebus with ovos-mark1-utils, and how they compare with the sysfs attributes |
