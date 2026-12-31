#include "saturn/core.h"
#include "saturn/int_math.h"
#include "saturn/math3d.h"

#include "src/core/math3d/logic.hpp"

using namespace saturn::core::math3d;

extern "C" sat_result_t sat_divu_start(sat_divu_t* op, int64_t dividend, int32_t divisor) {
    if (!op || !divisor) return SAT_ERR_INVALID_ARG;
    if (op->divisor) return SAT_ERR_BUSY;
    op->dividend = dividend;
    op->divisor = divisor;
#if defined(__sh__)
    // OVF is sticky. Preserve the overflow interrupt enable bit.
    auto* const control = reinterpret_cast<volatile uint32_t*>(kDivuControlAddress);
    *control = *control & 2u;
#endif
    divu_start(dividend, divisor);
    return SAT_OK;
}

extern "C" sat_result_t sat_divu_finish(sat_divu_t* op, int32_t* quotient, int32_t* remainder) {
    if (!op || !op->divisor || !quotient || quotient == remainder) return SAT_ERR_INVALID_ARG;
    const int64_t dividend = op->dividend;
    const int32_t divisor = op->divisor;
    op->divisor = 0;
#if defined(__sh__)
    const int32_t result = divu_finish(dividend, divisor);
    if ((*reinterpret_cast<volatile uint32_t*>(kDivuControlAddress) & 1u) == 0) {
        *quotient = result;
        if (remainder) {
            *remainder = static_cast<int32_t>(*reinterpret_cast<volatile uint32_t*>(kDivuDividendHighAddress));
        }
        return SAT_OK;
    }
    // SH7604 10.3.3 also flags INT32_MAX with a negative remainder.
#endif
    if (dividend == INT64_MIN && divisor == -1) return SAT_ERR_OVERFLOW;
    const int64_t wide = dividend / divisor;
    if (wide < INT32_MIN || wide > INT32_MAX) return SAT_ERR_OVERFLOW;
    *quotient = static_cast<int32_t>(wide);
    if (remainder) *remainder = static_cast<int32_t>(dividend - wide * divisor);
    return SAT_OK;
}

extern "C" sat_fx16_t sat_fx16_from_int(int32_t v) {
    return fx_from_int(v);
}

extern "C" int32_t sat_fx16_to_int(sat_fx16_t v) {
    return fx_to_int(v);
}

extern "C" sat_fx16_t sat_fx16_sqrt(sat_fx16_t v) {
    return fx_sqrt(v);
}

extern "C" sat_fx16_t sat_sin_deg(sat_fx16_t degrees) {
    return sin_deg_fx(degrees);
}

extern "C" sat_fx16_t sat_cos_deg(sat_fx16_t degrees) {
    return cos_deg_fx(degrees);
}

extern "C" void sat_sincos_deg(sat_fx16_t degrees, sat_fx16_t* sine, sat_fx16_t* cosine) {
    sincos_deg_fx(degrees, sine, cosine);
}

extern "C" sat_fx16_t sat_sin_deg_whole(int32_t degrees) {
    return sin_deg_fx((degrees % 360) * SAT_FX16_ONE);
}

extern "C" sat_fx16_t sat_cos_deg_whole(int32_t degrees) {
    return cos_deg_fx((degrees % 360) * SAT_FX16_ONE);
}

extern "C" sat_fx16_t sat_tan_deg(sat_fx16_t degrees) {
    return tan_deg_fx(degrees);
}

extern "C" sat_result_t sat_quat_identity(sat_quat_t* out) {
    if (!out) return SAT_ERR_INVALID_ARG;
    *out = {0, 0, 0, SAT_FX16_ONE};
    return SAT_OK;
}

extern "C" sat_result_t sat_quat_normalize(sat_quat_t* out, const sat_quat_t* q) {
    if (!out || !q) return SAT_ERR_INVALID_ARG;
    *out = quat_normalize(*q);
    return SAT_OK;
}

extern "C" sat_result_t sat_quat_from_axis_angle(
    sat_quat_t* out, const sat_vec3_t* axis, sat_fx16_t degrees) {
    if (!out || !axis || !(axis->x || axis->y || axis->z)) return SAT_ERR_INVALID_ARG;
    const sat_vec3_t direction = vec3_normalize(*axis);
    sat_fx16_t sine, cosine;
    sincos_deg_fx(degrees / 2, &sine, &cosine);
    const sat_vec3_t v = vec3_scale(direction, sine);
    *out = quat_normalize({v.x, v.y, v.z, cosine});
    return SAT_OK;
}

extern "C" sat_result_t sat_quat_conjugate(sat_quat_t* out, const sat_quat_t* q) {
    if (!out || !q || !quat_unit(*q)) return SAT_ERR_INVALID_ARG;
    *out = quat_conjugate(*q);
    return SAT_OK;
}

extern "C" sat_result_t sat_quat_multiply(sat_quat_t* out, const sat_quat_t* a, const sat_quat_t* b) {
    if (!out || !a || !b || !quat_unit(*a) || !quat_unit(*b)) return SAT_ERR_INVALID_ARG;
    const sat_quat_t product = quat_multiply(*a, *b);
    *out = quat_unit(product) ? product : quat_normalize(product);
    return SAT_OK;
}

