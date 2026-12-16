# Rotational sphere vs OBB CCD

`sat_obb3_sphere_cast_rotating` extends the linear sphere cast to a box
that rotates while the sphere moves. It detects rotational-only impacts
that a discrete endpoint test or a frozen-orientation sweep can miss.
It is a narrow-phase query. See [the rotating multi-impact step](physics3-rotating-sphere-step.md) for the integrated simulation API.

## Motion and API

```c
sat_vec3_t relative_end = proposed_ball_center;
sat_vec3_t angular_delta = {0, SAT_FX16(0.3), 0};
sat_obb3_rot_sphere_hit_t hit;
uint8_t found;

sat_result_t r = sat_obb3_sphere_cast_rotating(
    &car_box, &ball, &relative_end, &angular_delta, 64, &hit, &found);
if (r == SAT_OK && found) {
    /* Do not advance unchecked past hit.hit.t.
       If budget_exhausted, refine the remaining interval rather than
       applying an impulse with the approximate geometry. */
}
```

The sphere center moves linearly from its starting center to
`relative_end`. The box stays at its start center and its basis
is rotated by the world-space incremental quaternion

```text
q(t) = normalize((t * angular_delta / 2, 1)),  0 <= t <= 1
```

This is the normalized Euler orientation path in real arithmetic, as
used in the rigidbody foundation, not constant-angle SLERP. At t=1 it
matches the ideal normalized Euler update; fixed-point implementations
can differ slightly in rounding. Each angular component is limited to
±0.5 radians across the segment, matching the existing per-tick angular
envelope. For a fractional tick, scale angular velocity by its duration.
For a translating rotating box, subtract its proposed displacement
from the sphere end center. Add its displacement times the returned
fraction to the reported point to approximate world-space geometry.

## Outcome semantics

- On a certified miss, only `found=0` is written.
- On a possible collision, `found=1` and `hit.t` is a Q16.16 lower bound
  on the first possible contact time under the projected motion model.
  The point and normal are approximate geometry at that sample.
- An initial discrete overlap/touch sets `initial_overlap=1` and returns
  t=0. Otherwise rotating results are conservative candidates, not
  exact contact confirmations.
- If the budget is exhausted, `budget_exhausted=1` and the unsearched
  suffix may contain an impact. The sample geometry may be far from
  contact. Do not resolve an impulse there; stop or refine with a
  smaller time segment and updated start pose.
- If the step would round to zero or the separation enters the numeric
  error margin, the result is a conservative candidate even if the
  sample is not overlapping. A near miss can therefore be reported.
- A zero angular delta delegates to the existing translational CCD
  (including its precision flags); `samples=0` in that case.
- Invalid arguments leave all outputs unchanged. The caller chooses
  1–128 maximum rotational samples, with no heap allocation.

## Conservative advancement

Squared distance under rotation is not necessarily convex, so the
linear cast's convex-minimum bisection is not valid here. Instead,
transform the relative sphere center into the rotating local frame
and bound its distance change over time.

With A the initial box basis, R(t) the incremental rotation, and
r(t) the relative center, local coordinates are A^T R(t)^T r(t).
The accepted Gram matrix tolerance bounds the spectral norm of A by
65/64. The angular speed of the normalized Euler path is bounded above
by the norm of angular_delta. The norm of the relative center is
convex along its linear segment and bounded by the larger endpoint
norm. Thus a conservative distance-speed bound is

```text
L = (65/64) * (|r(1)-r(0)| + |angular_delta| * max(|r(0)|, |r(1)|))
```

The runtime rounds lengths and this bound upward. Distance to a closed
box is 1-Lipschitz in local coordinates. At each sample, the algorithm
subtracts the sphere radius and a fixed-point error allowance from the
floor of the local distance. A positive clearance divided by L is a
certified interval with no contact; advance by its rounded-down Q16
fraction and repeat. If that interval strictly covers the rest of the
segment, report no hit. If the advancement becomes too small or the
sample budget is spent, return a possible contact instead of a false
negative.

The Cayley matrix is evaluated in Q30 directly from the incremental
quaternion's rational form, using only 64-bit products/divisions. Each
matrix coefficient is rounded by less than 8 raw Q30 units under
the angular envelope (including the denominator and component
rounding). The start/end center envelope bounds the L1 relative
coordinate norm by 6144 world units. Together with Q16 interpolation,
inverse rotation and basis projection rounding, the 32-raw-unit Q16
distance margin covers the resulting local distance error. The
initial authored basis may itself differ from a perfect orthonormal
basis within the existing OBB tolerance: this is a conservative
predicate for the projected motion model, not an exact-world predicate.

## Test coverage and remaining work

Host tests cover rotation-only transient hits with disjoint endpoints,
opposite-spin misses, combined linear/angular motion from a rotated
basis, low-budget fallback, initial overlap, zero-angular fast path,
numeric extremes and invalid arguments. A deterministic 1,800-segment
comparison uses an independent double-precision axis-angle reference
and brackets sampled contacts. This reference is not a proof of
absence of arbitrarily short grazing contacts.

Rotating kinematic shapes and their angular surface velocities are integrated
in the rotating multi-impact sphere tick. Next: measure SH-2 sample
cost and stack usage. The rotational path has a bounded work budget but
no measured hardware timing yet. Multiple mutually dynamic bodies and
rotating OBB-vs-OBB CCD are not included.
