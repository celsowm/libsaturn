#include <cassert>
/* test_math3d_logic.cpp — host tests for the 3D math module */

#include <cstdio>
#include <cstdlib>
#include <cstdint>

#include "saturn/core.h"
#include "saturn/int_math.h"
#include "saturn/math3d.h"
#include "src/core/math3d/logic.hpp"

#define TEST(name) static void name()
#define ASSERT_EQ(a, b) do { if ((a) != (b)) { \
    fprintf(stderr, "FAIL %s:%d: %s != %s\n", __FILE__, __LINE__, #a, #b); \
    exit(1); } } while(0)
#define ASSERT_NEAR(a, b, tol) do { \
    long long _d = (long long)(a) - (long long)(b); \
    if (_d < 0) _d = -_d; \
    if (_d > (tol)) { \
        fprintf(stderr, "FAIL %s:%d: %s (%ld) not within %ld of %s (%ld)\n", \
                __FILE__, __LINE__, #a, (long)(a), (long)(tol), #b, (long)(b)); \
        exit(1); } } while(0)
#define ASSERT_TRUE(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    exit(1); } } while(0)

using namespace saturn::core::math3d;

/* fx_sqrt is the exact floor root of v << 16 across the whole positive range. */
TEST(fx_sqrt_is_floor_root) {
    const uint32_t extremes[] = {1u, 2u, 3u, 65535u, 65536u, 65537u, 0x7FFFFFFFu};
    for (uint32_t i = 0; i < sizeof(extremes) / sizeof(extremes[0]) + 5000u; ++i) {
        const uint32_t v = (i < sizeof(extremes) / sizeof(extremes[0]))
            ? extremes[i]
            : (uint32_t)((i * 2654435761u) & 0x7FFFFFFFu) | 1u;
        const uint64_t x = (uint64_t)v << 16;
        const uint64_t r = (uint64_t)sat_fx16_sqrt((sat_fx16_t)v);
        ASSERT_TRUE(r * r <= x);
        ASSERT_TRUE((r + 1) * (r + 1) > x);
    }
}

TEST(fx_mul_and_div_roundtrip) {
    const sat_fx16_t two = fx_from_int(2);
    const sat_fx16_t three = fx_from_int(3);
    ASSERT_EQ(fx_mul(two, three), fx_from_int(6));
    ASSERT_EQ(fx_div(fx_from_int(6), three), two);
    ASSERT_EQ(sat_fx16_mul(1, 1), 0);
    ASSERT_EQ(sat_fx16_mul(-1, 1), -1);
    ASSERT_EQ(sat_fx16_mul(INT32_MIN, SAT_FX16_ONE), INT32_MIN);
    ASSERT_EQ(sat_fx16_mul(INT32_MAX, SAT_FX16_ONE), INT32_MAX);
    ASSERT_EQ(sat_fx16_mul(INT32_MIN, -SAT_FX16_ONE), INT32_MIN);
    ASSERT_EQ(sat_fx16_mul(INT32_MAX, INT32_MAX), -65536);
}

TEST(fx_div_signed_boundaries) {
    const int32_t values[] = {INT32_MIN, INT32_MIN + 1, -65537, -65536, -65535,
                              -32768, -1, 0, 1, 32768, 65535, 65536, 65537, INT32_MAX};
    for (int32_t a : values) {
        for (int32_t b : values) {
            const int64_t expected = b ? static_cast<int64_t>(a) * SAT_FX16_ONE / b : 0;
            ASSERT_EQ(sat_fx16_div(a, b), static_cast<sat_fx16_t>(expected));
            if (b > SAT_FX16_ONE || b < -SAT_FX16_ONE)
                ASSERT_EQ(sat_fx16_div_unchecked(a, b), static_cast<sat_fx16_t>(expected));
        }
    }
    for (int32_t b = 1; b <= SAT_FX16_ONE; ++b) {
        const int32_t limit = static_cast<int32_t>(static_cast<uint32_t>(b) * 32768u - 1u);
        ASSERT_EQ(sat_fx16_div(limit, b), static_cast<int32_t>(static_cast<int64_t>(limit) * 65536 / b));
        ASSERT_EQ(sat_fx16_div(-limit, -b), sat_fx16_div(limit, b));
    }
}

TEST(divu_operation_lifetime) {
    sat_divu_t op{};
    int32_t q = 0;
    ASSERT_EQ(sat_divu_start(nullptr, 10, 3), SAT_ERR_INVALID_ARG);
    ASSERT_EQ(sat_divu_start(&op, 10, 0), SAT_ERR_INVALID_ARG);
    ASSERT_EQ(sat_divu_finish(&op, &q, nullptr), SAT_ERR_INVALID_ARG);
    ASSERT_EQ(sat_divu_start(&op, -10, 3), SAT_OK);
    ASSERT_EQ(sat_divu_start(&op, 5, 1), SAT_ERR_BUSY);
    ASSERT_EQ(sat_divu_finish(&op, nullptr, nullptr), SAT_ERR_INVALID_ARG);
    ASSERT_EQ(sat_divu_finish(&op, &q, &q), SAT_ERR_INVALID_ARG);
    ASSERT_EQ(sat_divu_finish(&op, &q, nullptr), SAT_OK);
    ASSERT_EQ(q, -3);
    ASSERT_EQ(sat_divu_finish(&op, &q, nullptr), SAT_ERR_INVALID_ARG);
}

