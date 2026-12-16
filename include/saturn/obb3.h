#ifndef SATURN_OBB3_H
#define SATURN_OBB3_H
#include "saturn/collide3d.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Right-handed orthonormal local X/Y/Z axes in world coordinates, Q16.16.
 * Supported envelope: abs(center components) <= 1024, 0 < half extents <=
 * 128. Axes must be unit and mutually perpendicular within 1/512 in
 * squared length/dot product, and right-handed. No allocation or globals. */
typedef struct sat_obb3 {
    sat_vec3_t center;
    sat_vec3_t half;
    sat_vec3_t axis[3];
} sat_obb3_t;

/* Normal points from first shape toward second. Depth >= 0, touching counts.
 * Box/box feature: 0..2 A face axes, 3..5 B face axes, 6..14 A_i x B_j
 * in row-major order. Sphere feature: 0..5 local signed faces (-,+),
 * 6 exterior closest point (may be a face/edge/corner).
 * This is a separating-axis result, NOT a contact manifold. */
typedef struct sat_obb3_contact {
    sat_vec3_t normal;
    sat_fx16_t depth;
    uint8_t feature;
} sat_obb3_contact_t;

/* Read translation and basis columns from a rigid row-major affine matrix.
 * Rejects scale, shear and reflections. On failure output is unchanged. */
sat_result_t sat_obb3_from_matrix(const sat_mat4_t* matrix,
    const sat_vec3_t* half, sat_obb3_t* out);

/* On SAT_OK, *found is 0 or 1. Output contact (and optional box point)
 * is unchanged on a miss. Invalid inputs leave all outputs unchanged.
 * Sphere radius must be in (0,128], center within the same envelope.
 * Box point is a point on the box surface, including for interior spheres. */
sat_result_t sat_obb3_sphere_contact(const sat_obb3_t* box,
    const sat_sphere_t* sphere, sat_obb3_contact_t* out,
    sat_vec3_t* optional_box_point, uint8_t* found);

/* Translational sphere sweep against a fixed-orientation OBB. t is a
 * conservative Q16.16 fraction of the segment from sphere->center to
 * end_center (both within the center envelope). Normal points box-to-sphere.
 * point and normal approximate the contact at internal Q0.24 time, rather
 * than at the rounded-down t. initial_overlap includes initial touching.
 * conservative is set for possible sub-grid grazing hits (may be near misses).
 * For a translating box, subtract its displacement from end_center and
 * translate the reported point by the box motion at impact. No angular CCD.
 * On miss only *found changes; on invalid input no output changes. */
typedef struct sat_obb3_sphere_hit {
    sat_fx16_t t;
    sat_vec3_t point, normal;
    uint8_t initial_overlap, conservative;
} sat_obb3_sphere_hit_t;

sat_result_t sat_obb3_sphere_cast(const sat_obb3_t* box,
    const sat_sphere_t* sphere, const sat_vec3_t* end_center,
    sat_obb3_sphere_hit_t* out, uint8_t* found);

#define SAT_OBB3_ROT_CAST_MAX_SAMPLES 128

/* Result of a potentially nonconvex rotational sweep. hit.t is a safe
 * lower bound on the first possible impact in Q16.16 segment time.
 * hit.normal/point are approximate geometry at that sample. An uncertain
 * hit (hit.conservative) must be treated as a possible contact, not a
 * proven intersection. If budget_exhausted is set the unsearched suffix
 * may contain an impact; do not apply an impulse using this geometry.
 * samples is the number of rotational distance evaluations (0 for the
 * translational fast path). */
typedef struct sat_obb3_rot_sphere_hit {
    sat_obb3_sphere_hit_t hit;
    uint8_t samples, budget_exhausted;
} sat_obb3_rot_sphere_hit_t;

/* Rotate the box while sweeping the sphere. angular_delta is WORLD radians
 * across the segment, each component in [-0.5,0.5] (Q16.16). The motion
 * uses R(t) of normalize((t*angular_delta/2, 1)), matching the rigidbody
 * normalized Euler orientation path in real arithmetic. Box center is
 * fixed; subtract prescribed box translation from end_center if needed.
 * Same numeric envelope as the translational cast. max_samples 1..128.
 * Uses bounded conservative advancement, not a convex-minimum search.
 * On an unresolved interval returns SAT_OK and found=1 (uncertain hit);
 * on a certified miss only *found changes; on error all outputs unchanged.
 * Zero angular_delta delegates to sat_obb3_sphere_cast. */
sat_result_t sat_obb3_sphere_cast_rotating(const sat_obb3_t* box,
    const sat_sphere_t* sphere, const sat_vec3_t* end_center,
    const sat_vec3_t* angular_delta, uint8_t max_samples,
    sat_obb3_rot_sphere_hit_t* out, uint8_t* found);

/* Same rotating cast, restricted to [start_time,start_time+duration]
 * of the original normalized Euler tick. Times are Q16.16; duration>0,
 * start_time>=0, sum<=1. angular_delta is the full-tick parameter.
 * box.axis is the original basis at time zero, box.center is the center
 * at the interval start. Sphere centers are relative to that fixed center
 * as in the original cast. Returned hit.t is normalized to the interval.
 * This preserves the prescribed path across successive impact queries. */
