/* vdp2_terraces: a raised terrace over a lower court, with no VDP1.
 *
 * RBG0 draws both floors from one top-down picture. Rotation parameter set A
 * is the terrace top and set B the court below it; the rotation parameter
 * window (RPMD 3) follows the terrace's outline line by line. The court under
 * the terrace is never visible, so that part of the picture holds the
 * terrace's own paving. NBG0 holds everything that stands up, as textured
 * walls the two SH-2s draw into a 160-wide 256-colour picture (the Master the
 * left half, the Slave the right) that the VDP2 stretches to 320.
 *
 * Pad: LEFT/RIGHT turn, A pauses the orbit, B switches the Slave off and on,
 * C shows CPUs, redraws per second, longest gap in fields and the last
 * redraw's work in percent of a field, START resets. */
#include <stdint.h>

#include "saturn/saturn.h"
#include "saturn/dma.h"
#include "saturn/parallel.h"
#include "saturn/time.h"
#include "saturn/vdp2_compose.h"
#include "saturn/vdp2_layers.h"
#include "saturn/vdp2_floor.h"
#include "example_util.h"

enum {
    WIDTH = 320, HEIGHT = 224, COLUMNS = WIDTH / 2, HORIZON = 60, FOCAL = 150, NEAR = 12,
    EYE_HEIGHT = 96, RADIUS = 230, CENTER = 256, ONE = 65536, FLOOR_SIZE = 512,
    FLOOR_SCALE = ONE * 3 / 4, HALF = 72, RISE = 30, COURT = 340, COURT_RISE = 200,
    GALLERY = 290, GALLERY_RISE = 112, RAIL_LOW = 102, RAIL_HIGH = 138,
    BEAM_RISE = 190, BEAM_HALF = 9,
    FLIGHT_STEPS = 8, FLIGHT_RUN = 25, FLIGHT_NEAR = 250,
    FOOT = -3, STEP_HALF = 30, STEP_DEPTH = 16, POST = 200, POST_HALF = 13, POST_RISE = 112, MANUAL_STEP = 448, RATE_FIELDS = 240, MIPS = 3, ORBIT_SECONDS = 12,
    FLOOR_BITMAP = 0, PICTURE0 = 0x20000, PICTURE1 = 0x40000,
    PARAMS0 = 0x60000, PARAMS1 = 0x60100, COEFFICIENTS = 0x61000,
    WINDOW0 = 0x62000, WINDOW1 = 0x62400
};

enum { CLEAR, SKY_HIGH, SKY_LOW };
/* 16-shade ramps: palette index = ramp * 16 + shade. */
enum { BRICK = 1, STONE, DUSK, GOLD, TEAL, WOOD, RAMPS };

typedef struct { int width, height; const uint8_t* texels; int holes; } texture_t; /* column by column; holes: 0 is see-through */
/* One CPU's share of the canvas and its scratch for polygon outlines. */
typedef struct { int left, right, run_left[HEIGHT], run_right[HEIGHT]; } strip_t;
typedef struct { int x, y, z; } point_t;
typedef struct { int x, y; } screen_point_t;

static const uint16_t floor_palette[] = {
    0, SAT_RGB555(6, 11, 8), SAT_RGB555(8, 13, 9), SAT_RGB555(3, 6, 6),
    SAT_RGB555(22, 17, 11), SAT_RGB555(24, 20, 14), SAT_RGB555(29, 26, 18)
};
static const uint8_t ramp_colors[RAMPS][3] = {
    [BRICK] = {27, 14, 10}, [STONE] = {29, 27, 22}, [DUSK] = {31, 19, 14},
    [GOLD] = {31, 24, 8}, [TEAL] = {9, 24, 23},
    [WOOD] = {24, 16, 9}
};

static _Alignas(16) uint8_t canvas[HEIGHT][COLUMNS];
static uint16_t wall_palette[256];
/* [0] in light, [1] in shade. Each holds its MIPS half-size copies after it. */
static uint8_t bay_texels[2][64 * 128 * 3 / 2], block_texels[2][64 * 32 * 3 / 2], post_texels[2][32 * 128 * 3 / 2];
static uint8_t rail_texels[2][32 * 32 * 3 / 2], banner_texels[2][32 * 64 * 3 / 2];
static const texture_t bay[2] = {{64, 128, bay_texels[0], 0}, {64, 128, bay_texels[1], 0}};
static const texture_t block[2] = {{64, 32, block_texels[0], 0}, {64, 32, block_texels[1], 0}};
static const texture_t post[2] = {{32, 128, post_texels[0], 0}, {32, 128, post_texels[1], 0}};
static const texture_t rail[2] = {{32, 32, rail_texels[0], 1}, {32, 32, rail_texels[1], 1}};
static const texture_t banner[2] = {{32, 64, banner_texels[0], 1}, {32, 64, banner_texels[1], 1}};
static strip_t strips[2];
static int dual = 1;
static int meter = 0;
static uint32_t rate;                        /* redraws per second over the last RATE_FIELDS */
static uint16_t spans[HEIGHT][2];
static uint32_t coefficients[HEIGHT];
static int eye_x, eye_z, cosine, sine;
static uint16_t view_angle;

volatile struct { uint32_t angle, views, field, longest_gap, slave_tasks, draw_ticks, load, cpu_uploads; } g_terraces;

/* Top-down paving: checkered court, warm slabs where the terrace stands. */
static uint8_t floor_pixel(int u, int v) {
    const int half = HALF * FLOOR_SCALE >> 16;
    const int du = u - FLOOR_SIZE / 2;
    const int dv = v - FLOOR_SIZE / 2;
    if (du >= -half && du < half && dv >= -half && dv < half) {
        if (du < -half + 3 || du >= half - 3 || dv < -half + 3 || dv >= half - 3) return 6;
        return (uint8_t)(4 + (((du + half) / 18 ^ (dv + half) / 18) & 1));
    }
    if (u % 32 < 2 || v % 32 < 2) return 3;
    return (uint8_t)(1 + ((u / 32 ^ v / 32) & 1));
}

