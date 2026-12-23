#include <stdint.h>

#include "saturn/fmt.h"
#include "saturn/font.h"
#include "saturn/saturn.h"
#include "saturn/vdp2_layers.h"
#include "saturn/vdp2_rotation_coefficients.h"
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

static _Alignas(4) uint16_t bitmap[HEIGHT][STRIDE];
static uint32_t coefficients[HEIGHT];
static int camera_x, camera_z, eye_x, eye_z, cosine, sine;
static unsigned scene_side;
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

static point_t camera_point(point_t p) {
    const int side_x = p.x - CENTER_X;
    const int side_z = p.z - CENTER_Z;
    switch (scene_side) {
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

static void fill_span(int y, int left, int right, uint8_t color) {
    if (left < 0) left = 0;
    if (right > WIDTH) right = WIDTH;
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

static void quad(point_t a, point_t b, point_t c, point_t d, uint8_t color) {
    const point_t view[4] = {camera_point(a), camera_point(b), camera_point(c), camera_point(d)};
    point_t clipped[5];
    screen_point_t screen[5];
    const unsigned count = clip_near(view, clipped);
    if (count < 3) return;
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
            if (x1 < x2) fill_span(y, x1, x2, color);
            else fill_span(y, x2, x1, color);
            forward.x += forward.step;
            backward.x += backward.step;
        }
    }
}

static void horizontal(int left, int right, int near, int far, int height, uint8_t color) {
    quad((point_t){left,height,near}, (point_t){right,height,near},
         (point_t){right,height,far}, (point_t){left,height,far}, color);
}

static void front(int left, int right, int low, int high, int z, uint8_t color) {
    quad((point_t){left,low,z}, (point_t){right,low,z},
         (point_t){right,high,z}, (point_t){left,high,z}, color);
}

static void side(int x, int near, int far, int low, int high, uint8_t color) {
    quad((point_t){x,low,near}, (point_t){x,low,far},
         (point_t){x,high,far}, (point_t){x,high,near}, color);
}

static void arena_stands(void) {
    enum { HALF_ROOM = 310, BACK = CENTER_Z + HALF_ROOM };
    const uint8_t seating = scene_side & 1u ? SEAT_RED : SEAT_BLUE;
    front(CENTER_X - HALF_ROOM, CENTER_X + HALF_ROOM, 0, 245, BACK, WALL);
    front(CENTER_X - HALF_ROOM, CENTER_X + HALF_ROOM, 109, 116, BACK - 1, DARK);
    front(CENTER_X - HALF_ROOM, CENTER_X + HALF_ROOM, 106, 109, BACK - 1, STEEL);
    for (int x = CENTER_X - 300; x < CENTER_X + 300; x += 60) {
        front(x, x + 9, 0, 245, BACK - 2, SHADOW);
        front(x + 10, x + 13, 66, 245, BACK - 2, STEEL);
        front(x + 19, x + 45, 90, 97, BACK - 3, GOLD);
        front(x + 19, x + 45, 94, 97, BACK - 4, LAMP);
    }

    /* Two banks leave an aisle down the middle and clear the room corners. */
    for (int bank = 0; bank < 2; ++bank) {
        const int left = CENTER_X + (bank ? 23 : -185);
        const int right = left + 162;
        for (int tier = 3; tier >= 0; --tier) {
            const int z = BACK - 97 + tier * 20;
            const int y = 13 + tier * 12;
            horizontal(left, right, z, z + 20, y, STEEL);
            front(left, right, y - 12, y, z, DARK);
            front(left, right, y - 2, y, z - 1, STEEL_LIGHT);
            for (int x = left + 3; x + 22 <= right; x += 25) {
                front(x, x + 19, y + 1, y + 7, z + 11, seating);
            }
        }
        front(left, right, 16, 18, BACK - 110, RAIL);
        for (int x = left; x <= right; x += 27) front(x, x + 2, 0, 16, BACK - 110, STEEL_LIGHT);
    }
}

static void arena_ring(void) {
    horizontal(LEFT, RIGHT, NEAR_EDGE, FAR_EDGE, DECK, GOLD);
    horizontal(LEFT + 4, RIGHT - 4, NEAR_EDGE + 4, FAR_EDGE - 4, DECK, TEAL);
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 6; ++column) {
            if ((row + column) & 1) {
                const int x = LEFT + 6 + column * 26;
                const int z = NEAR_EDGE + 6 + row * 26;
                horizontal(x, x + 26, z, z + 26, DECK, TEAL_LIGHT);
            }
        }
    }
    horizontal(215, 244, 140, 143, DECK, RAIL);
    horizontal(268, 297, 140, 143, DECK, RAIL);
    horizontal(254, 258, 136, 148, DECK, RAIL);

    if (camera_x < LEFT || camera_x > RIGHT) {
        const int x = camera_x < LEFT ? LEFT : RIGHT;
        side(x, NEAR_EDGE, FAR_EDGE, 0, DECK, TEAL_DARK);
        side(x, NEAR_EDGE, FAR_EDGE, 22, DECK, GOLD);
        side(x, NEAR_EDGE, FAR_EDGE, 3, 6, SHADOW);
        for (int z = NEAR_EDGE + 11; z < FAR_EDGE; z += 19) side(x, z, z + 2, 7, 20, STEEL);
    }
    if (camera_z < NEAR_EDGE || camera_z > FAR_EDGE) {
        const int z = camera_z < NEAR_EDGE ? NEAR_EDGE : FAR_EDGE;
        front(LEFT, RIGHT, 0, DECK, z, TEAL_DARK);
        front(LEFT, RIGHT, 22, DECK, z, GOLD);
        front(LEFT, RIGHT, 3, 6, z, SHADOW);
        for (int x = LEFT + 12; x < RIGHT; x += 19) front(x, x + 2, 7, 20, z, STEEL);
    }
}

