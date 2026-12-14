# Tangent-space reference preparation

Private P2 slice, no scene API or MMIO. Inputs use the existing Q16.16
sat_vec3_t in one shared coordinate space. For canonical ABCD, T follows
B-A, N follows cross(D-A,B-A), and B_t follows cross(T,N). This intentionally
left-handed texture frame matches the LSBM v1 image-right/image-down/outward
normal convention. An oblique D edge is orthogonalized. The four vertex
average is calculated with wide intermediates; convex planar input is a
caller responsibility. Collapsed or near-collinear A/B/D edges are refused
(sine below 1/64), as is a collapsed A/C diagonal or a C direction whose
absolute normalized dot with N exceeds 128 Q14 units. This is not a general
polygon or mesh validator.

Normalize once per face, scaling wide inputs before squaring and reusing
the existing core integer square root. Signed rounding is explicit. The
light vector points toward the light; the camera position minus center gives
V. H is the normalized L+V. Zero light gives ambient only; eye at the center,
zero or near-opposed half-vector (length below 1/256) disables specular.
Light and half-vector are projected and normalized in tangent coordinates.
The prepared Light feeds the existing palette kernel; no per-texel math.

The reference accepts already transformed world-space vertices, light and
eye, or all in one object space. It does not yet accept matrices, implement
inverse transpose, validate transform scale or cache per-instance bases.
The caller must keep every input in one space. Nonuniform scale and UV
mirroring/import policies remain outside the integrated MVP.

Tests cover winding, oblique edges, rotational covariance of actual palette
words, near-zero half-vectors, extreme Q16.16 coordinates, and a conditioned
seeded double-precision oracle. Dedicated CI runs host tests and UBSan.
No measured SH-2 cost or emulator/hardware sign-off yet.
