/* Timed public API calls and raw results for harness/scripts/math_bench.py. */
#include "saturn/app.h"
#include "saturn/math3d.h"
#include "saturn/time.h"

#ifdef MATH_BENCH_YAUL
#include <gamemath/fix16/fix16_mat43.h>
#include <gamemath/fix16/fix16_trig.h>
#endif

enum { COUNT = 256, REPEATS = 8, TRIALS = 7 };
enum { MUL, DIV, SQRT, SQRT_WIDE, DOT, LENGTH, NORMALIZE, SINCOS, AFFINE,
       DIV_UNCHECKED, DOT_ARRAY, OPERATIONS };
enum { SATURN, OTHER };
#ifdef MATH_BENCH_DIVISOR
#define DIVISOR(i) SAT_FX16(MATH_BENCH_DIVISOR)
#else
#define DIVISOR(i) in->b[i]
#endif

#if defined(MATH_BENCH_YAUL) || defined(MATH_BENCH_JO)
#define MATH_BENCH_COMPARE
enum { LIBRARIES = 2 };
#else
enum { LIBRARIES = 1 };
#endif

typedef struct {
    sat_fx16_t a[COUNT], b[COUNT], root[COUNT], wide[COUNT];
    sat_vec3_t v[COUNT], w[COUNT];
    uint32_t angle[COUNT];
    sat_affine3_t left[COUNT], right[COUNT];
} input_t;

typedef struct {
    sat_fx16_t mul[COUNT], div[COUNT], root[COUNT], wide[COUNT], dot[COUNT], length[COUNT];
    sat_vec3_t normalized[COUNT];
    sat_fx16_t sine[COUNT], cosine[COUNT];
    sat_affine3_t affine[COUNT];
    sat_fx16_t div_unchecked[COUNT], dot_array[COUNT];
} output_t;

struct {
    uint32_t done, count, repeats, trials, libraries, frequency;
    uint32_t ticks[LIBRARIES][OPERATIONS][TRIALS];
    input_t inputs;
    output_t outputs[LIBRARIES];
    sat_fx16_t length_260[LIBRARIES];
} g_math_bench;

static uint32_t seed = 0x51A7BEEFu;
static uint32_t random_word(void) {
    seed = seed * 1664525u + 1013904223u;
    return seed;
}

static sat_vec3_t vector(void) {
    /* Lengths below 111 keep the squared norm in signed Q16.16. */
    const sat_vec3_t v = {
        (int32_t)(random_word() >> 9) - SAT_FX16(64),
        (int32_t)(random_word() >> 9) - SAT_FX16(64),
        (int32_t)(random_word() >> 9) - SAT_FX16(64)
    };
    return v;
}

static sat_affine3_t matrix(uint16_t angle, sat_vec3_t p) {
    sat_fx16_t s, c;
    sat_sincos16(angle, &s, &c);
    const sat_affine3_t m = {{c, -s, 0, p.x, s, c, 0, p.y, 0, 0, SAT_FX16_ONE, p.z}};
    return m;
}

/* The barrier keeps every batch observable. Only the two FRT reads, loops
 * and public operations are timed. The host checks all final outputs. */
#define MEASURE(library, operation, call) do {                                  \
    const uint16_t start = sat_time_frc();                                      \
    for (unsigned batch = 0; batch < REPEATS; ++batch) {                        \
        for (unsigned i = 0; i < COUNT; ++i) { call; }                          \
        __asm__ volatile("" ::: "memory");                                     \
    }                                                                           \
    const uint16_t elapsed = (uint16_t)(sat_time_frc() - start);                \
    if (trial >= 0) g_math_bench.ticks[library][operation][trial] = elapsed;    \
} while (0)

_Static_assert(sizeof(input_t) == 35 * sizeof(int32_t) * COUNT, "input layout");
_Static_assert(sizeof(output_t) == 25 * sizeof(int32_t) * COUNT, "output layout");

#ifdef MATH_BENCH_JO_MAT4
static sat_mat4_t sat_left[COUNT], sat_right[COUNT], sat_composed[COUNT];
#endif

