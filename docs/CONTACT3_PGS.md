# Bounded pair-local PGS solver

sat_contact3_solve_patch resolves up to four distinct contact points sharing
one normal on a single pair of rigid bodies. Supply the points/depths from
sat_obb3_manifold (or another generator) and choose 1..16 velocity passes.
The caller controls the order. All arithmetic is Q16.16 and checked; the
entire call is transactional on failure.

The setup freezes each restitution target from its pre-solve closing speed
and calculates normal and two tangent effective masses. Each pass projects
the accumulated normal impulse to the nonnegative half-line, applying only
the difference. Tangent candidates are evaluated using the current slip,
component-limited and projected onto a Coulomb disk of radius mu*jn; the
two deltas are applied. This is a bounded diagonal tangent approximation,
not an exact coupled 2x2 tangent solve. The position correction uses the
deepest penetration once after all velocity passes.

## Limits and acceptance

No world stepping, islands, warm starting, persistent contact identifiers,
angular position correction, or CCD. The 0.5 rad/tick angular limit remains.
The fixed support stress test exercises repeated gravity kicks, not a complete
drop-and-rest simulation with changing manifolds and pose. The routine
returns CAPACITY instead of silently wrapping. No existing solver semantics
change. No heap, MMIO, or floating-point dependency.

New tests: four-point support, frozen restitution, two-axis friction disk,
single positional correction, repeated support impulses and atomic refusal.
Host CI, reference comparison and Saturn timing remain required. Profile
before choosing an iteration count for the game; start with four passes
and measure residuals. Next: sphere/OBB CCD, world/fixture integration and
a vehicle suspension lab.
