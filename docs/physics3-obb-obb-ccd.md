# Continuous OBB vs OBB collision queries

Two oriented boxes can now be swept against each other using prescribed
linear displacements and optional world angular increments. These
are allocation-free narrow-phase queries intended for fast box-shaped
rigid bodies. They return an earliest **possible** contact, not a
resolved impulse or contact patch.

## API

```c
sat_vec3_t end_a = proposed_a_center;
sat_vec3_t end_b = proposed_b_center;
sat_obb3_cast_hit_t hit;
uint8_t found;
sat_result_t status = sat_obb3_cast(&a, &b, &end_a, &end_b, &hit, &found);

/* Or use both angular increments, in world radians across the segment. */
status = sat_obb3_cast_rotating(
    &a, &b, &end_a, &end_b, &angular_a, &angular_b, 64, &hit, &found);
if (status == SAT_OK && found) {
    /* Drift both bodies by no more than hit.t of the segment.
       A budget-exhausted candidate is not a confirmed contact.
       Recompute geometry at the actual pose before applying impulses. */
}
```

`sat_obb3_separation` also evaluates the strongest sampled SAT
projection for two current boxes, even when they are separated:

- The approximate normal points from A toward B; feature numbering
  matches `sat_obb3_contact` (A face axes, B face axes, edge cross axes).
- Positive signed gap is **projected separation**, not Euclidean
  distance. A nonpositive value indicates candidate overlap/touch
  under the same near-orthonormal basis model.
- The signed gap is rounded down to Q16.16. Geometry is not a contact
  point or manifold.

Both start and end centers must satisfy the existing ±1024 world-unit
envelope; half extents are in (0,128]. Angular increments per component
are in [-0.5,0.5] radians. On a miss only `found=0` is written; invalid
inputs leave all outputs unchanged. Successful candidates contain a
Q16.16 fraction, an approximate separation axis sampled at that
fraction, initial-overlap and conservative flags, and rotational
sample/budget metadata.

## Fast linear path: swept separating-axis theorem

For two boxes with fixed orientations, choose their 6 face axes and
9 edge-cross axes. Numerically near-parallel cross axes are skipped
as in the discrete SAT. On each normalized axis n, the projected
relative center moves linearly:

```text
p = dot(b0 - a0, n)
v = dot((b1 - a1) - (b0 - a0), n)
r = projected_radius_a(n) + projected_radius_b(n)
|p + v t| <= r
```

Intersect all per-axis overlap **time intervals**, not only each axis's
swept extrema. The bounds of each interval are computed by signed
64-bit division, with the lower time rounded down and the upper time
rounded up. Projections use Q32 products and outward-rounded radii.
The first common entry is a conservative Q16.16 time. A sub-grid
near miss can be reported when independently rounded time intervals
overlap; future candidates are marked conservative. A separating axis
whose start and end are both outside the same slab is rejected exactly
for the sampled projection.

This handles high-speed pass-through, two oppositely translating
boxes, edge/face separation and endpoint contact without requiring
iterative substeps. Zero angular increments in the rotating API
delegate to this path (`samples=0`).

## Rotating path: conservative separating projections

The orientations of A and B each follow their own normalized Euler path,

```text
q(t) = normalize((t * angular_delta / 2, 1))
```

which matches the existing rotational sphere cast. The angular speed
of each ideal path is bounded by the norm of its angular parameter.

At each sample, select the strongest separating projection from the
15 SAT candidates. Projection remains a valid separating bound
along **that fixed world axis** over a short future interval, even if
the identities of the best SAT axes change. For any point on either
box, the angular motion speed is bounded by angular speed times a
circumradius. The existing basis tolerance bounds the basis spectral
norm by 65/64; use that factor on each box half-vector norm to bound
the circumradii. The normalized fixed-point candidate axis norm is
also bounded by 65/64. A conservative projection closing-speed bound is

```text
L = (65/64) * (|relative_linear_displacement|
              + |angular_a| * radius_a
              + |angular_b| * radius_b)
```

All lengths and products used for this bound are rounded upward.
Advance by at most the current positive projected clearance divided
by L, rounding the time down. Unlike a convex minimization of distance,
this does not assume the rotating boxes' separation is convex in time.

Rotated basis columns retain Q22 precision for projection radii; Q16
columns are used only to choose candidate axes. The Q30 rational
rotation matrix incurs less than 8 raw coefficient units of error
under the angular envelope. Transforming a column into Q22 incurs
less than 1.1 raw Q22 units/component (including the final truncation).
The sum of six projected half-extent errors under the 128-unit bound
and relative Q16 center interpolation is less than 64 raw Q16 units;
subtract that allowance from the sampled clearance. Outward radius
rounding further prevents overestimating clearance. A certified
positive interval strictly covering the rest of the segment proves a
miss under the authored-box model. If the clearance enters the error
allowance, the advancement rounds to zero, or the sample budget is
exhausted, return an explicit possible hit rather than an unsafe miss.

The rotating path is bounded by the caller's limit of 1–128 samples.
A budget-exhausted sample can be far from actual contact and must not
be used to generate an impulse. Other conservative candidates can
also be near misses; the initial-overlap flag is only a discrete SAT
classification at the initial pose, not proof of exact intersection
for near-orthogonal/near-parallel authored axes.

## Tests and scope

Host tests cover opposing high-speed translations, time-disjoint
axis intervals, endpoint and grazing contact, rotation-only
transient impacts with both endpoints disjoint, both boxes rotating,
skew rod edge-axis contact, sample-budget fallback, extreme ranges,
swapped normals and transactional errors.

A deterministic 1,600-pair test compares the linear path to an
independent double-precision swept-SAT oracle and the rotational path
to independently rotated SAT samples and bracketed contacts. The
sampled rotational reference cannot prove the absence of arbitrarily
short between-sample intersections; the conservative fallback may
return uncertain candidates on a sampled miss.

This change is the narrow-phase foundation only. Dynamic box/box
pair stepping with the existing manifold PGS solver, shared-world
earliest-event scheduling, broad phase and SH-2 timing measurements
remain separate work. No runtime floating point or heap allocation
is used.