/* Separate arrays, like the other libraries. Inside input_t GCC derives one
 * pointer from the other on every iteration. */
static sat_vec3_t sat_vectors[COUNT], sat_others[COUNT];

static void measure_saturn(int trial) {
    const input_t* in = &g_math_bench.inputs;
    output_t* out = &g_math_bench.outputs[SATURN];
    MEASURE(SATURN, MUL, out->mul[i] = sat_fx16_mul(in->a[i], in->b[i]));
    MEASURE(SATURN, DIV, out->div[i] = sat_fx16_div(in->a[i], DIVISOR(i)));
    MEASURE(SATURN, SQRT, out->root[i] = sat_fx16_sqrt(in->root[i]));
    MEASURE(SATURN, SQRT_WIDE, out->wide[i] = sat_fx16_sqrt(in->wide[i]));
    MEASURE(SATURN, DOT, out->dot[i] = sat_vec3_dot(&sat_vectors[i], &sat_others[i]));
    MEASURE(SATURN, LENGTH, out->length[i] = sat_vec3_length(&in->v[i]));
    MEASURE(SATURN, NORMALIZE, sat_vec3_normalize(&out->normalized[i], &in->v[i]));
    MEASURE(SATURN, SINCOS, sat_sincos16(in->angle[i], &out->sine[i], &out->cosine[i]));
#ifdef MATH_BENCH_JO_MAT4
    MEASURE(SATURN, AFFINE, sat_mat4_multiply(&sat_composed[i], &sat_left[i], &sat_right[i]));
#else
    MEASURE(SATURN, AFFINE, sat_affine3_multiply(&out->affine[i], &in->left[i], &in->right[i]));
#endif
    MEASURE(SATURN, DIV_UNCHECKED,
            out->div_unchecked[i] = sat_fx16_div_unchecked(in->a[i], DIVISOR(i)));
    /* One call covers the whole batch. */
    MEASURE(SATURN, DOT_ARRAY, {
        sat_vec3_dot_array(out->dot_array, sat_vectors, sat_others, COUNT);
        break;
    });
}

#ifdef MATH_BENCH_YAUL
static fix16_vec3_t vectors[COUNT], other[COUNT], normalized[COUNT];
static fix16_mat43_t left[COUNT], right[COUNT], composed[COUNT];

static fix16_vec3_t vector_to_yaul(sat_vec3_t v) {
    return (fix16_vec3_t){v.x, v.y, v.z};
}

static fix16_mat43_t matrix_to_yaul(const sat_affine3_t* m) {
    fix16_mat43_t result;
    for (unsigned row = 0; row < 3; ++row) {
        const sat_fx16_t* p = &m->m[row * 4];
        result.rotation.row[row] = (fix16_vec3_t){p[0], p[1], p[2]};
    }
    result.translation = (fix16_vec3_t){m->m[3], m->m[7], m->m[11]};
    return result;
}

static void prepare_other(unsigned i, const input_t* in) {
    vectors[i] = vector_to_yaul(in->v[i]);
    other[i] = vector_to_yaul(in->w[i]);
    left[i] = matrix_to_yaul(&in->left[i]);
    right[i] = matrix_to_yaul(&in->right[i]);
}

static void measure_other(int trial) {
    const input_t* in = &g_math_bench.inputs;
    output_t* out = &g_math_bench.outputs[OTHER];
    MEASURE(OTHER, MUL, out->mul[i] = fix16_mul(in->a[i], in->b[i]));
    MEASURE(OTHER, DIV, out->div[i] = fix16_div(in->a[i], DIVISOR(i)));
    MEASURE(OTHER, SQRT, out->root[i] = fix16_sqrt(in->root[i]));
    MEASURE(OTHER, SQRT_WIDE, out->wide[i] = fix16_sqrt(in->wide[i]));
    MEASURE(OTHER, DOT, out->dot[i] = fix16_vec3_dot(&vectors[i], &other[i]));
    MEASURE(OTHER, LENGTH, out->length[i] = fix16_vec3_length(&vectors[i]));
    MEASURE(OTHER, NORMALIZE, fix16_vec3_normalized(&vectors[i], &normalized[i]));
    MEASURE(OTHER, SINCOS, fix16_sincos((angle_t)in->angle[i], &out->sine[i], &out->cosine[i]));
    MEASURE(OTHER, AFFINE, fix16_mat43_mul(&left[i], &right[i], &composed[i]));
    MEASURE(OTHER, DIV_UNCHECKED, out->div_unchecked[i] = fix16_div(in->a[i], DIVISOR(i)));
    MEASURE(OTHER, DOT_ARRAY, out->dot_array[i] = fix16_vec3_dot(&vectors[i], &other[i]));
}