static int noise(int u, int v) {
    const uint32_t mix = ((uint32_t)u * 73u + (uint32_t)v * 151u) ^ ((uint32_t)u * (uint32_t)v * 29u);
    return (int)((mix >> 3) & 3u);
}

static uint8_t dye(int ramp, int shade, int dim) {
    if (dim) shade = shade * 5 / 8;
    if (shade < 1) shade = 1;
    return (uint8_t)(ramp * 16 + (shade > 15 ? 15 : shade));
}

/* One bay of the enclosure, v downwards: coping, frieze, a round-arched window
 * on the evening sky between two half pilasters, tiles and plinth. */
static uint8_t bay_texel(int u, int v, int dim) {
    const int du = u < 32 ? 31 - u : u - 32;
    const int arch = du * du + (v - 48) * (v - 48);
    if (v < 7) return dye(STONE, 14 - v / 2, dim);
    if (v < 16) return dye(GOLD, ((u % 16 < 8 ? u % 16 : 15 - u % 16) > v - 8) ? 12 : 5, dim);
    if (du >= 25) return dye(STONE, 15 - (31 - du) * 2 + (du == 31 ? -8 : 0), dim);
    if (v >= 116) return dye(STONE, 7 + noise(u, v) - (v == 116 ? 4 : 0), dim);
    if (v >= 102) return dye(TEAL, ((u + v) / 4 + (u + 128 - v) / 4) % 2 ? 11 : 6, dim);
    if (du < 14 && v < 94 && (v >= 48 || arch < 196)) {
        if (du == 0 || v == 48 || v == 71) return dye(STONE, 3, dim);
        return dye(DUSK, 4 + (v - 34) / 6, 0);
    }
    if (du < 18 && v < 97 && (v >= 48 || arch < 324)) return dye(STONE, 11 + noise(u, v), dim);
    if (v % 6 == 0 || (u + (v / 6 % 2) * 6) % 12 == 0) return dye(BRICK, 4, dim);
    return dye(BRICK, 8 + noise((u + (v / 6 % 2) * 6) / 12, v / 6) + noise(u, v) / 2, dim);
}

static uint8_t block_texel(int u, int v, int dim) {
    if (v < 4) return dye(GOLD, 14 - v * 2, dim);
    if (v % 14 == 4 || (u + (v / 14 % 2) * 8) % 16 == 0) return dye(STONE, 4, dim);
    return dye(STONE, 9 + noise(u / 16, v / 14) + noise(u, v) / 2, dim);
}

static uint8_t post_texel(int u, int v, int dim) {
    if (v < 10 || v >= 118) return dye(STONE, 13 - (v < 10 ? v / 2 : 3), dim);
    if (v < 16 || v >= 112) return dye(GOLD, 6 + (u % 8 < 4 ? 6 : 0), dim);
    return dye(STONE, 6 + (u % 8 < 4 ? u % 8 : 7 - u % 8) * 3, dim);
}

/* Gallery edge: a rail over a diamond lattice, standing on the floor's fascia. */
static uint8_t rail_texel(int u, int v, int dim) {
    if (v < 3) return dye(GOLD, 14 - v * 3, dim);
    if (v >= 23) return dye(WOOD, v == 23 ? 15 : 10 - (v - 23) / 2, dim);
    if (u % 16 < 2) return dye(TEAL, 13, dim);
    return (u + v) % 8 < 2 || (u + 64 - v) % 8 < 2 ? dye(TEAL, 9, dim) : CLEAR;
}

/* A swallow-tailed banner with a rayed sun. */
static uint8_t banner_texel(int u, int v, int dim) {
    const int du = u < 16 ? 15 - u : u - 16;
    const int dv = v < 26 ? 25 - v : v - 26;
    const int distance = du * du + dv * dv;
    if (v > 50 && v - 50 > du) return CLEAR;
    if (du >= 14 || v < 3) return dye(GOLD, 11, dim);
    if (distance < 36) return dye(GOLD, 15, dim);
    if (distance > 56 && distance < 150 && (du < 2 || dv < 2 || du == dv)) return dye(GOLD, 12, dim);
    return dye(TEAL, 6 + noise(u, v) / 2, dim);
}

static uint8_t nearest_color(int red, int green, int blue) {
    static uint8_t known[4096];              /* answers by the top 4 bits of each channel */
    uint8_t* answer = &known[(red >> 1) << 8 | (green >> 1) << 4 | blue >> 1];
    if (*answer) return *answer;
    int best = 16;
    int best_error = INT32_MAX;
    for (int i = 16; i < RAMPS * 16; ++i) {
        const int r = (wall_palette[i] & 31) - red;
        const int g = (wall_palette[i] >> 5 & 31) - green;
        const int b = (wall_palette[i] >> 10 & 31) - blue;
        const int error = r * r + g * g + b * b;
        if (error < best_error) {
            best_error = error;
            best = i;
        }
    }
    *answer = (uint8_t)best;
    return *answer;
}

/* Halves a texture by averaging 2x2 texels: thin lines fade with distance
 * instead of flickering in and out between columns. */
static void halve(const uint8_t* in, uint8_t* out, int width, int height) {
    for (int u = 0; u < width; u += 2) {
        for (int v = 0; v < height; v += 2) {
            int sum[3] = {0, 0, 0};
            int solid = 0;
            for (int i = 0; i < 4; ++i) {
                const uint8_t texel = in[(u + (i & 1)) * height + v + (i >> 1)];
                if (texel == CLEAR) continue;
                ++solid;
                sum[0] += wall_palette[texel] & 31;
                sum[1] += wall_palette[texel] >> 5 & 31;
                sum[2] += wall_palette[texel] >> 10 & 31;
            }
            *out++ = solid < 2 ? CLEAR : nearest_color((sum[0] + solid / 2) / solid,
                (sum[1] + solid / 2) / solid, (sum[2] + solid / 2) / solid);
        }
    }
}

