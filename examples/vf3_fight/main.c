/* Akira and Wolf over the VF3 Lion stage, moved by the game's own motion clips.
 *
 * Every vertex hangs from one of the 18 bones the retail pose solver drives,
 * and every face is a VDP1 quad with its own small texture and Gouraud table.
 * The arena costs the CPU nothing per dot: RBG0 draws the platform in
 * perspective below the horizon and the ceiling above it, and NBG0 scrolls a full turn of the hall behind it, while the
 * camera orbits to keep both fighters side by side.
 *
 * X switches between 704x448 and 320x224. In 704x448 a dot is a code of one
 * 256-colour palette and cannot be Gouraud shaded: every face has LIGHTS
 * tables of codes, and takes the one that fits its light.
 *
 * Each side's fighter is a file of its own (P1.BIN, P2.BIN: fighter_data.h),
 * loaded into Low Work RAM once; prepare.py chooses who they are. */
#include <saturn/saturn.h>
#include <saturn/model3d.h>
#include <saturn/scene3d_faces.h>
#include <saturn/audio.h>
#include <saturn/cd_mount.h>
#include <saturn/cdda.h>
#include <saturn/loader.h>
#include <saturn/hud.h>

#include "../common/example_util.h"
#include "fighter_data.h"
#include "generated/fighter.h"
#include "generated/stage.h"

enum {
    WIDTH = 320, HEIGHT = 224,                  /* the picture, in any mode's units */
    FOCAL = 326, HORIZON = 120,                 /* as in prepare.py */
    /* VDP1 coordinates have their origin in the middle of the screen. */
    DRAW_Y = HORIZON - HEIGHT / 2,
    OFF_SCREEN = 1023 - 704 / 2,
    ONE = 65536,
    PANORAMA_WIDTH = PANORAMA_COLUMNS * 8,
    /* VDP2 VRAM, one bank each: RBG0 owns the first two. The panorama's name
     * pages are only shown down to row 28, so the tables sit below that. */
    FLOOR_CHARS = 0x00000, FLOOR_NAMES = 0x20000, BLANK_FLOOR = 0x24000,
    CEILING_NAMES = 0x25000,
    PANORAMA_CHARS = 0x40000, PANORAMA_NAMES = 0x60000,
    /* 16-colour palettes; the HUD's font owns the first. */
    PANORAMA_PALETTE = 16, FLOOR_PALETTE = 32, CEILING_PALETTE = 33,
    HIRES_BANK = 3, LIGHTS = 6,                 /* 256-colour bank; tables a face */
    COEFFICIENTS = 0x62000, PARAMS = 0x63000,
    PUNCH_AT = 10, KICK_AT = 15,                /* ticks into the clip */
};
#define METRES(cm) ((int32_t)((cm) * 65536 / 100))
#define NEAREST METRES(300)
#define FARTHEST_GAP METRES(500)
#define EYE METRES(85)
#define CEILING METRES(360)                 /* above the eye */

/* 704 dots cover what 352 do, a little wider than 320 on screen: the scale
 * keeps the 320 x 224 framing. */
static const struct { uint16_t width, height; int32_t across, down; } modes[] = {
    {704, 448, ONE * 11 / 5, 2 * ONE}, {320, 224, ONE, ONE},
};
static unsigned mode;
static int hires(void) { return modes[mode].height == 448; }

typedef struct {
    int32_t x, z;               /* ring position, metres */
    int32_t dx, dz;             /* unit vector towards the opponent */
    unsigned clip, tick;
    int side;                   /* sidestep direction */
    int backwards;              /* walking away: the walk clip runs reversed */
    int who;                    /* which of `cast`: the port */
} fighter_t;

/* The two files, whole, and where their parts are. */
static uint8_t store[2][((P1_BYTES > P2_BYTES ? P1_BYTES : P2_BYTES) + 2047u) & ~2047u]
    __attribute__((section(".wram_l"), aligned(4)));
static fighter_data_t cast[2];
/* What is read every frame, copied to High Work RAM: Low is several times
 * slower to read. The texels and the clips' 864 bytes a frame stay where they are. */
static struct {
    sat_vec3_t vertices[MAX_VERTICES], fine_vertices[MAX_VERTICES];
    int16_t normals[MAX_VERTICES][3];
    uint16_t indices[MAX_FACES * 4];
    uint8_t bones[MAX_VERTICES], two_sided[MAX_FACES];
    int8_t behind[MAX_VERTICES], fine_behind[MAX_VERTICES];
} hot[2];

static sat_vdp1_texture_t textures[2][MAX_FACES];
/* One block, so the Master can drop its stale copy of what the Slave wrote. */
static struct {
    sat_projected_vertex_t screen[2][MAX_VERTICES];         /* w is the view depth */
    uint16_t shade[2][MAX_VERTICES];                        /* 704 x 448: the grey alone */
    sat_scene3d_material_program_t programs[2][MAX_FACES];
} posed;
/* 704 x 448: CMDCOLR of each face's first table; LIGHTS tables in a row. */
static uint16_t face_tables[2][MAX_FACES];
/* The camera, and both fighters as it sees them. */
static struct {
    int32_t cosine, sine;       /* right is (cos, -sin), forward (sin, cos) */
    int32_t distance;
    struct { int32_t x, z, dx, dz; } placed[2];
} view = {-ONE, 0, NEAREST, {{0, 0, 0, 0}, {0, 0, 0, 0}}};
static unsigned pose_buffer;

/* The library's painter: one queue for both fighters, so they can cross in
 * depth. Every face is a compiled material with its own Gouraud table in VDP1
 * VRAM, in two copies so the VDP1 never reads one being rewritten. */
