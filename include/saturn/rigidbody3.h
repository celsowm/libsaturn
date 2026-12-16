#ifndef SATURN_RIGIDBODY3_H
#define SATURN_RIGIDBODY3_H
#include "saturn/physics3_world.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Allocation-free 6-DOF foundation. Right-handed, +Y up, Q16.16.
 * Velocity: distance/tick; angular velocity: WORLD radians/tick.
 * Impulse: mass*distance/tick. Angular impulse: inertia*radians/tick.
 * Inverse inertia is diagonal in BODY coordinates (not world).
 * Zero inverse mass/inertia components lock corresponding motion from impulses.
 * Caller owns state; no collision/world registration in this initial API. */
typedef struct sat_rigidbody3 {
    sat_vec3_t position, velocity;
    sat_physics3_quat_t orientation;
    sat_vec3_t angular_velocity;
    sat_fx16_t inverse_mass;
    sat_vec3_t inverse_inertia;
} sat_rigidbody3_t;

/* Identity pose, zero velocity. Inverse mass/inertia must be nonnegative. */
sat_result_t sat_rigidbody3_init(sat_rigidbody3_t* body,
    sat_fx16_t inverse_mass, const sat_vec3_t* inverse_inertia);

/* Normalize a nonzero quaternion with components in [-2,2].
 * On failure, outputs are unchanged. All functions permit output aliasing
 * their input where the types match. */
sat_result_t sat_rigidbody3_normalize_quat(const sat_physics3_quat_t* q,
    sat_physics3_quat_t* out);

/* Unit quaternion (within 1/128 squared-length tolerance).
 * Row-major, right-handed matrix, translation from body position. */
sat_result_t sat_rigidbody3_model_matrix(const sat_rigidbody3_t* body,
    sat_mat4_t* out);

/* Instantaneous impulses at a WORLD point; no implicit time multiplier.
 * Angular impulse = (point - position) cross impulse.
 * Failure leaves the entire body unchanged. */
sat_result_t sat_rigidbody3_apply_impulse(sat_rigidbody3_t* body,
    const sat_vec3_t* impulse, const sat_vec3_t* world_point);
sat_result_t sat_rigidbody3_apply_angular_impulse(sat_rigidbody3_t* body,
    const sat_vec3_t* angular_impulse);

/* One fixed tick: kick (world delta velocity), drift, normalized quaternion
 * Euler integration using world angular velocity. Angular components must
 * remain within +/- 0.5 rad/tick. No gyroscopic term, contacts or damping
 * yet. This is not a general rigid-body solver. Zero inverse mass does not
 * erase existing prescribed velocity. Arithmetic overflow returns CAPACITY
 * without changing state. */
sat_result_t sat_rigidbody3_step(sat_rigidbody3_t* body,
    const sat_vec3_t* delta_velocity);
#ifdef __cplusplus
}
#endif
#endif
