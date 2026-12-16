#ifndef SATURN_SPHERE3_CCD_H
#define SATURN_SPHERE3_CCD_H
#include "saturn/contact3.h"
#include "saturn/obb3.h"
#ifdef __cplusplus
extern "C" {
#endif

#define SAT_SPHERE3_CCD_MAX_COLLIDERS 64
#define SAT_SPHERE3_CCD_MAX_IMPACTS 16
#define SAT_SPHERE3_CCD_NO_COLLIDER UINT16_MAX

/* Prescribed (infinite-mass), fixed-orientation boxes. Velocity is
 * world distance/tick, not displacement over a partial step. The box pose
 * is its pose at the start of the supplied step. Never mutated. */
typedef struct sat_sphere3_ccd_collider {
    sat_obb3_t box;
    sat_vec3_t velocity;
    sat_fx16_t restitution, friction; /* [0,1], pair material */
} sat_sphere3_ccd_collider_t;

typedef struct sat_sphere3_ccd_params {
    sat_fx16_t radius;           /* (0,128] */
    sat_fx16_t duration;         /* (0,1] ticks */
    sat_fx16_t bounce_threshold; /* >=0, distance/tick */
    sat_fx16_t separation_bias;  /* [0,1/64], e.g. 4 raw units */
    uint8_t max_impacts;         /* 1..16 */
} sat_sphere3_ccd_params_t;

typedef struct sat_sphere3_ccd_result {
    sat_fx16_t elapsed;          /* [0,duration] ticks, not normalized */
    sat_fx16_t remaining;        /* duration - elapsed */
    uint16_t last_collider;      /* NO_COLLIDER if no resolved impact */
    uint8_t impacts, conservative_hits;
    uint8_t exhausted;           /* another impact would exceed budget */
} sat_sphere3_ccd_result_t;

/* Kick once by the supplied delta_velocity, then repeatedly find earliest
 * relative sphere/OBB impact, drift, resolve via the angular contact solver,
 * and re-query the remaining time. Positive inverse mass required; inertia
 * and angular limits follow rigidbody3. Equal TOIs prefer lower array index.
 * Count 0..64, NULL colliders allowed only with count 0.
 *
 * The step uses the existing OBB numeric envelope; actual and relative
 * sweep endpoints must fit. A positive separation bias helps avoid repeated
 * zero-time hits in fixed point. This is a single dynamic sphere against
 * prescribed boxes, NOT a general rigid-body world or rotational CCD.
 *
 * SAT_OK may return a partial step when exhausted, without advancing
 * unchecked. To resume, advance box start poses by elapsed, pass remaining
 * as duration and a zero delta_velocity. No output or body changes on error;
 * body, colliders, params, kick and result must not overlap storage. */
sat_result_t sat_sphere3_ccd_step(sat_rigidbody3_t* body,
    const sat_vec3_t* delta_velocity,
    const sat_sphere3_ccd_collider_t* colliders, uint16_t count,
    const sat_sphere3_ccd_params_t* params, sat_sphere3_ccd_result_t* result);

/* Rotating variant uses a parallel array of world angular parameters,
 * one per collider, each component in [-0.5,0.5] rad/tick. Both collider
 * positions and bases are authored at time zero of the original tick.
 * start_time + step.duration <= 1. Resume with the SAME collider arrays,
 * increase start_time by elapsed, set duration=remaining and kick=0.
 * The full-tick normalized Euler trajectory is independent of impact order.
 * max_samples 1..128 per rotational cast, contact_slop [0,1/16] permits
 * early conservative impulses only within that approximate signed gap;
 * separation_bias >=64 raw units is recommended for rotating contacts. */
typedef struct sat_sphere3_ccd_rotating_params {
    sat_sphere3_ccd_params_t step;
    sat_fx16_t start_time, contact_slop;
    uint8_t max_samples;
} sat_sphere3_ccd_rotating_params_t;

enum {
    SAT_SPHERE3_CCD_ROT_BLOCK_NONE=0,
    SAT_SPHERE3_CCD_ROT_BLOCK_BUDGET=1,
    SAT_SPHERE3_CCD_ROT_BLOCK_GAP=2
};
typedef struct sat_sphere3_ccd_rotating_result {
    sat_sphere3_ccd_result_t step;
    uint16_t blocked_collider; /* NO_COLLIDER if no rotational block */
    uint8_t blocked_reason;
} sat_sphere3_ccd_rotating_result_t;

/* Same transaction and budget semantics as the translational step.
 * A rotational query that exhausts its sample budget, or has a sample
 * too far from contact at the conservative drift time, causes a partial
 * SAT_OK result with blocked_reason set and no speculative impulse.
 * Contact response uses instantaneous angular surface velocity.
 * Nonzero remaining means the caller must handle a partial tick; check
 * both step.exhausted and blocked_reason. No dynamic/dynamic interaction.
 * Angular array may be NULL only when count=0; inputs/outputs disjoint. */
sat_result_t sat_sphere3_ccd_step_rotating(sat_rigidbody3_t* body,
    const sat_vec3_t* delta_velocity,
    const sat_sphere3_ccd_collider_t* colliders,
    const sat_vec3_t* angular_velocities, uint16_t count,
    const sat_sphere3_ccd_rotating_params_t* params,
    sat_sphere3_ccd_rotating_result_t* result);

/* One mutually dynamic sphere/OBB pair. The box is centered at its
 * rigidbody position, with the supplied body-local half extents.
 * Both bodies must have positive inverse mass. Pair material values in
 * [0,1]; contact_slop [0,1/16] is the maximum approximate positive gap
 * for an early impulse. max_samples 1..128 per rotational cast. */
typedef struct sat_sphere3_ccd_pair_params {
    sat_sphere3_ccd_params_t step;
    sat_vec3_t box_half;
    sat_fx16_t restitution, friction, contact_slop;
    uint8_t max_samples;
} sat_sphere3_ccd_pair_params_t;

enum {
    SAT_SPHERE3_CCD_PAIR_BLOCK_NONE=0,
    SAT_SPHERE3_CCD_PAIR_BLOCK_BUDGET=1,
    SAT_SPHERE3_CCD_PAIR_BLOCK_GAP=2
};
typedef struct sat_sphere3_ccd_pair_result {
    sat_fx16_t elapsed, remaining;
    sat_contact3_result_t last_contact; /* zero if no resolved contact */
    uint8_t impacts, conservative_hits, exhausted, blocked_reason;
} sat_sphere3_ccd_pair_result_t;

/* Kick both bodies once, sweep their relative motion, drift both to the
 * conservative TOI, then resolve equal/opposite impulses at a shared
 * world point. Rebuild the OBB from the updated box orientation and
 * re-query remaining time after each contact. The geometric rotational
 * path uses normalized Euler, and impulses use body angular velocities.
 * All states and outputs are transactional on error. A partial SAT_OK
 * result may return with budget/gap block or impact exhaustion; the
 * blocked contact has not received an impulse. Resume using the returned
 * bodies, duration=remaining, and zero kicks. No world/island scheduling.
 * The two mutable bodies and result must not alias each other or inputs. */
sat_result_t sat_sphere3_ccd_step_pair(sat_rigidbody3_t* sphere_body,
    sat_rigidbody3_t* box_body, const sat_vec3_t* sphere_delta_velocity,
    const sat_vec3_t* box_delta_velocity, const sat_sphere3_ccd_pair_params_t* params,
    sat_sphere3_ccd_pair_result_t* result);

#ifdef __cplusplus
}
#endif
#endif
