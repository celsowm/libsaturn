/* Akira's head alone, filling the screen: the bench for the fight's face.
 *
 * Three levels of the same head, one VDP1 quad per face with its own texture,
 * CLUT and Gouraud shading: the arcade's own polygons, a reduced middle level,
 * and the one vf3_fight draws, the last also with textures of the fight's size.
 *
 * X compares 320x224 with the 640-wide modes. There a dot is a code of one
 * shared palette and cannot be Gouraud shaded: each face takes one of LIGHTS
 * tables of codes instead. Y draws nine heads, about two fighters' faces. */
#include <saturn/saturn.h>
#include <saturn/model3d.h>
#include <saturn/hud.h>

#include "../common/example_util.h"

enum { LIGHTS = 5, COPIES = 9, FIRST_CODE = 2, BANK = 1 };

typedef struct {
    const char* name;
    const sat_model_asset_t* asset;
    const int16_t (*normals)[3];
    const uint8_t* two_sided;
    const int8_t* behind;           /* millimetres added to a face's depth */
    const uint8_t (*codes)[LIGHTS][15];     /* hi-res palette codes of each table */
} head_t;

#include "generated/head.h"

enum {
    ONE = 65536, FOCAL = 1040,
    BUCKETS = 512,
    LEVELS = sizeof heads / sizeof heads[0] - 1,        /* the last is RING for hi-res */
    HALF_TURN = 180,
};
#define METRES(cm) ((int32_t)((cm) * 65536.0 / 100))
#define DISTANCE METRES(186)
#define RING_ZOOM (ONE * 13 / 56)        /* 130 dots per metre instead of 560 */
#define MIDDLE_Z METRES(12)

static const struct { const char* name; uint16_t width, height; uint8_t across, down; } modes[] = {
    {"320X224", 320, 224, 1, 1}, {"640X224", 640, 224, 2, 1}, {"640X448", 640, 448, 2, 2},
};
enum { MODES = sizeof modes / sizeof modes[0] };

static sat_vdp1_texture_t textures[HEAD_FACES];
static uint16_t tables[HEAD_FACES][LIGHTS];
static struct { int16_t x, y; int32_t near; uint16_t shade; int8_t grey; } seen[HEAD_VERTICES];
static uint16_t bucket[BUCKETS], next_face[HEAD_FACES];

static inline int32_t mul(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 16); }

static inline int clamp(int v, int low, int high) { return v < low ? low : v > high ? high : v; }

/* Turns, lights and projects the head; x is its front and z its top. */
static void transform(const head_t* head, int yaw, int pitch, int32_t zoom, unsigned mode) {
    const int32_t c = sat_sin_deg_whole(yaw + 90), s = sat_sin_deg_whole(yaw), d = sat_sin_deg_whole(pitch + 90), t = sat_sin_deg_whole(pitch);
    /* Rows: right, up and towards the viewer. */
    const int32_t m[3][3] = {{-s, -c, 0}, {-mul(t, c), mul(t, s), d}, {mul(d, c), -mul(d, s), t}};
    static const int32_t light[3] = {-26000, 38000, 46000};
    int32_t lit[3];
    for (int k = 0; k < 3; ++k)
        lit[k] = mul(m[0][k], light[0]) + mul(m[1][k], light[1]) + mul(m[2][k], light[2]);
    const int32_t lens = FOCAL * zoom;
    for (unsigned i = 0; i < head->asset->vertex_count; ++i) {
        const sat_vec3_t* v = &head->asset->vertices[i];
        const int32_t z = v->z - MIDDLE_Z;
        const int32_t right = (int32_t)(((int64_t)m[0][0] * v->x + (int64_t)m[0][1] * v->y) >> 16);
        const int32_t up = (int32_t)(((int64_t)m[1][0] * v->x + (int64_t)m[1][1] * v->y + (int64_t)m[1][2] * z) >> 16);
        const int32_t near = (int32_t)(((int64_t)m[2][0] * v->x + (int64_t)m[2][1] * v->y + (int64_t)m[2][2] * z) >> 16);
        const int32_t scale = sat_fx16_div(lens, DISTANCE - near);
        seen[i].x = (int16_t)((mul(scale, right) * modes[mode].across + ONE / 2) >> 16);
        seen[i].y = (int16_t)((ONE / 2 - mul(scale, up) * modes[mode].down) >> 16);
        seen[i].near = near;
        const int16_t* n = head->normals[i];
        /* Normal 2.14 by light 16.16 shifted to 2.14. */
        const int dot = (n[0] * (lit[0] >> 2) + n[1] * (lit[1] >> 2) + n[2] * (lit[2] >> 2)) >> 14;
        const int grey = clamp(((dot * 11) >> 14) - 9, -11, 0);
        seen[i].grey = (int8_t)grey;
        seen[i].shade = sat_gouraud_rgb(grey, grey, grey < 0 ? grey + 1 : grey);
    }
}

