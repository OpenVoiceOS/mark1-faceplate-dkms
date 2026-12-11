# Install

[Index](index.md)

## Requirements

- Raspberry Pi OS (Debian 13) with the headers of the running kernel in `/lib/modules/$(uname -r)/build`.
- The packages `dkms` and `device-tree-compiler`.
- The UART set up as in [pins.md](pins.md).

## Procedure

1. Copy the repository to the Pi.
2. Build the overlay as a normal user: `make -C driver mark1-faceplate.dtbo`.
3. Install as root: `sudo sh mark1-root.sh install`.
4. Reboot.
5. Make sure that the driver is bound: `ls /sys/bus/serial/drivers/mark1-faceplate/`.

`install.sh` and `uninstall.sh` are idempotent. `install.sh` adds the DKMS module, the overlay, the `dtoverlay` line, a udev rule that gives group `gpio` write access to the attributes, the helper `/usr/local/sbin/mark1-faceplate`, the module options in `/etc/modprobe.d/mark1-faceplate.conf` and three systemd units.

## Systemd units

| Unit | When | Face |
| :--- | :--- | :--- |
| `mark1-faceplate-boot.service` | before `sysinit.target` | eyes `solid` grey, then `breathe` blue; the mouth keeps the boot animation of the driver |
| `mark1-faceplate-up.service` | after `multi-user.target` | eyes `solid` grey, mouth reset (this stops the boot animation); only if the pattern is still `breathe` |
| `mark1-faceplate-shutdown.service` | at shutdown and reboot | eyes `breathe` amber, mouth text "goodbye" |

At power-off the driver turns the eyes off and clears the mouth.

## Test without install

`sudo sh mark1-root.sh load` applies the overlay at runtime and loads the module. `sudo sh mark1-root.sh unload` removes them. A runtime overlay on a UART that is already in use can fail. If it fails, use install and reboot.

## Remove

`sudo sh mark1-root.sh uninstall`, then reboot.
