# Bounded multi-impact sphere step

`sat_sphere3_ccd_step` integrates a single dynamic spherical rigid body
against a caller-supplied array of up to 64 fixed-orientation OBBs. Boxes
may translate at a prescribed velocity, but are infinite mass; a sphere
does not alter their trajectories. This is a reusable narrow-phase step
for fast balls, projectiles and arcade physics, not a replacement for the
existing actor world or a general 6-DOF world.

## Example

```c
sat_rigidbody3_t ball;
sat_vec3_t inverse_inertia = {0, 0, 0};
sat_rigidbody3_init(&ball, SAT_FX16_ONE, &inverse_inertia);
/* Initialize ball.position, ball.velocity and the collider array. */
sat_sphere3_ccd_params_t params = {
    SAT_FX16(0.5), SAT_FX16_ONE, SAT_FX16(0.05), 4, 8
};
sat_vec3_t gravity_kick = {0, -SAT_FX16(0.02), 0};
sat_sphere3_ccd_result_t result;
sat_result_t status = sat_sphere3_ccd_step(
    &ball, &gravity_kick, colliders, collider_count, &params, &result);
if (status == SAT_OK && result.exhausted) {
    /* ball is at result.elapsed within the tick.
       Account for result.remaining; never blindly drift it. */
}
```

Positions, velocities, radii, material values and time fractions are
Q16.16. Velocity is world distance per full fixed tick, even for partial
steps. The kick is applied exactly once on entry, so supply a zero kick
when resuming the same tick. Angular velocity and inverse inertia use
the existing rigidbody3 conventions and limits. For a true sphere with
unlocked spin use an isotropic inverse inertia.

## Step order

1. Validate all colliders, body state, parameter bounds and box endpoint
   poses. Work on a local copy of the rigid body.
2. Apply the caller's delta velocity (such as one tick of gravity).
3. Form a relative sphere sweep for each box from its pose at elapsed
   time to its pose at the end of this step. Find the earliest TOI;
   ties in quantized TOI prefer the lowest collider index.
4. Drift the ball by the conservative partial tick, integrating its
   quaternion with scaled world angular velocity.
5. Resolve the contact using the existing single-point solver: a temporary
   infinite-mass rigid body represents the prescribed box. A radial
   point on the sphere is used so that the normal impulse has no intended
   torque; friction may transfer momentum into spin. Correct initial
   penetration and apply the configured small separation bias.
6. Re-query the entire remaining segment using updated velocity.
   If no hit remains, drift the rest. If another hit would exceed the
   budget, return early with the unconsumed time instead.

Initial touching contacts with separating/tangent relative velocity are
ignored. Initial penetration is corrected even if the sphere is already
moving away. A small positive bias (e.g. 4 raw Q16 units) helps prevent
repeated zero-time contacts caused by rounding. It is a geometric nudge,
not a friction or compliance parameter. In very tight simultaneous
contacts or sub-grid grazes it may introduce a tiny overlap or gap;
the next query re-evaluates the geometry.

## Partial-step result and error handling

- `elapsed + remaining == params.duration` exactly in Q16.16.
- `impacts` counts resolved contacts, including overlap corrections.
- `last_collider` is the last resolved index or `NO_COLLIDER`.
- `conservative_hits` counts possible between-sample grazing contacts
  inherited from the CCD query; these can be near misses.
- `exhausted` means another impact would exceed the configured budget.
  The body remains at the state after the last resolved impact. No
  unchecked advance of the remaining time is performed. A partial step
  is not guaranteed penetration-free (e.g. opposing overlap corrections).

To resume an exhausted step, translate the box start poses by their
velocities times `elapsed`, pass `remaining` as the new duration, and
supply zero delta velocity. Q16 rounding can make resumed moving-box
poses differ by a raw unit from an uninterrupted step. If repeated
calls make zero time progress, do not loop indefinitely; report the
stalled constraint or adjust the simulation budget/geometry.

On a validation, range or solver error no body or result is changed.
The existing ±1024 center and (0,128] radius envelope applies to actual
and relative sweep endpoints, including speculative endpoints; choose
a smaller step or world scale if these exceed the envelope. Inverse
mass must be positive, and the existing angular limit can reject a
large friction impulse transactionally.

## Cost and scope

At most (max_impacts + 1) scans over the caller's collider array; no
dynamic allocation or persistent state. All queries use deterministic
fixed-point arithmetic. A broad phase should select a small local
candidate set on Saturn. Rotating OBBs, two dynamic-body CCD, contact
islands, warm starting, and shared-world synchronization remain separate
work; real SH-2 timing and stack budgets are not yet measured.

Host tests cover free-step equivalence, fast wall bounce, reversed
collider order, multiple impacts, budget exhaustion/resume, moving
kinematic box, overlap/separating touch, friction-induced spin, equal
TOIs, invalid/overflow rollback and 1,000 gravity ticks.
