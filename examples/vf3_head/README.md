# vf3_head

Akira's head from Virtua Fighter 3 alone on the screen: the bench for the face
used by [`vf3_fight`](../vf3_fight). Every face is a VDP1 distorted sprite with
its own 16-colour texture, CLUT and Gouraud shading.

| Level | Faces | What it is |
|---|---|---|
| `ORIGINAL` | 558 | the arcade's own polygons, paired into quads |
| `MEDIUM` | 399 | skin, headband and the hair under it reduced |
| `FIGHT` | 202 | the polygons `vf3_fight` draws, with larger textures than there |
| `RING` | 202 | the same at the size of the fight, with textures made for it |

The builder is `vf3_fight/head.py`, shared by both examples. The eyes, nose,
mouth and the rim behind the jaw resist the reduction; the hair sheets, modelled
once per side in the arcade, are drawn once and two-sided.

| Button | Action |
|---|---|
| Left / Right | turn |
| Up / Down | tilt |
| L / R | closer / farther, down to the size of the fight |
| A | next level |
| X | 320x224, 640x224 or 640x448 |
| Y | one head or nine, about the faces of two fighters |
| B | turn by itself, on or off |
| Start | front view, usual size |

The textures hold one texel per dot covered at the usual size. Each eyeball is
one quad instead of forty triangles of two dots. The painter's order is nudged
per piece: the nape and the eyes before the collar and lids, the headband after the hair.

## High resolution

In the 640-wide modes a VDP1 dot is a code of one 256-colour palette, so RGB
colours and Gouraud shading are gone. The converter picks 120 colours for the
head and writes five tables of codes per texture, one per level of light; the
program chooses one per face. The rest of the palette is left for a body.

640x448 is double-density interlace: the library draws the list again for each
field, so the extra lines are real detail even below 60 frames per second.
At the size of the fight that is what makes the eyes and the mouth readable.
Nine heads run at 10 to 11 fps on Mednafen and 13 to 15 on Ymir in all three
modes: this program is limited by the CPU, and heads cover few dots. It does not
show what the larger area of whole fighters costs. Not tested on a console.

## Data

No game data is included. Run `vf3_fight`'s extractor first, then:

```sh
python examples/vf3_head/prepare.py
```