static void make_texture(uint8_t* out, int width, int height, int dim,
                         uint8_t (*texel)(int, int, int)) {
    uint8_t* in = out;
    for (int u = 0; u < width; ++u) {
        for (int v = 0; v < height; ++v) *out++ = texel(u, v, dim);
    }
    for (int level = 0; level < MIPS; ++level) {
        halve(in, out, width, height);
        in = out;
        width /= 2;
        height /= 2;
        out += width * height;
    }
}

static point_t camera_point(int x, int height, int z) {
    const int rx = (CENTER + x) * 256 - (eye_x >> 8);
    const int rz = (CENTER + z) * 256 - (eye_z >> 8);
    return (point_t){(int)(((int64_t)rx * cosine - (int64_t)rz * sine) >> 16),
                     (EYE_HEIGHT - height) * 256,
                     (int)(((int64_t)rx * sine + (int64_t)rz * cosine) >> 16)};
}

/* Whether every camera point is left of the strip or every one is right of it.
 * Nothing between them can then reach its columns, whatever the near plane
 * cuts off, so the shape is skipped before any division. */
static int beside(const strip_t* strip, const point_t* p, unsigned count) {
    const int left = strip->left * 2 - WIDTH / 2 - 1;
    const int right = strip->right * 2 - WIDTH / 2 + 1;
    int all_left = 1, all_right = 1;
    for (unsigned i = 0; i < count; ++i) {
        const int x = p[i].x * FOCAL;
        if (x > left * p[i].z) all_left = 0;
        if (x < right * p[i].z) all_right = 0;
    }
    return all_left || all_right;
}

/* beside() for everything that stands on the rectangle (x0, z0)-(x1, z1). */
static int hidden(const strip_t* strip, int x0, int z0, int x1, int z1) {
    const point_t corners[4] = {camera_point(x0, 0, z0), camera_point(x1, 0, z0),
                                camera_point(x1, 0, z1), camera_point(x0, 0, z1)};
    return beside(strip, corners, 4);
}

static unsigned clip_near(const point_t input[4], point_t output[5]) {
    unsigned count = 0;
    point_t previous = input[3];
    for (unsigned i = 0; i < 4; ++i) {
        const point_t current = input[i];
        if ((previous.z >= NEAR * 256) != (current.z >= NEAR * 256)) {
            /* 16 bits of fraction: the court walls are long. */
            const int t = sat_fx16_div(NEAR * 256 - previous.z, current.z - previous.z);
            output[count++] = (point_t){
                previous.x + (int)(((int64_t)(current.x - previous.x) * t) >> 16),
                previous.y + (int)(((int64_t)(current.y - previous.y) * t) >> 16),
                                        NEAR * 256};
        }
        if (current.z >= NEAR * 256) output[count++] = current;
        previous = current;
    }
    return count;
}

/* Canvas points (a column is two screen dots) in 24.8. Returns 0 when the quad
 * is behind the near plane or beside the strip. */
static unsigned project(const strip_t* strip, const point_t world[4], screen_point_t screen[5]) {
    point_t view[4];
    point_t clipped[5];
    for (unsigned i = 0; i < 4; ++i) view[i] = camera_point(world[i].x, world[i].y, world[i].z);
    if (beside(strip, view, 4)) return 0;
    const unsigned count = clip_near(view, clipped);
    if (count < 3) return 0;
    for (unsigned i = 0; i < count; ++i) {
        const int scale = sat_fx16_div(FOCAL, clipped[i].z);
        screen[i].x = COLUMNS / 2 * 256 + (clipped[i].x * scale >> 9);
        screen[i].y = HORIZON * 256 + (clipped[i].y * scale >> 8);
    }
    return count;
}

/* Traces a convex polygon into the strip's outline for rows [*top, *bottom).
 * One division per edge; the rest is additions. */
static void trace(strip_t* strip, const screen_point_t* p, unsigned count, int* top, int* bottom) {
    int low = p[0].y;
    int high = p[0].y;
    for (unsigned i = 1; i < count; ++i) {
        if (p[i].y < low) low = p[i].y;
        if (p[i].y > high) high = p[i].y;
    }
    *top = low < 0 ? 0 : (low + 255) >> 8;
    *bottom = high >= HEIGHT * 256 ? HEIGHT : (high + 255) >> 8;
    for (int y = *top; y < *bottom; ++y) {
        strip->run_left[y] = INT32_MAX;
        strip->run_right[y] = INT32_MIN;
    }
    for (unsigned i = 0; i < count; ++i) {
        screen_point_t a = p[i];
        screen_point_t b = p[(i + 1u) % count];
        if (a.y > b.y) {
            const screen_point_t swap = a;
            a = b;
            b = swap;
        }
        int y = a.y < 0 ? 0 : (a.y + 255) >> 8;
        const int end = b.y >= HEIGHT * 256 ? HEIGHT : (b.y + 255) >> 8;
        if (y >= end) continue;
        const int dx = b.x - a.x;
        const int dy = b.y - a.y;
        /* The hardware divider, unless a nearly flat edge overflows 16.16. */
        const int64_t slope = (dx < 0 ? -dx : dx) / 32000 < dy ? sat_fx16_div(dx, dy)
                                                               : ((int64_t)dx << 16) / dy;
        int64_t x = ((int64_t)a.x << 16) + slope * (y * 256 - a.y);
        for (; y < end; ++y, x += slope << 8) {
            const int at = (int)(x >> 16);
            if (at < strip->run_left[y]) strip->run_left[y] = at;
            if (at > strip->run_right[y]) strip->run_right[y] = at;
        }
    }
}