TEST(divu_signed_limits) {
    const struct {
        int64_t n;
        int32_t d;
        sat_result_t status;
        int32_t q, r;
    } cases[] = {
        {INT64_MIN, -1, SAT_ERR_OVERFLOW, 77, 88},
        {INT64_MAX, 1, SAT_ERR_OVERFLOW, 77, 88},
        {4294967296LL, 2, SAT_ERR_OVERFLOW, 77, 88},
        {-4294967298LL, 2, SAT_ERR_OVERFLOW, 77, 88},
        {-4294967295LL, -2, SAT_OK, INT32_MAX, -1},
        {4294967295LL, 2, SAT_OK, INT32_MAX, 1},
        {-4294967297LL, 2, SAT_OK, INT32_MIN, -1},
        {4294967297LL, -2, SAT_OK, INT32_MIN, 1},
        {INT64_MIN, INT32_MIN, SAT_ERR_OVERFLOW, 77, 88},
        {INT32_MIN, INT32_MIN, SAT_OK, 1, 0},
        {10, -3, SAT_OK, -3, 1},
        {0, -1, SAT_OK, 0, 0},
    };
    sat_divu_t op{};
    for (const auto& c : cases) {
        int32_t q = 77, r = 88;
        ASSERT_EQ(sat_divu_start(&op, c.n, c.d), SAT_OK);
        ASSERT_EQ(sat_divu_finish(&op, &q, &r), c.status);
        ASSERT_EQ(q, c.q);
        ASSERT_EQ(r, c.r);
    }
}

TEST(quaternion_rotations) {
    const sat_vec3_t x = {SAT_FX16_ONE, 0, 0};
    const sat_vec3_t z = {0, 0, 7};
    sat_quat_t qx{}, qz{};
    ASSERT_EQ(sat_quat_from_axis_angle(&qx, &x, SAT_FX16(90)), SAT_OK);
    ASSERT_EQ(sat_quat_from_axis_angle(&qz, &z, SAT_FX16(90)), SAT_OK);
    sat_quat_t q = qx;
    ASSERT_EQ(sat_quat_multiply(&q, &q, &qz), SAT_OK);
    sat_vec3_t v = x;
    ASSERT_EQ(sat_quat_rotate_vec3(&v, &q, &v), SAT_OK);
    ASSERT_NEAR(v.x, 0, 3);
    ASSERT_NEAR(v.y, 0, 3);
    ASSERT_NEAR(v.z, SAT_FX16_ONE, 3);
    ASSERT_EQ(sat_quat_conjugate(&q, &q), SAT_OK);
    ASSERT_EQ(sat_quat_rotate_vec3(&v, &q, &v), SAT_OK);
    ASSERT_NEAR(v.x, SAT_FX16_ONE, 6);
    ASSERT_NEAR(v.y, 0, 6);
    ASSERT_NEAR(v.z, 0, 6);

    const sat_vec3_t translation = {SAT_FX16(2), SAT_FX16(-3), SAT_FX16(4)};
    sat_mat4_t m{}, expected{};
    sat_affine3_t affine{};
    ASSERT_EQ(sat_quat_to_mat4(&m, &qz, &translation), SAT_OK);
    ASSERT_EQ(sat_quat_to_affine3(&affine, &qz, &translation), SAT_OK);
    ASSERT_EQ(sat_affine3_to_mat4(&expected, &affine), SAT_OK);
    for (int i = 0; i < 16; ++i) ASSERT_EQ(m.m[i], expected.m[i]);
    ASSERT_EQ(sat_mat4_rotate_z(&expected, SAT_FX16(90)), SAT_OK);
    expected.m[3] = translation.x;
    expected.m[7] = translation.y;
    expected.m[11] = translation.z;
    for (int i = 0; i < 16; ++i) ASSERT_NEAR(m.m[i], expected.m[i], 3);
}

TEST(quaternion_normalization_and_interpolation) {
    sat_quat_t q{};
    ASSERT_EQ(sat_quat_normalize(&q, &q), SAT_OK);
    ASSERT_EQ(q.w, SAT_FX16_ONE);
    q = {INT32_MIN, INT32_MIN, INT32_MIN, INT32_MIN};
    ASSERT_EQ(sat_quat_normalize(&q, &q), SAT_OK);
    ASSERT_EQ(q.x, -32768);
    ASSERT_EQ(q.w, -32768);
    q = {1, -1, 0, 0};
    ASSERT_EQ(sat_quat_normalize(&q, &q), SAT_OK);
    ASSERT_NEAR(q.x, 46341, 1);
    ASSERT_NEAR(q.y, -46341, 1);
    ASSERT_EQ(sat_quat_identity(&q), SAT_OK);
    const sat_quat_t opposite = {0, 0, 0, -SAT_FX16_ONE};
    ASSERT_EQ(sat_quat_nlerp(&q, &q, &opposite, SAT_FX16(0.5)), SAT_OK);
    ASSERT_EQ(q.w, SAT_FX16_ONE);
    const sat_quat_t half_turn = {0, 0, SAT_FX16_ONE, 0};
    ASSERT_EQ(sat_quat_nlerp(&q, &q, &half_turn, SAT_FX16(0.5)), SAT_OK);
    ASSERT_NEAR(q.z, 46341, 1);
    ASSERT_NEAR(q.w, 46341, 1);
    ASSERT_EQ(sat_quat_nlerp(&q, &q, &half_turn, SAT_FX16(2)), SAT_OK);
    ASSERT_EQ(q.z, SAT_FX16_ONE);
    const sat_vec3_t zero{};
    ASSERT_EQ(sat_quat_from_axis_angle(&q, &zero, SAT_FX16(90)), SAT_ERR_INVALID_ARG);
    ASSERT_EQ(q.z, SAT_FX16_ONE);
    sat_vec3_t edge = {INT32_MIN, 0, 0};
    ASSERT_EQ(sat_quat_rotate_vec3(&edge, &q, &edge), SAT_ERR_OVERFLOW);
    ASSERT_EQ(edge.x, INT32_MIN);
    const sat_quat_t invalid{};
    ASSERT_EQ(sat_quat_multiply(&q, &q, &invalid), SAT_ERR_INVALID_ARG);
    ASSERT_EQ(q.z, SAT_FX16_ONE);
}