extern "C" sat_result_t sat_quat_nlerp(
    sat_quat_t* out, const sat_quat_t* a, const sat_quat_t* b, sat_fx16_t t) {
    if (!out || !a || !b || !quat_unit(*a) || !quat_unit(*b)) return SAT_ERR_INVALID_ARG;
    t = SAT_CLAMP(t, 0, SAT_FX16_ONE);
    const int32_t weight = quat_dot(*a, *b) < 0 ? -t : t;
    const auto blend = [&](sat_fx16_t x, sat_fx16_t y) {
        const int64_t sum = static_cast<int64_t>(x) * (SAT_FX16_ONE - t) +
                            static_cast<int64_t>(y) * weight;
        return static_cast<sat_fx16_t>((sum + 32768) >> 16);
    };
    *out = quat_normalize({blend(a->x, b->x), blend(a->y, b->y),
                           blend(a->z, b->z), blend(a->w, b->w)});
    return SAT_OK;
}

extern "C" sat_result_t sat_quat_rotate_vec3(
    sat_vec3_t* out, const sat_quat_t* q, const sat_vec3_t* v) {
    if (!out || !q || !v || !quat_unit(*q)) return SAT_ERR_INVALID_ARG;
    return quat_rotate_vec3(*out, *q, *v) ? SAT_OK : SAT_ERR_OVERFLOW;
}

extern "C" sat_result_t sat_quat_to_affine3(
    sat_affine3_t* out, const sat_quat_t* q, const sat_vec3_t* translation) {
    if (!out || !q || !quat_unit(*q)) return SAT_ERR_INVALID_ARG;
    quat_rows(out->m, *q, translation);
    return SAT_OK;
}

extern "C" sat_result_t sat_quat_to_mat4(
    sat_mat4_t* out, const sat_quat_t* q, const sat_vec3_t* translation) {
    if (!out || !q || !quat_unit(*q)) return SAT_ERR_INVALID_ARG;
    quat_rows(out->m, *q, translation);
    set_affine_row(out->m);
    return SAT_OK;
}

extern "C" sat_result_t sat_affine3_identity(sat_affine3_t* out) {
    if (!out) return SAT_ERR_INVALID_ARG;
    affine_identity(out->m);
    return SAT_OK;
}

extern "C" sat_result_t sat_affine3_from_mat4(sat_affine3_t* out, const sat_mat4_t* matrix) {
    if (!out || !matrix || !is_affine(matrix->m)) return SAT_ERR_INVALID_ARG;
    for (int i = 0; i < 12; ++i) out->m[i] = matrix->m[i];
    return SAT_OK;
}

extern "C" sat_result_t sat_affine3_to_mat4(sat_mat4_t* out, const sat_affine3_t* matrix) {
    if (!out || !matrix) return SAT_ERR_INVALID_ARG;
    for (int i = 0; i < 12; ++i) out->m[i] = matrix->m[i];
    set_affine_row(out->m);
    return SAT_OK;
}

extern "C" sat_result_t sat_affine3_multiply(
    sat_affine3_t* out, const sat_affine3_t* a, const sat_affine3_t* b) {
    if (!out || !a || !b) return SAT_ERR_INVALID_ARG;
    affine_multiply(out->m, a->m, b->m);
    return SAT_OK;
}

extern "C" sat_result_t sat_affine3_transform_point(
    sat_vec3_t* out, const sat_affine3_t* matrix, const sat_vec3_t* point) {
    if (!out || !matrix || !point) return SAT_ERR_INVALID_ARG;
    const sat_fx16_t* m = matrix->m;
    const auto component = [&](int row) {
        const uint32_t value = static_cast<uint32_t>(fx_mul(m[row], point->x)) +
                               static_cast<uint32_t>(fx_mul(m[row + 1], point->y)) +
                               static_cast<uint32_t>(fx_mul(m[row + 2], point->z)) +
                               static_cast<uint32_t>(m[row + 3]);
        return static_cast<sat_fx16_t>(value);
    };
    *out = vec3(component(0), component(4), component(8));
    return SAT_OK;
}

