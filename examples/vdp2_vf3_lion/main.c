/* vdp2_vf3_lion: stage 08 of Virtua Fighter 3tb with no VDP1, after XL2's
 * technique. convert.py builds generated/stage_data.h from your own dump;
 * that file is Sega's data and is git-ignored.
 *
 * The camera circles the middle of the platform at a fighter's height. RBG0
 * draws two floors: rotation parameter set A is the carpets on the platform's
 * top level, set B the lower floor, and the rotation parameter window (RPMD 3)
 * follows the platform's outline. NBG0 holds everything else: textured panels
 * drawn by both CPUs into a 320x224 256-colour picture, only those that
 * convert.py found in view from the current sector of the circle.
 *
 * Pad: LEFT/RIGHT turn, L zooms in and R out, A pauses the orbit, B switches
 * the Slave off and on, Y copies the picture with the CPU instead of the SCU
 * DMA, C hides and shows the debug band (CPUs, redraws per second, longest gap
 * in fields, drawing and copying time in percent of a field; the two digits
 * below are the cache-enable bits of the Master and the Slave), START resets. */
#include <stdint.h>

#include "saturn/saturn.h"
#include "saturn/dma.h"
#include "saturn/parallel.h"
#include "saturn/time.h"
#include "saturn/vdp2_compose.h"
#include "saturn/vdp2_layers.h"
#include "saturn/vdp2_rotation_coefficients.h"
#include "example_util.h"

typedef struct {
    int16_t lo[3], hi[3];
    uint8_t axis;
    int8_t sign;
    uint8_t width, height;    /* texels, at most 255 */
    uint32_t texels;          /* offset in stage_texels, column by column */
} stage_panel_t;

#include "generated/stage_data.h"

enum {
    WIDTH = 320, HEIGHT = 224,
    SHRINK = 0,                 /* 1: a canvas of half the columns, stretched by the VDP2 */
    COLUMNS = WIDTH >> SHRINK, HORIZON = 100, NEAR = 12,
    FOCAL = 280, FOCAL_MIN = 200, FOCAL_MAX = 400, ZOOM_STEP = 2,    /* dots; step per field */
    EYE_HEIGHT = STAGE_TOP_HEIGHT + 18 * 8 /* eighths, as all heights */, RADIUS = 66, ONE = 65536, FLOOR_SIZE = 512,
    FLOOR_SCALE = ONE * (FLOOR_SIZE / 2) / STAGE_EXTENT,
    MANUAL_STEP = 448, ORBIT_SECONDS = 20, RATE_FIELDS = 120,
    BAND = 16, BAND_TEXT = 4,   /* opaque text bands, rows */
    FLOOR_BITMAP = 0, PICTURE0 = 0x20000, PICTURE1 = 0x40000,
    PARAMS0 = 0x60000, PARAMS1 = 0x60100, COEFFICIENTS0 = 0x61000, COEFFICIENTS1 = 0x61400,
    WINDOW0 = 0x62000, WINDOW1 = 0x62400
};

enum { CLEAR, SKY_HIGH, SKY_LOW };

typedef struct { int x, y, z; } point_t;
typedef struct { int x, y; } screen_point_t;
/* One CPU's share of the canvas and its scratch for polygon outlines. */
typedef struct { int left, right, run_left[HEIGHT], run_right[HEIGHT]; } strip_t;

static _Alignas(16) uint8_t canvas[HEIGHT][COLUMNS];
static strip_t strips[2];
static uint16_t spans[HEIGHT][2];
static uint32_t coefficients[HEIGHT];
static int32_t row_inverse[HEIGHT];
static int eye_x, eye_z, cosine, sine;
static uint16_t order[STAGE_PANELS - STAGE_STEPS];     /* the visible ones, sorted */
static unsigned ordered;
static const uint32_t* visible;                /* the current sector of stage_visible */
static int depth[STAGE_PANELS];
static int dual = 1;
static volatile uint8_t cache_mode[2];         /* CCR of each CPU, shown by the credit */
static uint32_t view_angle;
static int copy_by_cpu = 0;                    /* pictures go to VRAM by CPU instead of SCU DMA */
static int meter = 1;
static int view_top = BAND;                    /* first row not under the debug band */
static int focal = FOCAL;                      /* the zoom */
static uint8_t hud_ink, hud_paper;
static uint32_t rate;                          /* redraws per ten seconds over RATE_FIELDS */

volatile struct {
    uint32_t angle, views, field, longest_gap, laps, quadrants,
             slave_tasks, draw_ticks, load, cpu_uploads,
             pauses, single_views, manual_views, hud_views, hud_toggles, resets, copy_ticks;
} g_lion;

/* A signed 64-bit numerator over a 32-bit denominator whose quotient fits in
 * 32 bits goes to the SH-2 hardware divider; only the rare extreme falls back
 * to the C library loop. */
