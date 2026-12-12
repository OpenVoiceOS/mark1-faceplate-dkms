# Pins and overlay
<!-- agent-hint
covers: which pins and overlay lines the faceplate needs
source: driver/mark1-faceplate-overlay.dts
generated: no
verify: grep -q 'current-speed = <9600>' driver/mark1-faceplate-overlay.dts
see: audio.md
-->

This page lists the Pi pins of the faceplate link and the boot settings that give the PL011 UART to the driver.

| Signal | Pi pin | Use |
| :--- | :--- | :--- |
| GPIO14 TXD | 8 | Pi to Arduino RX |
| GPIO15 RXD | 10 | Arduino TX to Pi |
| GPIO22 | 15 | Arduino RESET, active low; an input with pull-up except during a reset pulse |

The PL011 (`uart0`) must own GPIO14 and GPIO15. Set these lines in `/boot/firmware/config.txt`:

```
dtparam=audio=off
enable_uart=1
dtoverlay=miniuart-bt
dtoverlay=mark1-faceplate
```

`install.sh` sets `dtparam=audio=off`, removes `dtoverlay=proto-codec` and adds `dtoverlay=mark1-faceplate`. `enable_uart` and `miniuart-bt` stay in `config.txt`: the firmware reads them before the kernel starts, to set the core clock and to move Bluetooth to the mini UART.

Remove `console=serial0,115200` from `/boot/firmware/cmdline.txt`.

The overlay `driver/mark1-faceplate-overlay.dts` adds a child node to `&uart0` with `compatible = "mycroft,mark1-faceplate"` and `current-speed = <9600>` and `reset-gpios = <&gpio 22 GPIO_ACTIVE_LOW>`, and sets a pull-up on GPIO22. The overlay also declares the sound card of [audio.md](audio.md). While the driver is bound it holds GPIO22, so avrdude cannot flash the Arduino; unbind or unload the driver first. When the driver binds, the kernel does not make `/dev/ttyAMA0`. The driver owns the UART.

---
[← Prev](firmware.md) · [Home](index.md) · [Next →](audio.md)
