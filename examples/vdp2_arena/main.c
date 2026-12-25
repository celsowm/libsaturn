#include <stdint.h>

#include "saturn/fmt.h"
#include "saturn/font.h"
#include "saturn/saturn.h"
#include "saturn/vdp2_layers.h"
#include "saturn/vdp2_floor.h"
#include "saturn/parallel.h"
#include "example_util.h"

enum {
    WIDTH = 320, HEIGHT = 224, STRIDE = 512 / 4, HUD_TOP = 14, HUD_BOTTOM = 200,
    CENTER_X = 256, CENTER_Z = 144, EYE_HEIGHT = 74, DEFAULT_RADIUS = 200,
    HORIZON = 53, FOCAL = 142, NEAR = 12, ONE = 65536,
    LEFT = 172, RIGHT = 340, NEAR_EDGE = 88, FAR_EDGE = 203, DECK = 26,
    STAIR_LEFT = 286, STAIR_RIGHT = 322, STEP_COUNT = 3, STEP_DEPTH = 8, STEP_RISE = 6,
    FLOOR_SIZE = 512, FLOOR_SCALE = ONE * 3 / 4, MARK_OFFSET = 17,
    MANUAL_STEP = 448, ORBIT_SECONDS = 9,
    FLOOR_BITMAP = 0, PICTURE0 = 0x20000, PICTURE1 = 0x40000,
    PARAMS0 = 0x60000, PARAMS1 = 0x60100, COEFFICIENTS = 0x61000
};

enum {
    CLEAR, DARK, STEEL, STEEL_LIGHT, RAIL, ALIGNMENT, GOLD, WALL, SHADOW,
    SEAT_BLUE, SEAT_RED, TEAL_DARK, TEAL, TEAL_LIGHT, HUD_BLACK, LAMP
};

typedef struct { int x, y, z; } point_t;
typedef struct { int x, y; } screen_point_t;
typedef struct { int vertex, last, x, step; } scan_edge_t;
/* One CPU's share of the picture: columns [left, right) and the side of the
 * room being drawn. */
typedef struct { int left, right; unsigned side; } lane_t;

static const uint16_t floor_palette[] = {
    0, SAT_RGB555(9, 11, 15), SAT_RGB555(10, 12, 16),
    SAT_RGB555(6, 9, 12), SAT_RGB555(4, 6, 9), SAT_RGB555(16, 18, 19)
};

static const uint16_t scene_palette[16] = {
    [DARK] = SAT_RGB555(5, 6, 10), [STEEL] = SAT_RGB555(11, 13, 17),
    [STEEL_LIGHT] = SAT_RGB555(16, 19, 22), [RAIL] = SAT_RGB555(23, 24, 23),
    [ALIGNMENT] = SAT_RGB555(31, 0, 22), [GOLD] = SAT_RGB555(28, 21, 11),
    [WALL] = SAT_RGB555(8, 10, 15), [SHADOW] = SAT_RGB555(3, 5, 8),
    [SEAT_BLUE] = SAT_RGB555(11, 17, 25), [SEAT_RED] = SAT_RGB555(17, 8, 9),
    [TEAL_DARK] = SAT_RGB555(4, 13, 14), [TEAL] = SAT_RGB555(8, 20, 19),
    [TEAL_LIGHT] = SAT_RGB555(10, 23, 22), [HUD_BLACK] = SAT_RGB555(0, 0, 0),
    [LAMP] = SAT_RGB555(30, 28, 20)
};

static _Alignas(16) uint16_t bitmap[HEIGHT][STRIDE];
static uint32_t coefficients[HEIGHT];
static int camera_x, camera_z, eye_x, eye_z, cosine, sine;
static uint16_t view_angle;
static const int mark_x[] = {LEFT - MARK_OFFSET, RIGHT + MARK_OFFSET};
static const int mark_z[] = {NEAR_EDGE - MARK_OFFSET, FAR_EDGE + MARK_OFFSET};

volatile struct {
    uint32_t angle, views, laps, quadrants, field, longest_gap;
} g_arena_orbit;

static int floor_texel(int world, int center) {
    return FLOOR_SIZE / 2 + ((world - center) * FLOOR_SCALE >> 16);
}

