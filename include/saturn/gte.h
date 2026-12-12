#ifndef SATURN_GTE_H
#define SATURN_GTE_H

/* PlayStation GTE arithmetic, bit-exact, for ports of PS1 games.
 *
 * A PS1 game keeps its rotations as 3x3 matrices of signed 4.12 entries and multiplies them
 * with the GTE (MVMVA, or the libgte MulMatrix family). A port that must match the original's
 * results bit for bit (replays, collisions, AI that reads poses) needs the same saturation and
 * rounding. The C below is the definition and builds anywhere; on the SH-2 the product is a
 * hand-scheduled routine (src/core/math3d/gte_rotation_sh2.s) with the same results.
 * No allocation, initialization or target API is used. */

#include <stdint.h>
#include "saturn/int_math.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A GTE rotation: signed 4.12 entries, row-major. */
typedef struct {
    int16_t m[3][3];
} sat_gte_matrix_t;

static inline int16_t sat_gte_sat16(int32_t v) {
    return (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
}

/* out[i][j] = sat16(floor(sum_k a[i][k] * b[k][j] / 4096)): MVMVA with sf=1, lm=0 on each
 * column of b, the exact 64-bit sum before the shift. out must be neither a nor b.
 * Each 16x16 product fits 32 bits; floor(sum/4096) is the sum of each product's floor plus
 * the carry of their low 12 bits, so no 64-bit arithmetic is needed. */
static inline void sat_gte_mul_rot_c(const sat_gte_matrix_t* a, const sat_gte_matrix_t* b,
                                     sat_gte_matrix_t* out) {
    for (unsigned j = 0; j < 3u; ++j)
        for (unsigned i = 0; i < 3u; ++i) {
            const int32_t p0 = (int32_t)a->m[i][0] * b->m[0][j];
            const int32_t p1 = (int32_t)a->m[i][1] * b->m[1][j];
            const int32_t p2 = (int32_t)a->m[i][2] * b->m[2][j];
            out->m[i][j] = sat_gte_sat16(sat_floor_shift_i32(p0, 12u) +
                sat_floor_shift_i32(p1, 12u) + sat_floor_shift_i32(p2, 12u) +
                (int32_t)((uint32_t)((p0 & 4095) + (p1 & 4095) + (p2 & 4095)) >> 12));
        }
}

#if defined(__sh__)
/* The SH-2 routine: same results, out neither a nor b. It follows the GCC ABI and touches
 * only r0 to r7, MACH and MACL, so assembly may call it with r8 to r14 live.
 * About 120 cycles when nothing saturates (MAC.W, no taken branch). */
void sat_gte_mul_rot_sh2(const sat_gte_matrix_t* a, const sat_gte_matrix_t* b,
                         sat_gte_matrix_t* out);
#endif

/* The product for any arguments, out may be a or b. */
static inline void sat_gte_mul_rot(const sat_gte_matrix_t* a, const sat_gte_matrix_t* b,
                                   sat_gte_matrix_t* out) {
    sat_gte_matrix_t temporary;
    sat_gte_matrix_t* const r = (out == a || out == b) ? &temporary : out;
#if defined(__sh__)
    sat_gte_mul_rot_sh2(a, b, r);
#else
    sat_gte_mul_rot_c(a, b, r);
#endif
    /* Nine halfword moves: assigning this 18-byte struct is a memcpy call on the SH-2. */
    if (r != out)
        for (unsigned i = 0; i < 3u; ++i)
            for (unsigned j = 0; j < 3u; ++j) out->m[i][j] = temporary.m[i][j];
}

#ifdef __cplusplus
}
#endif

#endif