static void arena_step(int step) {
    const int z = NEAR_EDGE - (STEP_COUNT - step) * STEP_DEPTH;
    const int y = (step + 1) * STEP_RISE;
    if (camera_x < STAIR_LEFT) side(STAIR_LEFT, z, z + STEP_DEPTH, 0, y, DARK);
    if (camera_x > STAIR_RIGHT) side(STAIR_RIGHT, z, z + STEP_DEPTH, 0, y, STEEL);
    horizontal(STAIR_LEFT, STAIR_RIGHT, z, z + STEP_DEPTH, y, STEEL_LIGHT);
    if (camera_z < z) {
        front(STAIR_LEFT, STAIR_RIGHT, y - STEP_RISE, y, z, STEEL);
        front(STAIR_LEFT, STAIR_RIGHT, y - 1, y, z, RAIL);
    }
}

static void arena_stairs(void) {
    /* Step boundaries are parallel to the ring's front face. Draw the steps
     * on each side of the eye from far to near, ending with the nearest tread. */
    int split = 0;
    while (split < STEP_COUNT &&
           camera_z >= NEAR_EDGE - (STEP_COUNT - split - 1) * STEP_DEPTH) {
        arena_step(split++);
    }
    for (int step = STEP_COUNT - 1; step >= split; --step) arena_step(step);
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

static void make_picture(uint32_t address, uint16_t angle, int radius, int automatic, int show_alignment) {
    for (unsigned y = 0; y < HEIGHT; ++y) {
        uint16_t background = y <= HORIZON ? DARK * 0x1111 : 0;
        if (y < HUD_TOP || y >= HUD_BOTTOM) background = HUD_BLACK * 0x1111;
        for (unsigned word = 0; word < WIDTH / 4; ++word) bitmap[y][word] = background;
    }
    const int facing[4] = {cosine, sine, -cosine, -sine};
    for (scene_side = 0; scene_side < 4; ++scene_side) {
        if (facing[scene_side] >= -ONE / 4) arena_stands();
    }
    scene_side = 0;
    if (show_alignment) {
        for (unsigned x = 0; x < 2; ++x) {
            for (unsigned z = 0; z < 2; ++z) {
                horizontal(mark_x[x] - 1, mark_x[x] + 1, mark_z[z] - 1, mark_z[z] + 1,
                           0, ALIGNMENT);
            }
        }
    }
    /* The shared front plane separates the solids. Draw the far one first
     * so the ring can cover the stairs from the back and at grazing angles. */
    if (camera_z >= NEAR_EDGE) arena_stairs();
    arena_ring();
    if (camera_z < NEAR_EDGE) arena_stairs();
    draw_hud(angle, radius, automatic, show_alignment);
    sat_example_must(sat_vdp2_vram_write_words(address / 2, bitmap[0], HEIGHT * STRIDE));
}

static void prepare_view(uint16_t angle, int radius, uint32_t picture, int automatic, int show_alignment) {
    sine = sat_sin16((sat_angle16_t)angle);
    cosine = sat_cos16((sat_angle16_t)angle);
    eye_x = CENTER_X * ONE - sine * radius;
    eye_z = CENTER_Z * ONE - cosine * radius;
    camera_x = eye_x >> 16;
    camera_z = eye_z >> 16;
    make_picture(picture, angle, radius, automatic, show_alignment);
}

static void publish_floor_view(uint32_t table) {
    /* For Y=0, camera depth is EYE_HEIGHT * FOCAL / (y - HORIZON).
     * Camera X is that depth times (x - WIDTH/2) / FOCAL. */
    sat_vdp2_rotation_params_t params = {0};
    params.yst = (HORIZON + EYE_HEIGHT) * ONE;
    params.dx = (EYE_HEIGHT * ONE + FOCAL / 2) / FOCAL;
    /* Keep the line centered after the VDP2 quantizes the step to 10 bits. */
    params.dx = (params.dx + 32) & ~63;
    params.xst = WIDTH / 2 * (ONE - params.dx);
    params.matrix[0] = cosine;
    params.matrix[1] = sine;
    params.matrix[3] = -sine;
    params.matrix[4] = cosine;
    params.px = params.cx = WIDTH / 2;
    params.py = params.cy = HORIZON;
    params.mx = (FLOOR_SIZE / 2 - WIDTH / 2) * ONE +
                (int)(((int64_t)(eye_x - CENTER_X * ONE) * FLOOR_SCALE) >> 16);
    params.my = (FLOOR_SIZE / 2 - HORIZON) * ONE +
                (int)(((int64_t)(eye_z - CENTER_Z * ONE) * FLOOR_SCALE) >> 16);
    params.kx = params.ky = ONE;
    params.coefficient_address = COEFFICIENTS;
    params.coefficient_step = ONE;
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
    for (int y = 0; y < HEIGHT; ++y) {
        coefficients[y] = y <= HORIZON
            ? sat_vdp2_rotation_coefficient(0, 1)
            : sat_vdp2_rotation_coefficient((FOCAL * FLOOR_SCALE) / (y - HORIZON), 0);
    }
    sat_vdp2_rotation_bitmap_config_default(&floor);
    floor.priority = 2;
    floor.color_mode = SAT_VDP2_COLOR_MODE_16;
    floor.height_512 = 1;
    floor.over = SAT_VDP2_ROTATION_OVER_TRANSPARENT;
    floor.bitmap_address = FLOOR_BITMAP;
    floor.table_address = PARAMS0;
    floor.coefficients_a.enabled = 1;
    sat_example_must(sat_vdp2_rotation_bitmap_configure(&floor));
    sat_example_must(sat_vdp2_rotation_write_coefficients(COEFFICIENTS, coefficients, HEIGHT));

    prepare_view(0, DEFAULT_RADIUS, PICTURE0, 1, 0);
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
