# Python scripts with ovos-mark1-utils
<!-- agent-hint
covers: what ovos-mark1-utils offers, how its messages reach the faceplate, and how this path differs from the kernel driver
source: ovos-mark1-utils ovos_mark1/ (dev), ovos-PHAL-plugin-mk1 ovos_PHAL_plugin_mk1/__init__.py and driver.py (dev), driver/mark1-faceplate.c
generated: no
verify: test -f docs/patterns.md && grep -q 'DEVICE_ATTR_WO(mouth_icon)' driver/mark1-faceplate.c
see: patterns.md
-->

[ovos-mark1-utils](https://github.com/OpenVoiceOS/ovos-mark1-utils) is a Python library that draws on the Mark 1 face from a script. The library sends messages on the OVOS messagebus. It does not touch the hardware. This page tells you how the messages reach the faceplate, what this path costs compared with the sysfs attributes of the driver, and when you still want it.

## What the library offers

| Class | Use |
| :--- | :--- |
| `Mark1EnclosureAPI` | A subclass of `EnclosureAPI` from `ovos-bus-client`. It adds nothing. |
| `FaceplateGrid`, `BlackScreen` | An 8x32 pixel grid. `encode()` makes the Arduino image string. `display()` sends it to the mouth. `print()` draws it in the terminal. |
| `FacePlateAnimation` | A grid with an `animate()` method for each frame. `run()` calls it in a loop. |
| `ovos_mark1.faceplate.animations`, `cellular_automaton` | Ready animations, for example `ParticleBox` and `Rule110`. |
| `ovos_mark1.faceplate.icons` | Ready icon grids. |
| `Eyes`, `Eye`, `LeftEye`, `RightEye`, `EyePixel` | The 24 eye pixels with HSL colors, spins, blinks, fills and looks. |

The library has one runtime dependency, `ovos-bus-client`. The eye classes also use `ovos_utils` and `lingua_franca`. `EnclosureAPI` is deprecated in `ovos-bus-client`, so a script gets a `DeprecationWarning`.

## How a message reaches the hardware

The library never opens the UART or a sysfs file. The chain is:

1. The script calls `Mark1EnclosureAPI`, which emits a bus message.
2. `ovos-PHAL-plugin-mk1` receives the message in the PHAL service.
3. The plugin writes to the faceplate.

| Call | Bus message | Data |
| :--- | :--- | :--- |
| `FaceplateGrid.display()` | `enclosure.mouth.display` | `img_code`, `xOffset`, `yOffset`, `clearPrev` |
| `EyePixel.change_color()` | `enclosure.eyes.setpixel` | `idx`, `r`, `g`, `b` |
| `EyePixel.sync_color()` | `enclosure.eyes.rgb.get`, answered by `enclosure.eyes.rgb` | `pixels` |
| `Eyes` on, off, blink, look and spin | `enclosure.eyes.*` | See the plugin |

Step 3 depends on the plugin version:

- With the `serial` backend, the plugin opens `/dev/ttyAMA0` at 9600 baud and sends the firmware commands.
- With the `sysfs` backend, the plugin writes the attributes of this driver, for example `mouth_icon`. The default setting `"backend": "auto"` picks this backend when `/sys/bus/serial/drivers/mark1-faceplate/serial*-0` exists. The README of the plugin has the details.

## The driver and a serial-port program

The driver owns the UART. When it binds, the kernel does not make `/dev/ttyAMA0`. Two programs cannot both own the port:

- A plugin or script that opens `/dev/ttyAMA0` fails: `_init_serial` of the plugin raises, and the plugin does not start. A plugin with `"backend": "serial"` has the same result.
- The plugin with `"backend": "auto"` finds the driver and uses `sysfs`. Then `ovos-mark1-utils` works with no change, because the library only sees the bus.
- While the driver holds GPIO22, avrdude cannot flash the Arduino. See [pins.md](pins.md).

## Cost compared with the sysfs attributes

| Item | ovos-mark1-utils | Sysfs attributes |
| :--- | :--- | :--- |
| Needs OVOS | Yes: the messagebus and PHAL with the plugin must run | No |
| Before OVOS starts | Nothing: no boot or shutdown face | The driver draws them. See [faces.md](faces.md) |
| After OVOS stops | The face keeps its last state | The driver draws the goodbye face at shutdown |
| Hops | Script, bus, plugin, then the driver or the UART | Script, then the driver |
| Delay | The plugin waits 0.1 s before each `mouth.icon` write, and the eye helpers wait 0.05 s for each pixel | One write call |
| Software | Python, `ovos-bus-client`, `ovos_utils`, `lingua_franca`, the plugin | A shell |
| Animations | The script sends each frame as a new image over the bus | The driver runs `mouth_anim` itself. See [animations.md](animations.md) |

On the serial backend a long `mouth.icon` command is split in two and the plugin waits 0.25 s between the halves. The driver takes a line of any length.

## When to use it

- A script already runs on a machine with OVOS, and you want to draw your own grid or animation that the driver does not have.
- The script runs on another machine. The bus works over the network, and sysfs does not.
- You want the eye color of a pixel back. The plugin keeps it and answers `enclosure.eyes.rgb.get`.
- The skill or the tool already talks to the enclosure API of OVOS.

For a fixed pattern, a boot face or a shell script, write to the sysfs attributes. The driver has equivalents for the eye functions of the library. See [animations.md](animations.md).

---
[← Prev](audio.md) · [Home](index.md)
