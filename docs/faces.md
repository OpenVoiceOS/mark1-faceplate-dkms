# Boot and shutdown faces
<!-- agent-hint
covers: what the face shows from probe to power-off; the driver sets each face, with no userspace unit
source: systemd/mark1-stage@.service, systemd/mark1-stage-ready.service, driver/mark1-faceplate.c (stage_store, boot_animation, mk1_boot_mouth, mk1_probe, mk1_shutdown)
generated: no
verify: grep -q 'static bool boot_animation = true;' driver/mark1-faceplate.c && grep -q 'DEVICE_ATTR_WO(stage)' driver/mark1-faceplate.c && test -f 'systemd/mark1-stage@.service' && grep -q '"mouth.text=%s"' driver/mark1-faceplate.c
see: protocol.md
-->

The driver draws every face from probe to power-off. A systemd unit only tells the driver which boot stage the system reached.

| When | Eyes | Mouth |
| :--- | :--- | :--- |
| driver probe | `breathe` in `boot_color` (0040ff) | a mouth animation (`boot_mouth=random`) |
| `stage` `local-fs` | `progress` 20 %, 0040ff on 000010, 1500 ms | not changed |
| `stage` `sysinit` | `progress` 40 % | not changed |
| `stage` `basic` | `progress` 55 % | not changed |
| `stage` `network-online` | `progress` 75 %, 00c0c0 | not changed |
| `stage` `multi-user` | `progress` 90 %, 00c0c0 | not changed |
| `stage` `ready` | `solid` 706569 | `reset`, which stops the boot animation |
| userspace writes a pattern or a mouth | as written | as written |
| kernel shutdown, reboot or power-off | `solid` ffa000, brightness 255 to 20 in 10 steps of 0.2 s, then `off` | text `bye`, then `mouth.reset` |

The attribute `stage` takes `local-fs`, `sysinit`, `basic`, `network-online`, `multi-user` or `ready`. A read gives the stage on screen. The driver queues the stages. Each stage stays on screen for at least 1.5 s, and the face only moves forward: a write of an earlier stage has no effect. The driver changes the face only while the pattern is `breathe` or `progress`. When OVOS has set another pattern, a stage leaves the face alone.

The template unit `mark1-stage@.service` writes its instance name to `/sys/bus/serial/devices/serial0-0/stage` after the target of the same name. `install.sh` makes each target want its instance. `mark1-stage-ready.service` writes `ready` after `multi-user.target`. The driver and these units need only the OS. A program such as ovos-PHAL-plugin-mk1 can change the face after boot, but the boot faces do not need it. Set `boot_animation=0` to start with a dark face.

The Arduino stays powered after the Pi stops. The shutdown hook makes sure that the face is dark at power-off. Module unload and unbind blank the face with no goodbye.

The kernel log names the boot mouth and its seed, for example `boot mouth game_of_life, rule 182, boot_seed=3279426544`. Add `mark1_faceplate.boot_seed=3279426544` to `cmdline.txt` to show that animation again. [animations.md](animations.md) lists the boot mouth choices.

## Integration

The unit `mark1-stage-ready.service` depends only on the OS. A systemd drop-in `mark1-stage-ready.service.d/*.conf` can delay `ready`, for example until a voice assistant is up. Without a drop-in, the signal of the OS applies.

```ini
# /etc/systemd/system/mark1-stage-ready.service.d/wait.conf
[Service]
ExecStartPre=/usr/local/bin/wait-for-assistant
```

---
[← Prev](animations.md) · [Home](index.md) · [Next →](protocol.md)
