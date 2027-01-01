/* split_screen_fps: a first-person duel on one screen.
 *
 * Each player has a view of their own, one above the other. sat_scene_begin_view
 * draws both with one sat_scene_t, one after the other, in the same VDP1 list.
 * The floor is RBG0 with a parameter set per view: the rotation window shows set
 * A in the upper half and set B in the lower one. The sky is the back screen.
 *
 * A bot plays the rival until somebody presses a button on pad 2. Y switches
 * between one and two views, X adds faces to see what they cost, START begins a
 * new match.
 */
#include <stdint.h>

#include "saturn/color.h"
#include "saturn/font.h"
#include "saturn/parallel.h"
#include "saturn/physics.h"
#include "saturn/saturn.h"
#include "saturn/scene.h"
#include "saturn/vdp2_compose.h"
#include "saturn/vdp2_floor.h"
#include "saturn/vdp2_layers.h"
#include "example_util.h"
#include "game.h"

/* 640 dots across, each half as wide as it is tall. The VDP2 floor and the
 * layout count in dots of double width. */
enum { WIDTH = 640, HEIGHT = 224, WIDE = WIDTH / 2, HALF = HEIGHT / 2 };
enum { FACES = 1000, VERTICES = 128, OVERLAY = 160 };
enum { FOCAL_HALF = 140, FOCAL_FULL = 160 };
/* 2 atan(HALF/2 / FOCAL_HALF) and 2 atan(HEIGHT/2 / FOCAL_FULL). */
#define FOV_HALF SAT_FX16(43.603)
#define FOV_FULL SAT_FX16(69.984)
#define NEAR SAT_FX16(.25)
#define FAR SAT_FX16(90)

/* ---- colours ------------------------------------------------------------ */

/* A 640-wide framebuffer holds codes of one 256-colour palette. The font takes
 * code 1 for its white. */
static uint16_t palette[256];
static unsigned colors = 2;

static uint8_t code(uint16_t rgb555)
{
    const uint16_t color = rgb555 | 0x8000u;
    for (unsigned i = 2; i < colors; ++i)
        if (palette[i] == color) return i;
    sat_example_must(colors < 254 ? SAT_OK : SAT_ERR_CAPACITY);
    palette[colors] = color;
    sat_example_must(sat_vdp2_palette_upload(&color, 1, colors));
    return colors++;
}

static uint16_t ink(uint16_t rgb555)
{
    return 0x8000u | code(rgb555);
}

static sat_scene3d_material_t paint(uint16_t rgb555)
{
    return (sat_scene3d_material_t){
        .kind = SAT_SCENE3D_RGB, .color_calc_slot = SAT_INDEXED_SOLID_OPAQUE, .rgb555 = ink(rgb555)
    };
}

/* ---- scene -------------------------------------------------------------- */

enum { SCENERY, ACTORS };

static sat_scene3d_face_t faces[FACES];
static sat_scene3d_projected_face_t projected[FACES];
static uint32_t keys[FACES];
static uint16_t order[FACES];
static uint16_t slots[FACES];
static sat_scene_t scene;
static sat_projected_vertex_t screen[VERTICES];
static sat_vec3_t world[VERTICES];
static Game game;

/* A wall panel is one cell wide. Near the camera it is drawn in narrow strips:
 * the VDP1 cannot clip a texture, and a piece that reaches behind the camera
 * turns into its plain colour. */
enum { PANEL = 64, LIGHTS = 2, STRIP = 8, STRIPS = PANEL/STRIP, CRATE_PIXELS = 32, CRATE_STRIPS = CRATE_PIXELS/STRIP };
static sat_vdp1_texture_t panel_textures[LIGHTS], strip_textures[LIGHTS][STRIPS], crate_texture, crate_parts[CRATE_STRIPS];
static sat_scene3d_material_t panels[LIGHTS], strips[LIGHTS][STRIPS], crate_side, crate_strips[CRATE_STRIPS],
                              crate_top, spark_ink;

static uint32_t noise(uint32_t x, uint32_t y)
{
    uint32_t n = x*374761393u + y*668265263u;
    n = (n ^ n >> 13)*1274126177u;
    return n ^ n >> 16;
}

static sat_scene3d_material_t textured(const sat_vdp1_texture_t *texture, uint16_t fallback)
{
    return (sat_scene3d_material_t){
        .kind = SAT_SCENE3D_INDEXED_TEXTURED, .texture = texture,
        .color_calc_slot = SAT_INDEXED_SOLID_OPAQUE, .rgb555 = ink(fallback)
    };
}