/* The traced run of line y, clipped to the strip. */
static int line_run(const strip_t* strip, int y, int* left, int* right) {
    if (strip->run_left[y] > strip->run_right[y]) return 0;
    *left = (strip->run_left[y] + 255) >> 8;
    *right = (strip->run_right[y] + 255) >> 8;
    if (*left < strip->left) *left = strip->left;
    if (*right > strip->right) *right = strip->right;
    return *left < *right;
}

static void quad(strip_t* strip, const point_t world[4], uint8_t color) {
    screen_point_t screen[5];
    const unsigned count = project(strip, world, screen);
    if (count == 0) return;
    int top, bottom;
    trace(strip, screen, count, &top, &bottom);
    for (int y = top; y < bottom; ++y) {
        int left, right;
        if (!line_run(strip, y, &left, &right)) continue;
        for (int x = left; x < right; ++x) canvas[y][x] = color;
    }
}

/* A textured vertical rectangle from (x0, z0) to (x1, z1), the texture repeated
 * along it. A column has one depth, so v is linear down it and only u needs the
 * perspective division, once per column. */
static void wall(const strip_t* strip, int x0, int z0, int x1, int z1, int low, int high,
                 const texture_t* texture, int repeat) {
    point_t end[2] = {camera_point(x0, 0, z0), camera_point(x1, 0, z1)};
    int32_t u[2] = {0, (texture->width * repeat) << 16};
    if (end[0].z < NEAR * 256 && end[1].z < NEAR * 256) return;
    if (beside(strip, end, 2)) return;
    for (unsigned i = 0; i < 2; ++i) {
        if (end[i].z >= NEAR * 256) continue;
        const point_t* other = &end[i ^ 1u];
        const int32_t t = sat_fx16_div(NEAR * 256 - end[i].z, other->z - end[i].z);
        end[i].x += (int)(((int64_t)(other->x - end[i].x) * t) >> 16);
        u[i] += (int32_t)(((int64_t)(u[i ^ 1u] - u[i]) * t) >> 16);
        end[i].z = NEAR * 256;
    }
    int x[2];
    int32_t w[2], q[2];                      /* 2^36/z and 4u * 2^30/z: linear in x */
    for (unsigned i = 0; i < 2; ++i) {
        const int32_t inverse = sat_fx16_div(16384, end[i].z);
        x[i] = COLUMNS / 2 * 256 + (int)(((int64_t)end[i].x * sat_fx16_div(FOCAL, end[i].z)) >> 9);
        w[i] = inverse << 6;
        q[i] = (int32_t)(((int64_t)inverse * u[i]) >> 14);
    }
    const unsigned a = x[0] <= x[1] ? 0u : 1u;
    const unsigned b = a ^ 1u;
    int column = (x[a] + 127) >> 8;
    int last = (x[b] + 127) >> 8;
    if (column < strip->left) column = strip->left;
    if (last > strip->right) last = strip->right;
    if (column >= last) return;
    const int32_t dw = sat_fx16_div(w[b] - w[a], (x[b] - x[a]) * 256);
    const int32_t dq = sat_fx16_div(q[b] - q[a], (x[b] - x[a]) * 256);
    const int skip = column * 256 + 128 - x[a];
    int32_t at_w = w[a] + (int32_t)(((int64_t)dw * skip) >> 8);
    int32_t at_q = q[a] + (int32_t)(((int64_t)dq * skip) >> 8);
    const int above = (EYE_HEIGHT - high) * FOCAL;
    const int below = (EYE_HEIGHT - low) * FOCAL;
    const uint32_t texel_scale = ((uint32_t)texture->height << 24) / (uint32_t)(FOCAL * (high - low));

    /* u of the column before, for how many texels one column spans. */
    int32_t previous = at_w - dw >= 64 ? sat_fx16_div(at_q - dq, at_w - dw) << 4 : -1;

    for (; column < last; ++column, at_w += dw, at_q += dq) {
        if (at_w < 64) continue;
        const int32_t depth = sat_fx16_div(16384, at_w >> 6);
        const int32_t along = sat_fx16_div(at_q, at_w) << 4;
        int32_t span = previous < 0 ? 0 : along > previous ? along - previous : previous - along;
        previous = along;
        int tu = (along >> 16) & (texture->width - 1);
        const int top = HORIZON * ONE + (int)(((int64_t)above * at_w) >> 12);
        const int bottom = HORIZON * ONE + (int)(((int64_t)below * at_w) >> 12);
        int first = (top + 0x7FFF) >> 16;
        int end_row = (bottom + 0x7FFF) >> 16;
        if (first < 0) first = 0;
        if (end_row > HEIGHT) end_row = HEIGHT;
        int count = end_row - first;
        if (count <= 0) continue;
        int32_t dv = (int32_t)(((int64_t)depth * texel_scale) >> 16);
        int32_t v = (int32_t)(((int64_t)(first * ONE + 0x8000 - top) * dv) >> 16);
        if (v < 0) v = 0;
        /* The copy with about one texel per dot in the denser direction. */
        const uint8_t* source = texture->texels;
        int width = texture->width;
        int height = texture->height;
        if (dv > span) span = dv;
        for (int level = 0; level < MIPS && span > ONE * 5 / 4; ++level) {
            source += width * height;
            width >>= 1;
            height >>= 1;
            tu >>= 1;
            v >>= 1;
            dv >>= 1;
            span >>= 1;
        }
        source += tu * height;
        while (count > 0 && ((v + (int64_t)dv * (count - 1)) >> 16) >= height) --count;
        uint8_t* out = &canvas[first][column];
        if (texture->holes) {
            for (; count > 0; --count, v += dv, out += COLUMNS) {
                const uint8_t texel = source[v >> 16];
                if (texel) *out = texel;
            }
        } else {
            for (; count >= 4; count -= 4, out += COLUMNS * 4) {
                out[0] = source[v >> 16];
                v += dv;
                out[COLUMNS] = source[v >> 16];
                v += dv;
                out[COLUMNS * 2] = source[v >> 16];
                v += dv;
                out[COLUMNS * 3] = source[v >> 16];
                v += dv;
            }
            for (; count > 0; --count, v += dv, out += COLUMNS) *out = source[v >> 16];
        }
    }
}

