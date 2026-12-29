#include "saturn/vdp2_floor.h"

#include "src/core/math3d/logic.hpp"
#include "src/hal/vdp2/rotation_logic.hpp"

namespace {

namespace rot = saturn::hal::vdp2::rot;

constexpr int64_t kOne = 65536;
/* |right.y| above this (16.16, about 0.25 degree) is a rolled camera. */
constexpr int64_t kRollLimit = 0x120;

uint64_t isqrt(uint64_t v) {
    uint64_t r = 0, bit = uint64_t{1} << 62;
    while (bit > v) bit >>= 2;
    while (bit != 0) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}

int64_t length(const int32_t* row) {
    return static_cast<int64_t>(isqrt(static_cast<uint64_t>(
        static_cast<int64_t>(row[0]) * row[0] + static_cast<int64_t>(row[1]) * row[1] +
        static_cast<int64_t>(row[2]) * row[2])));
}

int32_t wrap(int64_t v, int32_t period) {
    if (period <= 0) return static_cast<int32_t>(v);
    v %= period;
    return static_cast<int32_t>(v < 0 ? v + period : v);
}

/* The map's axes; all zero is the identity. */
void axes_of(const sat_vdp2_floor_t& floor, int64_t a[4]) {
    const sat_fx16_t* given = floor.axes;
    const bool none = given[0] == 0 && given[1] == 0 && given[2] == 0 && given[3] == 0;
    a[0] = none ? kOne : given[0];
    a[1] = none ? 0 : given[1];
    a[2] = none ? 0 : given[2];
    a[3] = none ? kOne : given[3];
}

/* matrix = axes * {right, forward} / per: the rows of `axes` are the map x and
 * y, `m` the world x and z of the two screen axes. mx/my take the eye through
 * the same axes. */
void place(const sat_vdp2_floor_t& floor, const int64_t m[4], const sat_vec3_t& eye,
           int64_t half_width, int64_t top, int64_t per, sat_vdp2_rotation_params_t* params) {
    int64_t a[4];
    axes_of(floor, a);
    const int64_t x = static_cast<int64_t>(floor.density) * eye.x / kOne;
    const int64_t z = static_cast<int64_t>(floor.density) * eye.z / kOne;
    params->matrix[0] = static_cast<int32_t>((a[0] * m[0] + a[1] * m[2]) / per);
    params->matrix[1] = static_cast<int32_t>((a[0] * m[1] + a[1] * m[3]) / per);
    params->matrix[3] = static_cast<int32_t>((a[2] * m[0] + a[3] * m[2]) / per);
    params->matrix[4] = static_cast<int32_t>((a[2] * m[1] + a[3] * m[3]) / per);
    /* mx/my count from the viewpoint (half_width, top) the matrix turns about. */
    params->mx = wrap(floor.origin_x + ((a[0] * x + a[1] * z) >> 16), floor.period) -
                 static_cast<int32_t>(half_width * kOne);
    params->my = wrap(floor.origin_y + ((a[2] * x + a[3] * z) >> 16), floor.period) -
                 static_cast<int32_t>(top * kOne);
}

}  // namespace

/* With view_proj = P * V, row 0 is fx * right, row 1 fy * up and row 3 the
 * forward axis f (clip w is the depth along it). Without roll the right axis
 * is horizontal, the horizontal forward is g = (0, 1, 0) x right, and screen
 * line v (NDC) shows the floor line at depth w = h / -(f.y + v u.y / fy),
 * whose points are eye + w (f + v u / fy) + w (x / focal_x) right for the
 * dot x from the centre. Its horizontal part is w ((f.g + v u.g / fy) g +
 * (x / focal_x) right), so with the coefficient k = w density / focal_x the
 * rotation maps Xs = x to the right axis and Ys = focal_x (f.g + v u.g / fy),
 * which is linear in the line, to g. */