static int32_t divide64(int64_t numerator, int32_t denominator) {
    if (denominator != 0) {
#if defined(__sh__)
        const uint64_t magnitude = numerator < 0 ? 0u - (uint64_t)numerator : (uint64_t)numerator;
        const uint32_t divisor = denominator < 0 ? 0u - (uint32_t)denominator : (uint32_t)denominator;
        if (magnitude <= (uint64_t)0x7FFFFFFEu * divisor) {
            *(volatile uint32_t *)0xFFFFFF00u = (uint32_t)denominator;
            *(volatile uint32_t *)0xFFFFFF10u = (uint32_t)((uint64_t)numerator >> 32);
            *(volatile uint32_t *)0xFFFFFF14u = (uint32_t)numerator;
            return (int32_t)*(volatile uint32_t *)0xFFFFFF14u;
        }
#endif
        return (int32_t)(numerator / denominator);
    }
    return 0;
}

/* (numerator << 16) / denominator for results known to fit: a wall asks for
 * one per column, too often for a call into the library. */
static inline int32_t ratio16(int32_t numerator, int32_t denominator) {
#if defined(__sh__)
    *(volatile uint32_t *)0xFFFFFF00u = (uint32_t)denominator;
    *(volatile uint32_t *)0xFFFFFF10u = (uint32_t)(numerator >> 16);
    *(volatile uint32_t *)0xFFFFFF14u = (uint32_t)numerator << 16;
    return (int32_t)*(volatile uint32_t *)0xFFFFFF14u;
#else
    return (int32_t)(((int64_t)numerator << 16) / denominator);
#endif
}

/* A camera coordinate times ratio16(focal * 128, z), in 24.8 dots. With fewer
 * bits, floors and walls round apart and leave dots open between them. */
static inline int project16(int value, int32_t scale) {
    return (int)(((int64_t)(value * 2) * scale) >> 16);
}

static point_t camera_point(int x, int height, int z) {
    const int rx = x * 256 - (eye_x >> 8);
    const int rz = z * 256 - (eye_z >> 8);
    return (point_t){(int)(((int64_t)rx * cosine - (int64_t)rz * sine) >> 16),
                     (EYE_HEIGHT - height) * 32,
                     (int)(((int64_t)rx * sine + (int64_t)rz * cosine) >> 16)};
}

/* Whether every point is left of the strip or every point is right of it. */
static int beside(const strip_t* strip, const point_t* p, unsigned count) {
    const int left = (strip->left << SHRINK) - WIDTH / 2 - 1;
    const int right = (strip->right << SHRINK) - WIDTH / 2 + 1;
    int all_left = 1, all_right = 1;
    for (unsigned i = 0; i < count; ++i) {
        const int x = p[i].x * focal;
        if (x > left * p[i].z) all_left = 0;
        if (x < right * p[i].z) all_right = 0;
    }
    return all_left || all_right;
}