/* A square column; only the sides that face the eye. */
static void column_post(const strip_t* strip, int x, int z, int camera_x, int camera_z) {
    const int x0 = x - POST_HALF, x1 = x + POST_HALF;
    const int z0 = z - POST_HALF, z1 = z + POST_HALF;
    if (hidden(strip, x0, z0, x1, z1)) return;
    if (camera_z < z0) wall(strip, x0, z0, x1, z0, FOOT, POST_RISE, &post[0], 1);
    if (camera_z > z1) wall(strip, x0, z1, x1, z1, FOOT, POST_RISE, &post[1], 1);
    if (camera_x < x0) wall(strip, x0, z0, x0, z1, FOOT, POST_RISE, &post[1], 1);
    if (camera_x > x1) wall(strip, x1, z0, x1, z1, FOOT, POST_RISE, &post[0], 1);
}

/* The four columns behind the terrace's centre (behind = 1) or before it. They
 * stand far enough apart that no two on one side overlap. */
static void posts(const strip_t* strip, int behind, int camera_x, int camera_z) {
    for (int i = 0; i < 4; ++i) {
        const int x = i & 1 ? POST : -POST;
        const int z = i & 2 ? POST : -POST;
        if ((camera_point(x, 0, z).z > RADIUS * 256) == behind) {
            column_post(strip, x, z, camera_x, camera_z);
        }
    }
}

/* A step block in front of the terrace's near (-z) wall. */
static void step_block(strip_t* strip, int z0, int z1, int height, int camera_x, int camera_z) {
    const point_t tread[4] = {{-STEP_HALF, height, z0}, {STEP_HALF, height, z0},
                              {STEP_HALF, height, z1}, {-STEP_HALF, height, z1}};
    if (hidden(strip, -STEP_HALF, z0, STEP_HALF, z1)) return;
    if (camera_z < z0) wall(strip, -STEP_HALF, z0, STEP_HALF, z0, FOOT, height, &block[0], 1);
    if (camera_x < -STEP_HALF) wall(strip, -STEP_HALF, z1, -STEP_HALF, z0, FOOT, height, &block[1], 1);
    if (camera_x > STEP_HALF) wall(strip, STEP_HALF, z0, STEP_HALF, z1, FOOT, height, &block[1], 1);
    quad(strip, tread, STONE * 16 + 12);
}

static void steps(strip_t* strip, int camera_x, int camera_z) {
    const int inner = -HALF - STEP_DEPTH;
    const int outer = inner - STEP_DEPTH;
    if (camera_z < -HALF) {
        step_block(strip, inner, -HALF, RISE * 2 / 3, camera_x, camera_z);
        step_block(strip, outer, inner, RISE / 3, camera_x, camera_z);
    } else {
        step_block(strip, outer, inner, RISE / 3, camera_x, camera_z);
        step_block(strip, inner, -HALF, RISE * 2 / 3, camera_x, camera_z);
    }
}

/* One side of the court: two storeys, the gallery's underside, then its rail
 * and banners. (ax, az) points along the side, (nx, nz) from the centre to it. */
static void court_side(strip_t* strip, int ax, int az, int nx, int nz, int dim) {
    const point_t under[4] = {
        {nx * COURT - ax * COURT, GALLERY_RISE, nz * COURT - az * COURT},
        {nx * COURT + ax * COURT, GALLERY_RISE, nz * COURT + az * COURT},
        {nx * GALLERY + ax * GALLERY, GALLERY_RISE, nz * GALLERY + az * GALLERY},
        {nx * GALLERY - ax * GALLERY, GALLERY_RISE, nz * GALLERY - az * GALLERY}};
    /* Behind the eye's forward half-plane, or beside the strip, nothing of
     * this side can show. */
    point_t corner[4];
    for (unsigned i = 0; i < 4; ++i) corner[i] = camera_point(under[i].x, 0, under[i].z);
    if (corner[0].z < NEAR * 256 && corner[1].z < NEAR * 256) return;
    if (beside(strip, corner, 4)) return;
    wall(strip, under[0].x, under[0].z, under[1].x, under[1].z, FOOT, GALLERY_RISE, &bay[dim], 10);
    wall(strip, under[0].x, under[0].z, under[1].x, under[1].z, GALLERY_RISE, COURT_RISE, &bay[dim], 10);
    quad(strip, under, WOOD * 16 + 4);
    wall(strip, under[3].x, under[3].z, under[2].x, under[2].z, RAIL_LOW, RAIL_HIGH, &rail[dim], 16);
    for (int at = -170; at <= 170; at += 340) {
        wall(strip, nx * GALLERY + ax * (at - 13), nz * GALLERY + az * (at - 13),
             nx * GALLERY + ax * (at + 13), nz * GALLERY + az * (at + 13), 50, RAIL_LOW, &banner[dim], 1);
    }
}

/* A flight of steps up to the gallery, along the side at z = side * GALLERY.
 * Boxes side by side along x: the ones farther from the eye go first. */
