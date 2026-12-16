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

#ifdef __cplusplus
}
#endif
#endif