/* The picture whole and as strips, each of them a texture of its own. */
static void upload(const uint8_t *pixels, unsigned width, unsigned height, uint16_t fallback,
                   sat_vdp1_texture_t *texture, sat_scene3d_material_t *material,
                   sat_vdp1_texture_t *parts, sat_scene3d_material_t *part_materials)
{
    static uint8_t part[STRIP*PANEL];
    sat_example_must(sat_tex_upload_indexed8_pixels(texture, pixels, width, height, 0));
    *material = textured(texture, fallback);
    for (unsigned i = 0; i < width/STRIP; ++i) {
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < STRIP; ++x) part[y*STRIP + x] = pixels[y*width + i*STRIP + x];
        sat_example_must(sat_tex_upload_indexed8_pixels(&parts[i], part, STRIP, height, 0));
        part_materials[i] = textured(&parts[i], fallback);
    }
}

static void init_walls(void)
{
    static uint8_t pixels[PANEL*PANEL];
    static const uint16_t bricks[LIGHTS][3] = {
        {SAT_RGB555(19,14,12), SAT_RGB555(17,12,10), SAT_RGB555(20,15,12)},
        {SAT_RGB555(13,10,10), SAT_RGB555(12,9,9), SAT_RGB555(14,10,10)}
    };
    static const uint16_t joints[LIGHTS] = {SAT_RGB555(10,8,8), SAT_RGB555(7,6,7)};
    for (unsigned light = 0; light < LIGHTS; ++light) {
        for (unsigned y = 0; y < PANEL; ++y)
            for (unsigned x = 0; x < PANEL; ++x) {
                const unsigned course = y/8, u = x + course%2*8;
                uint16_t color = y%8 == 7 || u%16 == 15 ? joints[light] : bricks[light][noise(u/16%4, course) % 3];
                if (y < 4) color = light ? SAT_RGB555(4,15,18) : SAT_RGB555(6,21,25);
                else if (y < 6) color = joints[light];
                pixels[y*PANEL + x] = code(color);
            }
        upload(pixels, PANEL, PANEL, bricks[light][0], &panel_textures[light], &panels[light],
               strip_textures[light], strips[light]);
    }
    for (unsigned y = 0; y < CRATE_PIXELS; ++y)
        for (unsigned x = 0; x < CRATE_PIXELS; ++x) {
            const int frame = x < 3 || y < 3 || x > 28 || y > 28 || x - y < 2u || y - x < 2u;
            pixels[y*CRATE_PIXELS + x] = code(frame ? SAT_RGB555(24,18,8) : x%8 == 0 ? SAT_RGB555(11,7,3)
                                                    : SAT_RGB555(17,12,5));
        }
    upload(pixels, CRATE_PIXELS, CRATE_PIXELS, SAT_RGB555(17,12,5), &crate_texture, &crate_side,
           crate_parts, crate_strips);
    crate_top = paint(SAT_RGB555(21,16,8));
    spark_ink = paint(SAT_RGB555(31,28,12));
}

/* What the rays of this view have met. */
typedef struct {
    uint8_t sides[MAP_SIZE*MAP_SIZE];
    uint8_t cells[MAP_SIZE*MAP_SIZE];
    unsigned count;
} Seen;

static void see(void *user, int column, int row, int side, Cell cell)
{
    Seen *seen = user;
    if (cell == OPEN) return;
    const unsigned at = row*MAP_SIZE + column;
    if (!seen->sides[at]) seen->cells[seen->count++] = at;
    /* All of a crate shows over its near side. */
    seen->sides[at] |= cell == CRATE ? 15 : 1 << side;
}

static void submit(const sat_quad3_t *quad, const sat_scene3d_material_t *material, unsigned pass)
{
    sat_example_must(sat_scene_submit_quad(&scene, quad, material, pass));
}

/* An upright rectangle from (x0, z0) to (x1, z1). */
static sat_quad3_t upright(sat_fx16_t x0, sat_fx16_t z0, sat_fx16_t x1, sat_fx16_t z1, sat_fx16_t top)
{
    return (sat_quad3_t){{{x0, top, z0}, {x1, top, z1}, {x1, 0, z1}, {x0, 0, z0}}};
}

