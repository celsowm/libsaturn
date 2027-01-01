#ifndef SATURN_MATH3D_H
#define SATURN_MATH3D_H

#include <stdint.h>

#include "saturn/core.h"
#include "saturn/detail/divu.h"
#include "saturn/math_trig.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* 3D vector / matrix types (16.16 fixed point)                         */
/* ------------------------------------------------------------------ */
typedef struct sat_vec3 {
    sat_fx16_t x;
    sat_fx16_t y;
    sat_fx16_t z;
} sat_vec3_t;

typedef struct sat_vec4 {
    sat_fx16_t x;
    sat_fx16_t y;
    sat_fx16_t z;
    sat_fx16_t w;
} sat_vec4_t;

/* Right-handed rotation, vector part xyz and scalar part w in Q16.16. */
typedef struct sat_quat {
    sat_fx16_t x, y, z, w;
} sat_quat_t;

/* Row-major 4x4 matrix: element (row, col) at m[row * 4 + col]. */
typedef struct sat_mat4 {
    sat_fx16_t m[16];
} sat_mat4_t;

/* Row-major 3x4 affine matrix. Translation occupies m[3], m[7], m[11].
 * The implicit fourth row is [0, 0, 0, SAT_FX16_ONE]. */
typedef struct sat_affine3 {
    sat_fx16_t m[12];
} sat_affine3_t;

/* ------------------------------------------------------------------ */
/* Scalar helpers                                                      */
/* ------------------------------------------------------------------ */
sat_fx16_t sat_fx16_from_int(int32_t v);
int32_t sat_fx16_to_int(sat_fx16_t v);
/* Round the signed product down to Q16.16 and wrap to 32 bits. */
static inline sat_fx16_t sat_fx16_mul(sat_fx16_t a, sat_fx16_t b) {
    return (sat_fx16_t)(((int64_t)a * b) >> 16);
}

#if defined(__sh__)
/* Keep the quotient bound check out of the common DIVU path. */
static __attribute__((cold, noinline)) sat_fx16_t
sat_detail_fx16_div_small(sat_fx16_t a, sat_fx16_t b) {
    if (!b) return 0;
    const uint32_t dividend = a < 0 ? 0u - (uint32_t)a : (uint32_t)a;
    const uint32_t divisor = b < 0 ? 0u - (uint32_t)b : (uint32_t)b;
    /* Keep the magnitude below INT32_MAX, including the two-negative
     * overflow case in SH7604 section 10.3.3. */
    const uint32_t limit = (divisor << 15) - (divisor > 32768u);
    if (dividend >= limit) {
        if (a == INT32_MIN && b == -1) return 0;
        /* Divide the integer part first. Its remainder has magnitude
         * below |b|, so scaling it by 65536 always fits DIVU's quotient. */
        *(volatile uint32_t*)SAT_DETAIL_DIVU_WORD = (uint32_t)a;
        const uint32_t integer = *(volatile uint32_t*)SAT_DETAIL_DIVU_WORD;
        const int32_t remainder = (int32_t)*(volatile uint32_t*)SAT_DETAIL_DIVU_HIGH;
        return (sat_fx16_t)((integer << 16) + (uint32_t)sat_detail_divu_scaled(remainder));
    }
    return sat_detail_divu_scaled(a);
}
#endif