enum { FACES = 2 * MAX_FACES };
static sat_scene3d_faces_t queue;
static sat_scene3d_face_t cold_faces[FACES] __attribute__((section(".wram_l")));
static sat_scene3d_projected_face_t queued[FACES];
static uint32_t keys[FACES];
static uint16_t order[FACES];
static sat_scene3d_material_t materials[2][MAX_FACES] __attribute__((section(".wram_l")));
static sat_scene3d_material_programs_t compiled[2];
static sat_mesh_t meshes[2];
static sat_scene3d_instance_binding_t bindings[2];
static sat_scene3d_instance_t instances[2];
static uint16_t corner_offsets[2][MAX_FACES * 4];
static uint16_t face_materials[MAX_FACES];                  /* face n: material n */
static uint16_t table_address[2][2][MAX_FACES];
static volatile uint32_t* tables[2][2];
static uint32_t random_state = 0x2545F491u;

static unsigned clip_frames(const fighter_t* f) { return (unsigned)cast[f->who].header->clip_frames[f->clip]; }
static unsigned clip_ticks(const fighter_t* f) { return clip_frames(f) * 2u; }

static void play(fighter_t* f, unsigned clip) {
    if (f->clip != clip) { f->clip = clip; f->tick = 0; }
}

static int busy(const fighter_t* f) {
    return f->clip == CLIP_PUNCH || f->clip == CLIP_KICK || f->clip == CLIP_HIT ||
           f->clip == CLIP_STEP_IN || f->clip == CLIP_STEP_OUT;
}

static int faces_right(const fighter_t* f) {
    return sat_fx16_mul(f->dx, view.cosine) - sat_fx16_mul(f->dz, view.sine) >= 0;
}

/* Keys are relative to the screen; CPU control builds the same mask. */
static void control(fighter_t* f, uint16_t held, uint16_t pressed) {
    if (busy(f)) return;
    const uint16_t toward = faces_right(f) ? SAT_PAD_RIGHT : SAT_PAD_LEFT;
    const uint16_t away = faces_right(f) ? SAT_PAD_LEFT : SAT_PAD_RIGHT;
    if (pressed & SAT_PAD_A) play(f, CLIP_PUNCH);
    else if (pressed & SAT_PAD_B) play(f, CLIP_KICK);
    else if (held & SAT_PAD_C) play(f, CLIP_GUARD);
    else if (pressed & (SAT_PAD_UP | SAT_PAD_DOWN)) {
        f->side = !(pressed & SAT_PAD_UP) == !faces_right(f) ? 1 : -1;    /* up: into the screen */
        play(f, f->side > 0 ? CLIP_STEP_OUT : CLIP_STEP_IN);
    } else if (held & toward) {
        play(f, CLIP_WALK);
        f->backwards = 0;
        f->x += sat_fx16_mul(f->dx, METRES(2));
        f->z += sat_fx16_mul(f->dz, METRES(2));
    } else if (held & away) {
        play(f, CLIP_WALK);
        f->backwards = 1;
        f->x -= sat_fx16_mul(f->dx, METRES(16) / 10);
        f->z -= sat_fx16_mul(f->dz, METRES(16) / 10);
    } else {
        play(f, CLIP_IDLE);
    }
}

static void cpu(fighter_t* f, int32_t gap) {
    static unsigned wait;
    static uint16_t held;
    uint16_t pressed = 0;
    if (wait == 0) {
        random_state = random_state * 1103515245u + 12345u;
        const unsigned roll = (random_state >> 16) % 8u;
        const uint16_t toward = faces_right(f) ? SAT_PAD_RIGHT : SAT_PAD_LEFT;
        wait = 20u + roll * 4u;
        held = 0;
        if (gap > METRES(150)) held = roll < 6u ? toward : 0;
        else if (roll < 2u) pressed = SAT_PAD_A;
        else if (roll == 2u) pressed = SAT_PAD_B;
        else if (roll == 3u) held = SAT_PAD_C;
        else if (roll == 4u) held = toward ^ (SAT_PAD_LEFT | SAT_PAD_RIGHT);
        else if (roll == 5u) pressed = random_state & 0x100000u ? SAT_PAD_UP : SAT_PAD_DOWN;
    }
    --wait;
    control(f, held, pressed);
}

static void strike(const fighter_t* f, fighter_t* other, int32_t gap) {
    const int punch = f->clip == CLIP_PUNCH && f->tick == PUNCH_AT;
    const int kick = f->clip == CLIP_KICK && f->tick == KICK_AT;
    if ((!punch && !kick) || gap > METRES(punch ? 125 : 160) || other->clip == CLIP_GUARD) return;
    other->clip = CLIP_HIT;
    other->tick = 0;
    other->x += sat_fx16_mul(f->dx, METRES(25));
    other->z += sat_fx16_mul(f->dz, METRES(25));
}

static int32_t clamp(int32_t v, int32_t low, int32_t high) {
    return v < low ? low : v > high ? high : v;
}

