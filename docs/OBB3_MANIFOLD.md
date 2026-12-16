# OBB contact manifolds

Adds stateless world-space manifold generation on top of the 15-axis SAT.
For a face feature, select the reference face and the most opposed incident
face. Clip its quad against four side planes and the penetration plane.
Return up to four unique contact midpoints, with individual penetration
depths. Reduction is deterministic (deepest, then maximin distance).
For an edge-cross-axis feature, find the closest points on finite supporting
segments using boundary candidates and the interior line optimum.

The public SAT normal always points from A to B, independent of which box
owns the reference face. All work is stack-bounded and integer Q16.16 with
wide intermediates; no heap, floating point, renderer or MMIO dependencies.
On numerical clipping failure a flagged support midpoint is returned; callers
must treat it as approximate rather than a stable resting contact.

This is collision geometry, not an iterative solver. No persistent contact
IDs, accumulated impulses, warm starting or continuous collision detection.
Do NOT resolve each point by repeatedly calling the single-point solver
with full restitution or full positional correction. Next add a bounded
projected Gauss-Seidel solver with one pre-solve restitution target per point
and accumulated normal/tangent impulses.

Acceptance: face patches, partial clipping, rotated octagonal reduction,
touching, separation, skew edge cases and invalid-input rollback. Host CI,
additional reference fuzzing, and real Saturn profiling remain required.