sat_result_t sat_obb3_sphere_cast_rotating_interval(const sat_obb3_t* box,
    const sat_sphere_t* sphere, const sat_vec3_t* end_center,
    const sat_vec3_t* angular_delta, sat_fx16_t start_time,
    sat_fx16_t duration, uint8_t max_samples,
    sat_obb3_rot_sphere_hit_t* out, uint8_t* found);

/* Approximate signed gap and closest geometry at an absolute tick time.
 * signed_gap <= 0 indicates touching/penetration; positive is separation.
 * Uses the same projected model as the rotating cast. box.center and
 * sphere.center are their positions at time; box.axis is the time-zero
 * basis. All numeric limits remain unchanged; invalid input leaves out
 * unchanged. Geometry is available even when the sphere is separated. */
typedef struct sat_obb3_rot_sphere_sample {
    sat_vec3_t point, normal;
    sat_fx16_t signed_gap;
} sat_obb3_rot_sphere_sample_t;
sat_result_t sat_obb3_sphere_rotating_sample(const sat_obb3_t* box,
    const sat_sphere_t* sphere, const sat_vec3_t* angular_delta,
    sat_fx16_t time, sat_obb3_rot_sphere_sample_t* out);

/* 15-axis SAT, normalized axes for comparable depth. Cross axes shorter
 * than 1/1024 are skipped. Fixed-point rounding and this near-parallel
 * threshold can affect grazing contacts; not an exact geometric predicate.
 * Ties prefer the first axis. Coincident centers use axis sign as authored. */
sat_result_t sat_obb3_contact(const sat_obb3_t* a, const sat_obb3_t* b,
    sat_obb3_contact_t* out, uint8_t* found);

/* Strongest sampled SAT axis (same feature numbering as contact).
 * signed_gap > 0 is a projected separating gap, NOT Euclidean distance;
 * <= 0 is a candidate overlap/touch under the accepted basis tolerance.
 * Available even for separated boxes. No output change on invalid input. */
typedef struct sat_obb3_separation {
    sat_vec3_t normal;
    sat_fx16_t signed_gap;
    uint8_t feature;
} sat_obb3_separation_t;
sat_result_t sat_obb3_separation(const sat_obb3_t* a,const sat_obb3_t* b,
    sat_obb3_separation_t* out);

typedef struct sat_obb3_cast_hit {
    sat_fx16_t t; /* conservative lower bound, Q16 fraction of segment */
    sat_obb3_separation_t axis; /* approximate geometry at t */
    uint8_t initial_overlap, conservative, samples, budget_exhausted;
} sat_obb3_cast_hit_t;

/* Swept SAT for two translating fixed-orientation boxes. End centers
 * must fit the existing envelope. Outward-rounded entry/exit fractions
 * may report a sub-grid near miss; future candidates are conservative.
 * No persistent manifold; query actual contact at the advanced pose.
 * samples=0, budget_exhausted=0. On miss only found changes; invalid
 * input leaves all outputs unchanged. */
sat_result_t sat_obb3_cast(const sat_obb3_t* a,const sat_obb3_t* b,
    const sat_vec3_t* end_a,const sat_vec3_t* end_b,
    sat_obb3_cast_hit_t* out,uint8_t* found);

/* Two boxes may translate and rotate simultaneously. World angular
 * deltas per segment, each component in [-0.5,0.5] Q16 radians.
 * Uses normalized Euler paths and conservative advancement on separating
 * projections. max_samples 1..128; zero spin delegates to swept SAT.
 * Unresolved search gives found=1 and budget_exhausted=1 (not a proven
 * contact, do not use for impulses). Other future hits may be near
 * misses. On certified miss only found changes; on error none change. */
sat_result_t sat_obb3_cast_rotating(const sat_obb3_t* a,const sat_obb3_t* b,
    const sat_vec3_t* end_a,const sat_vec3_t* end_b,
    const sat_vec3_t* angular_a,const sat_vec3_t* angular_b,uint8_t max_samples,
    sat_obb3_cast_hit_t* out,uint8_t* found);

#define SAT_OBB3_MANIFOLD_MAX 4

typedef struct sat_obb3_manifold_point {
    sat_vec3_t point; /* world-space midpoint of paired surface points */
    sat_fx16_t depth; /* nonnegative point penetration */
} sat_obb3_manifold_point_t;

typedef struct sat_obb3_manifold {
    sat_obb3_contact_t axis; /* A-to-B SAT normal, depth and feature */
    sat_obb3_manifold_point_t points[SAT_OBB3_MANIFOLD_MAX];
    uint8_t count;
    uint8_t approximate; /* support midpoint fallback, not clipped geometry */
} sat_obb3_manifold_t;

/* Face contacts: clip incident quad against reference face side planes and
 * penetration plane, then reduce deterministically to <=4 distinct points.
 * Edge contacts: closest points of the selected finite supporting segments.
 * A rare empty clip due to basis/rounding tolerance uses a flagged support
 * midpoint fallback. On miss only *found changes; on error no output changes.
 * Same numeric envelope as sat_obb3_contact. No persistent contact IDs. */
sat_result_t sat_obb3_manifold(const sat_obb3_t* a, const sat_obb3_t* b,
    sat_obb3_manifold_t* out, uint8_t* found);
#ifdef __cplusplus
}
#endif
#endif