/* One 60 Hz step of both fighters; returns the gap between them. */
static int32_t simulate(fighter_t* f, const sat_pad_state_t* first, const sat_pad_state_t* second,
                        uint16_t pressed0, uint16_t pressed1) {
    const int32_t ox = f[1].x - f[0].x, oz = f[1].z - f[0].z;
    const sat_vec3_t offset = {ox, 0, oz};
    int32_t gap = sat_vec3_length(&offset);
    if (gap < METRES(1)) gap = METRES(1);
    f[0].dx = sat_fx16_div(ox, gap);
    f[0].dz = sat_fx16_div(oz, gap);
    f[1].dx = -f[0].dx;
    f[1].dz = -f[0].dz;

    control(&f[0], first->held, pressed0);
    /* The CPU plays the second fighter until someone presses a button there. */
    static int joined;
    if (pressed1) joined = 1;
    if (!second->connected) joined = 0;
    if (joined) control(&f[1], second->held, pressed1);
    else cpu(&f[1], gap);

    for (int i = 0; i < 2; ++i) {
        fighter_t* me = &f[i];
        if (me->clip == CLIP_STEP_IN || me->clip == CLIP_STEP_OUT) {
            me->x -= sat_fx16_mul(me->dz * me->side, METRES(2));
            me->z += sat_fx16_mul(me->dx * me->side, METRES(2));
        }
        strike(me, &f[i ^ 1], gap);
    }
    /* Bodies do not pass through each other, nor leave the camera behind. */
    const int32_t push = gap < METRES(75) ? (METRES(75) - gap) / 2
                       : gap > FARTHEST_GAP ? (FARTHEST_GAP - gap) / 2 : 0;
    for (int i = 0; i < 2 && push; ++i) {
        f[i].x -= sat_fx16_mul(f[i].dx, push);
        f[i].z -= sat_fx16_mul(f[i].dz, push);
    }
    for (int i = 0; i < 2; ++i) {
        fighter_t* me = &f[i];
        me->x = clamp(me->x, -METRES(750), METRES(750));
        me->z = clamp(me->z, -METRES(500), METRES(500));
        if (++me->tick >= clip_ticks(me)) {
            if (busy(me)) me->clip = CLIP_IDLE;
            me->tick = 0;
        }
    }
    return gap;
}

static inline int32_t mul(int32_t a, int32_t b) {
    return (int32_t)(((int64_t)a * b) >> 16);
}

/* Poses, places and projects one fighter as the camera sees it. */
static void transform(const fighter_t* f, int side) {
    const int32_t vx = view.placed[side].x, vz = view.placed[side].z;
    const int32_t dx = view.placed[side].dx, dz = view.placed[side].dz;
    int32_t bones[18][12];
    const fighter_data_t* who = &cast[side];
    const unsigned vertex_count = (unsigned)who->header->vertices;
    const unsigned face_count = (unsigned)who->header->faces;
    const int32_t (*pose)[12] = who->clips[f->clip][
        f->clip == CLIP_WALK && f->backwards ? clip_frames(f) - 1u - f->tick / 2u : f->tick / 2u];
    for (int b = 0; b < 18; ++b) {
        for (int c = 0; c < 12; c += 3) {
            const int32_t x = pose[b][c], z = pose[b][c + 2];
            bones[b][c] = sat_fx16_mul(dx, x) - sat_fx16_mul(dz, z);
            bones[b][c + 1] = pose[b][c + 1];
            bones[b][c + 2] = sat_fx16_mul(dz, x) + sat_fx16_mul(dx, z);
        }
        bones[b][9] += vx;
        bones[b][11] += vz;
    }
    /* The light seen from each bone, so a vertex costs one dot product. */
    static const int32_t light[3] = {22000, 47000, -40000};
    int32_t lit[18][3];
    for (int b = 0; b < 18; ++b) {
        for (int k = 0; k < 3; ++k) {
            const int32_t* axis = &bones[b][k * 3];
            lit[b][k] = sat_fx16_mul(axis[0], light[0]) + sat_fx16_mul(axis[1], light[1]) +
                        sat_fx16_mul(axis[2], light[2]);
        }
    }
    /* The bones carry the mode's scale, so a vertex does not pay for it. */
    const int32_t across = modes[mode].across, down = modes[mode].down;
    const int32_t draw_y = DRAW_Y * (down / ONE), eye = EYE * (down / ONE);
    const int fine = hires();
    if (fine) {
        for (int b = 0; b < 18; ++b)
            for (int c = 0; c < 12; c += 3) {
                bones[b][c] = mul(bones[b][c], across);
                bones[b][c + 1] = mul(bones[b][c + 1], down);
            }
    }
    const sat_vec3_t* vertices = fine ? who->fine_vertices : who->vertices;
    const int8_t* behind = fine ? who->fine_behind : who->behind;
    for (unsigned i = 0; i < vertex_count; ++i) {
        const int16_t* n = who->normals[i];
        const int32_t* l = lit[who->bones[i]];
        /* Normal is 2.14, light 16.16: the dot lands in 2.14 again. */
        const int32_t dot = (n[0] * (l[0] >> 2) + n[1] * (l[1] >> 2) + n[2] * (l[2] >> 2)) >> 14;
        const int grey = clamp(((dot * 13) >> 14) - 6, -8, 2);
        posed.shade[side][i] = fine ? (uint16_t)(2 - grey)
                                    : sat_gouraud_rgb(grey, grey, grey < 0 ? grey + 2 : grey);
        const sat_vec3_t* v = &vertices[i];
        const int32_t* m = bones[who->bones[i]];
        /* One 64-bit sum per row: DMULS.L inline instead of nine calls. */
        const int32_t x = (int32_t)(((int64_t)m[0] * v->x + (int64_t)m[3] * v->y + (int64_t)m[6] * v->z) >> 16) + m[9];
        const int32_t y = (int32_t)(((int64_t)m[1] * v->x + (int64_t)m[4] * v->y + (int64_t)m[7] * v->z) >> 16) + m[10];
        const int32_t z = (int32_t)(((int64_t)m[2] * v->x + (int64_t)m[5] * v->y + (int64_t)m[8] * v->z) >> 16) + m[11];
        const int32_t scale = sat_fx16_div(FOCAL * ONE, z);
        int32_t sx = mul(scale, x) >> 16, sy = draw_y + (mul(scale, eye - y) >> 16);
        /* Well off the screen, a corner stays where a VDP1 command can say it. */
        if ((uint32_t)(sx + OFF_SCREEN) > 2 * OFF_SCREEN) sx = sx < 0 ? -OFF_SCREEN : OFF_SCREEN;
        if ((uint32_t)(sy + OFF_SCREEN) > 2 * OFF_SCREEN) sy = sy < 0 ? -OFF_SCREEN : OFF_SCREEN;
        posed.screen[side][i].x = (int16_t)sx;
        posed.screen[side][i].y = (int16_t)sy;
        posed.screen[side][i].w = z + METRES(behind[i]) / 10;
    }
    const uint16_t* shade = posed.shade[side];
    if (fine) {
        /* Four corners of 0 to 10 steps down pick one of the LIGHTS tables. */
        const uint16_t* k = who->indices;
        for (unsigned f = 0; f < face_count; ++f, k += 4)
            posed.programs[side][f].command[3] = (uint16_t)(
                face_tables[side][f] + ((shade[k[0]] + shade[k[1]] + shade[k[2]] + shade[k[3]] + 4) >> 3) * 4);
        return;
    }
    /* This CPU also writes its fighter's shading, two corners per long word. */
    volatile uint32_t* out = tables[side][pose_buffer];
    for (unsigned k = 0; k < face_count * 4u; k += 2u)
        *out++ = (uint32_t)shade[who->indices[k]] << 16 | shade[who->indices[k + 1u]];
}