static void flight(strip_t* strip, int side, int camera_x) {
    const int near_z = side * FLIGHT_NEAR;
    const int far_z = side * GALLERY;
    if (camera_point(0, 0, near_z).z < NEAR * 256) return;
    if (hidden(strip, -FLIGHT_STEPS / 2 * FLIGHT_RUN, near_z, FLIGHT_STEPS / 2 * FLIGHT_RUN, far_z)) return;
    for (int pass = 0; pass < 2; ++pass) {
        for (int n = 0; n < FLIGHT_STEPS; ++n) {
            const int i = pass ? FLIGHT_STEPS - 1 - n : n;
            const int x0 = (i - FLIGHT_STEPS / 2) * FLIGHT_RUN;
            const int x1 = x0 + FLIGHT_RUN;
            const int height = GALLERY_RISE * (side > 0 ? i + 1 : FLIGHT_STEPS - i) / FLIGHT_STEPS;
            /* Pass 0 climbs towards the eye from the left, pass 1 from the right. */
            if (pass ? x1 <= camera_x : x1 > camera_x) continue;
            if (camera_x < x0) wall(strip, x0, near_z, x0, far_z, FOOT, height, &block[1], 1);
            if (camera_x > x1) wall(strip, x1, near_z, x1, far_z, FOOT, height, &block[1], 1);
            if (height < EYE_HEIGHT) {
                const point_t tread[4] = {{x0, height, near_z}, {x1, height, near_z},
                                          {x1, height, far_z}, {x0, height, far_z}};
                quad(strip, tread, STONE * 16 + 13);
            }
            wall(strip, x0, near_z, x1, near_z, FOOT, height, &block[side < 0], 1);
        }
    }
}

/* Timbers across the open court, above the eye. */
static void beams(strip_t* strip, int camera_z) {
    for (int z = -150; z <= 150; z += 150) {
        const int face = camera_z < z ? z - BEAM_HALF : z + BEAM_HALF;
        const point_t under[4] = {{-COURT, BEAM_RISE, z - BEAM_HALF}, {COURT, BEAM_RISE, z - BEAM_HALF},
                                  {COURT, BEAM_RISE, z + BEAM_HALF}, {-COURT, BEAM_RISE, z + BEAM_HALF}};
        const point_t front[4] = {{-COURT, BEAM_RISE, face}, {COURT, BEAM_RISE, face},
                                  {COURT, COURT_RISE, face}, {-COURT, COURT_RISE, face}};
        quad(strip, front, WOOD * 16 + 9);
        quad(strip, under, WOOD * 16 + 5);
    }
}

static const point_t terrace_top[4] = {{-HALF, RISE, -HALF}, {HALF, RISE, -HALF},
                                       {HALF, RISE, HALF}, {-HALF, RISE, HALF}};

/* Draws canvas columns [begin, end). Runs on both CPUs at once, so it touches
 * only its own columns and its own strip. */
static void draw_columns(void* context, uint32_t begin, uint32_t end) {
    (void)context;
    strip_t* strip = &strips[begin != 0];
    strip->left = (int)begin;
    strip->right = (int)end;
    for (int y = 0; y < HEIGHT; ++y) {
        const uint32_t fill = 0x01010101u * (y > HORIZON ? CLEAR :
                                             y > HORIZON - 22 ? SKY_LOW : SKY_HIGH);
        uint32_t* row = (uint32_t*)(void*)canvas[y];
        for (uint32_t word = begin / 4; word < end / 4; ++word) row[word] = fill;
    }
    const int camera_x = (eye_x >> 16) - CENTER;
    const int camera_z = (eye_z >> 16) - CENTER;
    /* The eye is always inside, so the four sides never overlap. */
    court_side(strip, 1, 0, 0, 1, 0);
    court_side(strip, 1, 0, 0, -1, 1);
    court_side(strip, 0, 1, -1, 0, 1);
    court_side(strip, 0, 1, 1, 0, 0);
    beams(strip, camera_z);
    flight(strip, 1, camera_x);
    flight(strip, -1, camera_x);
    posts(strip, 1, camera_x, camera_z);
    /* Back to front: what stands behind the terrace is cut out again where the
     * terrace top covers it, so RBG0 shows through. */
    const int steps_in_front = camera_z < -HALF;
    if (!steps_in_front) steps(strip, camera_x, camera_z);
    quad(strip, terrace_top, CLEAR);
    if (camera_z < -HALF) wall(strip, -HALF, -HALF, HALF, -HALF, FOOT, RISE, &block[0], 2);
    if (camera_z > HALF) wall(strip, HALF, HALF, -HALF, HALF, FOOT, RISE, &block[1], 2);
    if (camera_x < -HALF) wall(strip, -HALF, HALF, -HALF, -HALF, FOOT, RISE, &block[1], 2);
    if (camera_x > HALF) wall(strip, HALF, -HALF, HALF, HALF, FOOT, RISE, &block[0], 2);
    if (steps_in_front) steps(strip, camera_x, camera_z);
    posts(strip, 0, camera_x, camera_z);
}

/* Right-aligned decimal number ending at canvas column `right`. */
static void number(int right, uint32_t value) {
    static const uint16_t digits[10] = {        /* 3x5 dots, top row in the high bits */
        0x7B6F, 0x2C97, 0x73E7, 0x73CF, 0x5BC9, 0x79CF, 0x79EF, 0x7249, 0x7BEF, 0x7BCF
    };
    do {
        const uint16_t shape = digits[value % 10];
        for (int dot = 0; dot < 15; ++dot) {
            if (!(shape & (0x4000u >> dot))) continue;
            uint8_t* out = &canvas[8 + dot / 3 * 2][right - 3 + dot % 3];
            out[0] = out[COLUMNS] = STONE * 16 + 15;
        }
        right -= 4;
        value /= 10;
    } while (value);
}

/* Copies the canvas to the hidden picture, which is 512 bytes wide: the canvas
 * fills its first 160. The SCU takes SAT_DMA_MAX_LIST rows at a time; the CPU
 * does any it refuses. The caches are write-through, so Work RAM is current. */