static void draw_map(const Player *player, unsigned focal)
{
    enum { RAYS = 64 };
    static Seen seen;
    seen = (Seen){0};
    sat_fx16_t ahead_x, ahead_z;
    game_forward(player->yaw, &ahead_x, &ahead_z);
    const sat_fx16_t edge = SAT_FX16(WIDE/2) / (int)focal;
    for (int ray = 0; ray <= RAYS; ++ray) {
        const sat_fx16_t across = edge*(2*ray - RAYS)/RAYS;
        sat_vec3_t way = {ahead_x - sat_fx16_mul(ahead_z, across), 0, ahead_z + sat_fx16_mul(ahead_x, across)};
        sat_vec3_normalize(&way, &way);
        (void)map_walk(player->at.x, player->at.z, way.x, way.z, see, &seen);
    }
    for (unsigned i = 0; i < seen.count; ++i) {
        const int column = seen.cells[i] % MAP_SIZE, row = seen.cells[i] / MAP_SIZE;
        const int crate = map_cell(column, row) == CRATE;
        const sat_fx16_t x0 = map_edge(column), x1 = map_edge(column + 1), z0 = map_edge(row), z1 = map_edge(row + 1);
        const sat_fx16_t top = crate ? CRATE_HEIGHT : WALL_HEIGHT;
        if (crate) {
            const sat_quad3_t lid = {{{x0, top, z0}, {x1, top, z0}, {x1, top, z1}, {x0, top, z1}}};
            submit(&lid, &crate_top, SCENERY);
        }
        for (int side = 0; side < 4; ++side) {
            if (!(seen.sides[seen.cells[i]] >> side & 1)) continue;
            /* Only the sides turned to the camera. */
            if (side == 0 ? player->at.x >= x0 : side == 1 ? player->at.x <= x1 :
                side == 2 ? player->at.z >= z0 : player->at.z <= z1) continue;
            const sat_quad3_t quad = side < 2
                ? upright(side ? x1 : x0, z0, side ? x1 : x0, z1, top)
                : upright(x0, side == 3 ? z1 : z0, x1, side == 3 ? z1 : z0, top);
            const unsigned light = side >= 2;
            const sat_fx16_t away = SAT_MAX(sat_fx16_abs((quad.v[0].x + quad.v[1].x)/2 - player->at.x),
                                            sat_fx16_abs((quad.v[0].z + quad.v[1].z)/2 - player->at.z));
            if (away > SAT_FX16(3.5)) {
                submit(&quad, crate ? &crate_side : &panels[light], SCENERY);
                continue;
            }
            const int count = crate ? CRATE_STRIPS : STRIPS;
            const sat_fx16_t step_x = (quad.v[1].x - quad.v[0].x)/count, step_z = (quad.v[1].z - quad.v[0].z)/count;
            for (int strip = 0; strip < count; ++strip) {
                const sat_fx16_t x = quad.v[0].x + strip*step_x, z = quad.v[0].z + strip*step_z;
                const sat_quad3_t part = upright(x, z, x + step_x, z + step_z, top);
                submit(&part, crate ? &crate_strips[strip] : &strips[light][strip], SCENERY);
            }
        }
    }
}

/* Everything about a mesh that stays the same is checked and prepared once. */
typedef struct {
    sat_scene3d_instance_binding_t binding;
    sat_scene3d_material_programs_t programs;
    sat_scene3d_material_program_t compiled[12];
} Ready;

static void make_ready(sat_scene3d_instance_t *instance, Ready *ready)
{
    sat_example_must(sat_scene3d_instance_binding_init(&ready->binding, instance->mesh, instance->materials,
                                                       instance->material_count, instance->face_materials));
    sat_example_must(sat_scene3d_material_programs_init(&ready->programs, instance->materials, instance->material_count,
                                                        ready->compiled, sizeof(ready->compiled)/sizeof(ready->compiled[0])));
    ready->binding.programs = &ready->programs;
    instance->validated_binding = &ready->binding;
}

/* ---- the players -------------------------------------------------------- */

enum { PARTS = 7, BODY_FACES = PARTS*6, TONES = 3, PAINTS = 4 };
static sat_mesh_t body;
static uint16_t body_paint[BODY_FACES];
static sat_scene3d_material_t body_colors[PLAYERS][PAINTS*TONES];
static sat_mat4_t body_place;
static sat_scene3d_instance_t bodies[PLAYERS];

static unsigned tone_of(const sat_mesh_t *mesh, unsigned face)
{
    const sat_vec3_t light = {SAT_FX16(.42), SAT_FX16(.8), SAT_FX16(.42)};
    const sat_vec3_t *a = &mesh->vertices[mesh->indices[face*4]], *b = &mesh->vertices[mesh->indices[face*4 + 1]],
                     *c = &mesh->vertices[mesh->indices[face*4 + 2]];
    sat_vec3_t u, v, normal;
    sat_vec3_sub(&u, b, a);
    sat_vec3_sub(&v, c, a);
    sat_vec3_cross(&normal, &u, &v);
    sat_vec3_normalize(&normal, &normal);
    const sat_fx16_t lit = sat_fx16_abs(sat_vec3_dot(&normal, &light));
    return lit > SAT_FX16(.6) ? 2 : normal.x ? 1 : 0;
}