static uint8_t floor_pixel(int u, int v) {
    const int left = floor_texel(LEFT - 24, CENTER_X);
    const int right = floor_texel(RIGHT + 24, CENTER_X);
    const int near = floor_texel(NEAR_EDGE - 24, CENTER_Z);
    const int far = floor_texel(FAR_EDGE + 24, CENTER_Z);
    if (u >= left && u < right && v >= near && v < far) {
        for (unsigned i = 0; i < 2; ++i) {
            const int x = floor_texel(mark_x[i], CENTER_X);
            if (u < x - 3 || u > x + 3) continue;
            for (unsigned j = 0; j < 2; ++j) {
                const int z = floor_texel(mark_z[j], CENTER_Z);
                if (v >= z - 3 && v <= z + 3) return 5;
            }
        }
        if (u >= floor_texel(LEFT - 2, CENTER_X) && u < floor_texel(RIGHT + 5, CENTER_X) &&
            v >= floor_texel(NEAR_EDGE - 2, CENTER_Z) && v < floor_texel(FAR_EDGE + 7, CENTER_Z)) {
            return 4;
        }
        return 3;
    }
    const int panel_x = u + (v / 64 & 1) * 48;
    return (uint8_t)(1 + ((panel_x / 96 ^ v / 64) & 1));
}

static point_t camera_point(const lane_t* lane, point_t p) {
    const int side_x = p.x - CENTER_X;
    const int side_z = p.z - CENTER_Z;
    switch (lane->side) {
        case 1: p.x = CENTER_X + side_z; p.z = CENTER_Z - side_x; break;
        case 2: p.x = CENTER_X - side_x; p.z = CENTER_Z - side_z; break;
        case 3: p.x = CENTER_X - side_z; p.z = CENTER_Z + side_x; break;
    }
    const int x = p.x * 256 - (eye_x >> 8);
    const int z = p.z * 256 - (eye_z >> 8);
    return (point_t){(int)(((int64_t)x * cosine - (int64_t)z * sine) >> 16),
                     (EYE_HEIGHT - p.y) * 256,
                     (int)(((int64_t)x * sine + (int64_t)z * cosine) >> 16)};
}

static unsigned clip_near(const point_t input[4], point_t output[5]) {
    unsigned count = 0;
    point_t previous = input[3];
    for (unsigned i = 0; i < 4; ++i) {
        const point_t current = input[i];
        if ((previous.z >= NEAR * 256) != (current.z >= NEAR * 256)) {
            const int t = ((NEAR * 256 - previous.z) * 256) / (current.z - previous.z);
            output[count++] = (point_t){previous.x + (current.x - previous.x) * t / 256,
                                        previous.y + (current.y - previous.y) * t / 256,
                                        NEAR * 256};
        }
        if (current.z >= NEAR * 256) output[count++] = current;
        previous = current;
    }
    return count;
}

static void fill_span(const lane_t* lane, int y, int left, int right, uint8_t color) {
    if (left < lane->left) left = lane->left;
    if (right > lane->right) right = lane->right;
    if (right <= left) return;

    uint16_t* row = bitmap[y];
    const uint16_t packed = (uint16_t)(color * 0x1111u);
    const int first_word = left / 4;
    const int last_word = (right - 1) / 4;
    const uint16_t left_mask = (uint16_t)(0xFFFFu >> ((left & 3) * 4));
    const uint16_t right_mask = (uint16_t)(0xFFFFu << ((3 - ((right - 1) & 3)) * 4));
    if (first_word == last_word) {
        const uint16_t mask = left_mask & right_mask;
        row[first_word] = (uint16_t)((row[first_word] & ~mask) | (packed & mask));
        return;
    }
    row[first_word] = (uint16_t)((row[first_word] & ~left_mask) | (packed & left_mask));
    for (int word = first_word + 1; word < last_word; ++word) row[word] = packed;
    row[last_word] = (uint16_t)((row[last_word] & ~right_mask) | (packed & right_mask));
}

/* Each side of a convex polygon is a monotonic chain from its top vertex. */
static void advance_edge(scan_edge_t* edge, int y, int direction,
                         const screen_point_t* screen, int count) {
    while (y >= edge->last) {
        const screen_point_t from = screen[edge->vertex];
        edge->vertex += direction;
        if (edge->vertex < 0) edge->vertex = count - 1;
        if (edge->vertex == count) edge->vertex = 0;
        const screen_point_t to = screen[edge->vertex];
        edge->last = (to.y + 255) >> 8;
        if (edge->last <= y) continue;
        edge->step = sat_fx16_div(to.x - from.x, to.y - from.y);
        edge->x = from.x * 256 + (int)(((int64_t)(y * 256 - from.y) * edge->step) >> 8);
    }
}

