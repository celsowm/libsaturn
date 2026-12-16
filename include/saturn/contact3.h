#ifndef SATURN_CONTACT3_H
#define SATURN_CONTACT3_H
#include "saturn/rigidbody3.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Single-point, world-space contact, normal from A toward B. All Q16.16.
 * Supply a unit normal (squared-length tolerance 1/512), nonnegative depth,
 * restitution and friction [0,1]. Friction uses a single slip tangent and
 * a Coulomb bound based on this call's normal impulse. Bounce is disabled
 * when closing speed <= bounce_threshold (distance/tick). Position correction
 * is a separate mass-weighted translation, fraction [0,1], with slop.
 * No warm starting, persistent manifold, resting friction, or CCD. */
typedef struct sat_contact3_constraint {
    sat_vec3_t point, normal;
    sat_fx16_t depth;
    sat_fx16_t restitution, friction, bounce_threshold;
    sat_fx16_t correction_fraction, penetration_slop;
} sat_contact3_constraint_t;

typedef struct sat_contact3_result {
    sat_fx16_t normal_impulse;
    sat_fx16_t friction_impulse; /* magnitude */
    sat_fx16_t corrected_depth; /* requested total linear separation */
} sat_contact3_result_t;

/* Atomic on error: neither body nor output is changed. Bodies must be
 * distinct and valid; zero inverse mass/inertia describes a fixed or
 * prescribed-velocity surface. Separating contacts receive no velocity
 * impulse, but may receive positional correction. Optional result may
 * be NULL. Uses the rigidbody3 angular velocity limit (+/-0.5 rad/tick).
 * Out-of-range arithmetic or unrepresentable impulses return CAPACITY.
 * Caller owns collision detection, contact generation and iteration order. */
sat_result_t sat_contact3_solve(sat_rigidbody3_t* a, sat_rigidbody3_t* b,
    const sat_contact3_constraint_t* contact, sat_contact3_result_t* optional_result);
#ifdef __cplusplus
}
#endif
#endif