/* Range task: each CPU poses one fighter. */
static void transform_range(void* context, uint32_t begin, uint32_t end) {
    for (uint32_t i = begin; i < end; ++i) transform((const fighter_t*)context + i, (int)i);
}

/* 704 x 448: the fighter's colour tables darkened step by step, as codes of
 * the shared palette, and the textures with the head's finer ones. */
static void upload_hires(int side) {
    const fighter_data_t* who = &cast[side];
    const unsigned faces = (unsigned)who->header->faces, luts = (unsigned)who->header->luts;
    const unsigned body = faces - (unsigned)who->header->fine_faces;
    const uint32_t words = luts * LIGHTS * 16u;
    uint32_t offset;
    sat_example_must(sat_vdp1_vram_reserve(words * 2u + 24u, &offset));
    offset = (offset + 31u) & ~31u;
    const uint16_t first = (uint16_t)(offset >> 3);
    volatile uint16_t* out = (volatile uint16_t*)sat_vdp1_vram_address(offset, words * 2u);
    for (unsigned l = 0; l < luts; ++l) {
        const uint16_t* lut = &who->luts[l * 16u];
        for (int light = 0; light < LIGHTS; ++light) {
            const int grey = 2 - 2 * light;
            *out++ = 0;
            for (int i = 1; i < 16; ++i) {
                const int red = clamp((lut[i] & 31) + grey, 0, 31);
                const int green = clamp((lut[i] >> 5 & 31) + grey, 0, 31);
                const int blue = clamp((lut[i] >> 10 & 31) + (grey < 0 ? grey + 2 : grey), 0, 31);
                *out++ = hires_code[blue << 10 | green << 5 | red];
            }
        }
    }
    for (unsigned f = 0; f < faces; ++f) {
        const fighter_texture_t* t = f < body ? &who->textures[f] : &who->fine_textures[f - body];
        face_tables[side][f] = (uint16_t)(first + t->lut * LIGHTS * 4u);
        sat_example_must(sat_tex_upload_lut4_pixels(&textures[side][f], who->file + t->texels,
                                                    t->width, t->height, face_tables[side][f]));
    }
}

static void upload_lores(int side) {
    const fighter_data_t* who = &cast[side];
    uint16_t first = 0;
    for (unsigned l = 0; l < who->header->luts; ++l) {
        uint16_t handle = 0;
        sat_example_must(sat_vdp1_upload_lut(&who->luts[l * 16u], &handle));
        if (l == 0) first = handle;             /* the rest follow back to back */
    }
    for (unsigned f = 0; f < who->header->faces; ++f) {
        const fighter_texture_t* t = &who->textures[f];
        sat_example_must(sat_tex_upload_lut4_pixels(&textures[side][f], who->file + t->texels,
                                                    t->width, t->height, (uint16_t)(first + t->lut * 4u)));
    }
}

