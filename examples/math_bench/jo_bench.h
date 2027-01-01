/* Jo Engine adapter. Convert between column-major 4x4 and row-major
 * 3x4 matrices outside the timed regions. */
#include <stdbool.h>
#include <jo/conf.h>
#include <jo/types.h>
#include <jo/sega_saturn.h>
#include <jo/smpc.h>
#include <jo/time.h>
#include <jo/core.h>
#include <jo/tools.h>
#include <jo/math.h>

static jo_vector_fixed vectors[COUNT], other[COUNT], normalized[COUNT];
static jo_matrix left[COUNT], right[COUNT], composed[COUNT];

static jo_vector_fixed vector_to_jo(sat_vec3_t v) {
    return (jo_vector_fixed){.x = v.x, .y = v.y, .z = v.z};
}

static jo_matrix matrix_to_jo(const sat_affine3_t* m) {
    jo_matrix result = {.m33 = JO_FIXED_1};
    for (unsigned row = 0; row < 3; ++row)
        for (unsigned col = 0; col < 4; ++col)
            result.m[col][row] = m->m[row * 4 + col];
    return result;
}

static void prepare_other(unsigned i, const input_t* in) {
    vectors[i] = vector_to_jo(in->v[i]);
    other[i] = vector_to_jo(in->w[i]);
    left[i] = matrix_to_jo(&in->left[i]);
    right[i] = matrix_to_jo(&in->right[i]);
}

static void measure_other(int trial) {
    const input_t* in = &g_math_bench.inputs;
    output_t* out = &g_math_bench.outputs[OTHER];
    MEASURE(OTHER, MUL, out->mul[i] = jo_fixed_mult(in->a[i], in->b[i]));
    MEASURE(OTHER, DIV, out->div[i] = jo_fixed_div(in->a[i], DIVISOR(i)));
    MEASURE(OTHER, SQRT, out->root[i] = jo_fixed_sqrt(in->root[i]));
    MEASURE(OTHER, SQRT_WIDE, out->wide[i] = jo_fixed_sqrt(in->wide[i]));
    MEASURE(OTHER, DOT, out->dot[i] = jo_vector_fixed_dot(&vectors[i], &other[i]));
    MEASURE(OTHER, LENGTH, out->length[i] = jo_vector_fixed_length(&vectors[i]));
    MEASURE(OTHER, NORMALIZE, jo_vector_fixed_normalize(&vectors[i], &normalized[i]));
    MEASURE(OTHER, SINCOS, {
        jo_fixed sine;
        jo_fixed cosine;
        jo_sincos_angle((jo_angle)in->angle[i], &sine, &cosine);
        out->sine[i] = sine;
        out->cosine[i] = cosine;
    });
    MEASURE(OTHER, AFFINE, jo_matrix_mul(&left[i], &right[i], &composed[i]));
    MEASURE(OTHER, DIV_UNCHECKED, out->div_unchecked[i] = jo_fixed_div(in->a[i], DIVISOR(i)));
    MEASURE(OTHER, DOT_ARRAY, out->dot_array[i] = jo_vector_fixed_dot(&vectors[i], &other[i]));
}

static void export_other(sat_vec3_t large) {
    const jo_vector_fixed jo_large = vector_to_jo(large);
    g_math_bench.length_260[OTHER] = jo_vector_fixed_length(&jo_large);
    output_t* out = &g_math_bench.outputs[OTHER];
    for (unsigned i = 0; i < COUNT; ++i) {
        const jo_vector_fixed n = normalized[i];
        out->normalized[i] = (sat_vec3_t){n.x, n.y, n.z};
        for (unsigned row = 0; row < 3; ++row)
            for (unsigned col = 0; col < 4; ++col)
                out->affine[i].m[row * 4 + col] = composed[i].m[col][row];
    }
}
