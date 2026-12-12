# Install
<!-- agent-hint
covers: how to install, test and remove the driver on a Mark 1
source: driver/install.sh, driver/uninstall.sh, mark1-root.sh
generated: no
verify: for s in deps load unload install reload journal uninstall; do grep -q "	$s)" mark1-root.sh || exit 1; done
see: patterns.md
-->

This page tells you how to put the drivers, the overlay and the udev rule on a Mark 1.

## Example

```
$ ls /sys/bus/serial/drivers/mark1-faceplate/
bind  serial0-0  uevent  unbind
$ cat /sys/bus/serial/drivers/mark1-faceplate/serial0-0/firmware
mycroft 1.4.2
```

## Requirements

- Raspberry Pi OS (Debian 13) with the headers of the running kernel in `/lib/modules/$(uname -r)/build`.
- The packages `dkms` and `device-tree-compiler`. `mark1-root.sh deps` installs them.
- The UART set up as in [pins.md](pins.md).

## Procedure

1. Copy the repository to the Pi.
2. As root, run `sh mark1-root.sh install`.
3. Reboot.
4. Make sure that the driver is bound: `ls /sys/bus/serial/drivers/mark1-faceplate/`.

`install.sh` puts these items on the system:

- The DKMS modules `mark1-faceplate` and `mark1-audio`. DKMS builds them again for each kernel that apt installs.
- The overlay `mark1-faceplate.dtbo` and the `config.txt` lines of [pins.md](pins.md).
- The unit `mark1-stage@.service` and its target wants, for the boot stages of [faces.md](faces.md).
- The unit `mark1-stage-ready.service`. `install.sh` enables it. It tells the driver that the boot is complete.
- The udev rule `99-mark1-faceplate.rules`. It gives group `gpio` write access to the attributes. The kernel cannot give a sysfs file to a group, so this rule stays in userspace.

`install.sh` first removes the files of earlier versions: the face units `mark1-faceplate-*.service`, the helper `mark1-faceplate`, the mixer script `mark1-audio`, its udev rule, `/etc/asound.conf` and `/etc/modprobe.d/mark1-faceplate.conf`.

`install.sh` and `uninstall.sh` can run again on an installed system.

## Root steps

`mark1-root.sh` holds each step that needs root. Run it as root from the repository.

| Step | Effect |
| :--- | :--- |
| `deps` | installs `dkms`, `device-tree-compiler`, `alsa-utils` and the kernel headers |
| `install` | builds the overlay, then runs `driver/install.sh` |
| `reload` | runs `install.sh`, then unloads and loads the module, so the new `mark1_faceplate` build runs without a reboot. The module `mark1-audio` does not reload: a new build of it needs a reboot |
| `journal` | keeps the journal on disk, so that `journalctl -b -1` shows the last shutdown |
| `load`, `unload` | applies the overlay at runtime and loads the module from `driver/`, without install |
| `uninstall` | runs `driver/uninstall.sh` |

A runtime overlay on a UART that is in use can fail. If `load` fails, use `install` and reboot.

## Remove

Run `sh mark1-root.sh uninstall` as root, then reboot. For the stock codec driver, add `dtoverlay=proto-codec` to `config.txt`.

---
[Home](index.md) · [Next →](patterns.md)
