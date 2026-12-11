# Mouth animations

[Index](index.md)

The icons and animations are ported from [OpenVoiceOS/ovos-mark1-utils](https://github.com/OpenVoiceOS/ovos-mark1-utils) (`ovos_mark1/faceplate`, Apache-2.0) to integer kernel code.

## Framebuffer

The driver keeps a 32x8 picture of the mouth. `mouth_frame` reads and writes it as 64 hex digits: 32 columns from the left, one byte each, bit 0 is the top row, 1 is lit.

```
echo 0102040810204080804020100804020101020408102040808040201008040201 > mouth_frame
```

The driver sends a picture only when it differs from the picture on the mouth. It sends it as one `mouth.icon` command of 77 characters. The stock firmware takes at most 60 characters of an icon line, so on the stock firmware the driver splits the command in two lines joined with `$`.

## Icons

`echo heart > mouth_icon` shows a 32x8 icon from the table: `music plus heart hollow_heart skull dead_fish info arrow_left warning cross space_invader1 space_invader2 space_invader3 space_invader4 boat sunny partly_cloudy cloudy light_rain rain storm snow wind`.

## Animations

`mouth_anims` lists the names. Write a name to `mouth_anim` to start an animation, and `none` to stop it. A write to `mouth`, `mouth_text`, `mouth_lips` or a raw `mouth_icon` also stops it.

| Name | Frame |
| :--- | :--- |
| `hscroll`, `vscroll` | moves the shown picture one column right, or one row down, with wrap |
| `leftright`, `updown`, `collision_box` | moves the shown picture and turns at the edges |
| `square_wave` | a square wave that moves right |
| `stray_dot` | one dot that bounces off the edges |
| `falling_dots` | up to 10 dots that fall from the top |
| `particle_box` | 5 dots that bounce off the edges (the dots do not hit each other) |
| `particle_shooter` | a shooter at the left edge fires dots to the right |
| `game_of_life` | Conway's game of life; random cells again when the board dies or stops changing for 20 frames |
| `langtons_ant` | Langton's ant on a torus from a random start |
| `langtons_oscillator`, `langtons_trail` | two ants in the centre; `langtons_trail` has one reversed ant |
| `elementary_automaton` | the Wolfram rule in `mouth_anim_rule` (0 to 255, default 90); each row enters at the bottom |

`mouth_anim_period_ms` (40 to 5000, default 300) sets the time between frames. The driver uses the longer of this and the time the link needs for one frame.

## Frame rate limits

| Firmware | Bytes on the line for one frame | Shortest frame time |
| :--- | :--- | :--- |
| Stock, 9600 baud, echo | 2 lines of 33 and 59 bytes, and 2 echoes 10 bytes longer: 112 bytes | 117 ms + 10 ms render = 127 ms |
| Thalovant, 19200 baud, quiet | 1 line of 78 bytes | 41 ms + 10 ms render = 51 ms |

The 10 ms render time is an estimate for the HT1632 redraw. The eye patterns share the same link, so a mouth animation slows the eye patterns that send `eyes.set`.

## Boot mouth

With `boot_animation=1` the driver starts a mouth animation at probe, before userspace. The parameter `boot_mouth` selects it:

- `random` (default): one of `game_of_life`, `elementary_automaton` with a rule from 30, 45, 73, 90, 105, 110, 150, 182, or `langtons_ant`.
- `think`: the firmware `mouth.think`.
- a name from `mouth_anims`.

The kernel log names the animation, the rule and the seed, for example `boot mouth elementary_automaton, rule 110, boot_seed=1234`. Set `boot_seed` in `/etc/modprobe.d/mark1-faceplate.conf` to show that animation again. `mark1-faceplate-up.service` writes `reset` to `mouth`, which stops the animation.

## Eyes

The eye functions of ovos-mark1-utils map onto the patterns that exist:

| ovos-mark1-utils | Driver |
| :--- | :--- |
| `hue_spin` | `rainbow` |
| `saturation_spin` | `gradient` with `pattern_color2` = `ffffff` |
| `luminance_spin` | `gradient` with `pattern_color2` = `000000` |
| `blink_once` of one eye | `echo "blink l" > eyes` or `"blink r"` |

The firmware side `r` is pixels 0 to 11 and side `l` is pixels 12 to 23 (`MycroftEyes.cpp:102-121`). ovos-mark1-utils calls pixels 0 to 11 the left eye, which is the left eye as seen from the front. `mark1-faceplate pixeltest` shows which ring has pixel 0.
