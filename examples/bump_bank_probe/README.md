# Native 64/128-color bank probe

Build with `make all EXAMPLE=bump_bank_probe` using the standard Saturn
toolchain, or the repository example wrappers. The top two panels share
one immutable 64-index texture; the bottom two share a 128-index texture.
Each pair has independently reserved, aligned CRAM ranges. A zero index
should expose the clear color in the top-left tile, and the maximum index
should be white at bottom-right. The ordinary bank-zero font remains
visible. All palettes are static and uploaded once before rendering.

Expected CMDPMOD is 0x0090 for the top panels and 0x0098 below.
Expected CMDCOLR (first-fit with bank zero reserved) is 0x4100, 0x4140,
0x4180, 0x4200 respectively. The two commands in each pair must have
identical CMDSRCA. Capture VDP1 VRAM and CRAM in Ymir and cross-check
the visual result in Mednafen. This is a hardware-mode probe, not a
lighting implementation. No dynamic palette writes or unsupported profile
are exercised. Hardware validation is pending.