static unsigned clip_near(const point_t input[4], point_t output[5]) {
    unsigned count = 0;
    point_t previous = input[3];
    for (unsigned i = 0; i < 4; ++i) {
        const point_t current = input[i];
        if ((previous.z >= NEAR * 256) != (current.z >= NEAR * 256)) {
            /* 16 bits of fraction: the court walls are long. */
            const int t = (int)(((int64_t)(NEAR * 256 - previous.z) << 16) /
                                (current.z - previous.z));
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

/* Canvas points in 16.8. Returns 0 when the
 * quad is behind the near plane or beside the strip. */
static unsigned project(const strip_t* strip, const point_t world[4], screen_point_t screen[5]) {
    point_t view[4];
    point_t clipped[5];
    for (unsigned i = 0; i < 4; ++i) view[i] = camera_point(world[i].x, world[i].y, world[i].z);
    if (beside(strip, view, 4)) return 0;
    const unsigned count = clip_near(view, clipped);
    if (count < 3) return 0;
    for (unsigned i = 0; i < count; ++i) {
        const int32_t scale = ratio16(focal * 128, clipped[i].z);
        screen[i].x = COLUMNS / 2 * 256 + (project16(clipped[i].x, scale) >> SHRINK);
        screen[i].y = HORIZON * 256 + project16(clipped[i].y, scale);
    }
    return count;
}

/* A dot belongs to a shape when its centre does, here and in wall(), so that
 * neighbouring panels neither overlap nor leave a gap. */

/* Traces a convex polygon into the strip's outline for rows [*top, *bottom).
 * One division per edge; the rest is additions. */
static void trace(strip_t* strip, const screen_point_t* p, unsigned count, int* top, int* bottom) {
    int low = p[0].y;
    int high = p[0].y;
    for (unsigned i = 1; i < count; ++i) {
        if (p[i].y < low) low = p[i].y;
        if (p[i].y > high) high = p[i].y;
    }
    *top = low < view_top * 256 + 128 ? view_top : (low + 127) >> 8;
    *bottom = high >= (HEIGHT - BAND) * 256 ? HEIGHT - BAND : high < 0 ? 0 : (high + 127) >> 8;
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
        int y = a.y < view_top * 256 + 128 ? view_top : (a.y + 127) >> 8;
        const int end = b.y >= (HEIGHT - BAND) * 256 ? HEIGHT - BAND : (b.y + 127) >> 8;
        if (y >= end) continue;
        const int dx = b.x - a.x;
        const int dy = b.y - a.y;
        /* The hardware divider, unless a nearly flat edge overflows 16.16. */
        const int64_t slope = (dx < 0 ? -dx : dx) / 32000 < dy ? sat_fx16_div(dx, dy)
                                                               : ((int64_t)dx << 16) / dy;
        int64_t x = ((int64_t)a.x << 16) + slope * (y * 256 + 128 - a.y);
        for (; y < end; ++y, x += slope << 8) {
            const int at = (int)(x >> 16);
            if (at < strip->run_left[y]) strip->run_left[y] = at;
            if (at > strip->run_right[y]) strip->run_right[y] = at;
        }
    }
}

/* The traced pixel run of line y, clipped to the strip. */
static int line_run(const strip_t* strip, int y, int* left, int* right) {
    if (strip->run_left[y] > strip->run_right[y]) return 0;
    *left = (strip->run_left[y] + 127) >> 8;
    *right = (strip->run_right[y] + 127) >> 8;
    if (*left < strip->left) *left = strip->left;
    if (*right > strip->right) *right = strip->right;
    return *left < *right;
}

/* Fills a polygon given in canvas points with one colour. */
static void flat_quad(const strip_t* strip, const point_t world[4], uint8_t color) {
    screen_point_t screen[5];
    const unsigned count = project(strip, world, screen);
    if (count == 0) return;
    int top, bottom;
    trace((strip_t*)strip, screen, count, &top, &bottom);
    for (int y = top; y < bottom; ++y) {
        int left, right;
        if (!line_run(strip, y, &left, &right)) continue;
        for (int x = left; x < right; ++x) canvas[y][x] = color;
    }
}

/* A wall: every column has one depth, so v is linear down it and only u needs
 * the perspective division, once per column. */
static void wall(const strip_t* strip, const stage_panel_t* panel) {
    const int along = 2 - panel->axis;       /* x or z, whichever the wall runs along */
    const int width = panel->width;
    const int height = panel->height;
    const uint8_t* texels = &stage_texels[panel->texels];
    int world[3] = {panel->lo[0], 0, panel->lo[2]};
    point_t end[2];
    int32_t u[2] = {0, width << 16};
    end[0] = camera_point(world[0], 0, world[2]);
    world[along] = panel->hi[along];
    end[1] = camera_point(world[0], 0, world[2]);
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
    for (unsigned i = 0; i < 2; ++i) {
        x[i] = COLUMNS / 2 * 256 +
               (project16(end[i].x, ratio16(focal * 128, end[i].z)) >> SHRINK);
    }
    const unsigned a = x[0] <= x[1] ? 0u : 1u;
    const unsigned b = a ^ 1u;
    int column = (x[a] + 127) >> 8;
    int last = (x[b] + 127) >> 8;
    if (column < strip->left) column = strip->left;
    if (last > strip->right) last = strip->right;
    if (column >= last) return;
    int32_t w[2], q[2];                      /* 2^36/z and u*(2^30)/z, both linear in x */
    for (unsigned i = 0; i < 2; ++i) {
        const int32_t inverse = ratio16(16384, end[i].z);
        w[i] = inverse << 6;
        q[i] = (int32_t)(((int64_t)inverse * u[i]) >> 12);
    }
    const int32_t dw = divide64((int64_t)(w[b] - w[a]) << 8, x[b] - x[a]);
    const int32_t dq = divide64((int64_t)(q[b] - q[a]) << 8, x[b] - x[a]);
    const int skip = column * 256 + 128 - x[a];
    int32_t at_w = w[a] + (int32_t)(((int64_t)dw * skip) >> 8);
    int32_t at_q = q[a] + (int32_t)(((int64_t)dq * skip) >> 8);
    /* Scaled so that the products below shift by 16, which the SH-2 does in
     * one instruction; other 64-bit shifts are library calls. */
    const int above = (EYE_HEIGHT - panel->hi[1]) * focal * 2;
    const int below = (EYE_HEIGHT - panel->lo[1]) * focal * 2;
    const uint32_t texel_scale = ((uint32_t)height << 24) /
                                 (uint32_t)(focal * (panel->hi[1] - panel->lo[1])) * 8;

    for (; column < last; ++column, at_w += dw, at_q += dq) {
        if (at_w < 64) continue;
        const int32_t depth_fx = ratio16(16384, at_w >> 6);
        int tu = (int32_t)(((int64_t)at_q * depth_fx) >> 34);
        if (tu < 0) tu = 0;
        if (tu >= width) tu = width - 1;
        const int top = HORIZON * ONE + (int)(((int64_t)above * at_w) >> 16);
        const int bottom = HORIZON * ONE + (int)(((int64_t)below * at_w) >> 16);
        /* An eighth of a dot more at each end: the slab above rounds separately, and on a
         * tie neither would take the line between them. */
        int first = (top + 0x5FFF) >> 16;
        int end_row = (bottom + 0x9FFF) >> 16;
        if (first < view_top) first = view_top;
        if (end_row > HEIGHT - BAND) end_row = HEIGHT - BAND;
        int count = end_row - first;
        if (count <= 0) continue;
        const int32_t dv = (int32_t)(((int64_t)depth_fx * texel_scale) >> 16);
        int32_t v = (int32_t)(((int64_t)(first * ONE + 0x8000 - top) * dv) >> 16);
        if (v < 0) v = 0;
        /* Rounding can run off the texture before the last dot: repeat its end
         * there, since a dot left out shows as a hole. */
        int rest = 0;
        while (count > 0 && ((v + (int64_t)dv * (count - 1)) >> 16) >= height) {
            --count;
            ++rest;
        }
        const uint8_t* source = texels + tu * height;
        uint8_t* out = &canvas[first][column];
        for (; count > 0; --count, v += dv, out += COLUMNS) {
            const uint8_t texel = source[v >> 16];
            if (texel) *out = texel;
        }
        const uint8_t end_texel = source[height - 1];
        for (; rest > 0 && end_texel; --rest, out += COLUMNS) *out = end_texel;
    }
}

/* A balcony, step or ceiling: every row has one depth, so u and v are linear
 * along it. */
static void slab(const strip_t* strip, const stage_panel_t* panel) {
    const int level = panel->lo[1];
    if (level == EYE_HEIGHT) return;
    const point_t corners[4] = {{panel->lo[0], level, panel->lo[2]},
                                {panel->hi[0], level, panel->lo[2]},
                                {panel->hi[0], level, panel->hi[2]},
                                {panel->lo[0], level, panel->hi[2]}};
    screen_point_t screen[5];
    const unsigned count = project(strip, corners, screen);
    if (count == 0) return;
    int top, bottom;
    trace((strip_t*)strip, screen, count, &top, &bottom);
    const int width = panel->width;
    const int height = panel->height;
    const uint8_t* texels = &stage_texels[panel->texels];
    const int32_t u_scale = (width << 16) / (panel->hi[0] - panel->lo[0]);
    const int32_t v_scale = (height << 16) / (panel->hi[2] - panel->lo[2]);
    const int32_t level_focal = (EYE_HEIGHT - level) * focal * 256;
    for (int y = top; y < bottom; ++y) {
        int left, right;
        if (!line_run(strip, y, &left, &right)) continue;
        const int z = (int)(((int64_t)level_focal * row_inverse[y]) >> 32);
        if (z <= 0) continue;
        const int step = (z << (8 + SHRINK)) / focal;    /* view x per column, 16.16 */
        const int view_x = (step * (left - COLUMNS / 2) + step / 2) >> 8;
        const int world_x = (int)(((int64_t)view_x * cosine + (int64_t)z * sine) >> 16) +
                            (eye_x >> 8);
        const int world_z = (int)(((int64_t)z * cosine - (int64_t)view_x * sine) >> 16) +
                            (eye_z >> 8);
        int32_t u = (int32_t)(((int64_t)((world_x - panel->lo[0] * 256) * 256) * u_scale) >> 16);
        int32_t v = (int32_t)(((int64_t)((world_z - panel->lo[2] * 256) * 256) * v_scale) >> 16);
        const int32_t du = (int32_t)(((int64_t)(((int64_t)step * cosine) >> 16) * u_scale) >> 16);
        const int32_t dv = (int32_t)(((int64_t)(-((int64_t)step * sine) >> 16) * v_scale) >> 16);
        uint8_t* out = &canvas[y][left];
        const int32_t last_u = u + du * (right - left - 1);
        const int32_t last_v = v + dv * (right - left - 1);
        if (u >= 0 && last_u >= 0 && u < width << 16 && last_u < width << 16 &&
            v >= 0 && last_v >= 0 && v < height << 16 && last_v < height << 16) {
            for (int x = left; x < right; ++x, ++out, u += du, v += dv) {
                const uint8_t texel = texels[(u >> 16) * height + (v >> 16)];
                if (texel) *out = texel;
            }
            continue;
        }
        for (int x = left; x < right; ++x, ++out, u += du, v += dv) {
            int tu = u >> 16;
            int tv = v >> 16;
            if (tu < 0) tu = 0;
            if (tu >= width) tu = width - 1;
            if (tv < 0) tv = 0;
            if (tv >= height) tv = height - 1;
            const uint8_t texel = texels[tu * height + tv];
            if (texel) *out = texel;
        }
    }
}

static int facing(const stage_panel_t* panel) {
    const int eye[3] = {eye_x >> 16, EYE_HEIGHT, eye_z >> 16};
    return (eye[panel->axis] - panel->lo[panel->axis]) * panel->sign > 0;
}

static int under_deck(const stage_panel_t* panel) {
    return panel->hi[1] <= STAGE_DECK_HEIGHT + 2 * 8;
}

static void draw_panel(const strip_t* strip, const stage_panel_t* panel) {
    if (panel->axis == 1) slab(strip, panel);
    else wall(strip, panel);
}

/* Farthest corner from the eye, squared. A panel's centre depth along the
 * view axis ignores lateral offset and height, so parallel walls and stacked
 * slabs tie or invert; the farthest corner separates those layers and keeps
 * long panels behind what stands in front of them. */
static int panel_key(const stage_panel_t* panel) {
    const int eye[3] = {eye_x >> 16, EYE_HEIGHT, eye_z >> 16};
    int far_squared = 0;
    for (int axis = 0; axis < 3; ++axis) {
        const int a = panel->lo[axis] - eye[axis];
        const int b = panel->hi[axis] - eye[axis];
        const int aa = a < 0 ? -a : a;
        const int bb = b < 0 ? -b : b;
        const int d = (aa > bb ? aa : bb) >> (axis == 1 ? 3 : 0);
        far_squared += d * d;
    }
    return far_squared;
}

/* Painter's order, farthest first. The camera moves little between views,
 * so sorting the previous order again is nearly free. */
static void sort_panels(void) {
    const uint32_t* const now = stage_visible[view_angle * STAGE_SECTORS >> 16];
    if (now != visible) {
        visible = now;
        ordered = 0;
        for (unsigned i = STAGE_STEPS; i < STAGE_PANELS; ++i) {
            if (now[i / 32] >> (i % 32) & 1) order[ordered++] = (uint16_t)i;
        }
    }
    for (unsigned i = 0; i < ordered; ++i) depth[order[i]] = panel_key(&stage_panels[order[i]]);
    for (unsigned i = 1; i < ordered; ++i) {
        const uint16_t panel = order[i];
        const int z = depth[panel];
        unsigned at = i;
        for (; at > 0 && depth[order[at - 1]] < z; --at) order[at] = order[at - 1];
        order[at] = panel;
    }
}

/* Draws canvas columns [begin, end). Runs on both CPUs at once, so it touches
 * only its own columns and its own strip. */
static void draw_columns(void* context, uint32_t begin, uint32_t end) {
    (void)context;
    strip_t* strip = &strips[begin != 0];
    strip->left = (int)begin;
    strip->right = (int)end;
    for (int y = view_top; y < HEIGHT - BAND; ++y) {
        const uint32_t fill = 0x01010101u * (y > HORIZON ? CLEAR :
                                             y > HORIZON - 22 ? SKY_LOW : SKY_HIGH);
        uint32_t* row = (uint32_t*)(void*)canvas[y];
        for (uint32_t word = begin / 4; word < end / 4; ++word) row[word] = fill;
    }
    *(volatile uint8_t*)((uintptr_t)&cache_mode[begin != 0] | 0x20000000u) = *(volatile uint8_t*)0xFFFFFE92u;
    /* The hall goes on past the end of the floor picture, in the dark. */
    for (int side = -1; side <= 1; side += 2) {
        const point_t dark[4] = {{-STAGE_EXTENT, 0, side * STAGE_EXTENT}, {STAGE_EXTENT, 0, side * STAGE_EXTENT},
                                 {STAGE_EXTENT, 0, side * 3 * STAGE_EXTENT}, {-STAGE_EXTENT, 0, side * 3 * STAGE_EXTENT}};
        flat_quad(strip, dark, SKY_LOW);
    }
    /* What is below the decks goes first, then the levels from the lowest up:
     * from above, higher hides lower. The carpets on top are RBG0's. */
    for (unsigned i = 0; i < ordered; ++i) {
        const stage_panel_t* panel = &stage_panels[order[i]];
        if (under_deck(panel) && facing(panel)) draw_panel(strip, panel);
    }
    for (unsigned i = 0; i < STAGE_STEPS; ++i) {
        if ((visible[i / 32] >> (i % 32) & 1) && facing(&stage_panels[i])) draw_panel(strip, &stage_panels[i]);
    }
    for (int side = -1; side <= 1; side += 2) {
        const int inner = side * STAGE_CARPET_X;
        const int outer = side * STAGE_PLATFORM;
        const point_t carpet[4] = {{inner, STAGE_TOP_HEIGHT, -STAGE_PLATFORM},
                                   {outer, STAGE_TOP_HEIGHT, -STAGE_PLATFORM},
                                   {outer, STAGE_TOP_HEIGHT, STAGE_PLATFORM},
                                   {inner, STAGE_TOP_HEIGHT, STAGE_PLATFORM}};
        flat_quad(strip, carpet, CLEAR);
    }
    for (unsigned i = 0; i < ordered; ++i) {
        const stage_panel_t* panel = &stage_panels[order[i]];
        if (!under_deck(panel) && facing(panel)) draw_panel(strip, panel);
    }
}

static void band(int top) {
    for (int y = top; y < top + BAND; ++y) {
        for (int x = 0; x < COLUMNS; ++x) canvas[y][x] = hud_paper;
    }
}

/* Text on a band; x counts screen dots. */
static void text(const char* string, int x, int y) {
    for (; *string; ++string, x += 8) {
        const uint8_t* glyph = sat_font_ascii_8x8_rows(*string);
        for (int row = 0; row < 8; ++row) {
            for (int dot = 0; dot < 8; ++dot) {
                if (glyph[row] & (0x80 >> dot)) canvas[y + row][(x + dot) >> SHRINK] = hud_ink;
            }
        }
    }
}

static void labelled(const char* label, uint32_t value, int x) {
    char line[SAT_FMT_U32_MAX + 8];
    sat_example_must(sat_fmt_label_u32(label, value, line, sizeof(line), 0));
    text(line, x, BAND_TEXT);
}

static uint32_t field_percent(uint32_t ticks) {
    return ticks * 100u / (sat_time_frequency_hz() / sat_video_refresh_hz());
}

static void draw_bands(void) {
    static const char credit[] = "made using celsowm/libsaturn";
    band(HEIGHT - BAND);
    text(credit, (WIDTH - 8 * (int)(sizeof(credit) - 1)) / 2, HEIGHT - BAND + BAND_TEXT);
    if (!meter) return;
    const char caches[4] = {(char)('0' + (cache_mode[0] & 1)), (char)('0' + (cache_mode[1] & 1)), 0, 0};
    text(caches, 4, HEIGHT - BAND + BAND_TEXT);
    ++g_lion.hud_views;
    band(0);
    labelled("CPU ", dual && g_lion.slave_tasks ? 2 : 1, 4);
    labelled("FPS ", rate / 10, 52);
    char tenth[3] = {'.', (char)('0' + rate % 10), 0};
    text(tenth, rate >= 100 ? 100 : 92, BAND_TEXT);
    labelled("GAP ", g_lion.longest_gap, 124);
    labelled("DRAW ", field_percent(g_lion.draw_ticks), 180);
    labelled(copy_by_cpu ? "CCPY " : "COPY ", field_percent(g_lion.copy_ticks), 256);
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
        if (!copy_by_cpu && sat_dma_start_list(0, rows, SAT_DMA_MAX_LIST) == SAT_OK && sat_dma_wait(0) == SAT_OK) continue;
        ++g_lion.cpu_uploads;
        for (uint32_t i = 0; i < SAT_DMA_MAX_LIST; ++i) {
            sat_example_must(sat_vdp2_vram_write_words(picture / 2 + (y + i) * 256,
                             (const uint16_t*)(const void*)canvas[y + i], COLUMNS / 2));
        }
    }
}

static void make_picture(uint32_t picture, uint32_t window_table) {
    const uint64_t start = sat_time_ticks();
    sort_panels();
    if (dual) {
        sat_example_must(sat_parallel_for(0, COLUMNS, 16, draw_columns, 0, canvas, sizeof(canvas)));
    } else {
        draw_columns(0, 0, COLUMNS);
        ++g_lion.single_views;
    }
    g_lion.draw_ticks = (uint32_t)(sat_time_ticks() - start);
    draw_bands();
    const uint64_t copy = sat_time_ticks();
    upload(picture);
    g_lion.copy_ticks = (uint32_t)(sat_time_ticks() - copy);

    screen_point_t screen[5];
    const point_t top[4] = {{-STAGE_PLATFORM, STAGE_TOP_HEIGHT, -STAGE_PLATFORM},
                            {STAGE_PLATFORM, STAGE_TOP_HEIGHT, -STAGE_PLATFORM},
                            {STAGE_PLATFORM, STAGE_TOP_HEIGHT, STAGE_PLATFORM},
                            {-STAGE_PLATFORM, STAGE_TOP_HEIGHT, STAGE_PLATFORM}};
    int first = 0, end = 0;
    strip_t* strip = &strips[0];
    strip->left = 0;
    strip->right = COLUMNS;
    const unsigned count = project(strip, top, screen);
    if (count) trace(strip, screen, count, &first, &end);
    for (int y = 0; y < HEIGHT; ++y) {
        int left = 0, right = 0;
        const int inside = y > HORIZON && y >= first && y < end && line_run(strip, y, &left, &right);
        /* A start beyond the end leaves the whole line outside the window. */
        /* Table words count half dots in 320-wide modes. */
        spans[y][0] = (uint16_t)(inside ? left << (1 + SHRINK) : 2);
        spans[y][1] = (uint16_t)(inside ? (right << (1 + SHRINK)) - 2 : 0);
    }
    /* Written straight to the hidden table: the registers keep pointing at
     * the one on screen. */
    sat_example_must(sat_vdp2_vram_write_words(window_table / 2, spans[0], HEIGHT * 2));
}

/* `value` scaled by 64ths. */
static int32_t part(int32_t value, int scale) { return (int32_t)(((int64_t)value * scale) >> 6); }

/* A horizontal plane `drop` eighths of a unit below the eye. Both planes use one
 * coefficient table; the per-dot step, the start row and the map differ. The
 * floor picture holds the lower floor in rows 0-239, x across and z down, and
 * the platform top in rows 240-511, z across and x down (convert.py). */
static sat_vdp2_rotation_params_t plane(int drop, int platform, uint32_t table) {
    enum { LOWER_Z = 30, TOP_Z = 192, TOP_X = 102, LOWER_ROW = 120, TOP_ROW = 376 };
    const int32_t at_x = (int32_t)(((int64_t)eye_x * FLOOR_SCALE) >> 16);
    const int32_t at_z = (int32_t)(((int64_t)eye_z * FLOOR_SCALE) >> 16);
    sat_vdp2_rotation_params_t params = {0};
    params.yst = HORIZON * ONE + drop * (ONE / 8);
    params.dx = (((drop * (ONE / 8) + focal / 2) / focal) + 32) & ~63;
    params.xst = WIDTH / 2 * (ONE - params.dx);
    params.matrix[0] = platform ? part(-sine, TOP_Z) : cosine;
    params.matrix[1] = platform ? part(cosine, TOP_Z) : sine;
    params.matrix[3] = platform ? part(cosine, TOP_X) : part(-sine, LOWER_Z);
    params.matrix[4] = platform ? part(sine, TOP_X) : part(cosine, LOWER_Z);
    params.px = params.cx = WIDTH / 2;
    params.py = params.cy = HORIZON;
    params.mx = (FLOOR_SIZE / 2 - WIDTH / 2) * ONE + (platform ? part(at_z, TOP_Z) : at_x);
    params.my = ((platform ? TOP_ROW : LOWER_ROW) - HORIZON) * ONE +
                (platform ? part(at_x, TOP_X) : part(at_z, LOWER_Z));
    params.kx = params.ky = ONE;
    params.coefficient_address = table;
    params.coefficient_step = ONE;
    return params;
}

static void set_view(uint16_t angle) {
    view_angle = angle;
    sine = sat_sin16((sat_angle16_t)angle);
    cosine = sat_cos16((sat_angle16_t)angle);
    eye_x = -sine * RADIUS;
    eye_z = -cosine * RADIUS;
}

/* The floor scale of each line for the current zoom. Each picture has its own
 * table, so the one on screen never changes under it. */
static void write_coefficients(unsigned picture) {
    static int written[2];
    if (written[picture] == focal) return;
    written[picture] = focal;
    for (int y = 0; y < HEIGHT; ++y) {
        /* Next to the horizon the scale does not fit an entry. */
        const int32_t scale = y > HORIZON ? focal * FLOOR_SCALE / (y - HORIZON) : INT32_MAX;
        coefficients[y] = scale < 0x7F0000 ? sat_vdp2_rotation_coefficient(scale, 0)
                                           : sat_vdp2_rotation_coefficient(0, 1);
    }
    sat_example_must(sat_vdp2_rotation_write_coefficients(
        picture ? COEFFICIENTS1 : COEFFICIENTS0, coefficients, HEIGHT));
}

static void publish_floors(unsigned picture) {
    const uint32_t table = picture ? COEFFICIENTS1 : COEFFICIENTS0;
    const sat_vdp2_rotation_params_t deck = plane(EYE_HEIGHT - STAGE_TOP_HEIGHT, 1, table);
    const sat_vdp2_rotation_params_t lower = plane(EYE_HEIGHT, 0, table);
    sat_example_must(sat_vdp2_rotation_write_params(picture ? PARAMS1 : PARAMS0, &deck, &lower));
}

static void init_scene(void) {
    sat_vdp2_rotation_bitmap_config_t floor;
    sat_vdp2_layer_config_t walls;

    sat_example_must(sat_vdp2_vram_write_words(FLOOR_BITMAP / 2, stage_floor,
                                              FLOOR_SIZE * FLOOR_SIZE / 4));
    sat_example_must(sat_vdp2_palette_upload(stage_floor_palette, 16, 0));
    sat_example_must(sat_vdp2_palette_upload(stage_wall_palette, 256, 256));
    /* Brightest and darkest wall colours for the text bands. */
    int best = 3, best_score = -1, worst_score = 94;
    for (int i = 3; i < 256; ++i) {
        const uint16_t colour = stage_wall_palette[i] & 0x7FFFu;
        const int score = (colour & 31) + (colour >> 5 & 31) + (colour >> 10 & 31);
        if (score > best_score) {
            best_score = score;
            best = i;
        }
        if (score < worst_score) {
            worst_score = score;
            hud_paper = (uint8_t)i;
        }
    }
    hud_ink = (uint8_t)best;
    for (int y = 0; y < HEIGHT; ++y) {
        const int d = 2 * y + 1 - 2 * HORIZON;
        row_inverse[y] = d != 0 ? (int32_t)(((int64_t)1 << 30) / d) : 0;
    }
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
    write_coefficients(0);
    publish_floors(0);
    make_picture(PICTURE0, WINDOW0);
    sat_example_must(sat_vdp2_window_set_line_table(0, WINDOW0, 0, HEIGHT - 1));
    /* Lower floor (set B) everywhere outside the deck outline. */
    sat_example_must(sat_vdp2_rotation_window_set(SAT_VDP2_WINDOW_AREA_OUTSIDE,
                                                  SAT_VDP2_WINDOW_AREA_OFF, 0));

    sat_vdp2_layer_config_default(SAT_VDP2_NBG0, &walls);
    walls.bitmap = 1;
    walls.palette = 1;
    walls.priority = 5;
    walls.color_mode = SAT_VDP2_COLOR_MODE_256;
    walls.plane_address[0] = PICTURE0;
    sat_example_must(sat_vdp2_layer_configure(&walls));
    sat_example_must(sat_vdp2_layer_set_zoom(SAT_VDP2_NBG0, ONE << SHRINK, ONE));
}

int main(void) {
    const sat_video_config_t video = {WIDTH, HEIGHT, SAT_VIDEO_AUTO, 0};
    uint16_t angle = 0, next_angle, shown_angle = 0;
    unsigned active = 0;
    int automatic = 1, pending = 0;
    int wrapped = 0;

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
            publish_floors(active);
        }
        sat_example_must(sat_vdp2_layers_commit());
        const uint32_t field = sat_field_count();
        const uint32_t elapsed = field - previous_field;
        previous_field = field;
        if (pending) {
            const uint32_t gap = field - g_lion.field;
            if (g_lion.views && gap > g_lion.longest_gap) g_lion.longest_gap = gap;
            g_lion.field = field;
            g_lion.angle = shown_angle;
            g_lion.quadrants |= 1u << (shown_angle >> 14);
            if (wrapped) ++g_lion.laps;
            ++g_lion.views;
            sat_parallel_stats_t stats;
            if (sat_parallel_stats(&stats) == SAT_OK) g_lion.slave_tasks = stats.slave_tasks;
            if (field - rate_field >= RATE_FIELDS) {
                rate = ((g_lion.views - rate_views) * sat_video_refresh_hz() * 10u +
                        (field - rate_field) / 2) / (field - rate_field);
                rate_field = field;
                rate_views = g_lion.views;
            }
            pending = 0;
        }
        sat_example_must(sat_pad_poll(&pad));

        next_angle = angle;
        const int was_dual = dual;
        const int toggle_meter = (pad.pressed & SAT_PAD_C) != 0;
        int manual = 0;
        wrapped = 0;
        if (pad.pressed & SAT_PAD_A) {
            automatic = !automatic;
            ++g_lion.pauses;
        }
        if (pad.pressed & SAT_PAD_B) dual = !dual;
        if (pad.pressed & SAT_PAD_Y) copy_by_cpu = !copy_by_cpu;
        if (toggle_meter) {
            meter = !meter;
            view_top = meter ? BAND : 0;
            ++g_lion.hud_toggles;
        }
        int next_focal = focal;
        if (pad.held & SAT_PAD_L) next_focal += ZOOM_STEP * (int)elapsed;
        if (pad.held & SAT_PAD_R) next_focal -= ZOOM_STEP * (int)elapsed;
        if (next_focal > FOCAL_MAX) next_focal = FOCAL_MAX;
        if (next_focal < FOCAL_MIN) next_focal = FOCAL_MIN;
        if (pad.pressed & SAT_PAD_START) {
            next_angle = 0;
            next_focal = FOCAL;
            automatic = 1;
            remainder = 0;
            ++g_lion.resets;
        } else if (pad.held & (SAT_PAD_LEFT | SAT_PAD_RIGHT)) {
            automatic = 0;
            manual = 1;
            next_angle = (uint16_t)(angle + ((pad.held & SAT_PAD_LEFT) ? -MANUAL_STEP : MANUAL_STEP));
        } else if (automatic && elapsed <= revolution) {
            remainder += elapsed * ONE;
            next_angle = (uint16_t)(angle + remainder / revolution);
            remainder %= revolution;
            wrapped = next_angle < angle;
        }
        if (next_angle == angle && next_focal == focal && dual == was_dual && !toggle_meter) continue;
        focal = next_focal;

        angle = next_angle;
        shown_angle = angle;
        active ^= 1u;
        set_view(angle);
        write_coefficients(active);
        const uint64_t start = sat_time_ticks();
        if (manual) ++g_lion.manual_views;
        make_picture(active ? PICTURE1 : PICTURE0, active ? WINDOW1 : WINDOW0);
        g_lion.load = (uint32_t)(sat_time_ticks() - start) * 100u /
                      (sat_time_frequency_hz() / sat_video_refresh_hz());
        pending = 1;
    }
}