/* True when the view-space points all lie behind the camera or all to one side
 * of the lane (with a column of margin). The tests are linear, so they also
 * hold for everything between the points. */
static int out_of_lane(const lane_t* lane, const point_t* p, unsigned count) {
    unsigned behind = 0, left = 0, right = 0;
    for (unsigned i = 0; i < count; ++i) {
        const int x = p[i].x * FOCAL;
        if (p[i].z < NEAR * 256) ++behind;
        if (x < (lane->left - WIDTH / 2 - 1) * p[i].z) ++left;
        if (x > (lane->right - WIDTH / 2 + 1) * p[i].z) ++right;
    }
    return behind == count || left == count || right == count;
}

/* The same for a whole group of polygons, from its corners on the ground:
 * screen columns do not depend on height. */
static int block_hidden(const lane_t* lane, int left, int right, int near, int far) {
    const point_t view[4] = {
        camera_point(lane, (point_t){left, 0, near}), camera_point(lane, (point_t){right, 0, near}),
        camera_point(lane, (point_t){right, 0, far}), camera_point(lane, (point_t){left, 0, far}),
    };
    return out_of_lane(lane, view, 4);
}

static void quad(const lane_t* lane, point_t a, point_t b, point_t c, point_t d, uint8_t color) {
    const point_t view[4] = {camera_point(lane, a), camera_point(lane, b),
                             camera_point(lane, c), camera_point(lane, d)};
    point_t clipped[5];
    screen_point_t screen[5];
    const unsigned count = clip_near(view, clipped);
    if (count < 3 || out_of_lane(lane, clipped, count)) return;
    int top = 0;
    int bottom = 0;

    for (unsigned i = 0; i < count; ++i) {
        const int scale = sat_fx16_div(FOCAL, clipped[i].z);
        screen[i].x = WIDTH / 2 * 256 + (clipped[i].x * scale >> 8);
        screen[i].y = HORIZON * 256 + (clipped[i].y * scale >> 8);
        if (screen[i].y < screen[top].y) top = (int)i;
        if (screen[i].y > screen[bottom].y) bottom = (int)i;
    }

    int y = (screen[top].y + 255) >> 8;
    int end = (screen[bottom].y + 255) >> 8;
    if (y < HUD_TOP) y = HUD_TOP;
    if (end > HUD_BOTTOM) end = HUD_BOTTOM;
    scan_edge_t forward = {.vertex = top, .last = y};
    scan_edge_t backward = {.vertex = top, .last = y};
    while (y < end) {
        advance_edge(&forward, y, 1, screen, (int)count);
        advance_edge(&backward, y, -1, screen, (int)count);
        int limit = forward.last < backward.last ? forward.last : backward.last;
        if (limit > end) limit = end;
        for (; y < limit; ++y) {
            const int x1 = (forward.x + 32768) >> 16;
            const int x2 = (backward.x + 32768) >> 16;
            if (x1 < x2) fill_span(lane, y, x1, x2, color);
            else fill_span(lane, y, x2, x1, color);
            forward.x += forward.step;
            backward.x += backward.step;
        }
    }
}

static void horizontal(const lane_t* lane, int left, int right, int near, int far, int height, uint8_t color) {
    quad(lane, (point_t){left,height,near}, (point_t){right,height,near},
         (point_t){right,height,far}, (point_t){left,height,far}, color);
}

static void front(const lane_t* lane, int left, int right, int low, int high, int z, uint8_t color) {
    quad(lane, (point_t){left,low,z}, (point_t){right,low,z},
         (point_t){right,high,z}, (point_t){left,high,z}, color);
}

static void side(const lane_t* lane, int x, int near, int far, int low, int high, uint8_t color) {
    quad(lane, (point_t){x,low,near}, (point_t){x,low,far},
         (point_t){x,high,far}, (point_t){x,high,near}, color);
}

enum { HALF_ROOM = 310, BACK = CENTER_Z + HALF_ROOM };

