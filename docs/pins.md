# Pins and overlay

[Index](index.md)

| Signal | Pi pin | Use |
| :--- | :--- | :--- |
| GPIO14 TXD | 8 | Pi to Arduino RX |
| GPIO15 RXD | 10 | Arduino TX to Pi |

The PL011 (`uart0`) must own GPIO14 and GPIO15. Set these lines in `/boot/firmware/config.txt`:

```
enable_uart=1
dtoverlay=miniuart-bt
dtoverlay=mark1-faceplate
```

Remove `console=serial0,115200` from `/boot/firmware/cmdline.txt`.

The overlay `driver/mark1-faceplate-overlay.dts` adds a child node to `&uart0` with `compatible = "mycroft,mark1-faceplate"` and `current-speed = <9600>`. When the driver binds, the kernel does not make `/dev/ttyAMA0`. The driver owns the UART.