TEST(integer_roots_at_word_boundaries) {
    const uint32_t roots[] = {1u, 255u, 256u, 65535u, 65536u, 65537u,
                              0xFFFFFFu, 0x7FFFFFFFu, 0x80000000u, UINT32_MAX};
    for (uint32_t root : roots) {
        const uint64_t square = static_cast<uint64_t>(root) * root;
        ASSERT_EQ(isqrt64(square - 1), root - 1);
        ASSERT_EQ(isqrt64(square), root);
        ASSERT_EQ(isqrt64(square + 1), root);
        ASSERT_EQ(isqrt64_divu(square - 1), root - 1);
        ASSERT_EQ(isqrt64_divu(square), root);
        ASSERT_EQ(isqrt64_divu(square + 1), root);
    }
    ASSERT_EQ(isqrt64(UINT64_MAX), UINT32_MAX);
    ASSERT_EQ(isqrt64_divu(UINT64_MAX), UINT32_MAX);
    for (unsigned bit = 0; bit < 64; ++bit) {
        const uint64_t boundary = uint64_t{1} << bit;
        ASSERT_EQ(isqrt64_divu(boundary - 1), isqrt64(boundary - 1));
        ASSERT_EQ(isqrt64_divu(boundary), isqrt64(boundary));
        ASSERT_EQ(isqrt64_divu(boundary + 1), isqrt64(boundary + 1));
    }
    const uint64_t upper = uint64_t{0x30000000} << 32;
    ASSERT_EQ(isqrt64_divu(upper - 1), isqrt64(upper - 1));
    ASSERT_EQ(isqrt64_divu(upper), isqrt64(upper));
    for (uint32_t raw = 0; raw < 65536; ++raw) {
        const uint64_t n = static_cast<uint64_t>(raw) << 16;
        ASSERT_EQ(sat_fx16_sqrt(raw), static_cast<sat_fx16_t>(isqrt64(n)));
    }
    for (uint32_t root = 1; root <= 65535; ++root) {
        const uint32_t square = root * root;
        ASSERT_EQ(sat_isqrt32(square - 1), root - 1);
        ASSERT_EQ(sat_isqrt32(square), root);
    }
}

TEST(fx_sqrt_exact) {
    ASSERT_EQ(fx_sqrt(fx_from_int(9)), fx_from_int(3));
    ASSERT_EQ(fx_sqrt(0), 0);
    ASSERT_EQ(fx_sqrt(-1), 0);
    ASSERT_NEAR(fx_sqrt(fx_from_int(2)), 92681, 64);  /* sqrt(2) ~= 1.41421 */
}

TEST(sin_cos_cardinal_values) {
    ASSERT_NEAR(sin_deg_fx(0), 0, 64);
    ASSERT_NEAR(sin_deg_fx(fx_from_int(90)), SAT_FX16_ONE, 256);
    ASSERT_NEAR(sin_deg_fx(fx_from_int(180)), 0, 256);
    ASSERT_NEAR(sin_deg_fx(fx_from_int(270)), -SAT_FX16_ONE, 256);
    ASSERT_NEAR(cos_deg_fx(0), SAT_FX16_ONE, 256);
    ASSERT_NEAR(cos_deg_fx(fx_from_int(180)), -SAT_FX16_ONE, 256);
}

TEST(sin_45_degrees) {
    /* sin(45) = sqrt(2)/2 ~= 0.70711 => 46341 in fx16. */
    ASSERT_NEAR(sin_deg_fx(fx_from_int(45)), 46341, 512);
}

TEST(degrees_match_binary_angles) {
    const int32_t degrees[] = {INT32_MIN, -fx_from_int(450), -180, -179, 0, 179, 180, fx_from_int(450), INT32_MAX};
    for (int32_t d : degrees) {
        const int64_t biased = static_cast<int64_t>(d) + (d < 0 ? -180 : 180);
        const sat_angle16_t angle = static_cast<sat_angle16_t>(biased / 360);
        sat_fx16_t sine, cosine;
        sat_sincos_deg(d, &sine, &cosine);
        ASSERT_EQ(sine, sat_sin16(angle));
        ASSERT_EQ(sine, sat_sin_deg(d));
        ASSERT_EQ(cosine, sat_cos16(angle));
        ASSERT_EQ(cosine, sat_cos_deg(d));
    }
}