static void init_body(void)
{
    enum { ARMOR, CLOTH, VISOR, METAL };
    static const struct { sat_vec3_t middle; sat_fx16_t half[3]; uint8_t paint; } parts[PARTS] = {
        {{-SAT_FX16(.25), SAT_FX16(.4), 0}, {SAT_FX16(.18), SAT_FX16(.4), SAT_FX16(.2)}, CLOTH},
        {{SAT_FX16(.25), SAT_FX16(.4), 0}, {SAT_FX16(.18), SAT_FX16(.4), SAT_FX16(.2)}, CLOTH},
        {{0, SAT_FX16(1.15), 0}, {SAT_FX16(.5), SAT_FX16(.36), SAT_FX16(.28)}, ARMOR},
        {{0, SAT_FX16(1.8), 0}, {SAT_FX16(.25), SAT_FX16(.26), SAT_FX16(.25)}, ARMOR},
        {{0, SAT_FX16(1.84), -SAT_FX16(.26)}, {SAT_FX16(.2), SAT_FX16(.09), SAT_FX16(.04)}, VISOR},
        {{SAT_FX16(.6), SAT_FX16(1.2), -SAT_FX16(.1)}, {SAT_FX16(.13), SAT_FX16(.14), SAT_FX16(.4)}, CLOTH},
        {{SAT_FX16(.55), SAT_FX16(1.3), -SAT_FX16(.7)}, {SAT_FX16(.08), SAT_FX16(.1), SAT_FX16(.5)}, METAL}
    };
    static const uint16_t base[PLAYERS][PAINTS] = {
        {SAT_RGB555(6,16,31), SAT_RGB555(7,9,14), SAT_RGB555(18,31,31), SAT_RGB555(18,19,21)},
        {SAT_RGB555(31,13,4), SAT_RGB555(13,8,7), SAT_RGB555(31,30,16), SAT_RGB555(18,19,21)}
    };
    static sat_vec3_t vertices[PARTS*8], box_vertices[24];
    static uint16_t indices[BODY_FACES*4], box_indices[24];
    sat_mesh_t box;
    sat_example_must(sat_mesh_init(&body, vertices, PARTS*8, indices, BODY_FACES));
    sat_example_must(sat_mesh_init(&box, box_vertices, 24, box_indices, 6));
    for (unsigned part = 0; part < PARTS; ++part) {
        uint16_t at[24];
        sat_example_must(sat_mesh_build_box(&box, &parts[part].middle, parts[part].half[0], parts[part].half[1],
                                            parts[part].half[2]));
        for (unsigned i = 0; i < box.vertex_count; ++i)
            sat_example_must(sat_mesh_add_vertex(&body, box.vertices[i].x, box.vertices[i].y, box.vertices[i].z, &at[i]));
        for (unsigned i = 0; i < box.face_count; ++i) {
            const uint16_t *corner = &box.indices[i*4];
            body_paint[body.face_count] = parts[part].paint*TONES + tone_of(&box, i);
            sat_example_must(sat_mesh_add_face(&body, at[corner[0]], at[corner[1]], at[corner[2]], at[corner[3]]));
        }
    }
    for (unsigned team = 0; team < PLAYERS; ++team) {
        for (unsigned i = 0; i < PAINTS*TONES; ++i)
            body_colors[team][i] = paint(sat_shade_rgb555(base[team][i/TONES], SAT_FX16(.55) + i%TONES*SAT_FX16(.22)));
        static Ready ready[PLAYERS];
        bodies[team] = (sat_scene3d_instance_t){
            .mesh = &body, .materials = body_colors[team], .material_count = PAINTS*TONES,
            .face_materials = body_paint, .world = &body_place, .pass = SCENERY,
            .cull_backfaces = SAT_SCENE3D_CULL_SCREEN
        };
        make_ready(&bodies[team], &ready[team]);
    }
}

static void draw_rival(const Player *rival, unsigned team)
{
    if (rival->down) return;
    sat_fx16_t x, z;
    game_forward(rival->yaw, &x, &z);
    body_place = (sat_mat4_t){{
        -z, 0, -x, rival->at.x,
        0, SAT_FX16_ONE, 0, 0,
        x, 0, -z, rival->at.z,
        0, 0, 0, SAT_FX16_ONE
    }};
    sat_example_must(sat_scene_submit_instance(&scene, &bodies[team], SAT_SCENE3D_SLOT_INHERIT, screen, world));
}

static void draw_spark(const Player *shooter, const Player *viewer)
{
    if (!shooter->flash) return;
    sat_fx16_t x, z;
    game_forward(viewer->yaw, &x, &z);
    const sat_vec3_t *at = &shooter->spark;
    /* One on the viewer would cover the view; the red frame tells of it. */
    const sat_fx16_t away = sat_fx16_mul(at->x - viewer->at.x, x) + sat_fx16_mul(at->z - viewer->at.z, z);
    if (away < SAT_FX16(1.2)) return;
    const sat_fx16_t size = SAT_MIN(SAT_FX16(.07)*shooter->flash, away/16);
    const sat_fx16_t dx = sat_fx16_mul(-z, size), dz = sat_fx16_mul(x, size);
    const sat_quad3_t quad = {{
        {at->x - dx, at->y, at->z - dz}, {at->x, at->y + size, at->z},
        {at->x + dx, at->y, at->z + dz}, {at->x, at->y - size, at->z}
    }};
    submit(&quad, &spark_ink, ACTORS);
}

/* ---- extra faces -------------------------------------------------------- */

