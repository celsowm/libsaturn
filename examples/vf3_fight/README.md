# vf3_fight

Akira (port 1) and Wolf over the VF3 Lion stage, animated with the game's own
motion clips.

- The fight runs at 704x448 interlaced.
- Each vertex hangs from one of the 18 bones of the retail pose solver. The
  extractor loads all 13 skin meshes that bridge the joints.
- The fighters use textured VDP1 quads. The 8-bit framebuffer uses a shared palette of 250 fighter
  colours. Each SH-2 poses one fighter and selects one of six brightness
  tables per face. The faces go through the library's `scene3d_faces` queue
  as compiled materials. Earlier measurements showed 30 fps on Ymir and
  29 to 30 fps on Mednafen. Hardware testing is pending.
- Interlace shows two fields per picture, so fast limbs show combed edges in
  a still capture. The stage maps use their own coordinate scale.
- `head.py` builds the heads from the original polygons. The eyes,
  nose and mouth resist the reduction, each eyeball becomes one quad, and the
  hair sheets are drawn once, two-sided, without the inner crown. The painter
  uses a depth offset to keep the headband over the hair and the eyes visible.
  [`vf3_head`](../vf3_head) shows the head up close.
- The belt tails, the back flap of the jacket and the headband tails are the
  original pieces, placed from the two captures the extractor reads. They are
  rigid on their bone: there is no cloth simulation. The headband tails are
  laid on the back so they do not hang through the torso. The front flap is
  left out.
- The HUD uses VDP1 sprites for the life bars, clock, names and round markers.
  The 4-bit patterns use lookup tables of sprite palette codes, including
  green and gold at 252 and 253.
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
- RBG0 draws the platform in perspective below the horizon. Flipped names
  mirror one quarter of the floor across both axes.
- NBG0 shows the hall, including the columns, arches, upper gallery and
  vault, in a 2048-dot panorama. NBG1 draws the platform posts and chains.
  Both layers share one bank of 4096 characters.
- The rail moves with the platform as the camera turns. Its projected ends
  determine the horizontal scale, and vertical cell scroll aligns its base
  with the floor. Each visible rail uses a single scale, so the posts can
  stretch at grazing angles.
- The camera is 1.20 m above the platform and stays at least 4.15 m from
  the midpoint between the fighters.
- The camera keeps the fighters side by side: it orbits when one sidesteps,
  closes in as they meet and backs off as they part.
- The platform's low steps are painted, not raised.
- Movement, hit detection and the CPU opponent are simple stand-ins, not the
  VF3 rules.

## Match rules

Each fighter starts with 100 life. A punch takes 10 and a kick takes 15.
Guarding blocks both. The bar turns red at 20 life or below.

The round ends on a knockout or after 30 seconds. The fighter with more life
at the end earns a gold marker. A draw awards neither fighter a marker.
The result stays up for two seconds and the next round starts after five. The first fighter to earn three
markers wins the match, then both scores reset.

On a knockout the loser falls with the game's own clip, and the face changes
as it starts: the one the game's motion data selects (head slot 14), eyes shut
and teeth bared. From the ring's side a head is some 30 dots, so once the fall
has landed a panel under the loser's life bar shows it from the front. The
panel costs the demo a field now and then while it is up (Ymir).

## Controls

| Button | Action |
|---|---|
| Left / Right | Walk |
| Up / Down | Sidestep |
| A / B / C | Punch / kick / guard |

Any button on a pad in port 2 takes the second fighter from the CPU.

## Data

`generated/` is built from data you own and is never committed. First build the
extractor against the vf3 decompilation's host libraries (SDL3 installed; `D` is
the decomp directory):

```
cmake -S $D -B $D/build -DCMAKE_BUILD_TYPE=Release
cmake --build $D/build --target vf3nativeview vf3nativegame vf3assetpack
cc -O2 -I$D/src -I$D/src/native -I$D/src/media $(pkg-config --cflags sdl3) \
    examples/vf3_fight/host/extract_fighter.c -o extract_fighter \
    $D/build/libvf3nativeview.a $D/build/libvf3nativegame.a \
    $D/build/libvf3assetpack.a $(pkg-config --libs sdl3) -lm
```