extern "C" sat_result_t sat_vdp2_floor_from_view(const sat_vdp2_floor_t* floor, const sat_mat4_t* view_proj,
                                                 const sat_vec3_t* eye, sat_fx16_t near_z, sat_fx16_t far_z,
                                                 sat_vdp2_rotation_params_t* params, uint32_t* coefficients) {
    if (floor == nullptr || view_proj == nullptr || eye == nullptr || params == nullptr ||
        coefficients == nullptr || floor->width < 2u || floor->height < 2u || floor->density <= 0 ||
        floor->period < 0 || near_z <= 0 || far_z <= near_z ||
        (floor->far_lines != nullptr && floor->far_step == 0u)) return SAT_ERR_INVALID_ARG;
    const int32_t* m = view_proj->m;
    const int64_t fx = length(m), fy = length(m + 4), fl = length(m + 12);
    if (fx == 0 || fy == 0 || fl == 0) return SAT_ERR_UNSUPPORTED;
    /* Unit axes; the focal terms against a unit forward axis. Every division
     * by a variable is div (the divider when it provably fits, else C). */
    using saturn::core::math3d::div_s64_fast;
    const auto div = div_s64_fast;
    const int64_t right[3] = {div(m[0] * kOne, fx), div(m[1] * kOne, fx), div(m[2] * kOne, fx)};
    const int64_t up[3] = {div(m[4] * kOne, fy), div(m[5] * kOne, fy), div(m[6] * kOne, fy)};
    const int64_t forward[3] = {div(m[12] * kOne, fl), div(m[13] * kOne, fl), div(m[14] * kOne, fl)};
    const int64_t focal_x = div(fx * kOne, fl), focal_y = div(fy * kOne, fl);
    const int64_t height = static_cast<int64_t>(eye->y) - floor->plane_y;
    if (right[1] > kRollLimit || right[1] < -kRollLimit || height <= 0) return SAT_ERR_UNSUPPORTED;
    const int64_t g[2] = {right[2], -right[0]};   /* x, z */
    const int64_t f_h = (forward[0] * g[0] + forward[2] * g[1]) / kOne;
    const int64_t u_h = (up[0] * g[0] + up[2] * g[1]) / kOne;
    const int64_t half_w = floor->width / 2u, half_h = floor->height / 2u;
    const int64_t focal_px = focal_x * half_w;    /* 16.16 dots */
    if (focal_px <= 0 || focal_px > INT32_MAX) return SAT_ERR_UNSUPPORTED;
    /* Line y looks down dir_y = forward.y + v up.y / fy with v = (half_h -
     * y) / half_h, linear in y: kept in 16 extra fractional bits. Its floor
     * point lies at depth w = h / -dir_y with coefficient w density /
     * focal_px = scaled / -dir_y, so a line costs one 64/32 division (the
     * SH-2's divider) and the depth tests are multiplications. */
    const int64_t hk = height * kOne;
    const int64_t dir_step = div(up[1] * (kOne << 16), focal_y * half_h);
    int64_t dir = forward[1] * kOne + half_h * dir_step;
    /* scaled = hk density / focal_px, split so it cannot overflow. Past
     * 127 << 34 every line's coefficient reaches 127 (|dir_y| stays below 4
     * short of a 150-degree view). */
    const int64_t whole = div(hk, focal_px), rest = hk - whole * focal_px;
    const int64_t scaled = whole > div(int64_t{127} << 34, floor->density)
        ? INT64_MAX : whole * floor->density + div(rest * floor->density, focal_px);
    /* The near and range tests do not change along the screen: for a whole
     * n = -dir_y > 0, hk >= near_z n is n <= hk / near_z, scaled >= n is
     * n <= scaled, and scaled < 127 kOne n is n > scaled / (127 kOne). */
    int64_t most = div(hk, near_z);
    if (scaled < most) most = scaled;
    if (most > INT32_MAX) most = INT32_MAX;
    const int64_t least = div(scaled, 127 * kOne);
    uint16_t far_index = 0, far_count = 0;
    for (uint16_t y = 0; y < floor->height; ++y, dir -= dir_step) {
        const int64_t dir_y = dir >> 16;
        int32_t k = 0;
        bool hidden = true;
        int32_t far = far_z;
        if (floor->far_lines != nullptr) {
            const sat_fx16_t line_far = floor->far_lines[far_index];
            if (line_far > 0 && line_far < far) far = line_far;
            if (++far_count == floor->far_step) { far_count = 0; ++far_index; }
        }
        /* w = hk / -dir_y (truncated) within [near_z, far], and the
         * coefficient in (0, 127). With n in 32 bits, (far + 1) n is one
         * 32x32 product. */
        if (dir_y < 0 && -dir_y <= most && -dir_y > least) {
            const int32_t n = static_cast<int32_t>(-dir_y);
            if (hk < static_cast<int64_t>(far) * n + n) {
                k = saturn::core::math3d::div_s64_s32(scaled, n);
                hidden = false;
            }
        }
        coefficients[y] = rot::encode_coefficient(k, hidden);
    }
    *params = sat_vdp2_rotation_params_t{};
    params->xst = static_cast<int32_t>(-half_w * kOne);
    params->dx = static_cast<int32_t>(kOne);
    params->yst = static_cast<int32_t>(focal_px * (f_h + div(u_h * kOne, focal_y)) / kOne);
    params->dyst = static_cast<int32_t>(div(-focal_px * u_h, focal_y * half_h));
    const int64_t screen[4] = {right[0], g[0], right[2], g[1]};
    place(*floor, screen, *eye, 0, 0, kOne, params);
    params->kx = params->ky = static_cast<int32_t>(kOne);
    params->coefficient_step = static_cast<int32_t>(kOne);
    return SAT_OK;
}