static void arena_wall(const lane_t* lane) {
    front(lane, CENTER_X - HALF_ROOM, CENTER_X + HALF_ROOM, 0, 245, BACK, WALL);
    front(lane, CENTER_X - HALF_ROOM, CENTER_X + HALF_ROOM, 109, 116, BACK - 1, DARK);
    front(lane, CENTER_X - HALF_ROOM, CENTER_X + HALF_ROOM, 106, 109, BACK - 1, STEEL);
    for (int x = CENTER_X - 300; x < CENTER_X + 300; x += 60) {
        if (block_hidden(lane, x, x + 45, BACK - 4, BACK - 2)) continue;
        front(lane, x, x + 9, 0, 245, BACK - 2, SHADOW);
        front(lane, x + 10, x + 13, 66, 245, BACK - 2, STEEL);
        front(lane, x + 19, x + 45, 90, 97, BACK - 3, GOLD);
        front(lane, x + 19, x + 45, 94, 97, BACK - 4, LAMP);
    }
}

static void arena_stands(const lane_t* lane) {
    const uint8_t seating = lane->side & 1u ? SEAT_RED : SEAT_BLUE;
    /* Two banks leave an aisle down the middle and clear the room corners. */
    for (int bank = 0; bank < 2; ++bank) {
        const int left = CENTER_X + (bank ? 23 : -185);
        const int right = left + 162;
        if (block_hidden(lane, left, right + 2, BACK - 110, BACK - 17)) continue;
        for (int tier = 3; tier >= 0; --tier) {
            const int z = BACK - 97 + tier * 20;
            const int y = 13 + tier * 12;
            horizontal(lane, left, right, z, z + 20, y, STEEL);
            front(lane, left, right, y - 12, y, z, DARK);
            front(lane, left, right, y - 2, y, z - 1, STEEL_LIGHT);
            for (int x = left + 3; x + 22 <= right; x += 25) {
                front(lane, x, x + 19, y + 1, y + 7, z + 11, seating);
            }
        }
        front(lane, left, right, 16, 18, BACK - 110, RAIL);
        for (int x = left; x <= right; x += 27) front(lane, x, x + 2, 0, 16, BACK - 110, STEEL_LIGHT);
    }
}

static void arena_ring(const lane_t* lane) {
    horizontal(lane, LEFT, RIGHT, NEAR_EDGE, FAR_EDGE, DECK, GOLD);
    horizontal(lane, LEFT + 4, RIGHT - 4, NEAR_EDGE + 4, FAR_EDGE - 4, DECK, TEAL);
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 6; ++column) {
            if ((row + column) & 1) {
                const int x = LEFT + 6 + column * 26;
                const int z = NEAR_EDGE + 6 + row * 26;
                horizontal(lane, x, x + 26, z, z + 26, DECK, TEAL_LIGHT);
            }
        }
    }
    horizontal(lane, 215, 244, 140, 143, DECK, RAIL);
    horizontal(lane, 268, 297, 140, 143, DECK, RAIL);
    horizontal(lane, 254, 258, 136, 148, DECK, RAIL);

    if (camera_x < LEFT || camera_x > RIGHT) {
        const int x = camera_x < LEFT ? LEFT : RIGHT;
        side(lane, x, NEAR_EDGE, FAR_EDGE, 0, DECK, TEAL_DARK);
        side(lane, x, NEAR_EDGE, FAR_EDGE, 22, DECK, GOLD);
        side(lane, x, NEAR_EDGE, FAR_EDGE, 3, 6, SHADOW);
        for (int z = NEAR_EDGE + 11; z < FAR_EDGE; z += 19) side(lane, x, z, z + 2, 7, 20, STEEL);
    }
    if (camera_z < NEAR_EDGE || camera_z > FAR_EDGE) {
        const int z = camera_z < NEAR_EDGE ? NEAR_EDGE : FAR_EDGE;
        front(lane, LEFT, RIGHT, 0, DECK, z, TEAL_DARK);
        front(lane, LEFT, RIGHT, 22, DECK, z, GOLD);
        front(lane, LEFT, RIGHT, 3, 6, z, SHADOW);
        for (int x = LEFT + 12; x < RIGHT; x += 19) front(lane, x, x + 2, 7, 20, z, STEEL);
    }
}

