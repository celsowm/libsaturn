# Dynamic sphere / OBB pair CCD

`sat_sphere3_ccd_step_pair` advances a mutually dynamic sphere and
oriented box for a fixed or fractional tick. In contrast to the
prescribed-box APIs, **both** bodies receive equal/opposite contact
impulses and mass-weighted position corrections. The box's angular
velocity can change due to off-center impacts; its subsequent swept
orientation is rebuilt from the new state.

## Minimal setup

```c
sat_vec3_t sphere_ii = {SAT_FX16(0.2), SAT_FX16(0.2), SAT_FX16(0.2)};
sat_vec3_t box_ii = {SAT_FX16(0.1), SAT_FX16(0.05), SAT_FX16(0.1)};
sat_rigidbody3_t ball, car;
sat_rigidbody3_init(&ball, SAT_FX16_ONE, &sphere_ii);
sat_rigidbody3_init(&car, SAT_FX16(0.25), &box_ii);
/* Initialize positions, orientations, velocities and shape dimensions. */
sat_sphere3_ccd_pair_params_t p = {
    { SAT_FX16(0.5), SAT_FX16_ONE, SAT_FX16(0.05), 128, 8 },
    { SAT_FX16(1.5), SAT_FX16(0.5), SAT_FX16(2.5) },
    SAT_FX16(0.7), SAT_FX16(0.3), 128, 128
};
sat_vec3_t ball_kick = {0, -SAT_FX16(0.02), 0};
sat_vec3_t car_kick = {0, -SAT_FX16(0.02), 0};
sat_sphere3_ccd_pair_result_t r;
sat_result_t status = sat_sphere3_ccd_step_pair(
    &ball, &car, &ball_kick, &car_kick, &p, &r);
```

Both bodies must be distinct and have positive inverse mass. Inverse
inertia is body-local diagonal, with zero components locking the
corresponding impulse response. The sphere should use isotropic
inertia when spin is enabled. The box is centered on its rigidbody
position; there is no center-of-mass offset. Velocities, angular
velocities, radius, half extents, material and time values all use
the existing Q16.16 conventions. Per-component angular speed must
remain within ±0.5 world radians/tick.

## Algorithm

1. Validate both rigidbody states and the shape bounds. Copy both
   bodies locally so the entire invocation is atomic on error.
2. Apply both caller delta-velocity kicks once.
3. Generate the current OBB from the box body's orientation (normalize a
   copy first to meet the tighter OBB basis tolerance). Predict the
   two linear endpoints and subtract box displacement from the sphere
   end center.
4. Use the rotational sphere/OBB cast with the scaled box angular
   velocity for this interval. It delegates to the precise
   translational query when the angular delta is zero. A separating
   initial touch is skipped only when the swept orientation is fixed.
5. Drift **both** bodies by the conservative TOI using the rigidbody's
   normalized Euler orientation integrator. Rebuild the box and
   sample signed gap and normal at the actual drifted pose.
6. Resolve the contact via `sat_contact3_solve` with the box as A
   and sphere as B. Use one shared world point on the radial sphere
   surface. Both bodies contribute to normal/tangent effective mass,
   so a box hit away from its center transfers angular momentum and
   friction can spin either body.
7. Re-query the entire remaining segment using the now-updated
   positions, orientations and velocities. A contact can change
   either body's trajectory. If there is no further hit, drift the
   remainder; if a budget or gap blocks progress, return partial.

The rotating cast's normalized-Euler geometry approximates
constant-omega motion over each free segment. Impulses use the
stored physical angular velocities, rather than treating that
integration approximation as artificial angular damping. In contrast
to a prescribed kinematic path, the dynamic box's path is intentionally
rebased after a contact or resumed invocation. Splitting a free
rotating segment can change its numerical orientation slightly.

## Partial steps and uncertainty

`elapsed + remaining == params.step.duration`. The result includes
resolved impact count, conservative impact count, and the last
single-contact solver result (zero if no contact was resolved).
`exhausted` means another impact would exceed the configured impact
budget. The two block reasons are:

- **BUDGET:** rotational cast hit its sample cap; the geometry is
  uncertain, so no impulse is applied at that candidate.
- **GAP:** actual drifted pose's approximate gap exceeds
  `contact_slop`, so no impulse is applied at that candidate.

A candidate at the segment endpoint may be unresolved even when
remaining is zero; always inspect the flags. Earlier impacts and the
entry kicks are committed on a partial SAT_OK. If time remains, resume
with the returned bodies, duration set to remaining, and **zero
kicks**. A blocked/stalled contact can require a shorter interval or
a larger sample budget; never loop indefinitely or drift unchecked.
No body or result changes on any actual error, including a late
angular range failure inside the impulse solver.

The slop permits near-contact responses to conservative candidates;
approximate projection, time rounding and positional separation
bias can create early impulses or small gaps. A positive separation
bias (e.g. 128 raw units) helps escape rotational precision-limited
touches. Zero restitution and persistent rotating contacts may need
more work than a single tick's configured budget.

## Cost, validation and future work

At most (max_impacts + 1) sweeps of a single pair, each with a bounded
rotational sample count. No heap allocation and no floating point.
Both actual and relative speculative endpoints must fit the OBB
position envelope, even if a hit would have prevented reaching
them. Very strong friction/torque can exceed the current rigidbody
angular envelope and cause a transactional error.

Host tests cover equal/unequal masses, elastic/inelastic impacts,
linear momentum within fixed-point precision, off-center box torque,
friction and sphere spin, rotating dynamic blade launch with angular
reaction, budget exhaustion and resume, gap block and resume,
initial penetration/separating touch, rotated initial basis,
free-step equivalence and late solver failure rollback.

This is a **pair-level** stepping foundation, not a world-level
integrator. It must not be called independently for every pair of a
shared world, since that would drift or kick bodies multiple times.
A shared earliest-event scheduler, dynamic sphere/sphere and
rotating OBB/OBB CCD, broad phase, persistent contact islands, and
SH-2 cycle/stack measurement remain separate work.
