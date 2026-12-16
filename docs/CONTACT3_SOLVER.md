# Single-point rigid body contact solver

This is the next increment after rigidbody3 and OBB collision queries. The
caller supplies a world-space point, unit normal from A to B, penetration and
material coefficients. The solver applies equal and opposite impulses with
angular effective mass:

    v_rel = (vB + wB x rB) - (vA + wA x rA)
    K(n) = invMassA + invMassB
         + (rA x n) dot invInertiaWorldA(rA x n)
         + (rB x n) dot invInertiaWorldB(rB x n)
    jn = -(1 + restitution) * dot(v_rel,n) / K(n)

Restitution applies only to sufficiently fast approaching contacts.
The tangential slip is recomputed after the normal impulse. A single friction
impulse opposes slip and is clamped to mu*jn. Optional penetration correction
translates bodies in inverse-mass proportion, separately from velocities.
Zero inverse mass and inertia permit fixed or prescribed-velocity colliders.

The implementation is Q16.16, allocation-free, checked and transactional:
both bodies and the optional result remain unchanged on failure. It reuses
the rigidbody3 implementation helpers in the same translation unit, so there
is no second matrix or impulse implementation.

## Limits

This is NOT a full world solver. There is no contact manifold generation,
persistent accumulated impulses, warm starting, sleeping, resting friction,
CCD, or angular positional correction. The angular velocity cap can reject
strong off-center impulses. Near-zero effective masses may quantize to zero.
Do not run restitution independently on multiple points as if they were
independent impacts; a future iterative solver needs accumulated impulses and
a pre-solve velocity target. The legacy sphere physics world is unaffected.

## Next steps

1. Generate box/box face and edge contact points; test deterministic reduction.
2. Add accumulated normal/tangent constraints and a bounded iteration loop.
3. Add sphere/OBB relative-motion CCD and floor/wall fixtures.
4. Add fixed-tick suspension, tyre force and a vehicle3_lab.
5. Compare host references, emulator replay hashes and SH-2 timing.