static void upload(uint32_t picture) {
    for (uint32_t y = 0; y < HEIGHT; y += SAT_DMA_MAX_LIST) {
        sat_dma_transfer_t rows[SAT_DMA_MAX_LIST];
        for (uint32_t i = 0; i < SAT_DMA_MAX_LIST; ++i) {
            rows[i].src = canvas[y + i];
            rows[i].dst = (void*)(uintptr_t)(0x25E00000u + picture + (y + i) * 512u);
            rows[i].bytes = COLUMNS;
        }
        if (sat_dma_start_list(0, rows, SAT_DMA_MAX_LIST) == SAT_OK && sat_dma_wait(0) == SAT_OK) continue;
        ++g_terraces.cpu_uploads;
        for (uint32_t i = 0; i < SAT_DMA_MAX_LIST; ++i) {
            sat_example_must(sat_vdp2_vram_write_words(picture / 2 + (y + i) * 256,
                             (const uint16_t*)(const void*)canvas[y + i], COLUMNS / 2));
        }
    }
}

static void make_picture(uint32_t picture, uint32_t window_table) {
    const uint64_t start = sat_time_ticks();
    if (dual) {
        sat_example_must(sat_parallel_for(0, COLUMNS, 16, draw_columns, 0, canvas, sizeof(canvas)));
    } else {
        draw_columns(0, 0, COLUMNS);
    }
    g_terraces.draw_ticks = (uint32_t)(sat_time_ticks() - start);
    if (meter) {
        number(12, dual && g_terraces.slave_tasks ? 2 : 1);
        number(28, rate);
        number(40, g_terraces.longest_gap);
        number(60, g_terraces.load);
    }
    upload(picture);

    screen_point_t screen[5];
    int first = 0, end = 0;
    strip_t* strip = &strips[0];
    strip->left = 0;
    strip->right = COLUMNS;
    const unsigned count = project(strip, terrace_top, screen);
    if (count) trace(strip, screen, count, &first, &end);
    for (int y = 0; y < HEIGHT; ++y) {
        int left = 0, right = 0;
        const int inside = y > HORIZON && y >= first && y < end && line_run(strip, y, &left, &right);
        /* A start beyond the end leaves the whole line outside the window. */
        /* Table words count half dots in 320-wide modes. */
        spans[y][0] = (uint16_t)(inside ? left * 4 : 2);
        spans[y][1] = (uint16_t)(inside ? right * 4 - 2 : 0);
    }
    /* Written straight to the hidden table: the registers keep pointing at
     * the one on screen. */
    sat_example_must(sat_vdp2_vram_write_words(window_table / 2, spans[0], HEIGHT * 2));
}

static void set_view(uint16_t angle) {
    view_angle = angle;
    sine = sat_sin16((sat_angle16_t)angle);
    cosine = sat_cos16((sat_angle16_t)angle);
    eye_x = CENTER * ONE - sine * RADIUS;
    eye_z = CENTER * ONE - cosine * RADIUS;
}

/* The floor `height` units up for the current view; both use one coefficient
 * table. The floor bitmap has world (CENTER, CENTER) at its centre and its rows
 * run toward +z. This scene looks along +z, the library's camera along -z: z
 * and the yaw are negated. */
static sat_vdp2_rotation_params_t plane(int height, uint32_t* table) {
    const sat_vdp2_floor_t floor = {
        .width = WIDTH, .height = HEIGHT, .plane_y = height * ONE, .density = FLOOR_SCALE,
        .origin_x = FLOOR_SIZE / 2 * ONE, .origin_y = FLOOR_SIZE / 2 * ONE,
        .axes = {ONE, 0, 0, -ONE},
    };
    const sat_vdp2_yaw_camera_t camera = {
        .eye = {eye_x - CENTER * ONE, EYE_HEIGHT * ONE, CENTER * ONE - eye_z},
        .yaw = (sat_angle16_t)(0u - view_angle), .horizon = HORIZON, .focal = FOCAL,
    };
    sat_vdp2_rotation_params_t params;
    sat_example_must(sat_vdp2_floor_from_yaw(&floor, &camera, &params, table));
    params.coefficient_address = COEFFICIENTS;
    return params;
}

static void publish_floors(uint32_t table) {
    const sat_vdp2_rotation_params_t terrace = plane(RISE, 0);
    const sat_vdp2_rotation_params_t court = plane(0, 0);
    sat_example_must(sat_vdp2_rotation_write_params(table, &terrace, &court));
}

