# Boot and shutdown faces
<!-- agent-hint
covers: what the face shows from probe to power-off; the driver sets each face, with no userspace unit
source: driver/mark1-faceplate.c (boot_animation, mk1_boot_mouth, mk1_probe, mk1_shutdown)
generated: no
verify: grep -q 'static bool boot_animation = true;' driver/mark1-faceplate.c && grep -q '"mouth.text=%s"' driver/mark1-faceplate.c
see: protocol.md
-->

The driver shows a face from probe to power-off. No userspace unit sets a face.

| When | Eyes | Mouth |
| :--- | :--- | :--- |
| driver probe | `breathe` in `boot_color` (0040ff) | a mouth animation (`boot_mouth=random`) |
| userspace writes a pattern or a mouth | as written | as written |
| kernel shutdown, reboot or power-off | `solid` ffa000, brightness 255 to 20 in 10 steps of 0.2 s, then `off` | text `bye`, then `mouth.reset` |

The boot face stays until userspace, for example ovos-PHAL-plugin-mk1, writes a pattern. Write `reset` to `mouth` to stop the boot animation. Set `boot_animation=0` to start with a dark face.

The kernel cannot see the systemd boot targets, so the driver shows no boot progress.

The Arduino stays powered after the Pi stops. The shutdown hook makes sure that the face is dark at power-off. Module unload and unbind blank the face with no goodbye.

The kernel log names the boot mouth and its seed, for example `boot mouth game_of_life, rule 182, boot_seed=3279426544`. Add `mark1_faceplate.boot_seed=3279426544` to `cmdline.txt` to show that animation again. [animations.md](animations.md) lists the boot mouth choices.

---
[← Prev](animations.md) · [Home](index.md) · [Next →](protocol.md)