static void arena_step(const lane_t* lane, int step) {
    const int z = NEAR_EDGE - (STEP_COUNT - step) * STEP_DEPTH;
    const int y = (step + 1) * STEP_RISE;
    if (camera_x < STAIR_LEFT) side(lane, STAIR_LEFT, z, z + STEP_DEPTH, 0, y, DARK);
    if (camera_x > STAIR_RIGHT) side(lane, STAIR_RIGHT, z, z + STEP_DEPTH, 0, y, STEEL);
    horizontal(lane, STAIR_LEFT, STAIR_RIGHT, z, z + STEP_DEPTH, y, STEEL_LIGHT);
    if (camera_z < z) {
        front(lane, STAIR_LEFT, STAIR_RIGHT, y - STEP_RISE, y, z, STEEL);
        front(lane, STAIR_LEFT, STAIR_RIGHT, y - 1, y, z, RAIL);
    }
}

static void arena_stairs(const lane_t* lane) {
    /* Step boundaries are parallel to the ring's front face. Draw the steps
     * on each side of the eye from far to near, ending with the nearest tread. */
    int split = 0;
    while (split < STEP_COUNT &&
           camera_z >= NEAR_EDGE - (STEP_COUNT - split - 1) * STEP_DEPTH) {
        arena_step(lane, split++);
    }
    for (int step = STEP_COUNT - 1; step >= split; --step) arena_step(lane, step);
}

static void hud_text(const char* text, int x, int y) {
    /* Four glyph bits give one packed 4bpp word. HUD text is word-aligned. */
    static const uint16_t masks[16] = {
        0x0000, 0x000f, 0x00f0, 0x00ff, 0x0f00, 0x0f0f, 0x0ff0, 0x0fff,
        0xf000, 0xf00f, 0xf0f0, 0xf0ff, 0xff00, 0xff0f, 0xfff0, 0xffff
    };
    const uint16_t background = HUD_BLACK * 0x1111u;
    const uint16_t ink = (HUD_BLACK ^ RAIL) * 0x1111u;
    for (int word = x / 4; *text; ++text, word += 2) {
        const uint8_t* glyph = sat_font_ascii_8x8_rows(*text);
        for (int row = 0; row < 8; ++row) {
            bitmap[y + row][word] = background ^ (ink & masks[glyph[row] >> 4]);
            bitmap[y + row][word + 1] = background ^ (ink & masks[glyph[row] & 15u]);
        }
    }
}

static void draw_hud(uint16_t angle, int radius, int automatic, int show_alignment) {
    static const char title[] = "VDP2 ARENA";
    static const char credit[] = "made using celsowm/libsaturn";
    char number[SAT_FMT_U32_MAX + 8];
    sat_example_must(sat_fmt_label_u32("YAW ", (uint32_t)angle * 360u / ONE,
                                       number, sizeof(number), 0));
    hud_text(number, 8, 3);
    sat_example_must(sat_fmt_label_u32("RADIUS ", (uint32_t)radius,
                                       number, sizeof(number), 0));
    hud_text(number, 88, 3);
    hud_text(automatic ? "AUTO" : "PAUSE", 200, 3);
    if (show_alignment) hud_text("MARKS", 264, 3);
    hud_text(title, (WIDTH - 8 * (sizeof(title) - 1)) / 2, HUD_BOTTOM + 2);
    hud_text(credit, (WIDTH - 8 * (sizeof(credit) - 1)) / 2, HUD_BOTTOM + 13);
}

static int alignment_marks;

/* The room in the columns of words [begin, end): sat_parallel_for gives each
 * CPU one half, so nothing here may write outside those columns. */
