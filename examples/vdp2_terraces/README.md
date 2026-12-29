# vdp2_terraces

A raised terrace in a two-storey brick court with a gallery, stairs, banners and
overhead timbers, fully textured, with no VDP1. The
stage and its textures are original; the textures are generated at boot.

- RBG0 draws both floor heights from one picture: rotation parameter set A is
  the terrace, set B the court, and the rotation parameter window (RPMD 3)
  follows the terrace outline line by line.
- NBG0 holds everything that stands up: a 160x224, 256-colour picture drawn
  by software and stretched to 320 by the VDP2. Walls are drawn column by
  column, so there is no division per dot.
- The Master draws the left half and the Slave the right, through
  `sat_parallel_for`. Without a Slave the Master draws both.
- Polygons, walls and whole blocks (court sides, flights, posts, steps) beside
  a CPU's half are skipped before any division.

- Each texture has three half-size averaged copies, picked per column, so thin
  lines fade with distance instead of flickering.
- The finished picture goes to VRAM by SCU DMA, 16 rows per list.

Pad: LEFT/RIGHT turn, A pauses the orbit, B switches the Slave off and on, C
shows CPUs in use, redraws per second, longest gap in fields and the last
redraw's work in percent of a field, START resets.

## Evidence

Both CPUs drawing, NTSC. Two fields (200%) is the limit for 30 per second.

| Emulator | Redraws per second | Longest gap | Work per redraw |
|---|---|---|---|
| Mednafen | 30 | 2 fields | 157% and 163% of a field (two samples) |
| Ymir | 30 | 2 fields | 130% of a field (one sample) |

The table predates the off-screen skip. That change left the drawing identical
(compared on a PC at 4096 angles) and cut the mean drawing time over an orbit by
11% in Ymir; the demo was already at its limit of 30 redraws per second.

With the CPU copying the picture instead of DMA, Mednafen gave 23 per second
with gaps of 3 fields. Real hardware has not been run.
