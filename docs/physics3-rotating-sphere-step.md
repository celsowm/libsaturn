# Multi-impact CCD with rotating kinematic boxes

The existing `sat_sphere3_ccd_step` is kept unchanged as a public
translation-only API. Its rotating counterpart,
`sat_sphere3_ccd_step_rotating`, uses the same fixed-tick rigidbody and
single-point impulse solver, including friction and restitution. It
can launch a stationary sphere from a rotating car without requiring a
linear collision or overlap at either endpoint.

## Example

```c
/* Each collider stores the position, basis and velocity at time zero.
   angular[i] is its world-space full-tick angular parameter. */
sat_sphere3_ccd_rotating_params_t params = {
    { SAT_FX16(0.5), SAT_FX16_ONE, SAT_FX16(0.05), 128, 8 },
    0, 128, 64
};
sat_vec3_t kick = {0, -SAT_FX16(0.02), 0};
sat_sphere3_ccd_rotating_result_t result;
sat_result_t status = sat_sphere3_ccd_step_rotating(
    &ball, &kick, colliders, angular, collider_count, &params, &result);
if (status == SAT_OK && result.step.remaining != 0) {
    /* Handle exhaustion or rotational block before finishing this tick. */
}
```

Use positive inverse mass for the sphere and isotropic inverse inertia
if spin is enabled. Boxes remain infinite mass and are not mutated.
The angular array is parallel to the collider array; zero vectors use
the existing precise translational fast path. Each angular component
is restricted to ±0.5 radians/tick. The material, angular velocity,
range and impact limits of the existing rigidbody/CCD APIs still apply.

## Preserve the original kinematic path

Normalized Euler quaternion updates are not compositional: applying an
increment over a half tick and another increment over the next half
tick does not exactly reproduce the original full-tick update. Restarting
the car's rotation after each impact would therefore change its
prescribed path depending on unrelated collision order.

The new `sat_obb3_sphere_cast_rotating_interval` restricts the original
path to an absolute time interval. Its internal sample times are Q32,
so the product of the interval duration and normalized Q16 sample time
does not acquire a second coarse time rounding:

```text
absolute_time = start_time + duration * sample_fraction
q(t) = normalize((t * omega/2, 1))
```

The interval's box center is its center at interval start, but its
basis is always the time-zero basis. Relative sphere translation
subtracts only box motion over the remaining interval. The distance
speed bound scales the angular term by the interval duration.
`sat_obb3_sphere_cast_rotating` delegates to [0,1] with identical
behavior.

After drift to the conservative hit time, the new
`sat_obb3_sphere_rotating_sample` evaluates approximate signed gap,
point and normal at the actual absolute time. This avoids applying
stale contact geometry from a differently rounded prediction.

## Response and bounded uncertainty

The instantaneous angular velocity of the normalized-Euler trajectory
is not constant; the solver uses

```text
omega_instant(t) = omega / (1 + |t*omega/2|^2)
surface_velocity = velocity + omega_instant(t) cross (point - center)
```

with fixed-point rounding. A temporary infinite-mass rigid body carries
that velocity into the existing contact solver. The radial sphere
surface point avoids intentional torque from the normal impulse, while
tangential friction can spin the sphere. On conservative candidates
within `contact_slop`, impulses may occur slightly before actual
contact; the point and signed gap use the accepted OBB projection
tolerance and numeric rounding. A small separation bias (e.g. 128 raw
Q16 units) helps the next query escape the 32-raw-unit rotational
distance margin. Unlike translating contacts, separating rotational
touches are not ignored for the entire suffix: the moving surface
can re-enter, so the loop re-queries after a bounded correction.

A possible hit that used the full rotational sample budget or is
too separated at the actual drift time is **not** resolved blindly.
The step stops at that conservative time and returns:

- `blocked_reason == SAT_SPHERE3_CCD_ROT_BLOCK_BUDGET` when the
  search needs more samples or a smaller interval;
- `blocked_reason == SAT_SPHERE3_CCD_ROT_BLOCK_GAP` when the
  recomputed gap exceeds the caller's contact slop;
- `blocked_collider` identifies the collider that blocked progress.

Both block paths return SAT_OK with no impulse for the blocked contact.
Earlier resolved impacts and the entry kick are preserved. The
existing impact budget is tracked independently in `step.exhausted`.
Check flags as well as remaining time, including a possible unresolved
endpoint candidate; never blindly advance the leftover segment.

To resume, use the **same time-zero collider and angular arrays**, add
`step.elapsed` to `params.start_time`, set `step.duration` to
`step.remaining` and pass a zero kick. If progress is zero, callers
must change the budget/precision policy or subdivide the remaining
interval rather than loop indefinitely. A subdivided step must still
preserve absolute time. If an actual error is returned, neither body
nor result changes.

## Validation and limitations

Host tests cover rotational-only launch, combined translation and
rotation, mixed rotating/static two-impact tick, zero angular
compatibility, budget/gap block and resume, nonzero time interval
casts, signed-distance samples and transactional invalid input.
Existing OBB, manifold, translational/rotational cast and rigidbody
solver regression suites continue to run.

The implementation supports one dynamic sphere against prescribed
boxes, not dynamic/dynamic CCD or rotating box/box collision. Its
conservative slop allows small false contact responses. The per-cast
sample cap and per-step impact cap bound work; measure actual SH-2
cycles and stack before selecting a production budget.