/* Sorts by depth in buckets and draws from the back. Returns the faces drawn. */
static uint32_t draw(const head_t* head, int shift, int hires) {
    const sat_model_asset_t* asset = head->asset;
    uint32_t drawn = 0;
    for (int i = 0; i < BUCKETS; ++i) bucket[i] = 0xFFFFu;
    for (unsigned f = 0; f < asset->face_count; ++f) {
        const uint16_t* k = &asset->indices[f * 4u];
        const int ax = seen[k[2]].x - seen[k[0]].x, ay = seen[k[2]].y - seen[k[0]].y;
        const int bx = seen[k[3]].x - seen[k[1]].x, by = seen[k[3]].y - seen[k[1]].y;
        const int area = ax * by - ay * bx;
        if (area == 0 || (area < 0 && !head->two_sided[f])) continue;
        const int32_t near = (seen[k[0]].near + seen[k[1]].near + seen[k[2]].near + seen[k[3]].near) / 4 -
                             head->behind[f] * 66;
        const int at = clamp((near + METRES(22)) >> 6, 0, BUCKETS - 1);      /* about 1 mm each */
        next_face[f] = bucket[at];
        bucket[at] = (uint16_t)f;
    }
    for (int i = 0; i < BUCKETS; ++i) {
        for (unsigned f = bucket[i]; f != 0xFFFFu; f = next_face[f]) {
            const uint16_t* k = &asset->indices[f * 4u];
            sat_distorted_sprite_cmd_t cmd = {{0}, {0}, &textures[f], 0, 0};
            uint16_t shade[4];
            int grey = 0;
            for (int c = 0; c < 4; ++c) {
                cmd.x[c] = (int16_t)(seen[k[c]].x + shift);
                cmd.y[c] = seen[k[c]].y;
                shade[c] = seen[k[c]].shade;
                grey += seen[k[c]].grey;
            }
            if (hires) {
                sat_vdp1_texture_t flat = textures[f];
                flat.palette = tables[f][(22 - grey * (LIGHTS - 1)) / 44];      /* 4 corners of 0 to -11 */
                cmd.texture = &flat;
                sat_example_must(sat_draw_sprite_distorted(&cmd));
            } else {
                sat_example_must(sat_draw_sprite_distorted_gouraud(&cmd, shade));
            }
            ++drawn;
        }
    }
    return drawn;
}

/* Every texture once, with its tables of codes instead of colours. */
static void upload_codes(const head_t* head) {
    const sat_model_asset_t* asset = head->asset;
    for (unsigned f = 0; f < asset->face_count; ++f) {
        const sat_model_texture_asset_t* t = &asset->textures[f];
        for (int light = 0; light < LIGHTS; ++light) {
            uint16_t table[16] = {0};
            for (int i = 0; i < 15; ++i) table[i + 1] = head->codes[f][light][i];
            sat_example_must(sat_vdp1_upload_lut(table, &tables[f][light]));
        }
        sat_example_must(sat_tex_upload_lut4_pixels(&textures[f], t->pixels, t->width, t->height, tables[f][0]));
    }
}

/* A new mode or level starts over with an empty VDP1 memory. */
static const head_t* start(unsigned mode, unsigned level, sat_hud_t* hud, sat_ascii_font_t* font) {
    static int running;
    const sat_video_config_t video = {modes[mode].width, modes[mode].height, SAT_VIDEO_AUTO, 0};
    const head_t* head = &heads[mode && level == LEVELS - 1u ? LEVELS : level];

    if (running) sat_example_must(sat_shutdown());
    running = 1;
    sat_example_must(sat_init(&video));
    sat_example_must(sat_vdp2_set_backdrop_color(0x8000u | 9u << 10 | 6u << 5 | 5u));
    sat_example_must(sat_hud_init_default(hud, font));
    if (mode) {
        const uint16_t white = SAT_COLOR_WHITE;
        sat_example_must(sat_vdp2_palette_upload(&white, 1, BANK * 256 + 1));
        sat_example_must(sat_vdp2_palette_upload(palette, sizeof palette / sizeof palette[0], BANK * 256 + FIRST_CODE));
        sat_example_must(sat_vdp2_sprite_palette_bank_set(BANK));
        sat_example_must(sat_vdp2_layers_commit());
        upload_codes(head);
    } else {
        sat_example_must(sat_model_upload_textures(head->asset, textures, head->asset->face_count));
    }
    /* Double density shows two fields of one list and paces itself. */
    if (modes[mode].height != 448) sat_example_must(sat_vdp1_set_frame_mode(SAT_VDP1_FRAME_ON_SUBMIT));
    return head;
}