static void export_other(sat_vec3_t large) {
    const fix16_vec3_t yaul_large = vector_to_yaul(large);
    g_math_bench.length_260[OTHER] = fix16_vec3_length(&yaul_large);
    output_t* out = &g_math_bench.outputs[OTHER];
    for (unsigned i = 0; i < COUNT; ++i) {
        const fix16_vec3_t n = normalized[i];
        out->normalized[i] = (sat_vec3_t){n.x, n.y, n.z};
        const fix16_vec3_t t = composed[i].translation;
        out->affine[i].m[3] = t.x;
        out->affine[i].m[7] = t.y;
        out->affine[i].m[11] = t.z;
        for (unsigned row = 0; row < 3; ++row) {
            const fix16_vec3_t v = composed[i].rotation.row[row];
            sat_fx16_t* p = &out->affine[i].m[row * 4];
            p[0] = v.x;
            p[1] = v.y;
            p[2] = v.z;
        }
    }
}
#elif defined(MATH_BENCH_JO)
#include "jo_bench.h"
#endif

int main(void) {
    if (sat_app_init_default() != SAT_OK) return 1;
    g_math_bench.count = COUNT;
    g_math_bench.repeats = REPEATS;
    g_math_bench.trials = TRIALS;
    g_math_bench.libraries = LIBRARIES;
    g_math_bench.frequency = sat_time_frequency_hz();
    input_t* in = &g_math_bench.inputs;
    for (unsigned i = 0; i < COUNT; ++i) {
        in->a[i] = (int32_t)(random_word() >> 9) - SAT_FX16(64);
        in->b[i] = (int32_t)(random_word() >> 10) + SAT_FX16_ONE;
#ifdef MATH_BENCH_DIVISOR
        in->b[i] = DIVISOR(i);
#endif
        in->wide[i] = (int32_t)(random_word() >> 1);
        in->root[i] = in->wide[i] >> 1;
        in->v[i] = vector();
        in->w[i] = vector();
        sat_vectors[i] = in->v[i];
        sat_others[i] = in->w[i];
        in->angle[i] = random_word() >> 16;
        in->left[i] = matrix(in->angle[i], in->v[i]);
        in->right[i] = matrix(random_word() >> 16, in->w[i]);
#ifdef MATH_BENCH_JO_MAT4
        sat_affine3_to_mat4(&sat_left[i], &in->left[i]);
        sat_affine3_to_mat4(&sat_right[i], &in->right[i]);
#endif
#ifdef MATH_BENCH_COMPARE
        prepare_other(i, in);
#endif
    }
    /* Discard a warm-up pass and alternate the measurement order. */
    for (int trial = -1; trial < TRIALS; ++trial) {
#ifdef MATH_BENCH_COMPARE
        if (trial % 2 != 0) measure_other(trial);
#endif
        measure_saturn(trial);
#ifdef MATH_BENCH_COMPARE
        if (trial % 2 == 0) measure_other(trial);
#endif
    }
    const sat_vec3_t large = {SAT_FX16(260), 0, 0};
#ifdef MATH_BENCH_JO_MAT4
    for (unsigned i = 0; i < COUNT; ++i)
        for (unsigned j = 0; j < 12; ++j)
            g_math_bench.outputs[SATURN].affine[i].m[j] = sat_composed[i].m[j];
#endif
    g_math_bench.length_260[SATURN] = sat_vec3_length(&large);
#ifdef MATH_BENCH_COMPARE
    export_other(large);
#endif
    __asm__ volatile("" ::: "memory");
    g_math_bench.done = 1;
    for (;;) {}
}
