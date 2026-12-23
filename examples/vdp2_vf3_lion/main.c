/* vdp2_vf3_lion: stage 08 of Virtua Fighter 3tb with no VDP1, after XL2's
 * technique. convert.py builds generated/stage_data.h from your own dump;
 * that file is Sega's data and is git-ignored.
 *
 * RBG0 draws both floors from one top-down picture: rotation parameter set A
 * is the deck (carpets and aisle), set B the lower floor, and the rotation
 * parameter window (RPMD 3) follows the deck's outline. NBG0 holds everything
 * else: textured panels drawn by the CPU into a 160-wide 256-colour picture
 * that the VDP2 stretches to 320.
 *
 * Pad: LEFT/RIGHT turn, A pauses the orbit, START resets. */
#include <stdint.h>

#include "saturn/saturn.h"
#include "saturn/vdp2_compose.h"
#include "saturn/vdp2_layers.h"
#include "saturn/vdp2_rotation_coefficients.h"
#include "example_util.h"

typedef struct {
    int16_t lo[3], hi[3];
    uint8_t axis;
    int8_t sign;
    uint8_t width, height;    /* texels, at most 128 */
    uint32_t texels;          /* offset in stage_texels, column by column */
} stage_panel_t;

#include "generated/stage_data.h"

enum {
    WIDTH = 320, HEIGHT = 224, COLUMNS = WIDTH / 2, HORIZON = 72, FOCAL = 150, NEAR = 12,
    EYE_HEIGHT = STAGE_DECK_HEIGHT + 32, RADIUS = 180, ONE = 65536, FLOOR_SIZE = 512,
    FLOOR_SCALE = ONE * (FLOOR_SIZE / 2) / STAGE_EXTENT,
    FIRST_FLOOR_LINE = HORIZON + 2, MANUAL_STEP = 448, ORBIT_SECONDS = 20,
    FLOOR_BITMAP = 0, PICTURE0 = 0x20000, PICTURE1 = 0x40000,
    PARAMS0 = 0x60000, PARAMS1 = 0x60100, COEFFICIENTS = 0x61000,
    WINDOW0 = 0x62000, WINDOW1 = 0x62400
};

enum { CLEAR, SKY_HIGH, SKY_LOW };

typedef struct { int x, y, z; } point_t;
typedef struct { int x, y; } screen_point_t;

static _Alignas(4) uint8_t canvas[HEIGHT][COLUMNS];
static uint16_t spans[HEIGHT][2];
static uint32_t coefficients[HEIGHT];
static int eye_x, eye_z, cosine, sine;
static int run_left[HEIGHT], run_right[HEIGHT];
static uint16_t order[STAGE_PANELS];
static int depth[STAGE_PANELS];

volatile struct { uint32_t angle, views, field, longest_gap; } g_lion;

