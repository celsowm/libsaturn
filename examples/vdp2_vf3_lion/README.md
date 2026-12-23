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

## How it draws

- Both floors are one top-down picture on RBG0 (two parameter sets, split by
  the rotation parameter window).
- Everything else is textured panels drawn by the CPU into a 160x224,
  256-colour NBG0 bitmap that the VDP2 stretches to 320 wide. Walls are drawn
  column by column and horizontal surfaces row by row, so neither divides per
  dot.

## Current state (Ymir only)

- 819 panels and about 360 KiB of wall texture.
- About 8 redraws per second (105 in 797 fields, longest gap 8 fields). With
  `MAX_PANELS = 170` in `convert.py` it was about 13, but the pillars, the
  staircase detail and the balconies were missing.
- Panels are sorted by their centre depth, which can misorder large surfaces.
- Only one SH-2 draws.
- Mednafen and real hardware have not been run.