static void setup_fighters(void) {
    if (hires()) {
        const uint16_t white = SAT_COLOR_WHITE;
        sat_example_must(sat_vdp2_palette_upload(&white, 1, HIRES_BANK * 256 + 1));
        sat_example_must(sat_vdp2_palette_upload(hires_palette, sizeof hires_palette / sizeof hires_palette[0],
                                                 HIRES_BANK * 256 + HIRES_FIRST));
        sat_example_must(sat_vdp2_sprite_palette_bank_set(HIRES_BANK));
    }
    for (unsigned f = 0; f < MAX_FACES; ++f) face_materials[f] = (uint16_t)f;
    for (int side = 0; side < 2; ++side) {
        const fighter_data_t* who = &cast[side];
        const unsigned faces = (unsigned)who->header->faces;
        if (hires()) upload_hires(side);
        else upload_lores(side);
        for (unsigned f = 0; f < faces; ++f) {
            materials[side][f] = (sat_scene3d_material_t){0};
            materials[side][f].kind = SAT_SCENE3D_INDEXED_TEXTURED;
            materials[side][f].texture = &textures[side][f];
            materials[side][f].color_calc_slot = SAT_INDEXED_SOLID_OPAQUE;
        }
        for (unsigned k = 0; k < faces * 4u; ++k)
            corner_offsets[side][k] = (uint16_t)(who->indices[k] * sizeof(sat_projected_vertex_t));
    }
    for (int side = 0; side < 2 && !hires(); ++side)
        for (int copy = 0; copy < 2; ++copy) {
            const unsigned faces = (unsigned)cast[side].header->faces;
            uint32_t offset;
            sat_example_must(sat_vdp1_vram_reserve(faces * 8u, &offset));
            tables[side][copy] = (volatile uint32_t*)sat_vdp1_vram_address(offset, faces * 8u);
            for (unsigned f = 0; f < faces; ++f)
                table_address[side][copy][f] = (uint16_t)((offset >> 3) + f);
        }
    /* The queue reads no mesh vertex: the fighters arrive already projected. */
    static sat_vec3_t unused[1];
    for (int side = 0; side < 2; ++side) {
        const fighter_data_t* who = &cast[side];
        const uint16_t faces = (uint16_t)who->header->faces;
        sat_mesh_t* mesh = &meshes[side];
        mesh->vertices = unused;
        mesh->indices = (uint16_t*)(uintptr_t)who->indices;
        mesh->vertex_cap = mesh->vertex_count = (uint16_t)who->header->vertices;
        mesh->face_cap = mesh->face_count = faces;
        sat_example_must(sat_scene3d_material_programs_init(&compiled[side], materials[side], faces,
                                                            posed.programs[side], faces));
        sat_example_must(sat_scene3d_instance_binding_init(&bindings[side], mesh, materials[side], faces,
                                                           face_materials));
        bindings[side].programs = &compiled[side];
        sat_scene3d_instance_t* in = &instances[side];
        in->mesh = mesh;
        in->materials = materials[side];
        in->material_count = faces;
        in->face_materials = face_materials;
        in->validated_binding = &bindings[side];
        in->pre_projected = 1;
        in->cull_backfaces = SAT_SCENE3D_CULL_SCREEN;
        in->projected_offsets = corner_offsets[side];
        in->double_sided_faces = who->two_sided;
    }
    sat_example_must(sat_scene3d_faces_init(&queue, cold_faces, keys, order, FACES));
    sat_example_must(sat_scene3d_faces_use_projected_storage(&queue, queued, FACES));
}

static void draw_fighters(void) {
    static const sat_vec3_t eye = {0, 0, 0}, forward = {0, 0, ONE};
    static const sat_mat4_t identity = {{ONE, 0, 0, 0, 0, ONE, 0, 0, 0, 0, ONE, 0, 0, 0, 0, ONE}};
    static sat_vec3_t unused_world[1];
    sat_example_must(sat_scene3d_faces_begin(&queue, &identity, &eye, &forward,
                                             METRES(50), modes[mode].width, modes[mode].height));
    for (int side = 0; side < 2; ++side) {
        instances[side].face_gouraud_first = hires() ? 0 : table_address[side][pose_buffer][0];
        sat_example_must(sat_scene3d_faces_submit_instance(&queue, &instances[side],
            SAT_SCENE3D_SLOT_INHERIT, posed.screen[side], unused_world));
    }
    sat_example_must(sat_scene3d_faces_flush(&queue));
}

static void draw_shadow(int side) {
    const int32_t scale = sat_fx16_div(FOCAL * ONE, view.placed[side].z);
    /* Smaller in 448 lines, where the VDP1 has one field for the whole list. */
    const int32_t size = hires() ? METRES(22) : METRES(45);
    const int32_t wide = sat_fx16_mul(scale, modes[mode].across), high = scale * (modes[mode].down / ONE);
    const int16_t x = (int16_t)(sat_fx16_mul(wide, view.placed[side].x) >> 16);
    const int16_t y = (int16_t)(DRAW_Y * (modes[mode].down / ONE) + (sat_fx16_mul(high, EYE) >> 16));
    const int16_t w = (int16_t)(sat_fx16_mul(wide, size) >> 16);
    const int16_t h = (int16_t)(sat_fx16_mul(high, size) >> 18);
    sat_polygon_cmd_t shadow = {{(int16_t)(x - w), x, (int16_t)(x + w), x},
                                {y, (int16_t)(y - h), y, (int16_t)(y + h)},
                                hires() ? hires_code[0] : 0x8000u, SAT_SPRITE_FLAG_MESH};
    sat_example_must(sat_vdp1_draw_polygon(&shadow));
}

/* Metres from a point to the hall's edge, straight ahead. */
static int32_t to_edge(int32_t x, int32_t z) {
    int32_t best = METRES(4000);
    const int32_t ahead[2] = {view.sine, view.cosine}, at[2] = {x, z};
    const int32_t edge[2] = {METRES(1960), METRES(800)};
    for (int i = 0; i < 2; ++i) {
        const int32_t speed = ahead[i] < 0 ? -ahead[i] : ahead[i];
        const int32_t left = edge[i] - (ahead[i] < 0 ? -at[i] : at[i]);
        if (speed < ONE / 32) continue;
        const int32_t distance = sat_fx16_div(left, speed);
        if (distance < best) best = distance;
    }
    return best < METRES(100) ? METRES(100) : best;
}

/* VF3's camera: it turns until the fighters stand side by side, closes in as
 * they meet and backs off as they part. */
static struct { sat_vdp2_rotation_params_t floor, ceiling; int32_t zoom, x, y; } backdrop;