TEST(mat4_identity_multiply) {
    sat_mat4_t id;
    ASSERT_EQ(sat_mat4_identity(&id), SAT_OK);
    sat_mat4_t out;
    ASSERT_EQ(sat_mat4_multiply(&out, &id, &id), SAT_OK);
    for (int i = 0; i < 16; ++i) {
        ASSERT_EQ(out.m[i], id.m[i]);
    }
}

TEST(mat4_products_match_reference_with_aliasing) {
    uint32_t seed = 0x12345678u;
    for (unsigned sample = 0; sample < 1000; ++sample) {
        sat_mat4_t a, b, expected{}, out;
        for (int i = 0; i < 16; ++i) {
            seed = seed * 1664525u + 1013904223u;
            a.m[i] = static_cast<int32_t>(seed % 524289u) - 262144;
            seed = seed * 1664525u + 1013904223u;
            b.m[i] = static_cast<int32_t>(seed % 524289u) - 262144;
        }
        // Both affine, only A affine, only B affine, neither affine.
        if (sample % 4 < 2) {
            a.m[12] = a.m[13] = a.m[14] = 0; a.m[15] = SAT_FX16_ONE;
        }
        if (sample % 4 == 0 || sample % 4 == 2) {
            b.m[12] = b.m[13] = b.m[14] = 0; b.m[15] = SAT_FX16_ONE;
        }
        // The fourth product of two affine matrices is an exact translation.
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                int64_t sum = 0;
                for (int k = 0; k < 4; ++k) {
                    const int64_t product = static_cast<int64_t>(a.m[row * 4 + k]) * b.m[k * 4 + col];
                    sum += sample % 4 == 0 ? product : product >> 16;
                }
                expected.m[row * 4 + col] = static_cast<int32_t>(sample % 4 == 0 ? sum >> 16 : sum);
            }
        }
        ASSERT_EQ(sat_mat4_multiply(&out, &a, &b), SAT_OK);
        sat_mat4_t alias_a = a, alias_b = b;
        ASSERT_EQ(sat_mat4_multiply(&alias_a, &alias_a, &b), SAT_OK);
        ASSERT_EQ(sat_mat4_multiply(&alias_b, &a, &alias_b), SAT_OK);
        if (sample % 4 == 0) {
            sat_affine3_t left, right;
            ASSERT_EQ(sat_affine3_from_mat4(&left, &a), SAT_OK);
            ASSERT_EQ(sat_affine3_from_mat4(&right, &b), SAT_OK);
            sat_affine3_t product = left;
            ASSERT_EQ(sat_affine3_multiply(&product, &product, &right), SAT_OK);
            ASSERT_EQ(sat_affine3_multiply(&right, &left, &right), SAT_OK);
            ASSERT_EQ(sat_affine3_to_mat4(&alias_a, &product), SAT_OK);
            ASSERT_EQ(sat_affine3_to_mat4(&alias_b, &right), SAT_OK);
        }
        for (int i = 0; i < 16; ++i) {
            ASSERT_EQ(out.m[i], expected.m[i]);
            ASSERT_EQ(alias_a.m[i], expected.m[i]);
            ASSERT_EQ(alias_b.m[i], expected.m[i]);
        }
    }
}

TEST(affine3_rounding_and_wrap) {
    const sat_affine3_t left = {{1, 1, 1, INT32_MAX, -1, -1, -1, INT32_MIN,
                                 INT32_MIN, INT32_MIN, INT32_MIN, 0}};
    const sat_affine3_t right = {{32768, 0, INT32_MAX, 32768, 32768, 0, INT32_MAX, 32768,
                                  32768, 0, INT32_MAX, 32768}};
    sat_affine3_t result;
    ASSERT_EQ(sat_affine3_multiply(&result, &left, &right), SAT_OK);
    ASSERT_EQ(result.m[0], 1);
    ASSERT_EQ(result.m[4], -2);
    ASSERT_EQ(result.m[3], INT32_MIN);
    ASSERT_EQ(result.m[7], INT32_MAX - 1);
    // Three products exceed signed 64-bit range before Q16.16 extraction.
    ASSERT_EQ(result.m[10], 98304);
    sat_affine3_t square = left;
    ASSERT_EQ(sat_affine3_multiply(&result, &left, &left), SAT_OK);
    ASSERT_EQ(sat_affine3_multiply(&square, &square, &square), SAT_OK);
    for (int i = 0; i < 12; ++i) ASSERT_EQ(square.m[i], result.m[i]);
}

TEST(affine3_layout_and_point_transform) {
    static_assert(sizeof(sat_affine3_t) == 48);
    sat_affine3_t matrix;
    ASSERT_EQ(sat_affine3_identity(&matrix), SAT_OK);
    sat_mat4_t projection;
    ASSERT_EQ(sat_mat4_perspective(&projection, fx_from_int(90), SAT_FX16_ONE,
                                  SAT_FX16_ONE, fx_from_int(100)), SAT_OK);
    ASSERT_EQ(sat_affine3_from_mat4(&matrix, &projection), SAT_ERR_INVALID_ARG);
    sat_vec3_t point = {fx_from_int(2), fx_from_int(3), fx_from_int(4)};
    matrix.m[0] = -SAT_FX16_ONE;
    matrix.m[3] = fx_from_int(5);
    ASSERT_EQ(sat_affine3_transform_point(&point, &matrix, &point), SAT_OK);
    ASSERT_EQ(point.x, fx_from_int(3));
    ASSERT_EQ(point.y, fx_from_int(3));
    ASSERT_EQ(point.z, fx_from_int(4));
}