static point_t camera_point(int x, int height, int z) {
    const int rx = x * 256 - (eye_x >> 8);
    const int rz = z * 256 - (eye_z >> 8);
    return (point_t){(int)(((int64_t)rx * cosine - (int64_t)rz * sine) >> 16),
                     (EYE_HEIGHT - height) * 256,
                     (int)(((int64_t)rx * sine + (int64_t)rz * cosine) >> 16)};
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

/* Canvas points (one column per two screen dots) in 24.8. Returns 0 when the quad is behind the near plane. */
static unsigned project(const point_t world[4], screen_point_t screen[5]) {
    point_t view[4];
    point_t clipped[5];
    for (unsigned i = 0; i < 4; ++i) view[i] = camera_point(world[i].x, world[i].y, world[i].z);
    const unsigned count = clip_near(view, clipped);
    if (count < 3) return 0;
    for (unsigned i = 0; i < count; ++i) {
        const int scale = sat_fx16_div(FOCAL, clipped[i].z);
        screen[i].x = COLUMNS / 2 * 256 + (clipped[i].x * scale >> 9);
        screen[i].y = HORIZON * 256 + (clipped[i].y * scale >> 8);
    }
    return count;
}

/* Traces a convex polygon into run_left/run_right for rows [*top, *bottom).
 * One division per edge; the rest is additions. */
static void trace(const screen_point_t* p, unsigned count, int* top, int* bottom) {
    int low = p[0].y;
    int high = p[0].y;
    for (unsigned i = 1; i < count; ++i) {
        if (p[i].y < low) low = p[i].y;
        if (p[i].y > high) high = p[i].y;
    }
    *top = low < 0 ? 0 : (low + 255) >> 8;
    *bottom = high >= HEIGHT * 256 ? HEIGHT : (high + 255) >> 8;
    for (int y = *top; y < *bottom; ++y) {
        run_left[y] = INT32_MAX;
        run_right[y] = INT32_MIN;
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
        const int64_t slope = ((int64_t)(b.x - a.x) << 16) / (b.y - a.y);
        int64_t x = ((int64_t)a.x << 16) + slope * (y * 256 - a.y);
        for (; y < end; ++y, x += slope << 8) {
            const int at = (int)(x >> 16);
            if (at < run_left[y]) run_left[y] = at;
            if (at > run_right[y]) run_right[y] = at;
        }
    }
}

/* The traced pixel run of line y, clipped to the screen. */
static int line_run(int y, int* left, int* right) {
    if (run_left[y] > run_right[y]) return 0;
    *left = (run_left[y] + 255) >> 8;
    *right = (run_right[y] + 255) >> 8;
    if (*left < 0) *left = 0;
    if (*right > COLUMNS) *right = COLUMNS;
    return *left < *right;
}

/* Fills a polygon given in canvas points with one colour. */
static void flat_quad(const point_t world[4], uint8_t color) {
    screen_point_t screen[5];
    const unsigned count = project(world, screen);
    if (count == 0) return;
    int top, bottom;
    trace(screen, count, &top, &bottom);
    for (int y = top; y < bottom; ++y) {
        int left, right;
        if (!line_run(y, &left, &right)) continue;
        for (int x = left; x < right; ++x) canvas[y][x] = color;
    }
}

/* A wall: every column has one depth, so v is linear down it and only u needs
 * the perspective division, once per column. */
static void wall(const stage_panel_t* panel) {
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
    for (unsigned i = 0; i < 2; ++i) {
        if (end[i].z >= NEAR * 256) continue;
        const point_t* other = &end[i ^ 1u];
        const int32_t t = sat_fx16_div(NEAR * 256 - end[i].z, other->z - end[i].z);
        end[i].x += (int)(((int64_t)(other->x - end[i].x) * t) >> 16);
        u[i] += (int32_t)(((int64_t)(u[i ^ 1u] - u[i]) * t) >> 16);
        end[i].z = NEAR * 256;
    }
    int x[2];
    int32_t w[2], q[2];                      /* 1/z (2^36/z) and u/z, both linear in x */
    for (unsigned i = 0; i < 2; ++i) {
        const int32_t inverse = sat_fx16_div(16384, end[i].z);
        x[i] = COLUMNS / 2 * 256 + (int)(((int64_t)end[i].x * sat_fx16_div(FOCAL, end[i].z)) >> 9);
        w[i] = inverse << 6;
        q[i] = (int32_t)(((int64_t)inverse * u[i]) >> 12);
    }
    const unsigned a = x[0] <= x[1] ? 0u : 1u;
    const unsigned b = a ^ 1u;
    int column = (x[a] + 127) >> 8;
    int last = (x[b] + 127) >> 8;
    if (column < 0) column = 0;
    if (last > COLUMNS) last = COLUMNS;
    if (column >= last) return;
    const int32_t dw = (int32_t)(((int64_t)(w[b] - w[a]) << 8) / (x[b] - x[a]));
    const int32_t dq = (int32_t)(((int64_t)(q[b] - q[a]) << 8) / (x[b] - x[a]));
    const int skip = column * 256 + 128 - x[a];
    int32_t at_w = w[a] + (int32_t)(((int64_t)dw * skip) >> 8);
    int32_t at_q = q[a] + (int32_t)(((int64_t)dq * skip) >> 8);
    const int above = (EYE_HEIGHT - panel->hi[1]) * FOCAL;
    const int below = (EYE_HEIGHT - panel->lo[1]) * FOCAL;
    const uint32_t texel_scale = ((uint32_t)height << 24) /
                                 (uint32_t)(FOCAL * (panel->hi[1] - panel->lo[1]));

    for (; column < last; ++column, at_w += dw, at_q += dq) {
        if (at_w < 64) continue;
        const int32_t depth_fx = sat_fx16_div(16384, at_w >> 6);
        int tu = (sat_fx16_div(at_q, at_w) << 2) >> 16;
        if (tu < 0) tu = 0;
        if (tu >= width) tu = width - 1;
        const int top = HORIZON * ONE + (int)(((int64_t)above * at_w) >> 12);
        const int bottom = HORIZON * ONE + (int)(((int64_t)below * at_w) >> 12);
        int first = (top + 0x7FFF) >> 16;
        int end_row = (bottom + 0x7FFF) >> 16;
        if (first < 0) first = 0;
        if (end_row > HEIGHT) end_row = HEIGHT;
        int count = end_row - first;
        if (count <= 0) continue;
        const int32_t dv = (int32_t)(((int64_t)depth_fx * texel_scale) >> 16);
        int32_t v = (int32_t)(((int64_t)(first * ONE + 0x8000 - top) * dv) >> 16);
        if (v < 0) v = 0;
        while (count > 0 && ((v + (int64_t)dv * (count - 1)) >> 16) >= height) --count;
        const uint8_t* source = texels + tu * height;
        uint8_t* out = &canvas[first][column];
        for (; count > 0; --count, v += dv, out += COLUMNS) {
            const uint8_t texel = source[v >> 16];
            if (texel) *out = texel;
        }
    }
}

/* A balcony, step or ceiling: every row has one depth, so u and v are linear
 * along it. */
static void slab(const stage_panel_t* panel) {
    const int level = panel->lo[1];
    const point_t corners[4] = {{panel->lo[0], level, panel->lo[2]},
                                {panel->hi[0], level, panel->lo[2]},
                                {panel->hi[0], level, panel->hi[2]},
                                {panel->lo[0], level, panel->hi[2]}};
    screen_point_t screen[5];
    const unsigned count = project(corners, screen);
    if (count == 0 || level == EYE_HEIGHT) return;
    int top, bottom;
    trace(screen, count, &top, &bottom);
    const int width = panel->width;
    const int height = panel->height;
    const uint8_t* texels = &stage_texels[panel->texels];
    const int32_t u_scale = (width << 16) / (panel->hi[0] - panel->lo[0]);
    const int32_t v_scale = (height << 16) / (panel->hi[2] - panel->lo[2]);
    for (int y = top; y < bottom; ++y) {
        int left, right;
        if (!line_run(y, &left, &right)) continue;
        const int z = sat_fx16_div((EYE_HEIGHT - level) * FOCAL, (2 * y + 1 - 2 * HORIZON) * 128);
        if (z <= 0) continue;
        const int step = sat_fx16_div(2 * z, FOCAL * ONE);       /* view x per column */
        const int view_x = step * (left - COLUMNS / 2) + step / 2;
        const int world_x = (int)(((int64_t)view_x * cosine + (int64_t)z * sine) >> 16) +
                            (eye_x >> 8);
        const int world_z = (int)(((int64_t)z * cosine - (int64_t)view_x * sine) >> 16) +
                            (eye_z >> 8);
        int32_t u = (int32_t)(((int64_t)(world_x - panel->lo[0] * 256) * u_scale) >> 8);
        int32_t v = (int32_t)(((int64_t)(world_z - panel->lo[2] * 256) * v_scale) >> 8);
        const int32_t du = (int32_t)(((int64_t)(((int64_t)step * cosine) >> 16) * u_scale) >> 8);
        const int32_t dv = (int32_t)(((int64_t)(-((int64_t)step * sine) >> 16) * v_scale) >> 8);
        uint8_t* out = &canvas[y][left];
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
    return panel->hi[1] <= STAGE_DECK_HEIGHT + 2;
}

static void draw_panel(const stage_panel_t* panel) {
    if (panel->axis == 1) slab(panel);
    else wall(panel);
}

/* Painter's order on the centre depth, farthest first. The camera moves
 * little between views, so sorting the previous order again is nearly free. */
static void sort_panels(void) {
    for (unsigned i = 0; i < STAGE_PANELS; ++i) {
        const stage_panel_t* panel = &stage_panels[i];
        depth[i] = camera_point((panel->lo[0] + panel->hi[0]) / 2, 0,
                                (panel->lo[2] + panel->hi[2]) / 2).z;
    }
    for (unsigned i = 1; i < STAGE_PANELS; ++i) {
        const uint16_t panel = order[i];
        const int z = depth[panel];
        unsigned at = i;
        for (; at > 0 && depth[order[at - 1]] < z; --at) order[at] = order[at - 1];
        order[at] = panel;
    }
}

static void make_picture(uint32_t picture, uint32_t window_table) {
    for (int y = 0; y < HEIGHT; ++y) {
        const uint32_t fill = 0x01010101u * (y > HORIZON ? CLEAR :
                                             y > HORIZON - 22 ? SKY_LOW : SKY_HIGH);
        uint32_t* row = (uint32_t*)(void*)canvas[y];
        for (int word = 0; word < COLUMNS / 4; ++word) row[word] = fill;
    }
    const point_t top[4] = {{-STAGE_DECK_X, STAGE_DECK_HEIGHT, -STAGE_DECK_Z},
                            {STAGE_DECK_X, STAGE_DECK_HEIGHT, -STAGE_DECK_Z},
                            {STAGE_DECK_X, STAGE_DECK_HEIGHT, STAGE_DECK_Z},
                            {-STAGE_DECK_X, STAGE_DECK_HEIGHT, STAGE_DECK_Z}};
    sort_panels();
    /* What is below the deck goes first and is cut out again where the deck
     * covers it, so RBG0 shows through; the rest paints over both. */
    for (unsigned i = 0; i < STAGE_PANELS; ++i) {
        const stage_panel_t* panel = &stage_panels[order[i]];
        if (under_deck(panel) && facing(panel)) draw_panel(panel);
    }
    flat_quad(top, CLEAR);
    for (unsigned i = 0; i < STAGE_PANELS; ++i) {
        const stage_panel_t* panel = &stage_panels[order[i]];
        if (!under_deck(panel) && facing(panel)) draw_panel(panel);
    }
    for (int y = 0; y < HEIGHT; ++y) {
        /* The picture is 512 bytes wide; the canvas fills its first 160. */
        sat_example_must(sat_vdp2_vram_write_words(picture / 2 + (uint32_t)y * 256,
                         (const uint16_t*)(const void*)canvas[y], COLUMNS / 2));
    }

    screen_point_t screen[5];
    const unsigned count = project(top, screen);
    int first = 0, end = 0;
    if (count) trace(screen, count, &first, &end);
    for (int y = 0; y < HEIGHT; ++y) {
        int left = 0, right = 0;
        const int inside = y > HORIZON && y >= first && y < end && line_run(y, &left, &right);
        /* A start beyond the end leaves the whole line outside the window. */
        /* Table words count half dots in 320-wide modes. */
        spans[y][0] = (uint16_t)(inside ? left * 4 : 2);
        spans[y][1] = (uint16_t)(inside ? right * 4 - 2 : 0);
    }
    /* Written straight to the hidden table: the registers keep pointing at
     * the one on screen. */
    sat_example_must(sat_vdp2_vram_write_words(window_table / 2, spans[0], HEIGHT * 2));
}

/* A horizontal plane `drop` units below the eye. Both planes use one
 * coefficient table; only the per-dot step and the start row differ. */
static sat_vdp2_rotation_params_t plane(int drop) {
    sat_vdp2_rotation_params_t params = {0};
    params.yst = (HORIZON + drop) * ONE;
    params.dx = (((drop * ONE + FOCAL / 2) / FOCAL) + 32) & ~63;
    params.xst = WIDTH / 2 * (ONE - params.dx);
    params.matrix[0] = cosine;
    params.matrix[1] = sine;
    params.matrix[3] = -sine;
    params.matrix[4] = cosine;
    params.px = params.cx = WIDTH / 2;
    params.py = params.cy = HORIZON;
    params.mx = (FLOOR_SIZE / 2 - WIDTH / 2) * ONE +
                (int)(((int64_t)eye_x * FLOOR_SCALE) >> 16);
    params.my = (FLOOR_SIZE / 2 - HORIZON) * ONE +
                (int)(((int64_t)eye_z * FLOOR_SCALE) >> 16);
    params.kx = params.ky = ONE;
    params.coefficient_address = COEFFICIENTS;
    params.coefficient_step = ONE;
    return params;
}

static void set_view(uint16_t angle) {
    sine = sat_sin16((sat_angle16_t)angle);
    cosine = sat_cos16((sat_angle16_t)angle);
    eye_x = -sine * RADIUS;
    eye_z = -cosine * RADIUS;
}

static void publish_floors(uint32_t table) {
    const sat_vdp2_rotation_params_t deck = plane(EYE_HEIGHT - STAGE_DECK_HEIGHT);
    const sat_vdp2_rotation_params_t lower = plane(EYE_HEIGHT);
    sat_example_must(sat_vdp2_rotation_write_params(table, &deck, &lower));
}

static void init_scene(void) {
    sat_vdp2_rotation_bitmap_config_t floor;
    sat_vdp2_layer_config_t walls;

    sat_example_must(sat_vdp2_vram_write_words(FLOOR_BITMAP / 2, stage_floor,
                                              FLOOR_SIZE * FLOOR_SIZE / 4));
    sat_example_must(sat_vdp2_palette_upload(stage_floor_palette, 16, 0));
    sat_example_must(sat_vdp2_palette_upload(stage_wall_palette, 256, 256));
    for (int y = 0; y < HEIGHT; ++y) {
        /* Nearer the horizon than this the scale no longer fits an entry. */
        coefficients[y] = y < FIRST_FLOOR_LINE
            ? sat_vdp2_rotation_coefficient(0, 1)
            : sat_vdp2_rotation_coefficient((FOCAL * FLOOR_SCALE) / (y - HORIZON), 0);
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
    sat_example_must(sat_vdp2_rotation_write_coefficients(COEFFICIENTS, coefficients, HEIGHT));

    for (unsigned i = 0; i < STAGE_PANELS; ++i) order[i] = (uint16_t)i;
    set_view(0);
    publish_floors(PARAMS0);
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
    sat_example_must(sat_vdp2_layer_set_zoom(SAT_VDP2_NBG0, 2 * ONE, ONE));
}

int main(void) {
    const sat_video_config_t video = {WIDTH, HEIGHT, SAT_VIDEO_AUTO, 0};
    uint16_t angle = 0, next_angle;
    unsigned active = 0;
    int automatic = 1, pending = 0;

    sat_example_must(sat_init(&video));
    init_scene();
    uint32_t previous_field = sat_field_count();
    const uint32_t revolution = ORBIT_SECONDS * sat_video_refresh_hz();
    uint32_t remainder = 0;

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
            const uint32_t gap = field - g_lion.field;
            if (g_lion.views && gap > g_lion.longest_gap) g_lion.longest_gap = gap;
            g_lion.field = field;
            g_lion.angle = angle;
            ++g_lion.views;
            pending = 0;
        }
        sat_example_must(sat_pad_poll(&pad));

        next_angle = angle;
        if (pad.pressed & SAT_PAD_A) automatic = !automatic;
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
        make_picture(active ? PICTURE1 : PICTURE0, active ? WINDOW1 : WINDOW0);
        pending = 1;
    }
}
