# vdp2_vf3_lion

Stage 08 of Virtua Fighter 3tb with no VDP1, using the technique of
`vdp2_terraces`. The stage data is Sega's: it is read from your own dump,
written to the git-ignored `generated/` directory, and must not be
redistributed, including inside a built ISO.

```
python examples/vdp2_vf3_lion/convert.py <directory with ST08*.POL/TEX>
./build-example.ps1 vdp2_vf3_lion
```

The converter needs Pillow.

## The view

The camera circles the middle of the platform at a fighter's height, about
where a fight would be framed. LEFT/RIGHT turn it, A pauses the orbit, L zooms
in and R out (1.43x to 0.71x), START resets.

## How it draws

- RBG0 draws two floors from one 512x512 picture: parameter set A is the carpets
  on the platform's top level, set B the lower floor. The rotation parameter
  window follows the platform's outline.
- Everything else is textured panels drawn by both SH-2s into a 320x224,
  256-colour NBG0 bitmap. Walls are drawn column by column and horizontal
  surfaces row by row, so neither divides per dot. `SHRINK = 1` in `main.c`
  halves the columns and lets the VDP2 stretch them, which is faster.
- `convert.py` renders the circle from 64 sectors and stores which panels can be
  seen from each, so hidden ones cost nothing: about 270 of 870 are in view.
- The platform (seven levels, from the aisle up to the carpets) is real geometry,
  painted from the lowest surface to the highest. Seen from above, a higher
  surface always hides a lower one, so it needs no sorting. Heights are kept in
  eighths of a world unit, or the steps come out uneven.
- The PowerVR flip bits of each mesh are honoured: the carpets' gold edge is
  drawn on one side of the texture and mirrored to the other side of the stairs.
- Each rail is flattened onto one plane, and panels that look the same share a
  texture. Texture density follows how close the camera gets to each panel.
- The bands on top and at the bottom are drawn into the same bitmap. The scene
  is not drawn behind them.

## Debug band

C hides and shows it. CPUs drawing (B toggles the Slave), redraws per second,
longest gap in fields, then drawing and copying time in percent of a field. Y
copies with the CPU instead of the SCU DMA, and the label becomes `CCPY`. The
two digits at the bottom left are the cache-enable bits of the Master and the
Slave.

## Current state

- About 627 KiB of wall texture, at 0.53 of the density that would match the
  screen.
- Ymir: 10.4 redraws per second over a full orbit (longest gap 8 fields), against
  8.6 with the previous camera, which circled outside the platform.
- Curved ceilings and arches are flattened to axis-aligned panels.
- Panels are sorted by their farthest corner, which can still misorder some.
- First console run (Saturn with SAROO, 2026-12-23, previous camera): the picture
  was right but the demo drew 2.3 views per second, with the last view taking
  2691% of a field against about 700% in Ymir. The cause is not known yet; the
  debug band times drawing and copying apart to find it.
