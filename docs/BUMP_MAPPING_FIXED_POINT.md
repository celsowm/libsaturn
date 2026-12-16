# Bump lighting kernel — isolated P2 reference slice

This private header is not a published bump-mapping API and is not yet
called by the renderer. P1's static bank probe must still be qualified
before dynamic CRAM writes or scene integration.

`src/graphics/3d/lighting/bump_kernel.hpp` builds a complete 64- or
128-word palette in caller storage from 1..63 or 1..127 opaque entries.
Entry zero and unused entries are zero. Inputs are RGB888 albedo and
signed Q14 tangent-space unit vectors. The light and halfway vectors
are supplied pre-normalized; zero light gives ambient only and zero
halfway disables specular. Unit vectors are accepted within 1% of
squared unit length, with each component individually bounded.
The source and destination must not overlap.

The kernel computes the positive dot, ambient, diffuse, macro-surface
terminator and optional white Blinn-Phong specular. Intensities are
Q14 in [0,1], terminator multiplier is integer 1..4 and the exponent
is one of 1,2,4,8,16,32,64. Repeated squaring has bounded rounding.
No floating point, heap, MMIO, or 64-bit multiply is needed. The
entire input is checked before any output write. RGB555 conversion
rounds to nearest and leaves CRAM bit 15 clear.

For the initial comparison the albedo and output use byte-domain
lighting (not linear-light sRGB). The later converter must explicitly
version its color policy. Do not claim physically correct sRGB
lighting. Tangent-basis construction and transform normalization are
separate work, as is a validated asset format.

Run `make build/tests/test_bump_kernel && ./build/tests/test_bump_kernel`.
The host oracle uses double precision on the same quantized input,
checks 237,500 seeded entries across both bank sizes and all supported
exponents with a <=1 RGB555 channel step limit, deterministic repeat
output, ambient/back/grazing/zero-vector behavior, specular on black,
and invalid-input atomicity. The dedicated probe CI also runs UBSan.
These are test requirements, not a report of executed tests.
No performance or hardware qualification is claimed.