static void draw_lane(void* context, uint32_t begin, uint32_t end) {
    (void)context;
    lane_t lane = {.left = (int)begin * 4, .right = (int)end * 4};
    for (unsigned y = 0; y < HEIGHT; ++y) {
        uint16_t background = y <= HORIZON ? DARK * 0x1111 : 0;
        if (y < HUD_TOP || y >= HUD_BOTTOM) background = HUD_BLACK * 0x1111;
        for (uint32_t word = begin; word < end; ++word) bitmap[y][word] = background;
    }
    const int facing[4] = {cosine, sine, -cosine, -sine};
    /* A wall still reaches a corner of the screen when it faces well away from
     * the view: anything under 120 degrees from it is drawn. All walls go
     * first, so that none covers the stands of another side. */
    for (lane.side = 0; lane.side < 4; ++lane.side) {
        if (facing[lane.side] >= -ONE / 2) arena_wall(&lane);
    }
    for (lane.side = 0; lane.side < 4; ++lane.side) {
        if (facing[lane.side] >= -ONE / 2) arena_stands(&lane);
    }
    lane.side = 0;
    if (alignment_marks) {
        for (unsigned x = 0; x < 2; ++x) {
            for (unsigned z = 0; z < 2; ++z) {
                horizontal(&lane, mark_x[x] - 1, mark_x[x] + 1, mark_z[z] - 1, mark_z[z] + 1,
                           0, ALIGNMENT);
            }
        }
    }
    /* The shared front plane separates the solids. Draw the far one first
     * so the ring can cover the stairs from the back and at grazing angles. */
    if (camera_z >= NEAR_EDGE) arena_stairs(&lane);
    arena_ring(&lane);
    if (camera_z < NEAR_EDGE) arena_stairs(&lane);
}

static void make_picture(uint32_t address, uint16_t angle, int radius, int automatic, int show_alignment) {
    alignment_marks = show_alignment;
    sat_example_must(sat_parallel_for(0, WIDTH / 4, WIDTH / 16, draw_lane, 0, bitmap, sizeof(bitmap)));
    draw_hud(angle, radius, automatic, show_alignment);
    sat_example_must(sat_vdp2_vram_write_words(address / 2, bitmap[0], HEIGHT * STRIDE));
}

static void prepare_view(uint16_t angle, int radius, uint32_t picture, int automatic, int show_alignment) {
    view_angle = angle;
    sine = sat_sin16((sat_angle16_t)angle);
    cosine = sat_cos16((sat_angle16_t)angle);
    eye_x = CENTER_X * ONE - sine * radius;
    eye_z = CENTER_Z * ONE - cosine * radius;
    camera_x = eye_x >> 16;
    camera_z = eye_z >> 16;
    make_picture(picture, angle, radius, automatic, show_alignment);
}

/* The floor at height 0 for the current view. The floor bitmap has world
 * (CENTER_X, CENTER_Z) at its centre and its rows run toward +z. This arena
 * looks along +z, the library's camera along -z: z and the yaw are negated. */
static void floor_view(sat_vdp2_rotation_params_t* params, uint32_t* table) {
    static const sat_vdp2_floor_t plane = {
        .width = WIDTH, .height = HEIGHT, .density = FLOOR_SCALE,
        .origin_x = FLOOR_SIZE / 2 * ONE, .origin_y = FLOOR_SIZE / 2 * ONE,
        .axes = {ONE, 0, 0, -ONE},
    };
    const sat_vdp2_yaw_camera_t camera = {
        .eye = {eye_x - CENTER_X * ONE, EYE_HEIGHT * ONE, CENTER_Z * ONE - eye_z},
        .yaw = (sat_angle16_t)(0u - view_angle), .horizon = HORIZON, .focal = FOCAL,
    };
    sat_example_must(sat_vdp2_floor_from_yaw(&plane, &camera, params, table));
    params->coefficient_address = COEFFICIENTS;
}

static void publish_floor_view(uint32_t table) {
    sat_vdp2_rotation_params_t params;
    floor_view(&params, 0);
    sat_example_must(sat_vdp2_rotation_write_params(table, &params, &params));
}

static void init_arena(void) {
    uint16_t row[FLOOR_SIZE / 4];
    sat_vdp2_rotation_bitmap_config_t floor;
    sat_vdp2_layer_config_t scene;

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
    sat_example_must(sat_vdp2_palette_upload(scene_palette, 16, 256));
    sat_vdp2_rotation_bitmap_config_default(&floor);
    floor.priority = 2;
    floor.color_mode = SAT_VDP2_COLOR_MODE_16;
    floor.height_512 = 1;
    floor.over = SAT_VDP2_ROTATION_OVER_TRANSPARENT;
    floor.bitmap_address = FLOOR_BITMAP;
    floor.table_address = PARAMS0;
    floor.coefficients_a.enabled = 1;
    sat_example_must(sat_vdp2_rotation_bitmap_configure(&floor));

    prepare_view(0, DEFAULT_RADIUS, PICTURE0, 1, 0);
    /* The table depends on the focal length and horizon alone: written once. */
    sat_vdp2_rotation_params_t first;
    floor_view(&first, coefficients);
    sat_example_must(sat_vdp2_rotation_write_coefficients(COEFFICIENTS, coefficients, HEIGHT));
    publish_floor_view(PARAMS0);
    sat_vdp2_layer_config_default(SAT_VDP2_NBG0, &scene);
    scene.bitmap = 1;
    scene.palette = 1;
    scene.priority = 5;
    scene.plane_address[0] = PICTURE0;
    sat_example_must(sat_vdp2_layer_configure(&scene));
}