/* Truncate toward zero, wrapping to 32 bits. A zero divisor returns zero. */
static inline sat_fx16_t sat_fx16_div(sat_fx16_t a, sat_fx16_t b) {
#if defined(__sh__)
    /* Cancel the Q16 scale for a known integer divisor. GCC emits short
     * shift or multiply sequences for small divisors. For larger ones
     * DVDNT avoids both the 64-bit setup and a possible libgcc shift. */
    if (__builtin_constant_p(b) && (uint32_t)b % SAT_FX16_ONE == 0) {
        const int32_t divisor = b / SAT_FX16_ONE;
        if (!divisor) return 0;
        if (divisor == -1) return (sat_fx16_t)(0u - (uint32_t)a);
        if (__builtin_constant_p(a) || (divisor >= -3 && divisor <= 3))
            return a / divisor;
        *(volatile uint32_t*)SAT_DETAIL_DIVU_DIVISOR = (uint32_t)divisor;
        *(volatile uint32_t*)SAT_DETAIL_DIVU_WORD = (uint32_t)a;
        return (sat_fx16_t)*(volatile uint32_t*)SAT_DETAIL_DIVU_WORD;
    }
    /* Writing DVSR alone does not start a division. Both paths reuse it. */
    *(volatile uint32_t*)SAT_DETAIL_DIVU_DIVISOR = (uint32_t)b;
    /* Divisors outside [-ONE, ONE] guarantee a signed 32-bit quotient.
     * For smaller divisors, compare the magnitudes before starting DIVU. */
    if (__builtin_expect((uint32_t)b + 65536u > 131072u, 1))
        return sat_detail_divu_scaled(a);
    return sat_detail_fx16_div_small(a, b);
#else
    return b ? (sat_fx16_t)(((int64_t)a * SAT_FX16_ONE) / b) : 0;
#endif
}

/* sat_fx16_div without the range check. The caller guarantees b != 0 and a
 * quotient that fits in Q16.16, which always holds when |b| > SAT_FX16_ONE.
 * Outside that contract the result is unspecified. */
static inline sat_fx16_t sat_fx16_div_unchecked(sat_fx16_t a, sat_fx16_t b) {
#if defined(__sh__)
    if (__builtin_constant_p(b)) return sat_fx16_div(a, b);
    *(volatile uint32_t*)SAT_DETAIL_DIVU_DIVISOR = (uint32_t)b;
    return sat_detail_divu_scaled(a);
#else
    return sat_fx16_div(a, b);
#endif
}

/* Exact floor for positive Q16.16 inputs, zero otherwise. On SH-2 the
 * square root, vector length and normalization may use the divider. */
sat_fx16_t sat_fx16_sqrt(sat_fx16_t v);

/* A 16.16 value carries no more information negated than an int32_t does, so
 * this is a plain branch rather than a library call -- the same reason
 * sat_gouraud_rgb (saturn/vdp1.h) is header-only. */
static inline sat_fx16_t sat_fx16_abs(sat_fx16_t v) {
    return (v < 0) ? -v : v;
}

/* Q16.16 degrees round to the nearest binary angle, with ties away from
 * zero. Sine and cosine interpolate the shared 256-entry table. */
sat_fx16_t sat_sin_deg(sat_fx16_t degrees);
sat_fx16_t sat_cos_deg(sat_fx16_t degrees);
sat_fx16_t sat_tan_deg(sat_fx16_t degrees);
/* Both outputs are optional, as in sat_sincos16. */
void sat_sincos_deg(sat_fx16_t degrees, sat_fx16_t* sine, sat_fx16_t* cosine);

/* Whole degrees wrap over a full turn and use the same interpolation. */
sat_fx16_t sat_sin_deg_whole(int32_t degrees);
sat_fx16_t sat_cos_deg_whole(int32_t degrees);

/* ------------------------------------------------------------------ */
/* Vector helpers                                                      */
/* ------------------------------------------------------------------ */
/* All operate on 16.16 components, so a world coordinate of a few hundred
 * units is well inside range. Products of two large vectors are not: a cross
 * product of components near 32768 overflows, which in practice means keeping
 * scene coordinates in the hundreds rather than the tens of thousands. */

void sat_vec3_set(sat_vec3_t* out, sat_fx16_t x, sat_fx16_t y, sat_fx16_t z);
void sat_vec3_add(sat_vec3_t* out, const sat_vec3_t* a, const sat_vec3_t* b);
void sat_vec3_sub(sat_vec3_t* out, const sat_vec3_t* a, const sat_vec3_t* b);
void sat_vec3_scale(sat_vec3_t* out, const sat_vec3_t* a, sat_fx16_t s);
/* Round the sum of all three products down once. The result wraps to
 * signed Q16.16 and is zero for a null input. MAC.L needs SR.S clear, as it
 * is in all compiled code. Assembly that sets S must clear it before
 * calling back into C. */