static void init_scene(void) {
    uint16_t row[FLOOR_SIZE / 4];
    sat_vdp2_rotation_bitmap_config_t floor;
    sat_vdp2_layer_config_t walls;

    wall_palette[SKY_HIGH] = SAT_RGB555(9, 10, 20);
    wall_palette[SKY_LOW] = SAT_RGB555(22, 16, 19);
    for (int i = 16; i < RAMPS * 16; ++i) {
        const uint8_t* color = ramp_colors[i / 16];
        const int shade = i % 16;
        wall_palette[i] = SAT_RGB555(color[0] * shade / 15, color[1] * shade / 15,
                                     color[2] * shade / 15);
    }
    for (int dim = 0; dim < 2; ++dim) {
        make_texture(bay_texels[dim], 64, 128, dim, bay_texel);
        make_texture(block_texels[dim], 64, 32, dim, block_texel);
        make_texture(post_texels[dim], 32, 128, dim, post_texel);
        make_texture(rail_texels[dim], 32, 32, dim, rail_texel);
        make_texture(banner_texels[dim], 32, 64, dim, banner_texel);
    }
    for (int v = 0; v < FLOOR_SIZE; ++v) {
        for (int u = 0; u < FLOOR_SIZE; u += 4) {
            row[u / 4] = (uint16_t)(floor_pixel(u, v) << 12 | floor_pixel(u + 1, v) << 8 |
                                    floor_pixel(u + 2, v) << 4 | floor_pixel(u + 3, v));
        }
        sat_example_must(sat_vdp2_vram_write_words(FLOOR_BITMAP / 2 + v * (FLOOR_SIZE / 4),
                                                  row, FLOOR_SIZE / 4));
    }
    sat_example_must(sat_vdp2_palette_upload(floor_palette,
                                             sizeof(floor_palette) / sizeof(floor_palette[0]), 0));
    sat_example_must(sat_vdp2_palette_upload(wall_palette, 256, 256));
    sat_vdp2_rotation_bitmap_config_default(&floor);
    floor.priority = 2;
    floor.color_mode = SAT_VDP2_COLOR_MODE_16;
    floor.height_512 = 1;
    floor.over = SAT_VDP2_ROTATION_OVER_TRANSPARENT;
    floor.parameter_mode = SAT_VDP2_ROTATION_PARAMETER_WINDOW;
    floor.bitmap_address = FLOOR_BITMAP;
    floor.table_address = PARAMS0;
    floor.coefficients_a.enabled = 1;
    floor.coefficients_b.enabled = 1;
    sat_example_must(sat_vdp2_rotation_bitmap_configure(&floor));

    set_view(0);
    (void)plane(0, coefficients);
    sat_example_must(sat_vdp2_rotation_write_coefficients(COEFFICIENTS, coefficients, HEIGHT));
    publish_floors(PARAMS0);
    make_picture(PICTURE0, WINDOW0);
    sat_example_must(sat_vdp2_window_set_line_table(0, WINDOW0, 0, HEIGHT - 1));
    /* Court (set B) everywhere outside the terrace outline. */
    sat_example_must(sat_vdp2_rotation_window_set(SAT_VDP2_WINDOW_AREA_OUTSIDE,
                                                  SAT_VDP2_WINDOW_AREA_OFF, 0));

    sat_vdp2_layer_config_default(SAT_VDP2_NBG0, &walls);
    walls.bitmap = 1;
    walls.palette = 1;
    walls.priority = 5;
    walls.color_mode = SAT_VDP2_COLOR_MODE_256;
    walls.plane_address[0] = PICTURE0;
    sat_example_must(sat_vdp2_layer_configure(&walls));
    sat_example_must(sat_vdp2_layer_set_zoom(SAT_VDP2_NBG0, 2 * ONE, ONE));
}

int main(void) {
    const sat_video_config_t video = {WIDTH, HEIGHT, SAT_VIDEO_AUTO, 0};
    uint16_t angle = 0, next_angle;
    unsigned active = 0;
    int automatic = 1, pending = 0;

    sat_example_must(sat_init(&video));
    /* Without a Slave the loop runs whole on the Master. */
    const sat_parallel_config_t parallel = {SAT_PARALLEL_AUTO, 0, 0, 0, 60000};
    (void)sat_parallel_init(&parallel);
    init_scene();
    uint32_t previous_field = sat_field_count();
    const uint32_t revolution = ORBIT_SECONDS * sat_video_refresh_hz();
    uint32_t remainder = 0;
    uint32_t rate_field = previous_field, rate_views = 0;

    for (;;) {
        sat_pad_state_t pad = {0};
        sat_example_must(sat_wait_vblank());
        if (pending) {
            /* Picture, window outline and both planes change in one VBlank. */
            sat_example_must(sat_vdp2_layer_set_pattern_name_base(SAT_VDP2_NBG0,
                             active ? PICTURE1 : PICTURE0));
            sat_example_must(sat_vdp2_window_set_line_table(0, active ? WINDOW1 : WINDOW0,
                                                            0, HEIGHT - 1));
            publish_floors(active ? PARAMS1 : PARAMS0);
        }
        sat_example_must(sat_vdp2_layers_commit());
        const uint32_t field = sat_field_count();
        const uint32_t elapsed = field - previous_field;
        previous_field = field;
        if (pending) {
            const uint32_t gap = field - g_terraces.field;
            if (g_terraces.views && gap > g_terraces.longest_gap) g_terraces.longest_gap = gap;
            g_terraces.field = field;
            g_terraces.angle = angle;
            ++g_terraces.views;
            sat_parallel_stats_t stats;
            if (sat_parallel_stats(&stats) == SAT_OK) g_terraces.slave_tasks = stats.slave_tasks;
            if (field - rate_field >= RATE_FIELDS) {
                rate = ((g_terraces.views - rate_views) * sat_video_refresh_hz() +
                        (field - rate_field) / 2) / (field - rate_field);
                rate_field = field;
                rate_views = g_terraces.views;
            }
            pending = 0;
        }
        sat_example_must(sat_pad_poll(&pad));

        next_angle = angle;
        if (pad.pressed & SAT_PAD_A) automatic = !automatic;
        if (pad.pressed & SAT_PAD_B) dual = !dual;
        if (pad.pressed & SAT_PAD_C) meter = !meter;
        if (pad.pressed & SAT_PAD_START) {
            next_angle = 0;
            automatic = 1;
        } else if (pad.held & (SAT_PAD_LEFT | SAT_PAD_RIGHT)) {
            automatic = 0;
            next_angle = (uint16_t)(angle + ((pad.held & SAT_PAD_LEFT) ? -MANUAL_STEP : MANUAL_STEP));
        } else if (automatic && elapsed <= revolution) {
            remainder += elapsed * ONE;
            next_angle = (uint16_t)(angle + remainder / revolution);
            remainder %= revolution;
        }
        if (next_angle == angle) continue;

        angle = next_angle;
        active ^= 1u;
        set_view(angle);
        const uint64_t start = sat_time_ticks();
        make_picture(active ? PICTURE1 : PICTURE0, active ? WINDOW1 : WINDOW0);
        g_terraces.load = (uint32_t)(sat_time_ticks() - start) * 100u /
                          (sat_time_frequency_hz() / sat_video_refresh_hz());
        pending = 1;
    }
}