static void move_camera(const fighter_t* f, unsigned elapsed) {
    static sat_angle16_t yaw = 0x8000u;
    const int32_t ox = f[1].x - f[0].x, oz = f[1].z - f[0].z;
    /* Either side will do: the turn is never more than a quarter. */
    int16_t turn = (int16_t)(sat_atan2_16(-oz, ox) - yaw);
    if (turn > 0x4000 || turn < -0x4000) turn = (int16_t)(turn + 0x8000);
    const sat_vec3_t offset = {ox, 0, oz};
    /* FOCAL * (half the gap + 60 cm) / distance = 152 dots. */
    int32_t wanted = (sat_vec3_length(&offset) / 2 + METRES(60)) / 152 * FOCAL;
    if (wanted < NEAREST) wanted = NEAREST;
    while (elapsed--) {
        yaw = (sat_angle16_t)(yaw + turn / 16);
        turn = (int16_t)(turn - turn / 16);
        view.distance += (wanted - view.distance) / 16;
    }
    view.sine = sat_sin16(yaw);
    view.cosine = sat_cos16(yaw);

    const int32_t middle_x = f[0].x + ox / 2, middle_z = f[0].z + oz / 2;
    for (int i = 0; i < 2; ++i) {
        const int32_t x = f[i].x - middle_x, z = f[i].z - middle_z;
        view.placed[i].x = sat_fx16_mul(x, view.cosine) - sat_fx16_mul(z, view.sine);
        view.placed[i].z = sat_fx16_mul(x, view.sine) + sat_fx16_mul(z, view.cosine) + view.distance;
        view.placed[i].dx = sat_fx16_mul(f[i].dx, view.cosine) - sat_fx16_mul(f[i].dz, view.sine);
        view.placed[i].dz = sat_fx16_mul(f[i].dx, view.sine) + sat_fx16_mul(f[i].dz, view.cosine);
    }

    /* A line's coefficient is its floor dots per screen dot; the ray through
     * a dot is right * (H - centre) + forward * FOCAL. The map holds 64 dots a
     * metre along z and 128 / 3 along x. */
    const int32_t eye_x = middle_x - sat_fx16_mul(view.sine, view.distance);
    const int32_t eye_z = middle_z - sat_fx16_mul(view.cosine, view.distance);
    sat_vdp2_rotation_params_t params = {0};
    params.xst = -WIDTH / 2 * ONE;
    params.yst = FOCAL * ONE;
    params.dx = hires() ? ONE * 10 / 11 : ONE;          /* RBG0 stays 352 dots by 224 lines */
    params.matrix[0] = view.cosine * 2 / 3;
    params.matrix[1] = view.sine * 2 / 3;
    params.matrix[3] = -view.sine;
    params.matrix[4] = view.cosine;
    params.mx = 512 * ONE + eye_x / 3 * 128;
    params.my = 512 * ONE + eye_z * 64;
    params.kx = params.ky = ONE;
    params.coefficient_address = COEFFICIENTS;
    params.coefficient_step = ONE;
    backdrop.floor = params;
    /* The ceiling's map holds 32 dots a metre both ways. */
    params.matrix[0] = view.cosine;
    params.matrix[1] = view.sine;
    params.mx = 1024 * ONE + eye_x * 32;
    params.my = 1024 * ONE + eye_z * 32;
    params.coefficient_address = COEFFICIENTS + HEIGHT * 4;
    backdrop.ceiling = params;
    /* The panorama was drawn from 1.7 m behind the middle of the ring: it
     * grows as the camera nears the hall's edge, so its foot stays on the
     * platform's. */
    int32_t zoom = sat_fx16_div(to_edge(0, 0) + METRES(170), to_edge(eye_x, eye_z));
    zoom = clamp(zoom, ONE, 2 * ONE);
    backdrop.zoom = zoom;
    backdrop.x = (int32_t)yaw * PANORAMA_WIDTH - sat_fx16_div(WIDTH / 2 * ONE, zoom);
    backdrop.y = HORIZON * ONE - sat_fx16_div(HORIZON * ONE, zoom);
}

/* Hands the camera to the VDP2. Only once the previous list's swap has been
 * asked for: the library then shows this with the list about to be submitted,
 * so the floor never moves before the feet on it. */
static void publish_backdrop(void) {
    static unsigned buffer;
    sat_example_must(sat_vdp1_wait_swap_requested());
    buffer ^= 0x100u;
    sat_example_must(sat_vdp2_rotation_write_params(PARAMS + buffer, &backdrop.floor, &backdrop.ceiling));
    sat_example_must(sat_vdp2_layer_set_zoom(SAT_VDP2_NBG0, (uint32_t)mul(backdrop.zoom, modes[mode].across),
                                             (uint32_t)mul(backdrop.zoom, modes[mode].down)));
    sat_example_must(sat_vdp2_layer_set_scroll(SAT_VDP2_NBG0, backdrop.x, backdrop.y));
}

static void write_name(uint32_t address, uint32_t name) {
    const uint16_t words[2] = {(uint16_t)(name >> 16), (uint16_t)name};
    sat_example_must(sat_vdp2_vram_write_words(address / 2, words, 2));
}