enum { SEGMENTS = 12, RINGS = 8, BALL_FACES = SEGMENTS*RINGS, LOADS = 4, MOST_BALLS = 6 };
enum { BALL_VERTICES = (SEGMENTS + 1)*(RINGS + 1), TIMEOUT = 60000 };
static const uint8_t loads[LOADS] = {0, 2, 4, MOST_BALLS};
static unsigned load;
static sat_scene3d_instance_t balls[MOST_BALLS];
static sat_mat4_t ball_places[MOST_BALLS];
/* The second SH-2 prepares the balls while the first one does the rest. */
static sat_scene3d_prepare_batch_t batches[LOADS];
static sat_parallel_handle_t handle;
static int second_cpu;

static void init_ball(void)
{
    static sat_mesh_t mesh;
    static sat_vec3_t vertices[BALL_VERTICES];
    static uint16_t indices[BALL_FACES*4], colors_of[BALL_FACES];
    static sat_scene3d_material_t tones[6];
    const sat_vec3_t origin = {0};
    sat_example_must(sat_mesh_init(&mesh, vertices, BALL_VERTICES, indices, BALL_FACES));
    sat_example_must(sat_mesh_build_sphere(&mesh, &origin, SAT_FX16(.8), SEGMENTS, RINGS));
    for (unsigned i = 0; i < mesh.face_count; ++i) colors_of[i] = (i/SEGMENTS + i%2) % 6;
    for (unsigned i = 0; i < 6; ++i) tones[i] = paint(SAT_RGB555(12 + 3*i, 8 + 2*i, 20 + 2*i));
    static Ready ready;
    for (unsigned i = 0; i < MOST_BALLS; ++i) {
        balls[i] = (sat_scene3d_instance_t){
            .mesh = &mesh, .materials = tones, .material_count = 6, .face_materials = colors_of,
            .world = &ball_places[i], .pass = ACTORS, .cull_backfaces = SAT_SCENE3D_CULL_SCREEN
        };
        if (!i) make_ready(&balls[0], &ready);
        balls[i].validated_binding = &ready.binding;
    }

    static sat_projected_vertex_t ball_screen[MOST_BALLS][BALL_VERTICES];
    static sat_vec3_t ball_world[MOST_BALLS][BALL_VERTICES];
    static sat_scene3d_prepare_item_t items[MOST_BALLS];
    static uint32_t ball_keys[MOST_BALLS*BALL_FACES];
    const sat_parallel_config_t config = {SAT_PARALLEL_AUTO, 0, 0, 0, TIMEOUT};
    sat_example_must(sat_scene3d_prepare_parallel_register());
    if (sat_parallel_init(&config) != SAT_OK || !sat_parallel_slave_available()) return;
    sat_example_must(sat_scene3d_faces_use_projected_indices(&scene.faces, slots, FACES));
    for (unsigned i = 0; i < MOST_BALLS; ++i)
        items[i] = (sat_scene3d_prepare_item_t){&balls[i], ball_screen[i], ball_world[i], SAT_SCENE3D_SLOT_INHERIT, 0, 0};
    for (unsigned i = 1; i < LOADS; ++i) {
        sat_example_must(sat_scene3d_prepare_batch_init(&batches[i], items, loads[i], faces, ball_keys,
                                                        loads[i]*BALL_FACES));
        batches[i].dispatch = SAT_SCENE3D_PREPARE_DISPATCH_RUNTIME;
    }
    second_cpu = 1;
}

/* Balls in front of the camera, to add the same work to every view. */
static void begin_load(const Player *player)
{
    if (!load) return;
    sat_fx16_t x, z;
    game_forward(player->yaw, &x, &z);
    for (int i = 0; i < loads[load]; ++i) {
        const int across = 2*i - loads[load] + 1;
        sat_example_must(sat_mat4_identity(&ball_places[i]));
        ball_places[i].m[3] = player->at.x + 8*x - across*z;
        ball_places[i].m[7] = SAT_FX16(2.3);
        ball_places[i].m[11] = player->at.z + 8*z + across*x;
        if (!second_cpu)
            sat_example_must(sat_scene_submit_instance(&scene, &balls[i], SAT_SCENE3D_SLOT_INHERIT, screen, world));
    }
    if (!second_cpu) return;
    sat_example_must(sat_scene3d_faces_reserve_batch(&scene.faces, &batches[load]));
    sat_example_must(sat_scene_prepare_batch_async(&scene, &batches[load], &handle));
}

static void end_load(void)
{
    if (!load || !second_cpu) return;
    sat_example_must(sat_parallel_wait(handle, TIMEOUT));
    sat_example_must(sat_scene_merge_prepared_batch(&scene, &batches[load], handle));
    sat_example_must(sat_scene_prepare_batch_release(&scene, &batches[load], handle));
}

/* ---- floor and sky (VDP2) ----------------------------------------------- */

/* Bank A0 holds the tables, bank B0 the picture of the floor. */
enum {
    PARAMS = 0x00000, PARAMS_STRIDE = 0x100, COEFFICIENTS = 0x00400, COEFFICIENTS_STRIDE = 0x400,
    SKY = 0x01000, SKY_STRIDE = 0x200, FLOOR = 0x40000, FLOOR_WIDTH = 512, FLOOR_LINES = 256, FLOOR_PALETTE = 1
};
static unsigned next_params;
static int split = 1;

