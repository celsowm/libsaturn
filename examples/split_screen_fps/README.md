# Split-screen first-person duel

Two players hunt each other in a small arena, each with a view of their own,
one above the other on a 640x224 screen. Three hits take a player out, who
comes back in the corner farthest from the rival; the first to score five wins.
A bot plays the lower view until somebody presses a button on pad 2.

## Controls

- D-pad: walk and turn. L/R: step sideways. A, B or C: shoot.
- START: new match.
- Y: switch between two views and a single one.
- X: add 192, 384 or 576 faces to each view, then none, to see what they cost.

The upper right corner of each view shows its faces and VDP1 commands.

## How it works

- `sat_scene_begin_view` gives the scene a rectangle of the screen. The same
  `sat_scene_t` draws the upper view, is flushed, and draws the lower one. The
  VDP1 clips each view to its rectangle, so neither needs a mask.
- RBG0 draws both floors. Its parameter set A holds the upper camera, set B the
  lower one, and the rotation window selects B in the lower half. Cameras that
  only turn keep the scale of every line, so the coefficient table is written
  once; only the parameters change each frame.
- The sky is the back screen, a colour per line.
- Walls are found by casting rays through the map of each player. A near wall is
  drawn in narrow strips: the VDP1 cannot clip a texture, so a piece that reaches
  behind the camera falls back to a plain colour.
- The second SH-2 prepares the added faces.
- `game.c` holds the rules and the bot, without any drawing.

## Measured

Picture changes per second in Ymir with the player turning. Ymir is not a stock
Saturn, and its divider takes no time.

| Added faces per view | Two views | One view |
|---:|---:|---:|
| 0 | 60 | 60 |
| 192 | 41 | 60 |
| 384 | 26 | 49 |
| 576 | 18 | 35 |

## Build

```sh
LIBSATURN_TOOLCHAIN_ROOT=/path/to/saturn-tools ./build-example.sh split_screen_fps
LIBSATURN_BIOS=/path/to/bios.bin ./run-example.sh split_screen_fps
```