static inline sat_fx16_t sat_vec3_dot(const sat_vec3_t* a, const sat_vec3_t* b) {
    if (!a || !b) return 0;
#if defined(__sh__)
    /* Separate post-increment registers are required even for a == b. */
    uint32_t high, low;
    __asm__ volatile(
        "clrmac\n\t"
        "mac.l @%0+,@%1+\n\t"
        "mac.l @%0+,@%1+\n\t"
        "mac.l @%0+,@%1+\n\t"
        "sts mach,%2\n\t"
        "sts macl,%3\n\t"
        "xtrct %2,%3"
        : "+&r"(a), "+&r"(b), "=&r"(high), "=&r"(low)
        :
        : "mach", "macl", "memory");
    return (sat_fx16_t)low;
#else
    /* Unsigned accumulation retains bits 16..47 even on signed overflow. */
    const uint64_t sum = (uint64_t)((int64_t)a->x * b->x) +
                         (uint64_t)((int64_t)a->y * b->y) +
                         (uint64_t)((int64_t)a->z * b->z);
    return (sat_fx16_t)(sum >> 16);
#endif
}

/* out[i] = sat_vec3_dot(&a[i], &b[i]) for count contiguous pairs. a and b
 * may be the same array. out must not overlap either one. A null pointer
 * leaves out untouched. */
static inline void sat_vec3_dot_array(sat_fx16_t* out, const sat_vec3_t* a,
                                      const sat_vec3_t* b, uint32_t count) {
    if (!out || !a || !b || !count) return;
#if defined(__sh__)
    uint32_t high, low;
    __asm__ volatile(
        "1:\n\t"
        "clrmac\n\t"
        "mac.l @%0+,@%1+\n\t"
        "mac.l @%0+,@%1+\n\t"
        "mac.l @%0+,@%1+\n\t"
        "dt %3\n\t"
        "sts mach,%4\n\t"
        "sts macl,%5\n\t"
        "xtrct %4,%5\n\t"
        "mov.l %5,@%2\n\t"
        "bf.s 1b\n\t"
        "add #4,%2"
        : "+&r"(a), "+&r"(b), "+&r"(out), "+&r"(count), "=&r"(high), "=&r"(low)
        :
        : "mach", "macl", "t", "memory");
#else
    for (uint32_t i = 0; i < count; ++i) out[i] = sat_vec3_dot(&a[i], &b[i]);
#endif
}

/* Right-handed cross product: out = a x b. */
void sat_vec3_cross(sat_vec3_t* out, const sat_vec3_t* a, const sat_vec3_t* b);

sat_fx16_t sat_vec3_length(const sat_vec3_t* v);

/* Scales `v` to unit length. A zero-length vector is left at zero rather than
 * producing a division by zero, so callers can normalise unconditionally. */
void sat_vec3_normalize(sat_vec3_t* out, const sat_vec3_t* v);

/* ------------------------------------------------------------------ */
/* Quaternion rotations                                                */
/* ------------------------------------------------------------------ */
/* Outputs may alias inputs of the same type. Rotation operations require
 * unit quaternions (squared length within 1/128 of one). Invalid arguments
 * leave the output untouched. */
sat_result_t sat_quat_identity(sat_quat_t* out);
/* Accepts any Q16.16 components. Zero becomes identity. */
sat_result_t sat_quat_normalize(sat_quat_t* out, const sat_quat_t* q);
/* Normalizes the axis internally. A zero axis is invalid. */
sat_result_t sat_quat_from_axis_angle(
    sat_quat_t* out, const sat_vec3_t* axis, sat_fx16_t degrees);
/* The conjugate inverts a unit rotation. */
sat_result_t sat_quat_conjugate(sat_quat_t* out, const sat_quat_t* q);
/* Hamilton product a * b applies b first, then a. */
sat_result_t sat_quat_multiply(sat_quat_t* out, const sat_quat_t* a, const sat_quat_t* b);
/* Shortest-arc normalized linear interpolation. Clamps t to [0, ONE]. */
sat_result_t sat_quat_nlerp(
    sat_quat_t* out, const sat_quat_t* a, const sat_quat_t* b, sat_fx16_t t);