int main(void) {
    static sat_ascii_font_t font;
    static sat_hud_t hud;
    unsigned mode = 0, copies = 1, settle = 0;
    const head_t* head = start(0, 0, &hud, &font);

    unsigned level = 0;
    int yaw = 0, pitch = 0, spin = 1;
    int32_t zoom = ONE;
    uint32_t previous = sat_field_count(), since = previous, frames = 0, rate = 0;
    for (;;) {
        sat_pad_state_t pad = {0};
        sat_example_must(sat_pad_poll_port(0, &pad));
        if (settle) {                       /* sat_init forgets which buttons were down */
            pad.pressed = 0;
            --settle;
        }
        const uint32_t field = sat_field_count();
        const int elapsed = clamp((int)(field - previous), 0, 6);
        previous = field;

        if (pad.pressed & (SAT_PAD_A | SAT_PAD_X)) {
            if (pad.pressed & SAT_PAD_A) level = (level + 1u) % LEVELS;
            else mode = (mode + 1u) % MODES;
            if (pad.pressed & SAT_PAD_A && level == LEVELS - 1u) zoom = RING_ZOOM;
            head = start(mode, level, &hud, &font);
            previous = since = sat_field_count();
            frames = 0;
            settle = 2;
            continue;
        }
        if (pad.pressed & SAT_PAD_Y) copies = copies == 1 ? COPIES : 1;
        if (pad.pressed & SAT_PAD_B) spin = !spin;
        if (pad.pressed & SAT_PAD_START) { yaw = pitch = spin = 0; zoom = ONE; }
        if (pad.held & (SAT_PAD_LEFT | SAT_PAD_RIGHT)) {
            spin = 0;
            yaw += pad.held & SAT_PAD_LEFT ? -2 * elapsed : 2 * elapsed;
        }
        if (spin) yaw += elapsed;
        if (pad.held & SAT_PAD_UP) pitch += elapsed;
        if (pad.held & SAT_PAD_DOWN) pitch -= elapsed;
        if (pad.held & SAT_PAD_L) zoom += elapsed * 900;
        if (pad.held & SAT_PAD_R) zoom -= elapsed * 900;
        yaw = (yaw + 2 * HALF_TURN) % (2 * HALF_TURN);
        pitch = clamp(pitch, -40, 40);
        zoom = clamp(zoom, ONE / 5, ONE * 7 / 4);       /* the least is the fight's size */

        ++frames;
        if (field - since >= 60) {
            rate = (frames * sat_video_refresh_hz() + (field - since) / 2) / (field - since);
            since = field;
            frames = 0;
        }

        const int right = modes[mode].across, down = modes[mode].down;
        uint32_t drawn = 0;
        sat_example_must(sat_begin_frame());
        for (unsigned i = 0; i < copies && drawn < 1500; ++i) {
            transform(head, yaw, pitch, zoom, mode);
            drawn += draw(head, copies == 1 ? 0 : ((int)i - COPIES / 2) * 34 * right, mode != 0);
        }
        sat_example_must(sat_hud_value(&hud, "FPS", rate, 8 * right, 6 * down));
        sat_example_must(sat_hud_text(&hud, head->name, 8 * right, 18 * down));
        sat_example_must(sat_hud_text(&hud, modes[mode].name, 8 * right, 30 * down));
        sat_example_must(sat_hud_value(&hud, "FACES", drawn, 224 * right, 6 * down));
        sat_example_must(sat_hud_value(&hud, "YAW", (uint32_t)yaw, 224 * right, 18 * down));
        sat_example_must(sat_hud_text_centered(&hud, "made using celsowm/libsaturn",
                                               160 * right, 212 * down));
        sat_example_must(sat_end_frame());
    }
}