TEST(mat4_translate_transform) {
    sat_mat4_t t;
    ASSERT_EQ(sat_mat4_translate(&t, fx_from_int(5), fx_from_int(0), fx_from_int(0)), SAT_OK);
    sat_vec4_t v = { fx_from_int(1), 0, 0, SAT_FX16_ONE };
    sat_vec4_t out;
    ASSERT_EQ(sat_mat4_transform_vec4(&t, &v, &out), SAT_OK);
    ASSERT_EQ(out.x, fx_from_int(6));
    ASSERT_EQ(out.y, 0);
    ASSERT_EQ(out.z, 0);
}

TEST(mat4_rotate_z_90) {
    sat_mat4_t r;
    ASSERT_EQ(sat_mat4_rotate_z(&r, fx_from_int(90)), SAT_OK);
    sat_vec4_t v = { SAT_FX16_ONE, 0, 0, SAT_FX16_ONE };
    sat_vec4_t out;
    ASSERT_EQ(sat_mat4_transform_vec4(&r, &v, &out), SAT_OK);
    ASSERT_NEAR(out.x, 0, 64);
    ASSERT_NEAR(out.y, SAT_FX16_ONE, 64);
    ASSERT_EQ(out.z, 0);
}

TEST(mat4_look_at_basic) {
    sat_mat4_t view;
    sat_vec3_t eye = { fx_from_int(0), fx_from_int(0), fx_from_int(1) };
    sat_vec3_t center = { 0, 0, 0 };
    sat_vec3_t up = { 0, 1, 0 };
    ASSERT_EQ(sat_mat4_look_at(&view, &eye, &center, &up), SAT_OK);
    /* The look-at target is at world (0,0,0). From the camera at (0,0,1)
     * looking toward the origin, that point is 1 unit in front of the camera,
     * i.e. at view-space z = -1. */
    sat_vec4_t v = { 0, 0, 0, SAT_FX16_ONE };
    sat_vec4_t out;
    ASSERT_EQ(sat_mat4_transform_vec4(&view, &v, &out), SAT_OK);
    ASSERT_NEAR(out.z, -SAT_FX16_ONE, 64);
}

TEST(mat4_perspective_basic) {
    sat_mat4_t proj;
    ASSERT_EQ(sat_mat4_perspective(&proj, fx_from_int(90), fx_from_int(4) / fx_from_int(3),
                                    fx_from_int(1), fx_from_int(100)), SAT_OK);
    /* With 90-degree FOV, aspect 4/3, near 1, far 100:
     * projection of (0, 0, -1, 1) (a point at near plane) should give ndc (0,0) */
    sat_vec4_t v = { 0, 0, -SAT_FX16_ONE, SAT_FX16_ONE };
    sat_vec4_t out;
    ASSERT_EQ(sat_mat4_transform_vec4(&proj, &v, &out), SAT_OK);
    /* After perspective divide, ndc should be (0, 0) */
    ASSERT_NEAR(out.x, 0, 64);
    ASSERT_NEAR(out.y, 0, 64);
}

TEST(project_to_screen_basic) {
    sat_mat4_t view, proj;
    ASSERT_EQ(sat_mat4_identity(&view), SAT_OK);
    view.m[14] = -SAT_FX16_ONE;  /* translate z by -1 */
    ASSERT_EQ(sat_mat4_perspective(&proj, fx_from_int(90), fx_from_int(1),
                                    fx_from_int(1), fx_from_int(100)), SAT_OK);
    sat_mat4_t vp;
    ASSERT_EQ(sat_mat4_multiply(&vp, &proj, &view), SAT_OK);

    int16_t sx, sy;
    ASSERT_EQ(sat_project_to_screen(&vp, 0, 0, -SAT_FX16_ONE, 320, 224, &sx, &sy), SAT_OK);
    ASSERT_EQ(sx, 160);
    ASSERT_EQ(sy, 112);
}

TEST(project_to_screen_behind_camera) {
    /* Camera at origin looking toward -Z (default OpenGL convention).
     * A world point at (0,0,+1) is behind the camera, so projection must
     * refuse to rasterise it. */
    sat_mat4_t view, proj, vp;
    sat_vec3_t eye = { 0, 0, 0 };
    sat_vec3_t center = { 0, 0, -SAT_FX16_ONE };
    sat_vec3_t up = { 0, SAT_FX16_ONE, 0 };
    ASSERT_EQ(sat_mat4_look_at(&view, &eye, &center, &up), SAT_OK);
    ASSERT_EQ(sat_mat4_perspective(&proj, fx_from_int(90), fx_from_int(1),
                                    fx_from_int(1), fx_from_int(100)), SAT_OK);
    ASSERT_EQ(sat_mat4_multiply(&vp, &proj, &view), SAT_OK);
    int16_t sx, sy;
    ASSERT_EQ(sat_project_to_screen(&vp, 0, 0, SAT_FX16_ONE, 320, 224, &sx, &sy),
              SAT_ERR_UNSUPPORTED);
}