static sat_vdp2_floor_t floor_plane = {
    .width = WIDE, .height = HEIGHT, .density = SAT_FX16(32), .period = SAT_FX16(FLOOR_WIDTH)
};

static void floor_from(const Player *player, int horizon, unsigned focal, sat_vdp2_rotation_params_t *params,
                       uint32_t *coefficients)
{
    const sat_vdp2_yaw_camera_t camera = {
        .eye = {player->at.x, EYE_HEIGHT, player->at.z}, .yaw = player->yaw, .horizon = horizon, .focal = focal
    };
    sat_example_must(sat_vdp2_floor_from_yaw(&floor_plane, &camera, params, coefficients));
}

static void init_floor(void)
{
    static const uint16_t tiles[] = {
        0, SAT_RGB555(9,11,13), SAT_RGB555(10,12,14), SAT_RGB555(11,13,15),
        SAT_RGB555(5,6,8), SAT_RGB555(14,16,17), SAT_RGB555(6,19,21)
    };
    uint16_t row[FLOOR_WIDTH/2];
    for (unsigned y = 0; y < FLOOR_LINES; ++y) {
        for (unsigned x = 0; x < FLOOR_WIDTH; ++x) {
            /* Slabs of two units, a lit stud where four cells meet. */
            const unsigned u = x%64, v = y%64, stud = (x + 4)%128 < 8 && (y + 4)%128 < 8;
            const unsigned dot = stud ? 6 : u == 0 || v == 0 ? 4 : u == 1 || v == 1 ? 5
                               : 1 + noise(x/4, y/4)%8/3;
            row[x/2] = x%2 ? row[x/2] | dot : dot << 8;
        }
        sat_example_must(sat_vdp2_vram_write_words((FLOOR + y*FLOOR_WIDTH)/2, row, FLOOR_WIDTH/2));
    }
    sat_example_must(sat_vdp2_palette_upload(tiles, sizeof(tiles)/sizeof(tiles[0]), FLOOR_PALETTE*256));

    /* A camera that never tilts keeps its scale on each line: one table for two
       views and one for a single view, written once. */
    static uint32_t table[2][HEIGHT];
    sat_vdp2_rotation_params_t unused;
    floor_from(&game.players[0], HEIGHT/2, FOCAL_FULL, &unused, table[0]);
    floor_from(&game.players[0], HALF/2, FOCAL_HALF, &unused, table[1]);
    for (unsigned y = 0; y < HALF; ++y) table[1][HALF + y] = table[1][y];
    for (unsigned two = 0; two < 2; ++two) {
        sat_example_must(sat_vdp2_rotation_write_coefficients(COEFFICIENTS + two*COEFFICIENTS_STRIDE, table[two], HEIGHT));
    }

    sat_vdp2_rotation_bitmap_config_t config;
    sat_vdp2_rotation_bitmap_config_default(&config);
    config.palette = FLOOR_PALETTE;
    config.parameter_mode = SAT_VDP2_ROTATION_PARAMETER_WINDOW;
    config.coefficients_a.enabled = config.coefficients_b.enabled = 1;
    config.bitmap_address = FLOOR;
    config.table_address = PARAMS;
    sat_example_must(sat_vdp2_rotation_bitmap_configure(&config));
    const sat_vdp2_window_rect_t lower = {0, HALF, WIDTH - 1, HEIGHT - 1};
    sat_example_must(sat_vdp2_window_set_rect(0, &lower));
    sat_example_must(sat_vdp2_rotation_window_set(SAT_VDP2_WINDOW_AREA_INSIDE, SAT_VDP2_WINDOW_AREA_OFF, 0));
}

static void draw_floor(void)
{
    /* With one view both sets hold the same camera. */
    sat_vdp2_rotation_params_t sets[PLAYERS];
    for (unsigned i = 0; i < PLAYERS; ++i) {
        floor_from(&game.players[split ? i : 0], split ? HALF/2 + i*HALF : HEIGHT/2,
                   split ? FOCAL_HALF : FOCAL_FULL, &sets[i], 0);
        sets[i].coefficient_address = COEFFICIENTS + split*COEFFICIENTS_STRIDE;
    }
    sat_example_must(sat_vdp2_rotation_write_params(PARAMS + next_params*PARAMS_STRIDE, &sets[0], &sets[1]));
    next_params ^= 1;
}

static void show_sky(void)
{
    uint16_t sky[HEIGHT];
    const int lines = split ? HALF : HEIGHT;
    for (int y = 0; y < HEIGHT; ++y) {
        const int down = SAT_MIN(y%lines*32/(lines/2), 31);
        sky[y] = SAT_RGB555(2 + down*20/31, 3 + down*10/31, 11 + down*6/31);
    }
    sat_example_must(sat_vdp2_back_screen_set_lines(SKY + split*SKY_STRIDE, sky, HEIGHT));
}