int main(void) {
    const sat_video_config_t video = {WIDTH, HEIGHT, SAT_VIDEO_AUTO, 0};
    uint16_t angle = 0, shown_angle = 0;
    int radius = DEFAULT_RADIUS;
    unsigned active = 0;
    int automatic = 1;
    int show_alignment = 0;
    int pending = 0;
    int wrapped = 0;
    uint32_t previous_field;

    sat_example_must(sat_init(&video));
    /* Without a Slave the Master draws both halves. */
    const sat_parallel_config_t parallel = {SAT_PARALLEL_AUTO, 0, 0, 0, 60000};
    (void)sat_parallel_init(&parallel);
    init_arena();
    previous_field = sat_field_count();
    const uint32_t revolution = ORBIT_SECONDS * sat_video_refresh_hz();
    uint32_t orbit_remainder = 0;

    for (;;) {
        sat_pad_state_t pad = {0};
        sat_example_must(sat_wait_vblank());
        if (pending) {
            /* Neither base is changed until the same VBlank. */
            const uint32_t picture = active ? PICTURE1 : PICTURE0;
            const uint32_t table = active ? PARAMS1 : PARAMS0;
            sat_example_must(sat_vdp2_layer_set_pattern_name_base(SAT_VDP2_NBG0, picture));
            publish_floor_view(table);
        }
        sat_example_must(sat_vdp2_layers_commit());
        const uint32_t field = sat_field_count();
        const uint32_t elapsed = field - previous_field;
        previous_field = field;
        if (pending) {
            const uint32_t gap = field - g_arena_orbit.field;
            if (g_arena_orbit.views && gap > g_arena_orbit.longest_gap) g_arena_orbit.longest_gap = gap;
            g_arena_orbit.field = field;
            ++g_arena_orbit.views;
            if (wrapped) ++g_arena_orbit.laps;
            g_arena_orbit.angle = shown_angle;
            g_arena_orbit.quadrants |= 1u << (shown_angle >> 14);
            pending = 0;
        }
        sat_example_must(sat_pad_poll(&pad));

        uint16_t next_angle = angle;
        int next_radius = radius;
        const int was_automatic = automatic;
        const int toggle_alignment = (pad.pressed & SAT_PAD_B) != 0;
        if (toggle_alignment) show_alignment = !show_alignment;
        wrapped = 0;
        if (pad.pressed & SAT_PAD_A) automatic = !automatic;
        if (pad.pressed & SAT_PAD_START) {
            next_angle = 0;
            next_radius = DEFAULT_RADIUS;
            automatic = 1;
            orbit_remainder = 0;
        } else {
            if (pad.held & SAT_PAD_LEFT) {
                automatic = 0;
                next_angle = (uint16_t)(next_angle - MANUAL_STEP);
            }
            if (pad.held & SAT_PAD_RIGHT) {
                automatic = 0;
                next_angle = (uint16_t)(next_angle + MANUAL_STEP);
            }
            if ((pad.held & SAT_PAD_UP) && radius > 181) --next_radius;
            if ((pad.held & SAT_PAD_DOWN) && radius < 211) ++next_radius;
            if (automatic) {
                if (elapsed <= revolution) orbit_remainder += elapsed * ONE;
                next_angle = (uint16_t)(angle + orbit_remainder / revolution);
                orbit_remainder %= revolution;
                wrapped = next_angle < angle;
            }
        }

        if (next_angle != angle || next_radius != radius || toggle_alignment || automatic != was_automatic) {
            const uint32_t picture = active ? PICTURE0 : PICTURE1;
            prepare_view(next_angle, next_radius, picture, automatic, show_alignment);
            angle = next_angle;
            shown_angle = angle;
            pending = 1;
            radius = next_radius;
            active ^= 1u;
        }
    }
}
