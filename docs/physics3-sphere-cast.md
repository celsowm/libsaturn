# Translational sphere vs OBB continuous collision detection

Use `sat_obb3_sphere_cast` when a moving sphere can cross a thin oriented
box between discrete physics ticks. The function is allocation-free, uses
fixed-point arithmetic throughout and accepts the same OBB and radius
envelope as `sat_obb3_sphere_contact`. Both sphere centers must be within
the existing ±1024 world-unit envelope.

## Example

```c
sat_obb3_sphere_hit_t hit;
uint8_t found;
sat_vec3_t end = proposed_ball_center;
sat_result_t result = sat_obb3_sphere_cast(&car_box, &ball, &end, &hit, &found);
if (result == SAT_OK && found) {
    /* Advance by at most hit.t of the tick, resolve the contact, then
       re-query the remaining time with updated velocities. */
}
```

- `t` is a conservative Q16.16 fraction of the proposed segment. A hit
  exactly at the end may return 65535 rather than 65536.
- `point` is on the box surface and `normal` points from the box toward
  the sphere. They use the finer internal time rather than the rounded
  fraction, so should not be interpreted as exact geometry at `t`.
- `initial_overlap` includes initial touching, even if the sphere moves
  away. Use discrete contact resolution for penetration and avoid advancing
  repeatedly by zero time.
- `conservative` indicates a possible contact between internal grid times.
  Near misses can be flagged; a caller may use a contact slop or re-query.
- A miss sets only `found` to zero. Invalid pointers, basis or numeric
  inputs leave outputs unchanged.

For two translating bodies, keep the box fixed at its start pose and
subtract its displacement from the sphere's proposed end center. The
resulting point is in the reference frame of the original box; add box
translation at impact to recover a world-space point. This is not a
rotating-box sweep and does not solve the remaining tick or apply impulses.

## Algorithm and numeric limits

Project the two endpoints into the local basis, then sweep the segment
against the actual rounded Minkowski sum of the box and sphere. Squared
distance to a box is convex along a line: its derivative is monotone,
with possible flat regions. Bisection locates the minimum, then locates the
first time the squared distance is within the radius. Unlike an expanded
AABB slab test, this handles the rounded edges and corners.

Internal time resolution is 2^-24 of a tick. Quotient/remainder splitting
at radix 2^24 compares squared distances and derivative signs exactly
for the projected endpoints using 64-bit integers (no 128-bit or floating
point). Projection itself is Q16.16 and uses the accepted OBB basis
tolerance, so this is not an exact continuous-world geometric predicate.
At most 24 iterations per search; coarse axis rejection and a separating
initial derivative avoid unnecessary searches. When the minimum falls
between samples and neither neighbor touches, a conservative radius
padding of at most the L1 local displacement per internal step, rounded
up to a raw unit, admits possible grazing contacts. The output time is
rounded down from the previous internal grid point.

## Validation

`tests/host/test_obb3_cast.cpp` covers fast pass-through, face/edge/corner
hits, rounded corner misses, tangency, initial overlap, endpoint hits,
rotation, transactional failures, a sub-grid hit, and 5,000 deterministic
segments compared against a double-precision reference. The library
implementation itself never uses floating point.

This is a narrow-phase query. Hardware cycle and stack measurements on
SH-2, angular CCD, broad-phase scheduling and multi-impact integration
remain separate work.