TEST(mat4_scale_transform) {
    sat_mat4_t s;
    ASSERT_EQ(sat_mat4_scale(&s, fx_from_int(2), fx_from_int(2), fx_from_int(2)), SAT_OK);
    sat_vec4_t v = { fx_from_int(1), fx_from_int(1), fx_from_int(1), SAT_FX16_ONE };
    sat_vec4_t out;
    ASSERT_EQ(sat_mat4_transform_vec4(&s, &v, &out), SAT_OK);
    ASSERT_EQ(out.x, fx_from_int(2));
    ASSERT_EQ(out.y, fx_from_int(2));
    ASSERT_EQ(out.z, fx_from_int(2));
}


TEST(dot_rounds_once_and_wraps) {
    const sat_vec3_t a{1, 1, 1};
    const sat_vec3_t b{65535, 65535, 65535};
    const sat_vec3_t negative{-1, -1, -1};
    const sat_vec3_t extreme{INT32_MIN, INT32_MIN, INT32_MIN};
    ASSERT_EQ(sat_vec3_dot(&a, &b), 2);
    ASSERT_EQ(sat_vec3_dot(&a, &negative), -1);
    ASSERT_EQ(sat_vec3_dot(&b, &b), 196602);
    ASSERT_EQ(sat_vec3_dot(&extreme, &extreme), 0);
    ASSERT_EQ(sat_vec3_dot(&extreme, &a), -98304);
    ASSERT_EQ(sat_vec3_dot(nullptr, &a), 0);
    ASSERT_EQ(sat_vec3_dot(&a, nullptr), 0);

    const sat_vec3_t left[] = {a, a, b, extreme, extreme};
    const sat_vec3_t right[] = {b, negative, b, extreme, a};
    sat_fx16_t out[6] = {7, 7, 7, 7, 7, 7};
    sat_vec3_dot_array(out, left, right, 0);
    sat_vec3_dot_array(out, nullptr, right, 5);
    ASSERT_EQ(out[0], 7);
    sat_vec3_dot_array(out, left, right, 5);
    for (int i = 0; i < 5; ++i) ASSERT_EQ(out[i], sat_vec3_dot(&left[i], &right[i]));
    ASSERT_EQ(out[5], 7);
}

TEST(vec3_dot_and_cross_follow_the_right_hand_rule) {
    sat_vec3_t x = { fx_from_int(1), 0, 0 };
    sat_vec3_t y = { 0, fx_from_int(1), 0 };
    sat_vec3_t out;
    ASSERT_EQ(sat_vec3_dot(&x, &y), 0);
    ASSERT_EQ(sat_vec3_dot(&x, &x), SAT_FX16_ONE);
    sat_vec3_cross(&out, &x, &y);
    ASSERT_EQ(out.x, 0);
    ASSERT_EQ(out.y, 0);
    ASSERT_EQ(out.z, SAT_FX16_ONE);
}

TEST(vec3_normalize_leaves_a_zero_vector_alone) {
    sat_vec3_t zero = { 0, 0, 0 };
    sat_vec3_t out = { fx_from_int(9), fx_from_int(9), fx_from_int(9) };
    sat_vec3_normalize(&out, &zero);
    ASSERT_EQ(out.x, 0);
    ASSERT_EQ(out.y, 0);
    ASSERT_EQ(out.z, 0);
}

TEST(vec3_normalize_gives_unit_length) {
    sat_vec3_t v = { fx_from_int(3), fx_from_int(4), 0 };
    sat_vec3_t out;
    ASSERT_EQ(sat_vec3_length(&v), fx_from_int(5));
    sat_vec3_normalize(&out, &v);
    ASSERT_EQ(out.x, 39322);
    ASSERT_EQ(out.y, 52429);
    ASSERT_EQ(sat_vec3_length(&out), SAT_FX16_ONE);
}

TEST(vec3_normalize_preserves_direction_across_scales) {
    const sat_vec3_t inputs[] = {
        {1, -1, 0}, {32767, 0, 0}, {32768, 0, 0},
        {fx_from_int(3000), -fx_from_int(4000), 0},
        {INT32_MIN, 0, 0}, {INT32_MIN, INT32_MIN, INT32_MIN},
        {INT32_MAX, INT32_MIN, INT32_MAX}
    };
    for (const sat_vec3_t& v : inputs) {
        sat_vec3_t out = v;
        sat_vec3_normalize(&out, &out);
        ASSERT_NEAR(sat_vec3_length(&out), SAT_FX16_ONE, 2);
        ASSERT_TRUE((out.x < 0) == (v.x < 0));
        ASSERT_TRUE((out.y < 0) == (v.y < 0));
        ASSERT_TRUE((out.z < 0) == (v.z < 0));
    }
    const sat_vec3_t tiny = vec3_normalize(inputs[0]);
    ASSERT_EQ(tiny.x, 46341);
    ASSERT_EQ(tiny.y, -46341);
    const sat_vec3_t long_vector = vec3_normalize(inputs[3]);
    ASSERT_EQ(long_vector.x, 39322);
    ASSERT_EQ(long_vector.y, -52429);
    ASSERT_EQ(sat_vec3_length(&inputs[5]), INT32_MAX);
}

/* vec3_cross reduces by 2^16 as it goes and overflows on long edges;
 * vec3_cross_unit keeps the full products. A wall run crossed with its own
 * height is exactly the case that broke. */