static void setup_stage(void) {
    static uint32_t coefficients[HEIGHT * 2];           /* the floor's, the ceiling's */
    sat_example_must(sat_vdp2_vram_write_words(FLOOR_CHARS / 2, floor_dots,
                                               sizeof floor_dots / 2));
    sat_example_must(sat_vdp2_vram_write_words(PANORAMA_CHARS / 2, panorama_dots,
                                               sizeof panorama_dots / 2));
    /* Four pages mirror the one quarter round the ring's middle. */
    for (uint32_t page = 0; page < 4; ++page)
        for (uint32_t i = 0; i < 32 * 32; ++i) {
            const uint32_t x = i % 32, y = i / 32;
            const uint32_t u = page & 1 ? x : 31 - x, v = page & 2 ? y : 31 - y;
            write_name(FLOOR_NAMES + page * 0x1000 + i * 4,
                       (page & 2 ? 0 : 0x80000000u) | (page & 1 ? 0 : 0x40000000u) |
                       FLOOR_PALETTE << 16 | (uint32_t)floor_names[v * 32 + u] * 4);
            /* The ceiling, 24 by 30 m: two panes four times over, then the end. */
            const uint32_t cell = u < 24 && v < 30 ? ceiling_names[(v < 24 ? v % 6 : v - 18) * 24 + u] : 0;
            write_name(CEILING_NAMES + page * 0x1000 + i * 4,
                       (page & 2 ? 0 : 0x80000000u) | (page & 1 ? 0 : 0x40000000u) |
                       (CEILING_PALETTE + (cell >> 15)) << 16 | (cell & 0x7FFFu) * 4);
        }
    for (uint32_t i = 0; i < 32 * 32; ++i) write_name(BLANK_FLOOR + i * 4, 0);
    for (uint32_t i = 0; i < 32 * PANORAMA_COLUMNS; ++i) {
        const uint32_t x = i % PANORAMA_COLUMNS, y = i / PANORAMA_COLUMNS;
        const uint32_t name = y < PANORAMA_ROWS ? panorama_names[i] : 0;
        write_name(PANORAMA_NAMES + x / 64 * 0x4000 + (y * 64 + x % 64) * 4,
                   ((name & 0xFFFF0000u) + (PANORAMA_PALETTE << 16)) | (PANORAMA_CHARS / 32 + (name & 0xFFFFu)));
    }
    sat_example_must(sat_vdp2_palette_upload(floor_palette, 16, FLOOR_PALETTE * 16));
    sat_example_must(sat_vdp2_palette_upload(ceiling_palette, 32, CEILING_PALETTE * 16));
    sat_example_must(sat_vdp2_palette_upload(panorama_palette, 256, PANORAMA_PALETTE * 16));

    sat_vdp2_layer_config_t hall;
    sat_vdp2_layer_config_default(SAT_VDP2_NBG0, &hall);
    hall.pattern_name_words = 2;
    hall.plane_pages_x = 2;
    hall.priority = 4;
    hall.char_bank_mask = SAT_VDP2_BANK_B0;
    for (int i = 0; i < 4; ++i) hall.plane_address[i] = PANORAMA_NAMES + (i & 1) * 0x8000u;

    /* A flagged line shows parameter set B, the ceiling. By the horizon both
     * planes are past their edges, where the hall shows through. */
    for (int y = 0; y < HEIGHT; ++y) {
        const int below = y > HORIZON ? y - HORIZON : 1, above = y < HORIZON ? HORIZON - y : 1;
        coefficients[y] = sat_vdp2_rotation_coefficient(EYE * 64 / below, y <= HORIZON);
        coefficients[HEIGHT + y] = sat_vdp2_rotation_coefficient(CEILING / above * 32, 0);
    }
    sat_vdp2_rotation_config_t floor;
    sat_vdp2_rotation_config_default(&floor);
    floor.color_mode = SAT_VDP2_COLOR_MODE_16;
    floor.char_size = SAT_VDP2_CHAR_SIZE_2X2;
    floor.pattern_name_words = 2;
    floor.priority = 5;
    floor.over = SAT_VDP2_ROTATION_OVER_TRANSPARENT;
    floor.name_bank_mask = SAT_VDP2_BANK_A1;
    floor.char_bank_mask = SAT_VDP2_BANK_A0;
    floor.coefficients_a.enabled = floor.coefficients_b.enabled = 1;
    floor.parameter_mode = SAT_VDP2_ROTATION_PARAMETER_COEFFICIENT;
    floor.map_b.plane_pages_x = floor.map_b.plane_pages_y = 1;
    floor.map_b.over = SAT_VDP2_ROTATION_OVER_TRANSPARENT;
    floor.table_address = PARAMS;
    for (uint32_t i = 0; i < 16; ++i)
        floor.plane_address[i] = i % 4 < 2 && i / 4 < 2 ? FLOOR_NAMES + (i / 4 * 2 + i % 4) * 0x1000u
                                                        : BLANK_FLOOR;
    for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t x = i % 4 - 1, y = i / 4 - 1;
        floor.map_b.plane_address[i] = x < 2 && y < 2 ? CEILING_NAMES + (y * 2 + x) * 0x1000u : BLANK_FLOOR;
    }
    sat_example_must(sat_vdp2_rotation_configure(&floor));
    sat_example_must(sat_vdp2_rotation_write_coefficients(COEFFICIENTS, coefficients, HEIGHT * 2));
    sat_example_must(sat_vdp2_layer_configure(&hall));
    sat_example_must(sat_vdp2_sprite_set_priority(6));
}

static sat_cd_block_t cd_block;
static sat_cdfs_volume_t volume;

/* Repoints `*field` at a copy of its `bytes` bytes. */
static void move_up(const void* field, void* to, uint32_t bytes) {
    const uint8_t** from = (const uint8_t**)field;
    uint8_t* out = (uint8_t*)to;
    for (uint32_t i = 0; i < bytes; ++i) out[i] = (*from)[i];
    *from = out;
}

/* Both fighters, once: Work RAM keeps them through a change of mode. */
static void load_fighters(void) {
    static sat_cd_device_t device;
    static const sat_load_item_t files[2] = {{"P1.BIN", P1_BYTES, 0, 0, store[0]},
                                             {"P2.BIN", P2_BYTES, 0, 0, store[1]}};
    sat_example_must(sat_cd_mount_default(&cd_block, 0, 0, &device, 0u, &volume));
    sat_example_must(sat_load_files(&volume, files, 2, 0, 0, 0));
    for (int side = 0; side < 2; ++side) {
        fighter_data_t* who = &cast[side];
        sat_example_must(fighter_data_open(who, store[side]) ? SAT_OK : SAT_ERR_VERSION);
        const uint32_t vertices = who->header->vertices, faces = who->header->faces;
        sat_example_must(vertices <= MAX_VERTICES && faces <= MAX_FACES ? SAT_OK : SAT_ERR_CAPACITY);
        move_up(&who->vertices, hot[side].vertices, vertices * sizeof(sat_vec3_t));
        move_up(&who->fine_vertices, hot[side].fine_vertices, vertices * sizeof(sat_vec3_t));
        move_up(&who->normals, hot[side].normals, vertices * 6u);
        move_up(&who->bones, hot[side].bones, vertices);
        move_up(&who->behind, hot[side].behind, vertices);
        move_up(&who->fine_behind, hot[side].fine_behind, vertices);
        move_up(&who->indices, hot[side].indices, faces * 8u);
        move_up(&who->two_sided, hot[side].two_sided, faces);
    }
}

