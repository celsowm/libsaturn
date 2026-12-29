# vf3_fight

Akira (port 1) and Wolf over the VF3 Lion stage, animated with the game's own
motion clips.

- It starts at 704x448 interlaced; X switches to 320x224 and back, to compare.
- Each vertex hangs from one of the 18 bones of the retail pose solver. The
  extractor loads all 13 skin meshes that bridge the joints.
- Akira is 941 textured VDP1 quads and Wolf 838 (triangles are paired into
  real quads). At 320x224 they have per-vertex Gouraud lighting. The hi-res
  framebuffer holds only 8-bit palette codes and has no Gouraud, so at 704x448
  both fighters share 250 colours and each face picks one of six brightness
  tables: the light is flat per face. Each SH-2 poses one fighter
  and writes its shading tables; the faces go through the library's
  `scene3d_faces` queue as compiled materials. Both modes hold 30 fps on Ymir;
  704x448 runs at 29 to 30 fps on Mednafen. Not measured on hardware.
- Interlace shows two fields per picture, so fast limbs show combed edges in
  a still capture. The stage pictures keep their 320x224 detail.
- The head is 202 quads built by `head.py` from the original polygons: the eyes,
  nose and mouth resist the reduction, each eyeball becomes one quad, and the
  hair sheets are drawn once, two-sided, without the inner crown. `fighter_behind` offsets a corner's
  depth for the painter only, so the headband stays over the hair and the eyes,
  two dots tall here, are not covered by the lids. [`vf3_head`](../vf3_head) shows it up close.
- The belt tails, the back flap of the jacket and the headband tails are the
  original pieces, placed from the two captures the extractor reads. They are
  rigid on their bone: there is no cloth simulation. The headband tails are
  laid on the back so they do not hang through the torso. The front flap is
  left out.
- In 704x448 the VDP1 has one field to draw the whole list. Over that, the end
  of the list is lost: the HUD disappears and near limbs break up. Mednafen
  models this and Ymir does not, so check new geometry in Mednafen. The fighter
  shadows are smaller in this mode for the same reason.
- The chest keeps all its triangles: in 704x448 a face has one light, and the
  reduced chest was a flat plate. The line between the pectorals and under each
  one is painted into the textures, as the original's lines are too faint to
  survive a tile of a few texels.
- The original head meshes are left out of the body: drawn as well, they show
  through the head as noise.
- The arena is drawn by the VDP2, so it costs the CPU nothing per dot. RBG0
  shows two planes in perspective: rotation parameter set A is the floor and
  set B the ceiling, and the flag of each line's coefficient picks one, B from
  the horizon up. Each is baked as one quarter and mirrored by flipped names;
  the ceiling repeats two panes of the skylight along its length.
- The ceiling uses the stage's own skylight and coffers, but hangs 4.45 m above
  the floor instead of 12 to 19 m, where this camera would never see it.
- NBG0 holds a 2048-dot turn of the hall, ray cast from the stage's own
  triangles, scrolled with the camera and enlarged as it nears the edge.
- The camera keeps the fighters side by side: it orbits when one sidesteps,
  closes in as they meet and backs off as they part.
- The platform's low steps are painted, not raised, and the hall is a picture
  without parallax between its near and far parts.
- Movement, hit detection and the CPU opponent are simple stand-ins, not the
  VF3 rules.

## Controls

| Button | Action |
|---|---|
| Left / Right | Walk |
| Up / Down | Sidestep |
| A / B / C | Punch / kick / guard |
| X | 704x448 / 320x224 |

Any button on a pad in port 2 takes the second fighter from the CPU.

## Data

`generated/` is built from data you own and is never committed. First build the
extractor against the vf3 decompilation's host libraries (MSYS2 UCRT64 shell,
SDL3 installed; `D` is the decomp directory with its `build/` done):

```
gcc -O2 -I$D/src -I$D/src/native -I$D/src/media \
    examples/vf3_fight/host/extract_fighter.c -o extract_fighter.exe \
    -Wl,--start-group $D/build/libvf3nativeview.a $D/build/libvf3nativegame.a \
    $D/build/libvf3nativedisplay.a $D/build/libvf3core.a $D/build/libvf3assetpack.a \
    -Wl,--end-group $(pkg-config --static --libs sdl3) -ld3d11 -ld3dcompiler -ldxguid -lm
```

The decomp's libraries must be as new as its headers: a stale one links, but
writes every motion frame with the same pose.

Run it once per fighter (`extract_fighter <decomp dir> <output dir> akira`,
then `wolf`), and give both directories to the converter:

```
python examples/vf3_fight/prepare.py <vf3 gamedata dir> akira=<dir> wolf=<dir>
./build-example.ps1 vf3_fight
```

### Fighters

The extractor knows `akira` and `wolf` (costume `WO2`). What differs between
them is one row of the `fighters` table in `host/extract_fighter.c`: model and
motion files, the decomp's part table, hands, seams, cloth panels and loose
pieces. A new fighter needs that row plus a part table from the decomp.

The converter has its own table, `FIGHTERS` in `prepare.py` (and a head table
in `head.py`): triangle budgets per body part, head keys and budgets, and
colour fixes. The first fighter named plays on port 1.

Each fighter is one file on the disc (`P1.BIN`, `P2.BIN`, see
`fighter_data.h`), loaded into Low Work RAM at boot; what is read every frame is
copied to High Work RAM. So that both fit in VDP1 VRAM, faces of a like look
share a 15-colour table: 256 tables a fighter.

Wolf wears his hat and long hair, which the extractor places from the same
capture of the retail opening as Akira's loose pieces. The hat is rebuilt from
the original's measures (an eight-sided brim, crown and top): reduced to so few
triangles, the original brim tore and left a cap. The head faces under the
hat are dropped, and the hair is laid on the back like the head band's ends.

The floor shadows are smaller in 704 x 448: with the hat, the larger ones kept
the VDP1 from finishing its list in one field (only Mednafen shows it, as a
footer cut short).

## Music

Lion's stage theme plays as CD audio (track 2 of a mixed-mode disc). It is
optional: without `generated/lion.wav` the disc is data only and silent.

```
python examples/vf3_fight/prepare_music.py <decomp dir>
./build-example.ps1 vf3_fight
```

The decomp directory holds `src/` and `extract/gamedata/BGM_LEON.BIN`; the
script needs a host `gcc`. It renders the intro and three passes of the loop
(152 s) with the decomp's player; the CD block repeats that track, so the intro
comes back once per repeat, after a seek. The player's DSP reverb is not
rendered, and the decomp has validated the player only on its opening track.

Why CD audio rather than sequenced playback on the SCSP (what the SM64 DS port
does): the theme's 36 samples are about 686 KiB as PCM8, more than the 512 KiB
of Sound RAM, so they would have to be cut down in quality. CD audio costs the
SH-2s nothing during the fight. The price: the drive cannot read data while the
music plays, which matters if fighters or stages are ever loaded mid-fight.

Checked: the sound recorded from Ymir and from Mednafen matches the rendered
file, and it keeps playing across X (the resolution switch). Not tested on a
Saturn.