/* ---- picture on top ----------------------------------------------------- */

static sat_ascii_font_t font;
enum { DARK, LIGHT, RED, GOLD, STEEL, IRON, GLOVE, FLAME, TEAMS, INKS = TEAMS + PLAYERS };
static uint16_t inks[INKS];
static sat_scene_stats_t stats[PLAYERS];
static unsigned fps;

static void init_inks(void)
{
    static const uint16_t rgb[INKS] = {
        SAT_RGB555(2,3,6), SAT_RGB555(29,30,31), SAT_RGB555(29,4,4), SAT_RGB555(31,25,6), SAT_RGB555(16,18,21),
        SAT_RGB555(8,9,11), SAT_RGB555(10,8,6), SAT_RGB555(31,24,8), SAT_RGB555(6,16,31), SAT_RGB555(31,13,4)
    };
    for (unsigned i = 0; i < INKS; ++i) inks[i] = ink(rgb[i]);
}

static void box(int x, int y, int width, int height, unsigned color)
{
    sat_example_must(sat_draw_rect_screen(x*2, y, width*2, height, inks[color]));
}

static void text(const char *string, int x, int y)
{
    for (; *string; ++string, x += 8)
        if (*string > ' ')
            sat_example_must(sat_draw_sprite_scaled_screen(&font.glyphs[*string - ' '], x*2 + 8, y + 4, 16, 8, 0));
}

static void number(const char *label, unsigned value, int x, int y)
{
    char string[32];
    sat_example_must(sat_fmt_label_u32(label, value, string, sizeof(string), 0));
    text(string, x, y);
}

/* A four-cornered shape around x = middle, standing on line `bottom`. */
static void shape(int middle, int bottom, const int8_t at[8], unsigned color)
{
    sat_quad2_t quad;
    for (unsigned i = 0; i < 4; ++i) {
        quad.x[i] = (middle + at[i*2])*2 - WIDTH/2;
        quad.y[i] = SAT_MIN(bottom + at[i*2 + 1], bottom) - HEIGHT/2;
    }
    sat_example_must(sat_draw_quad2_polygon(&quad, inks[color]));
}

static void draw_gun(const Player *player, int middle, int bottom)
{
    /* Top left, top right, bottom right, bottom left. */
    static const int8_t flame[8] = {18,-52, 32,-52, 29,-34, 20,-34}, barrel[8] = {21,-38, 29,-38, 36,-12, 22,-12},
        sight[8] = {23,-41, 27,-41, 28,-36, 23,-36}, body_shape[8] = {20,-20, 36,-20, 48,0, 24,0},
        glove[8] = {16,-11, 27,-13, 34,0, 14,0};
    /* The gun kicks back with the flash. */
    const int kick = player->flash;
    bottom -= 1;
    if (player->flash > 2) shape(middle + kick, bottom, flame, FLAME);
    shape(middle + kick, bottom, sight, DARK);
    shape(middle + kick, bottom, barrel, STEEL);
    shape(middle + kick, bottom, body_shape, IRON);
    shape(middle + kick, bottom, glove, GLOVE);
}

static void draw_status(unsigned index, int top, int height)
{
    const Player *player = &game.players[index];
    const int middle = WIDE/2, center = top + height/2, bottom = top + height;
    if (!player->down) {
        draw_gun(player, middle, bottom);
        box(middle - 6, center, 4, 1, LIGHT);
        box(middle + 2, center, 4, 1, LIGHT);
        box(middle, center - 5, 1, 4, LIGHT);
        box(middle, center + 2, 1, 4, LIGHT);
    }
    if (player->hurt || player->down) {
        box(0, top, WIDE, 3, RED);
        box(0, bottom - 3, WIDE, 3, RED);
        box(0, top, 3, height, RED);
        box(WIDE - 3, top, 3, height, RED);
    }
    box(8, bottom - 17, 78, 12, DARK);
    box(8, bottom - 17, 3, 12, TEAMS + index);
    for (int i = 0; i < player->health; ++i) box(15 + i*13, bottom - 14, 10, 6, player->health > 1 ? TEAMS + index : RED);
    number("", player->score, 66, bottom - 15);
    if (game.over) text(game.winner == index ? "YOU WIN" : "YOU LOSE", middle - 30, center - 20);
    else if (player->down) text("HIT! WAIT...", middle - 48, center - 20);
}

static void draw_overlay(int bot)
{
    const int height = split ? HALF : HEIGHT;
    for (int i = 0; i <= split; ++i) {
        draw_status(i, i*HALF, height);
        number("F", stats[i].flushed_faces, 236, i*HALF + 4);
        number("C", stats[i].world_commands, 280, i*HALF + 4);
    }
    number("FPS ", fps, 8, 4);
    if (load) number("LOAD ", loads[load]*BALL_FACES, 72, 4);
    if (bot && split) text("CPU", 290, HEIGHT - 15);
    if (split) box(0, HALF - 1, WIDE, 2, DARK);
}