/* Returns SAT_ERR_OVERFLOW if a rotated component falls outside Q16.16. */
sat_result_t sat_quat_rotate_vec3(sat_vec3_t* out, const sat_quat_t* q, const sat_vec3_t* v);
/* A null translation produces a pure rotation. */
sat_result_t sat_quat_to_affine3(
    sat_affine3_t* out, const sat_quat_t* q, const sat_vec3_t* translation);
sat_result_t sat_quat_to_mat4(
    sat_mat4_t* out, const sat_quat_t* q, const sat_vec3_t* translation);

/* ------------------------------------------------------------------ */
/* Matrix construction / math                                          */
/* ------------------------------------------------------------------ */
sat_result_t sat_affine3_identity(sat_affine3_t* out);
/* Rejects a non-affine fourth row before writing to out. */
sat_result_t sat_affine3_from_mat4(sat_affine3_t* out, const sat_mat4_t* matrix);
sat_result_t sat_affine3_to_mat4(sat_mat4_t* out, const sat_affine3_t* matrix);
/* Computes a * b, rounding each sum of three products down once before
 * adding the parent translation. Results wrap to Q16.16. The output may
 * alias either or both inputs. */
sat_result_t sat_affine3_multiply(
    sat_affine3_t* out, const sat_affine3_t* a, const sat_affine3_t* b);
/* Applies the linear part and translation. Supports in-place transforms. */
sat_result_t sat_affine3_transform_point(
    sat_vec3_t* out, const sat_affine3_t* matrix, const sat_vec3_t* point);

sat_result_t sat_mat4_identity(sat_mat4_t* out);
/* Two affine inputs use sat_affine3_multiply rounding. General 4x4
 * multiplication rounds each product down before summation. */
sat_result_t sat_mat4_multiply(sat_mat4_t* out, const sat_mat4_t* a, const sat_mat4_t* b);
sat_result_t sat_mat4_translate(sat_mat4_t* out, sat_fx16_t tx, sat_fx16_t ty, sat_fx16_t tz);
sat_result_t sat_mat4_scale(sat_mat4_t* out, sat_fx16_t sx, sat_fx16_t sy, sat_fx16_t sz);
sat_result_t sat_mat4_rotate_x(sat_mat4_t* out, sat_fx16_t degrees);
sat_result_t sat_mat4_rotate_y(sat_mat4_t* out, sat_fx16_t degrees);
sat_result_t sat_mat4_rotate_z(sat_mat4_t* out, sat_fx16_t degrees);

/* Reflect world positions about the plane through point with unit normal.
 * Multiply this matrix on the left of a model-to-world transform. The
 * reflection reverses winding, so reverse face indices for back-face culling.
 * A non-unit normal (length error above 4 raw Q16.16 units) or an out-of-range
 * translation returns SAT_ERR_INVALID_ARG without changing out. */
sat_result_t sat_mat4_reflection(sat_mat4_t* out, const sat_vec3_t* point,
                                  const sat_vec3_t* normal);

/* Right-handed view matrix (camera looks down -Z). */
sat_result_t sat_mat4_look_at(
    sat_mat4_t* out,
    const sat_vec3_t* eye,
    const sat_vec3_t* center,
    const sat_vec3_t* up
);

/* OpenGL-style perspective projection. fov_y in degrees, aspect = w/h. */
sat_result_t sat_mat4_perspective(
    sat_mat4_t* out,
    sat_fx16_t fov_y,
    sat_fx16_t aspect,
    sat_fx16_t near_z,
    sat_fx16_t far_z
);

sat_result_t sat_mat4_transform_vec4(
    const sat_mat4_t* matrix,
    const sat_vec4_t* v,
    sat_vec4_t* out
);

/* Projects a world point through a pre-computed view-projection matrix to
 * screen pixels, (0,0) top-left. Returns SAT_ERR_UNSUPPORTED when the point is
 * behind the camera (w <= 0); callers must skip drawing then. */
sat_result_t sat_project_to_screen(
    const sat_mat4_t* view_proj,
    sat_fx16_t x,
    sat_fx16_t y,
    sat_fx16_t z,
    int16_t screen_w,
    int16_t screen_h,
    int16_t* out_x,
    int16_t* out_y
);

#ifdef __cplusplus
}
#endif

#endif /* SATURN_MATH3D_H */