TEST(vec3_cross_unit_survives_long_edges) {
    const sat_vec3_t along = { fx_from_int(224), 0, 0 };
    const sat_vec3_t down = { 0, fx_from_int(-200), 0 };
    const sat_vec3_t n = saturn::core::math3d::vec3_cross_unit(down, along);
    ASSERT_EQ(n.x, 0);
    ASSERT_EQ(n.y, 0);
    ASSERT_TRUE(n.z > SAT_FX16_ONE - 128);
}


/* fx_mul(v, v) overflows int32 once v passes about 181.0, so building a view
 * matrix from a camera further out than that used to produce a sign-flipped
 * forward vector and a view of nothing in particular. A board-game camera is
 * routinely 250+ units up. */
TEST(look_at_survives_a_distant_camera) {
    sat_mat4_t view;
    const sat_vec3_t eye = { fx_from_int(112), fx_from_int(260), fx_from_int(290) };
    const sat_vec3_t center = { fx_from_int(112), 0, fx_from_int(100) };
    const sat_vec3_t up = { 0, SAT_FX16_ONE, 0 };
    ASSERT_EQ(sat_mat4_look_at(&view, &eye, &center, &up), SAT_OK);

    /* Row 2 is -forward, so it must be a unit vector pointing back towards
     * the camera: up and away from the board, never negative. */
    ASSERT_TRUE(view.m[9] > 0);
    ASSERT_TRUE(view.m[10] > 0);
    const sat_vec3_t back = { view.m[8], view.m[9], view.m[10] };
    const sat_fx16_t len = sat_vec3_length(&back);
    ASSERT_TRUE(len > SAT_FX16_ONE - 256 && len < SAT_FX16_ONE + 256);
}

TEST(vec3_length_does_not_overflow_on_long_vectors) {
    const sat_vec3_t v = { fx_from_int(3000), fx_from_int(4000), 0 };
    ASSERT_NEAR(sat_vec3_length(&v), fx_from_int(5000), 256);
}

TEST(fx16_abs_negates_only_negative_values) {
    ASSERT_EQ(sat_fx16_abs(fx_from_int(5)), fx_from_int(5));
    ASSERT_EQ(sat_fx16_abs(fx_from_int(-5)), fx_from_int(5));
    ASSERT_EQ(sat_fx16_abs(0), 0);
    ASSERT_EQ(sat_fx16_abs(1), 1);
    ASSERT_EQ(sat_fx16_abs(-1), 1);
}

TEST(core_helpers_isqrt_triangle_fx16_fourcc) {
    for (uint32_t v = 0u; v < 70000u; ++v) {
        const uint32_t r = sat_isqrt32(v);
        ASSERT_TRUE(r * r <= v && (r + 1u) * (r + 1u) > v);
    }
    ASSERT_EQ(sat_isqrt32(0xFFFFFFFFu), 65535u);
    ASSERT_EQ(sat_isqrt32(0x80000000u), 46340u);
    ASSERT_EQ(sat_triangle_wave(0u, 8u, 100), 0);
    ASSERT_EQ(sat_triangle_wave(4u, 8u, 100), 100);
    ASSERT_EQ(sat_triangle_wave(6u, 8u, 100), 50);
    ASSERT_EQ(sat_triangle_wave(12u, 8u, 100), 100);
    ASSERT_EQ(sat_triangle_wave(3u, 1u, 100), 0);
    ASSERT_EQ(SAT_FX16(3), 3 * 65536);
    ASSERT_EQ(SAT_FX16(-2), -2 * 65536);
    ASSERT_EQ(SAT_FX16(0.25), 16384);
    ASSERT_EQ(SAT_FOURCC('L', 'I', 'T', '1'), 0x4C495431u);
    ASSERT_EQ(SAT_CLAMP(9, 0, 5), 5);
    ASSERT_EQ(SAT_MIN(2, 3), 2);
}

/* The reference is the previous 64-bit per-bit scaling, including signed
 * rounding. Exercise narrow and wide cross products and zero degeneracy. */
TEST(vec3_cross_scaled_matches_wide_reference) {
    uint32_t random = 0x61c8591u;
    auto check = [](sat_vec3_t a, sat_vec3_t b) {
        int64_t x = (int64_t)a.y*b.z - (int64_t)a.z*b.y;
        int64_t y = (int64_t)a.z*b.x - (int64_t)a.x*b.z;
        int64_t z = (int64_t)a.x*b.y - (int64_t)a.y*b.x;
        auto magnitude = [](int64_t value) {return value < 0 ? -value : value;};
        int64_t maximum = magnitude(x);
        if(magnitude(y)>maximum)maximum=magnitude(y);
        if(magnitude(z)>maximum)maximum=magnitude(z);
        while(maximum > (1LL<<20)) {x>>=1;y>>=1;z>>=1;maximum>>=1;}
        const auto actual=vec3_cross_scaled(a,b);
        ASSERT_EQ(actual.x,x);ASSERT_EQ(actual.y,y);ASSERT_EQ(actual.z,z);
    };
    for(unsigned i=0;i<100000;++i) {
        sat_vec3_t a,b;
        int32_t* values[]={&a.x,&a.y,&a.z,&b.x,&b.y,&b.z};
        const unsigned bits=1+i%29;
        const uint32_t mask=(1u<<bits)-1;
        for(auto value:values) {
            random=random*1664525u+1013904223u;
            *value=(int32_t)(random&mask)-(int32_t)(1u<<(bits-1));
        }
        check(a,b);
    }
    for(unsigned bit=0;bit<30;++bit)for(int residue=-1;residue<=1;++residue) {
        int32_t value=(1<<bit)+residue;
        check({0,value,0},{0,0,1});
        check({0,-value,0},{0,0,1});
        check({1,value,-value},{value,-1,1});
    }
    check({0,0,0},{0,0,0});
    check({INT32_MAX,0,0},{0,INT32_MAX,0});
    check({INT32_MIN,0,0},{0,INT32_MIN,0});
}

