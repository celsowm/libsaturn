# Oriented box collision queries (physics3)

This independent, allocation-free API adds oriented boxes for future dynamic
rigid bodies and vehicle chassis. It does not alter the legacy physics3 world
or require the rigid body API to be merged first.

- sat_obb3_from_matrix: extracts a rigid basis from a row-major affine matrix.
- sat_obb3_sphere_contact: closest point in box coordinates; interior spheres
  use the nearest face and an outward normal.
- sat_obb3_contact: 15 separating axes, including all nine edge cross axes,
  normalized before comparing penetration depths.

The normal points from A to B; touching is a contact. Box/box results provide
a separating-axis normal, penetration depth and deterministic feature index,
not a contact point or manifold. The sphere query can return a surface point.
The solver must still generate and reduce face/edge contact manifolds, account
for angular effective mass, and handle friction, restitution and CCD.

## Numeric and performance contract

Q16.16, right handed, +Y up. Centers are bounded to +/-1024, half extents and
sphere radii to (0,128]. Input axes are approximately orthonormal; small
fixed-point errors are tolerated. Near-parallel cross axes below 1/1024 are
skipped; grazing contacts are approximate. Integer products and squared
distances use wide intermediates. No heap, floating point, MMIO or globals.

The initial path prioritizes correctness and bounded work over cycle cost.
The normalized-axis SAT uses integer square roots and divisions; profile on
SH-2 before adopting it in the tick loop. Future optimization may use
unnormalized-axis separation and normalize only the selected contact axis,
with regression comparisons and explicit near-parallel tolerances.

## Validation gates

Host tests cover axis-aligned and rotated boxes, separation/touching, sphere
face/edge/corner/inside cases, matrix convention and invalid inputs. Further
reference-model fuzzing, adversarial edge-axis cases, SH-2 build, profiling
and physical console validation are required before claiming vehicle readiness.