With GNU ld, put the three libraries between `-Wl,--start-group` and
`-Wl,--end-group`. On Windows (MSYS2 UCRT64) also add
`-ld3d11 -ld3dcompiler -ldxguid`.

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

Regenerate both fighter files with `prepare.py --fighter-only` when upgrading
from the two-resolution build, and run `extract_fighter` again when upgrading
from a build without the knockout or the win pose. The `VF3K` header stores one
texture per face, two more for the shut eyelids, and one set of vertex positions
and depth offsets per fighter. Faces and vertices are ordered so that the
standing fighter, the knocked-out one and the knocked-out head are each one run
of them (see `fighter_data.h`).

The winner of a round finishes the move and takes a win pose, which closes the
eyes where the game's own events for that motion say (Akira's `0x8e2`, Wolf's
`0x9fb`): the two eyeball faces are then drawn with the shut eyelids. The retail
image has no blink timer, so nobody blinks while fighting. The game draws one of
six win motions at random; the demo plays the one of the six that closes the
eyes. The game's four eyelid stages are two here, open and shut, and from the
fight camera the eyes are only a dot or two.

Akira's head band is rebuilt as a ring round the head (`ring` in `head.py`),
because reducing its triangles broke it open.

Each fighter is one file on the disc (`P1.BIN`, `P2.BIN`, see
`fighter_data.h`), loaded at boot into the RAM cartridge, which the demo
requires (the 4 MiB one: `ss.cart extram4` in Mednafen); the motion frames are
read from there and what is read for each vertex and face is copied to High Work
RAM. So that both fit in VDP1 VRAM, faces of a like look
share a 15-colour table: 256 tables a fighter.

Wolf wears his hat and long hair, which the extractor places from the same
capture of the retail opening as Akira's loose pieces. The hat is rebuilt from
the original's measures (an eight-sided brim, crown and top): reduced to so few
triangles, the original brim tore and left a cap. The head faces under the
hat are dropped, and the hair is laid on the back like the head band's ends.

The floor shadows are smaller in 704 x 448: with the hat, the larger ones kept
the VDP1 from finishing its list in one field. Mednafen shows the missing
sprites at the end of the list.

A reduced face can point away from the eye where the surface it replaces did
not, and culled there it leaves a hole. The converter draws every motion from
eight sides, winds each face as it is mostly seen, and marks for drawing from
both sides the faces that culling would still turn into holes. Akira's head band
ends in four loose squares that the game animates; here they are joined into one
ribbon and laid on the back.

## Checking the result

    python examples/vf3_fight/host/compare.py wolf --clip 9 --frames 0,40 --out wolf.png
    python harness/scripts/ymir_shots.py vf3_fight --ram-cart 4m \
        --pad harness/scripts/vf3_fight_win.pad --shots 500 1000 1450 --out shots

The first draws the converted fighter beside the game's model in the same pose.
The second runs the disc in the Ymir probe, takes screenshots and measures the
frame rate; `vf3_fight_win.pad` has Akira win the round and `vf3_fight_lose.pad`
has him lose it.

## Music

Lion's stage theme plays as CD audio (track 2 of a mixed-mode disc). It is
optional: without `generated/lion.wav` the disc is data only and silent.

```
python examples/vf3_fight/prepare_music.py <decomp dir>
./build-example.ps1 vf3_fight
```

The decomp picks the track as the game does: by the stage, from the tables in
`1ST_READ.BIN`. Lion's stage plays `BGM_ITO3.BIN`, not `BGM_LEON.BIN`. The
script needs a host `gcc` and the decomp's `tools/vf3music.c`. It renders the
intro and three passes of the loop (197 s); the CD block repeats that track, so
the intro comes back once per repeat, after a seek. The player's DSP reverb is
not rendered, and the decomp has validated the player only on its opening track.

Why CD audio rather than sequenced playback on the SCSP (what the SM64 DS port
does): the samples would have to fit the 512 KiB of Sound RAM. CD audio costs the
SH-2s nothing during the fight. The price: the drive cannot read data while the
music plays, which matters if fighters or stages are ever loaded mid-fight.

The sound recorded from Ymir and Mednafen matched the rendered file in the
earlier mixed-mode build. Hardware testing is pending.