static void whole_degree_tables_match_the_approximation() {
    for (int32_t degrees = -1080; degrees <= 1080; ++degrees) {
        assert(sat_sin_deg_whole(degrees) == sat_sin_deg(degrees * SAT_FX16_ONE));
        assert(sat_cos_deg_whole(degrees) == sat_cos_deg(degrees * SAT_FX16_ONE));
    }
    assert(sat_sin_deg_whole(INT32_MAX) == sat_sin_deg((INT32_MAX % 360) * SAT_FX16_ONE));
    assert(sat_sin_deg_whole(INT32_MIN) == sat_sin_deg((INT32_MIN % 360) * SAT_FX16_ONE));
}

TEST(mat4_reflection_planes) {
    const sat_vec3_t point = {SAT_FX16(3), SAT_FX16(4), 0};
    const sat_vec3_t wall = {SAT_FX16_ONE, 0, 0};
    const sat_vec3_t ceiling = {0, -SAT_FX16_ONE, 0};
    const sat_vec4_t position = {SAT_FX16(1), SAT_FX16(2), SAT_FX16(5), SAT_FX16_ONE};
    sat_vec4_t reflected;
    sat_mat4_t matrix;
    ASSERT_EQ(sat_mat4_reflection(&matrix, &point, &wall), SAT_OK);
    ASSERT_EQ(sat_mat4_transform_vec4(&matrix, &position, &reflected), SAT_OK);
    ASSERT_EQ(reflected.x, SAT_FX16(5));
    ASSERT_EQ(reflected.y, position.y);
    ASSERT_EQ(reflected.z, position.z);
    ASSERT_EQ(sat_mat4_reflection(&matrix, &point, &ceiling), SAT_OK);
    ASSERT_EQ(sat_mat4_transform_vec4(&matrix, &position, &reflected), SAT_OK);
    ASSERT_EQ(reflected.y, SAT_FX16(6));
    const sat_vec3_t diagonal = {46341, 46341, 0};
    ASSERT_EQ(sat_mat4_reflection(&matrix, &point, &diagonal), SAT_OK);
    ASSERT_EQ(sat_mat4_transform_vec4(&matrix, &position, &reflected), SAT_OK);
    ASSERT_NEAR(reflected.x, SAT_FX16(5), 16);
    ASSERT_NEAR(reflected.y, SAT_FX16(6), 16);
    ASSERT_EQ(sat_mat4_transform_vec4(&matrix, &reflected, &reflected), SAT_OK);
    ASSERT_NEAR(reflected.x, position.x, 32);
    ASSERT_NEAR(reflected.y, position.y, 32);
    const sat_vec3_t zero = {};
    const sat_vec3_t far = {INT32_MAX, 0, 0};
    ASSERT_EQ(sat_mat4_reflection(&matrix, &point, &zero), SAT_ERR_INVALID_ARG);
    ASSERT_EQ(sat_mat4_reflection(&matrix, &far, &wall), SAT_ERR_INVALID_ARG);
    ASSERT_EQ(sat_mat4_reflection(&matrix, &point, nullptr), SAT_ERR_INVALID_ARG);
    ASSERT_EQ(matrix.m[10], SAT_FX16_ONE);
    ASSERT_NEAR(matrix.m[3], SAT_FX16(7), 16);
}

int main() {
    mat4_reflection_planes();
    whole_degree_tables_match_the_approximation();
    vec3_cross_scaled_matches_wide_reference();
    fx_mul_and_div_roundtrip();
    fx_div_signed_boundaries();
    divu_operation_lifetime();
    divu_signed_limits();
    quaternion_rotations();
    quaternion_normalization_and_interpolation();
    fx_sqrt_exact();
    fx_sqrt_is_floor_root();
    integer_roots_at_word_boundaries();
    sin_cos_cardinal_values();
    sin_45_degrees();
    degrees_match_binary_angles();
    mat4_identity_multiply();
    mat4_products_match_reference_with_aliasing();
    affine3_rounding_and_wrap();
    affine3_layout_and_point_transform();
    mat4_translate_transform();
    mat4_rotate_z_90();
    mat4_look_at_basic();
    mat4_perspective_basic();
    project_to_screen_basic();
    project_to_screen_behind_camera();
    mat4_scale_transform();
    dot_rounds_once_and_wraps();
    vec3_dot_and_cross_follow_the_right_hand_rule();
    vec3_normalize_leaves_a_zero_vector_alone();
    vec3_normalize_gives_unit_length();
    vec3_normalize_preserves_direction_across_scales();
    vec3_cross_unit_survives_long_edges();
    look_at_survives_a_distant_camera();
    vec3_length_does_not_overflow_on_long_vectors();
    fx16_abs_negates_only_negative_values();
    core_helpers_isqrt_triangle_fx16_fourcc();

    printf("PASS: test_math3d_logic.cpp (%d tests)\n", 35);
    return 0;
}
