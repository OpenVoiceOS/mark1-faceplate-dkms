# Boot, idle and shutdown faces
<!-- agent-hint
covers: what the face shows from probe to power-off, and which unit sets each face
source: systemd/mark1-faceplate, systemd/*.service, driver/mark1-faceplate.c (mk1_boot_mouth, mk1_shutdown)
generated: no
verify: for s in boot local-fs sysinit basic network-online multi-user up shutdown; do grep -q "	$s)\|^			$s)" systemd/mark1-faceplate || exit 1; done
see: protocol.md
-->

The face shows the state of the system from the first second of boot to power-off. This page lists each face and the unit that sets it.

## Example

```
$ mark1-faceplate stage network-online
$ cat /sys/bus/serial/drivers/mark1-faceplate/serial0-0/pattern_value
75
```

## Faces in order

```mermaid
flowchart LR
  probe["driver probe: eyes breathe blue, mouth random automaton"] --> boot["boot unit: breathe blue"]
  boot --> stages["stage units: eyes progress 20..90 %"]
  stages --> up["up unit: eyes solid grey, mouth clear"]
  up --> ovos["OVOS takes the face"]
  ovos --> shut["shutdown unit: mouth 'bye', eyes fade out"]
  shut --> off["driver shutdown hook: eyes off, mouth clear"]
```

| When | Set by | Eyes | Mouth |
| :--- | :--- | :--- | :--- |
| driver probe | module (`boot_animation=1`) | `breathe` in `boot_color` | a random cellular automaton (`boot_mouth=random`) |
| before `local-fs.target` | `mark1-faceplate-boot.service` | `breathe` 0040ff, 3000 ms | not changed |
| after `local-fs.target` | `mark1-faceplate-stage@local-fs.service` | `progress` 20 %, 0040ff on 000010 | not changed |
| after `sysinit.target` | `mark1-faceplate-stage@sysinit.service` | `progress` 40 % | not changed |
| after `basic.target` | `mark1-faceplate-stage@basic.service` | `progress` 55 % | not changed |
| after `network-online.target` | `mark1-faceplate-stage@network-online.service` | `progress` 75 %, 00c0c0 | not changed |
| after `multi-user.target` | `mark1-faceplate-stage@multi-user.service` | `progress` 90 %, 00c0c0 | not changed |
| after the multi-user stage | `mark1-faceplate-up.service` | `solid` 706569 | `reset`, which stops the boot animation |
| shutdown or reboot starts | `mark1-faceplate-shutdown.service` | `solid` ffa000, brightness 255 to 0 in 10 steps of 0.2 s, then `off` | text `bye`, then `reset` |
| kernel shutdown | driver `shutdown` hook | `eyes.off` | `mouth.reset` |

A stage unit and the up unit change the face only while the pattern is `breathe` or `progress`. When OVOS has set another pattern, they leave the face alone.

The Arduino stays powered after the Pi stops. The driver shutdown hook makes sure that the face is dark at power-off.

The kernel log names the boot mouth and its seed, for example `boot mouth game_of_life, rule 182, boot_seed=3279426544`. Set `boot_seed` in `/etc/modprobe.d/mark1-faceplate.conf` to show that animation again. [animations.md](animations.md) lists the boot mouth choices.

## Helper

`/usr/local/sbin/mark1-faceplate` waits up to 10 s for the driver, then writes the attributes.

| Command | Effect |
| :--- | :--- |
| `mark1-faceplate PATTERN [RRGGBB [PERIOD_MS [VALUE [RRGGBB2]]]]` | sets an eye pattern |
| `mark1-faceplate mouth MODE`, `text TEXT`, `anim NAME`, `icon NAME` | sets the mouth |
| `mark1-faceplate stage NAME` | shows the face of a stage from the table above: `boot`, a target name, `up` or `shutdown` |
| `mark1-faceplate pixeltest` | shows all pixels white, red, green and blue, then each pixel alone |

---
[← Prev](animations.md) · [Home](index.md) · [Next →](protocol.md)