/* Everything lives in video memory: a new mode starts over. */
static void start(sat_hud_t* hud, sat_ascii_font_t* font) {
    static int running;
    const sat_video_config_t video = {modes[mode].width, modes[mode].height, SAT_VIDEO_AUTO, 0};
    if (running) sat_example_must(sat_shutdown());
    running = 1;
    sat_example_must(sat_init(&video));
    static int loaded;
    if (!loaded) load_fighters();
    loaded = 1;
    if (hires()) {
        sat_example_must(sat_ascii_font_init_scaled_indexed8(font, SAT_COLOR_WHITE, SAT_COLOR_BLACK, 0, 2));
        sat_example_must(sat_hud_init(hud, font, 0, 16));
    } else {
        sat_example_must(sat_hud_init_default(hud, font));
    }
    setup_fighters();
    setup_stage();
    /* Without a Slave the loop runs whole on the Master. */
    const sat_parallel_config_t parallel = {SAT_PARALLEL_AUTO, 0, 0, 0, 60000};
    (void)sat_parallel_init(&parallel);
    /* The next frame is built while the VDP1 draws this one; each picture and
     * its VDP2 camera appear together, two fields or more apart. 704 x 448 is
     * interlaced: the library shows both fields of every list by itself. */
    if (!hires()) {
        sat_example_must(sat_vdp1_set_frame_mode(SAT_VDP1_FRAME_ON_SUBMIT));
        sat_example_must(sat_vdp1_set_min_swap_fields(2));
    }
    sat_example_must(sat_vdp1_set_swap_commits_vdp2(1));
}

/* Plays the disc's track 2 on repeat, if it has one: the CD block streams it,
 * so the fight pays nothing for it. A disc without the track stays silent. */
static int start_music(void) {
    sat_cd_toc_t toc;
    uint32_t first, length;
    if (sat_audio_init() != SAT_OK) return 0;
    if (sat_cd_read_toc(&cd_block, &toc) != SAT_OK) return 0;
    if (sat_cd_toc_audio_track(&toc, 2u, &first, &length) != SAT_OK) return 0;
    return sat_cdda_play(&cd_block, first, length) == SAT_OK;
}

int main(void) {
    static sat_ascii_font_t font;
    static sat_hud_t hud;
    static fighter_t fighters[2];

    fighters[1].who = 1;
    /* The camera starts turned to the throne stairs, so left is +x. */
    fighters[0].x = METRES(95);
    fighters[1].x = -METRES(95);
    start(&hud, &font);
    const int music = start_music();
    if (music) sat_cdda_set_level(SAT_CDDA_LEVEL_MAX);

    unsigned settle = 0;
    uint32_t previous = sat_field_count(), since = previous, frames = 0, rate = 0;
    for (;;) {
        sat_pad_state_t first = {0}, second = {0};
        sat_example_must(sat_pad_poll_port(0, &first));
        sat_example_must(sat_pad_poll_port(1, &second));

        if (settle) {                           /* sat_init forgets which buttons were down */
            first.pressed = second.pressed = 0;
            --settle;
        }
        if (first.pressed & SAT_PAD_X) {
            mode ^= 1u;
            start(&hud, &font);
            /* start() shut the runtime down, SCSP included; the CD block is
             * still playing, so only the sound has to come back. */
            if (music && sat_audio_init() == SAT_OK) sat_cdda_set_level(SAT_CDDA_LEVEL_MAX);
            previous = since = sat_field_count();
            frames = 0;
            settle = 2;
            continue;
        }

        const uint32_t field = sat_field_count();
        uint32_t elapsed = field - previous;
        previous = field;
        if (elapsed > 4u) elapsed = 4u;
        uint16_t pressed0 = first.pressed, pressed1 = second.pressed;
        for (uint32_t i = 0; i < elapsed; ++i) {
            (void)simulate(fighters, &first, &second, pressed0, pressed1);
            pressed0 = pressed1 = 0;            /* a press acts once */
        }
        move_camera(fighters, elapsed);

        ++frames;
        if (field - since >= 60) {
            rate = (frames * sat_video_refresh_hz() + (field - since) / 2) / (field - since);
            since = field;
            frames = 0;
        }

        pose_buffer ^= 1u;
        sat_example_must(sat_parallel_cache_sync_range(&view, sizeof view));
        sat_example_must(sat_parallel_for(0, 2, 1, transform_range, fighters,
                                          &posed, sizeof posed));
        sat_example_must(sat_begin_frame());
        draw_shadow(0);
        draw_shadow(1);
        draw_fighters();
        sat_example_must(sat_hud_value(&hud, "FPS", rate, modes[mode].width / 40, modes[mode].height / 37));
        sat_example_must(sat_hud_text_centered(&hud, "made using celsowm/libsaturn",
                                               modes[mode].width / 2, modes[mode].height * 212 / 224));
        publish_backdrop();
        sat_example_must(sat_end_frame());
    }
}