/* ---- frame -------------------------------------------------------------- */

static void draw_view(unsigned index)
{
    const Player *player = &game.players[index];
    const sat_scene_view_t view = {0, split ? index*HALF : 0, WIDTH, split ? HALF : HEIGHT};
    sat_fx16_t x, z;
    game_forward(player->yaw, &x, &z);
    const sat_vec3_t eye = {player->at.x, EYE_HEIGHT, player->at.z}, up = {0, SAT_FX16_ONE, 0};
    const sat_vec3_t target = {eye.x + 16*x, eye.y, eye.z + 16*z};
    sat_camera3d_t camera;
    sat_example_must(sat_camera3d_init(&camera, &eye, &target, &up, split ? FOV_HALF : FOV_FULL,
                                       SAT_FX16(WIDE)/view.height, NEAR, FAR));
    sat_example_must(sat_scene_begin_view(&scene, &camera, NEAR, &view, OVERLAY));
    begin_load(player);
    draw_map(player, split ? FOCAL_HALF : FOCAL_FULL);
    draw_rival(&game.players[index ^ 1], index ^ 1);
    for (unsigned i = 0; i < PLAYERS; ++i) draw_spark(&game.players[i], player);
    end_load();
    /* Every texture stays where it is for the whole run. */
    sat_example_must(sat_scene_flush_trusted(&scene));
    sat_example_must(sat_scene_stats(&scene, &stats[index]));
}

static Orders read_orders(const sat_pad_state_t *pad)
{
    const uint16_t held = pad->held;
    return (Orders){
        .ahead = (!!(held & SAT_PAD_UP) - !!(held & SAT_PAD_DOWN))*SAT_FX16_ONE,
        .side = (!!(held & SAT_PAD_R) - !!(held & SAT_PAD_L))*SAT_FX16_ONE,
        .turn = (!!(held & SAT_PAD_LEFT) - !!(held & SAT_PAD_RIGHT))*SAT_FX16_ONE,
        .fire = !!(held & (SAT_PAD_A | SAT_PAD_B | SAT_PAD_C))
    };
}

int main(void)
{
    const sat_video_config_t video = {WIDTH, HEIGHT, SAT_VIDEO_AUTO, 0};
    sat_example_must(sat_init(&video));
    sat_example_must(sat_vdp1_set_frame_mode(SAT_VDP1_FRAME_ON_SUBMIT));
    /* First: it clears the palette the other colours are added to. */
    sat_example_must(sat_ascii_font_init_8x8_indexed8(&font, SAT_COLOR_WHITE, SAT_COLOR_BLACK, 0));
    sat_example_must(sat_vdp2_sprite_palette_bank_set(0));
    init_inks();
    init_walls();
    init_body();
    game_start(&game);
    init_floor();
    show_sky();
    sat_example_must(sat_scene_init(&scene, faces, keys, order, FACES));
    sat_example_must(sat_scene3d_faces_use_projected_storage(&scene.faces, projected, FACES));
    init_ball();
    sat_example_must(sat_vdp1_set_swap_commits_vdp2(1));

    sat_step_clock_t clock;
    sat_step_clock_init(&clock);
    uint32_t second = sat_time_ms();
    unsigned frames = 0;
    int bot = 1;
    for (;;) {
        sat_pad_state_t pads[PLAYERS] = {0};
        if (!sat_irq_active()) sat_example_must(sat_wait_vblank());
        sat_example_must(sat_begin_frame());
        sat_example_must(sat_input_poll());
        for (unsigned i = 0; i < PLAYERS; ++i) (void)sat_pad_tap_state(i, 0, &pads[i]);
        const uint16_t pressed = pads[0].pressed | pads[1].pressed;
        if (pressed & SAT_PAD_START) game_start(&game);
        if (pressed & SAT_PAD_X) load = (load + 1) % LOADS;
        if (pressed & SAT_PAD_Y) {
            split = !split;
            show_sky();
        }
        if (pads[1].pressed) bot = 0;
        if (!pads[1].connected) bot = 1;
        for (unsigned ticks = sat_step_clock_steps(&clock, 8); ticks; --ticks) {
            const Orders orders[PLAYERS] = {
                read_orders(&pads[0]), bot ? game_bot(&game, 1) : read_orders(&pads[1])
            };
            game_tick(&game, orders);
        }
        for (int i = 0; i <= split; ++i) draw_view(i);
        sat_example_must(sat_vdp1_overlay_begin());
        draw_overlay(bot);
        /* Let the last swap take its table before writing the other one. */
        sat_example_must(sat_vdp1_wait_swap_requested());
        draw_floor();
        sat_example_must(sat_end_frame());

        ++frames;
        const uint32_t now = sat_time_ms();
        if (now - second >= 1000) {
            fps = (frames*1000 + (now - second)/2)/(now - second);
            second = now;
            frames = 0;
        }
    }
}