/* Line y is depth = drop * focal / |y - horizon| down the view, and dot x of it
 * lies (x - width/2) * depth / focal to the right. With the coefficient
 * k = focal / |y - horizon| those are k * drop and k * (x - width/2) * drop /
 * focal: a start row `drop` rows from the viewpoint and a step of drop / focal
 * per dot, both in map dots, which the matrix turns into the map. */
extern "C" sat_result_t sat_vdp2_floor_from_yaw(const sat_vdp2_floor_t* floor,
                                                const sat_vdp2_yaw_camera_t* camera,
                                                sat_vdp2_rotation_params_t* params, uint32_t* coefficients) {
    if (floor == nullptr || camera == nullptr || params == nullptr || floor->width < 2u ||
        floor->height < 2u || floor->density <= 0 || floor->period < 0 || camera->focal == 0u ||
        camera->horizon < -2048 || camera->horizon > 2047) return SAT_ERR_INVALID_ARG;
    const int64_t above = static_cast<int64_t>(camera->eye.y) - floor->plane_y;
    /* The table's start and step keep 10 fraction bits, the matrix up to +-8:
     * a map stretched by its axes puts the stretch into the step, where a low
     * eye needs the bits, and leaves the matrix within +-1. */
    int64_t a[4], per = kOne;
    axes_of(*floor, a);
    for (int64_t v : a) {
        if (v > per) per = v;
        if (-v > per) per = -v;
    }
    const int64_t dots = ((above < 0 ? -above : above) * floor->density) >> 16;   /* 16.16 */
    const int64_t drop = dots < 4000 * kOne ? (dots * per) >> 16 : dots;
    const int64_t half_w = floor->width / 2u, horizon = camera->horizon;
    const int64_t yst = horizon * kOne + drop;
    if (drop <= 0 || drop >= 4000 * kOne || yst >= 4096 * kOne || yst < -4096 * kOne)
        return SAT_ERR_UNSUPPORTED;
    /* Rounded to the 10 fraction bits the VDP2 keeps, so the line stays centred. */
    const int64_t dx = ((static_cast<int32_t>(drop) + camera->focal / 2) / camera->focal + 32) & ~63;
    if (dx <= 0 || dx >= 4 * kOne) return SAT_ERR_UNSUPPORTED;
    const int64_t x_start = half_w * (kOne - dx);
    if (x_start >= 4096 * kOne || x_start < -4096 * kOne) return SAT_ERR_UNSUPPORTED;
    const int64_t s = sat_sin16(camera->yaw), c = sat_cos16(camera->yaw);
    /* World x and z of the screen's right axis and of the view direction. */
    const int64_t screen[4] = {c, -s, -s, -c};
    *params = sat_vdp2_rotation_params_t{};
    params->xst = static_cast<int32_t>(x_start);
    params->yst = static_cast<int32_t>(yst);
    params->dx = static_cast<int32_t>(dx);
    params->px = params->cx = static_cast<int16_t>(half_w);
    params->py = params->cy = camera->horizon;
    place(*floor, screen, camera->eye, half_w, horizon, per, params);
    /* The VDP2 drops the low 6 bits: round to nearest rather than down. */
    for (int i = 0; i < 6; ++i) params->matrix[i] = (params->matrix[i] + 32) & ~63;
    if (params->mx >= 8191 * kOne || params->mx < -8191 * kOne ||
        params->my >= 8191 * kOne || params->my < -8191 * kOne) return SAT_ERR_UNSUPPORTED;
    params->kx = params->ky = static_cast<int32_t>(kOne);
    params->coefficient_step = static_cast<int32_t>(kOne);
    if (coefficients == nullptr) return SAT_OK;
    const uint32_t focal = static_cast<uint32_t>(camera->focal) << 16;
    for (int32_t y = 0; y < floor->height; ++y) {
        const int32_t lines = above > 0 ? y - camera->horizon : camera->horizon - y;
        /* Next to the horizon the scale does not fit an entry. */
        const uint32_t k = lines > 0 ? focal / static_cast<uint32_t>(lines) : 0u;
        const bool shown = lines > 0 && k < (127u << 16);
        coefficients[y] = rot::encode_coefficient(shown ? static_cast<int32_t>(k) : 0, !shown);
    }
    return SAT_OK;
}