extern "C" sat_result_t sat_mat4_identity(sat_mat4_t* out) {
    if (out == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    mat4_identity(out->m);
    return SAT_OK;
}

extern "C" sat_result_t sat_mat4_multiply(sat_mat4_t* out, const sat_mat4_t* a, const sat_mat4_t* b) {
    if (out == nullptr || a == nullptr || b == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    mat4_multiply(out->m, a->m, b->m);
    return SAT_OK;
}

extern "C" sat_result_t sat_mat4_translate(sat_mat4_t* out, sat_fx16_t tx, sat_fx16_t ty, sat_fx16_t tz) {
    if (out == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    mat4_translate(out->m, tx, ty, tz);
    return SAT_OK;
}

extern "C" sat_result_t sat_mat4_scale(sat_mat4_t* out, sat_fx16_t sx, sat_fx16_t sy, sat_fx16_t sz) {
    if (out == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    mat4_scale(out->m, sx, sy, sz);
    return SAT_OK;
}

extern "C" sat_result_t sat_mat4_rotate_x(sat_mat4_t* out, sat_fx16_t degrees) {
    if (out == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    mat4_rotate_x(out->m, degrees);
    return SAT_OK;
}

extern "C" sat_result_t sat_mat4_rotate_y(sat_mat4_t* out, sat_fx16_t degrees) {
    if (out == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    mat4_rotate_y(out->m, degrees);
    return SAT_OK;
}

extern "C" sat_result_t sat_mat4_rotate_z(sat_mat4_t* out, sat_fx16_t degrees) {
    if (out == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    mat4_rotate_z(out->m, degrees);
    return SAT_OK;
}

extern "C" sat_result_t sat_mat4_reflection(
    sat_mat4_t* out, const sat_vec3_t* point, const sat_vec3_t* normal
) {
    if (out == nullptr || point == nullptr || normal == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    return mat4_reflection(out->m, *point, *normal);
}

extern "C" sat_result_t sat_mat4_look_at(
    sat_mat4_t* out,
    const sat_vec3_t* eye,
    const sat_vec3_t* center,
    const sat_vec3_t* up
) {
    if (out == nullptr || eye == nullptr || center == nullptr || up == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    mat4_look_at(out->m, eye->x, eye->y, eye->z, center->x, center->y, center->z,
                 up->x, up->y, up->z);
    return SAT_OK;
}

extern "C" sat_result_t sat_mat4_perspective(
    sat_mat4_t* out,
    sat_fx16_t fov_y,
    sat_fx16_t aspect,
    sat_fx16_t near_z,
    sat_fx16_t far_z
) {
    if (out == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    return mat4_perspective(out->m, fov_y, aspect, near_z, far_z);
}

extern "C" sat_result_t sat_mat4_transform_vec4(
    const sat_mat4_t* matrix,
    const sat_vec4_t* v,
    sat_vec4_t* out
) {
    if (matrix == nullptr || v == nullptr || out == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    *out = mat4_transform_vec4(matrix->m, v->x, v->y, v->z, v->w);
    return SAT_OK;
}

extern "C" sat_result_t sat_project_to_screen(
    const sat_mat4_t* view_proj,
    sat_fx16_t x,
    sat_fx16_t y,
    sat_fx16_t z,
    int16_t screen_w,
    int16_t screen_h,
    int16_t* out_x,
    int16_t* out_y
) {
    if (view_proj == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    return project_to_screen(view_proj->m, x, y, z, screen_w, screen_h, out_x, out_y);
}

/* ------------------------------------------------------------------ */
/* Vector helpers                                                      */
/* ------------------------------------------------------------------ */

extern "C" void sat_vec3_set(sat_vec3_t* out, sat_fx16_t x, sat_fx16_t y, sat_fx16_t z) {
    if (out == nullptr) {
        return;
    }
    *out = saturn::core::math3d::vec3(x, y, z);
}

extern "C" void sat_vec3_add(sat_vec3_t* out, const sat_vec3_t* a, const sat_vec3_t* b) {
    if (out == nullptr || a == nullptr || b == nullptr) {
        return;
    }
    *out = saturn::core::math3d::vec3_add(*a, *b);
}

extern "C" void sat_vec3_sub(sat_vec3_t* out, const sat_vec3_t* a, const sat_vec3_t* b) {
    if (out == nullptr || a == nullptr || b == nullptr) {
        return;
    }
    *out = saturn::core::math3d::vec3_sub(*a, *b);
}

extern "C" void sat_vec3_scale(sat_vec3_t* out, const sat_vec3_t* a, sat_fx16_t s) {
    if (out == nullptr || a == nullptr) {
        return;
    }
    *out = saturn::core::math3d::vec3_scale(*a, s);
}

extern "C" void sat_vec3_cross(sat_vec3_t* out, const sat_vec3_t* a, const sat_vec3_t* b) {
    if (out == nullptr || a == nullptr || b == nullptr) {
        return;
    }
    *out = saturn::core::math3d::vec3_cross(*a, *b);
}

extern "C" sat_fx16_t sat_vec3_length(const sat_vec3_t* v) {
    if (v == nullptr) {
        return 0;
    }
    return saturn::core::math3d::vec3_length(*v);
}

extern "C" void sat_vec3_normalize(sat_vec3_t* out, const sat_vec3_t* v) {
    if (out == nullptr || v == nullptr) {
        return;
    }
    *out = saturn::core::math3d::vec3_normalize(*v);
}

extern "C" uint32_t sat_isqrt32(uint32_t v) {
    return isqrt32(v);
}

extern "C" int32_t sat_triangle_wave(uint32_t step, uint32_t period, int32_t amplitude) {
    if (period < 2u) {
        return 0;
    }
    const uint32_t half = period / 2u;
    const uint32_t phase = step % period;
    const uint32_t up = phase < half ? phase : period - phase;
    return static_cast<int32_t>((static_cast<int64_t>(up) * amplitude) / static_cast<int64_t>(half));
}
