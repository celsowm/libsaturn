/* Akira and Wolf over the VF3 Lion stage, moved by the game's own motion clips.
 *
 * Every vertex hangs from one of the 18 bones the retail pose solver drives,
 * and every face is a VDP1 quad with its own small texture.
 * The arena costs the CPU nothing per dot: RBG0 draws the platform in
 * perspective. NBG0 draws the hall and NBG1 draws the platform rails
 * with a vertical scroll for each column of cells.
 *
 * At 704x448 a dot is a code of one
 * 256-colour palette and cannot be Gouraud shaded: every face has LIGHTS
 * tables of codes, and takes the one that fits its light.
 *
 * Each side's fighter is a file of its own (P1.BIN, P2.BIN: fighter_data.h),
 * loaded into the RAM cartridge once; prepare.py chooses who they are. */
#include <saturn/saturn.h>
#include <saturn/model3d.h>
#include <saturn/scene3d_faces.h>
#include <saturn/audio.h>
#include <saturn/cd_mount.h>
#include <saturn/cdda.h>
#include <saturn/loader.h>
#include <saturn/ram_cart.h>
#include "fight_hud.h"

#include "../common/example_util.h"
#include "fighter_data.h"
#include "generated/fighter.h"
#include "generated/stage.h"

enum {
    SCREEN_WIDTH = 704, SCREEN_HEIGHT = 448,
    /* The stage maps use square units. Each spans 2.2 dots by two lines. */
    STAGE_WIDTH = 320, STAGE_HEIGHT = 224,
    FOCAL = 326, HORIZON = 110,                 /* as in prepare.py */
    /* VDP1 coordinates have their origin in the middle of the screen. */
    DRAW_Y = HORIZON - STAGE_HEIGHT / 2,
    OFF_SCREEN = 1023 - SCREEN_WIDTH / 2,
    ONE = 65536, ACROSS = ONE * 11 / 5, DOWN = 2 * ONE,
    PANORAMA_WIDTH = PANORAMA_COLUMNS * 8,
    /* RBG0 owns banks A0 and A1. The hall and rails share B0 characters.
     * B1 holds the name pages and the floor tables below the visible rows. */
    FLOOR_CHARS = 0x00000, FLOOR_NAMES = 0x20000, BLANK_FLOOR = 0x24000,
    PANORAMA_CHARS = 0x40000, PANORAMA_NAMES = 0x60000,
    NEAR_NAMES = 0x70000,
    /* 16-colour palettes. */
    PANORAMA_PALETTE = 16, FLOOR_PALETTE = 32,
    HIRES_BANK = 3, LIGHTS = 6,                 /* 256-colour bank; tables a face */
    COEFFICIENTS = 0x62000, PARAMS = 0x63000, RAIL_SCROLL = 0x63400,
    RAIL_CELLS = 96, RAIL_SCALE = 30, RAIL_TABLE_STRIDE = 0x200,
    MAX_TURN_PER_FIELD = 80,                  /* about 0.44 degrees */
    PUNCH_AT = 10, KICK_AT = 15,                /* ticks into the clip */
};
#define METRES(cm) ((int32_t)((cm) * 65536 / 100))
#define NEAREST METRES(415)
#define FARTHEST_GAP METRES(500)
#define EYE METRES(120)
/* Half the fighters' gap and a margin at each side, as a distance. */
#define CAMERA_DISTANCE(gap) (((gap) / 2 + METRES(85)) / 152 * FOCAL)

_Static_assert(sizeof panorama_dots <= PANORAMA_NAMES - PANORAMA_CHARS,
               "The hall patterns must fit in VDP2 bank B0");
_Static_assert(sizeof panorama_names / sizeof panorama_names[0] == 2 * PANORAMA_ROWS * PANORAMA_COLUMNS,
               "Regenerate the hall and rails with prepare.py --stage-only");

typedef struct {
    int32_t x, z;               /* ring position, metres */
    int32_t dx, dz;             /* unit vector towards the opponent */
    unsigned clip, tick;
    int side;                   /* sidestep direction */
    int backwards;              /* walking away: the walk clip runs reversed */
    int who;                    /* which of `cast`: the port */
} fighter_t;

/* Where the parts of the two files are. */
static fighter_data_t cast[2];
/* What is read every frame, copied to High Work RAM: Low is several times
 * slower to read. The texels and the clips' 864 bytes a frame stay where they are. */
static struct {
    sat_vec3_t vertices[MAX_VERTICES];
    int16_t normals[MAX_VERTICES][3];
    uint16_t indices[MAX_FACES * 4];
    uint8_t bones[MAX_VERTICES], two_sided[MAX_FACES];
    int8_t behind[MAX_VERTICES];
} hot[2];

/* One a face, and the two shut eyelids. */
static sat_vdp1_texture_t textures[2][MAX_FACES + 2];
/* The two eyeball faces' commands, open and shut. */
static sat_scene3d_material_program_t eyes[2][2][2];
/* One block, so the Master can drop its stale copy of what the Slave wrote. */
static struct {
    sat_projected_vertex_t screen[2][MAX_VERTICES];         /* w is the view depth */
    uint16_t shade[2][MAX_VERTICES];                        /* brightness per corner */
    sat_scene3d_material_program_t programs[2][MAX_FACES];
} posed;
/* 704 x 448: CMDCOLR of each face's first table; LIGHTS tables in a row. */
static uint16_t face_tables[2][MAX_FACES + 2];
/* The camera, and both fighters as it sees them. */
static struct {
    sat_fx16_t cosine, sine;    /* right is (cos, -sin), forward (sin, cos) */
    int32_t distance;
    struct { int32_t x, z, dx, dz; } placed[2];
    int shut[2];                /* the eyelids, this frame */
} view = {-ONE, 0, NEAREST, {{0, 0, 0, 0}, {0, 0, 0, 0}}, {0, 0}};

/* The library's painter: one queue for both fighters, so they can cross in
 * depth. Each face selects a brightness table in its compiled material. */
enum { FACES = 2 * MAX_FACES };
static sat_scene3d_faces_t queue;
static sat_scene3d_face_t cold_faces[FACES] __attribute__((section(".wram_l")));
static sat_scene3d_projected_face_t queued[FACES];
static uint32_t keys[FACES];
static uint16_t order[FACES];
static sat_scene3d_material_t materials[2][MAX_FACES] __attribute__((section(".wram_l")));
/* Each fighter three times (fighter_data.h): standing, knocked out, and the
 * knocked-out head alone for the close-up. */
enum { STANDING, KNOCKED_OUT, CLOSE_UP, LOOKS };
static sat_scene3d_material_programs_t compiled[2][LOOKS];
static sat_mesh_t meshes[2][LOOKS];
static sat_scene3d_instance_binding_t bindings[2][LOOKS];
static sat_scene3d_instance_t instances[2][LOOKS];
static uint16_t corner_offsets[2][MAX_FACES * 4];
/* The head alone counts its corners from its own first vertex: the queue wants
 * a mesh with more face corners than vertices. */
static uint16_t head_indices[2][MAX_HEAD_FACES * 4], head_offsets[2][MAX_HEAD_FACES * 4];
static uint16_t face_materials[MAX_FACES];                  /* face n: material n */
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

/* The game has no blink timer: a fighter's eyes close where the motion being
 * played says so, which here is the win pose. A field is a motion frame. */
static int eyes_shut(const fighter_t* f) {
    const fighter_header_t* h = cast[f->who].header;
    return f->clip == CLIP_WIN && f->tick >= h->shut_from && f->tick < h->shut_to;
}

/* The face changes as the fall starts, as in the game. */
static int knocked_out(const fighter_t* f) { return f->clip == CLIP_KNOCKOUT; }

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

static void strike(const fighter_t* f, fighter_t* other, int32_t gap, unsigned* life) {
    const int punch = f->clip == CLIP_PUNCH && f->tick == PUNCH_AT;
    const int kick = f->clip == CLIP_KICK && f->tick == KICK_AT;
    if ((!punch && !kick) || gap > METRES(punch ? 125 : 160) || other->clip == CLIP_GUARD) return;
    const unsigned damage = punch ? 10 : 15;
    *life = *life > damage ? *life - damage : 0;
    other->clip = CLIP_HIT;
    other->tick = 0;
    other->x += sat_fx16_mul(f->dx, METRES(25));
    other->z += sat_fx16_mul(f->dz, METRES(25));
}

static int32_t clamp(int32_t v, int32_t low, int32_t high) {
    return v < low ? low : v > high ? high : v;
}

static void start_round(fighter_t* f, match_t* match, unsigned hz) {
    if (match->wins[0] == MATCH_WINS || match->wins[1] == MATCH_WINS)
        match->wins[0] = match->wins[1] = 0;
    match->life[0] = match->life[1] = FULL_LIFE;
    match->fields_left = ROUND_SECONDS * hz;
    match->result_fields = 0;
    /* The camera starts turned to the throne stairs, so left is +x. */
    f[0] = (fighter_t){.x = METRES(95)};
    f[1] = (fighter_t){.who = 1, .x = -METRES(95)};
}

/* One field of play, including the hold on the final pose. */
static void simulate(fighter_t* f, match_t* match, unsigned hz,
                     const sat_pad_state_t* first, const sat_pad_state_t* second,
                     uint16_t pressed0, uint16_t pressed1) {
    if (match->result_fields) {
        if (--match->result_fields) {
            /* The loser falls and stays down; the winner finishes the move,
             * then takes the win pose and holds its end. */
            const int winner = match->life[0] == match->life[1] ? -1 : match->life[1] > match->life[0];
            for (int i = 0; i < 2; ++i) {
                fighter_t* me = &f[i];
                const int ending = me->tick + 1u >= clip_ticks(me);
                if (i == winner && me->clip != CLIP_WIN && (!busy(me) || ending)) {
                    me->clip = CLIP_WIN;
                    me->tick = 0;
                } else if (!ending) ++me->tick;
                else if (!knocked_out(me) && me->clip != CLIP_WIN) { me->clip = CLIP_IDLE; me->tick = 0; }
            }
            return;
        }
        start_round(f, match, hz);
    }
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
        strike(me, &f[i ^ 1], gap, &match->life[i ^ 1]);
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
    --match->fields_left;
    if (!match->fields_left || !match->life[0] || !match->life[1]) {
        if (match->life[0] != match->life[1])
            ++match->wins[match->life[0] < match->life[1]];
        match->result_fields = 5 * hz;        /* long enough for the whole win pose */
        for (int i = 0; i < 2; ++i)
            if (!match->life[i]) { f[i].clip = CLIP_KNOCKOUT; f[i].tick = 0; }
    }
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
    const int out = knocked_out(f);
    const unsigned vertex_end = out ? who->header->vertices : who->header->vertices_standing;
    const unsigned first_face = out ? who->header->face_first : 0u;
    const unsigned face_end = out ? who->header->faces : who->header->faces_standing;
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
    /* Scale each bone once so the vertex loop works in screen dots. */
    for (int b = 0; b < 18; ++b)
        for (int c = 0; c < 12; c += 3) {
            bones[b][c] = mul(bones[b][c], ACROSS);
            bones[b][c + 1] = mul(bones[b][c + 1], DOWN);
        }
    for (unsigned i = 0; i < vertex_end; ++i) {
        const int16_t* n = who->normals[i];
        const int32_t* l = lit[who->bones[i]];
        /* Normal is 2.14, light 16.16: the dot lands in 2.14 again. */
        const int32_t dot = (n[0] * (l[0] >> 2) + n[1] * (l[1] >> 2) + n[2] * (l[2] >> 2)) >> 14;
        const int grey = clamp(((dot * 13) >> 14) - 6, -8, 2);
        posed.shade[side][i] = (uint16_t)(2 - grey);
        const sat_vec3_t* v = &who->vertices[i];
        const int32_t* m = bones[who->bones[i]];
        /* One 64-bit sum per row: DMULS.L inline instead of nine calls. */
        const int32_t x = (int32_t)(((int64_t)m[0] * v->x + (int64_t)m[3] * v->y + (int64_t)m[6] * v->z) >> 16) + m[9];
        const int32_t y = (int32_t)(((int64_t)m[1] * v->x + (int64_t)m[4] * v->y + (int64_t)m[7] * v->z) >> 16) + m[10];
        const int32_t z = (int32_t)(((int64_t)m[2] * v->x + (int64_t)m[5] * v->y + (int64_t)m[8] * v->z) >> 16) + m[11];
        const int32_t scale = sat_fx16_div(FOCAL * ONE, z);
        int32_t sx = mul(scale, x) >> 16, sy = DRAW_Y * 2 + (mul(scale, EYE * 2 - y) >> 16);
        /* Well off the screen, a corner stays where a VDP1 command can say it. */
        if ((uint32_t)(sx + OFF_SCREEN) > 2 * OFF_SCREEN) sx = sx < 0 ? -OFF_SCREEN : OFF_SCREEN;
        if ((uint32_t)(sy + OFF_SCREEN) > 2 * OFF_SCREEN) sy = sy < 0 ? -OFF_SCREEN : OFF_SCREEN;
        posed.screen[side][i].x = (int16_t)sx;
        posed.screen[side][i].y = (int16_t)sy;
        posed.screen[side][i].w = z + METRES(who->behind[i]) / 10;
    }
    const uint16_t* shade = posed.shade[side];
    const unsigned eye = who->header->eye_face;
    posed.programs[side][eye] = eyes[side][view.shut[side]][0];
    posed.programs[side][eye + 1u] = eyes[side][view.shut[side]][1];
    /* Four corners of 0 to 10 steps down pick one of the LIGHTS tables. */
    const uint16_t* k = who->indices + first_face * 4u;
    for (unsigned f = first_face; f < face_end; ++f, k += 4)
        posed.programs[side][f].command[3] = (uint16_t)(
            face_tables[side][f] + ((shade[k[0]] + shade[k[1]] + shade[k[2]] + shade[k[3]] + 4) >> 3) * 4);
    /* A shut lid has its own colours: the eyeball's were set just above. */
    for (unsigned i = 0; i < 2u && !out && view.shut[side]; ++i) {
        const uint16_t* corner = who->indices + (eye + i) * 4u;
        posed.programs[side][eye + i].command[3] = (uint16_t)(face_tables[side][who->header->faces + i] +
            ((shade[corner[0]] + shade[corner[1]] + shade[corner[2]] + shade[corner[3]] + 4) >> 3) * 4);
    }
}

/* Range task: each CPU poses one fighter. */
static void transform_range(void* context, uint32_t begin, uint32_t end) {
    for (uint32_t i = begin; i < end; ++i) transform((const fighter_t*)context + i, (int)i);
}

/* 704 x 448: the fighter's colour tables darkened step by step, as codes of
 * the shared palette. */
static void upload_fighter(int side) {
    const fighter_data_t* who = &cast[side];
    const unsigned faces = (unsigned)who->header->faces, luts = (unsigned)who->header->luts;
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
    for (unsigned f = 0; f < faces + 2u; ++f) {
        const fighter_texture_t* t = &who->textures[f];
        face_tables[side][f] = (uint16_t)(first + t->lut * LIGHTS * 4u);
        sat_example_must(sat_tex_upload_lut4_pixels(&textures[side][f], who->file + t->texels,
                                                    t->width, t->height, face_tables[side][f]));
    }
}

static void setup_fighters(void) {
    const uint16_t white = SAT_COLOR_WHITE;
    sat_example_must(sat_vdp2_palette_upload(&white, 1, HIRES_BANK * 256 + 1));
    sat_example_must(sat_vdp2_palette_upload(hires_palette, sizeof hires_palette / sizeof hires_palette[0],
                                             HIRES_BANK * 256 + HIRES_FIRST));
    sat_example_must(sat_vdp2_sprite_palette_bank_set(HIRES_BANK));
    for (unsigned f = 0; f < MAX_FACES; ++f) face_materials[f] = (uint16_t)f;
    for (int side = 0; side < 2; ++side) {
        const fighter_data_t* who = &cast[side];
        const unsigned faces = (unsigned)who->header->faces;
        upload_fighter(side);
        for (unsigned f = 0; f < faces; ++f) {
            materials[side][f] = (sat_scene3d_material_t){0};
            materials[side][f].kind = SAT_SCENE3D_INDEXED_TEXTURED;
            materials[side][f].texture = &textures[side][f];
            materials[side][f].color_calc_slot = SAT_INDEXED_SOLID_OPAQUE;
        }
        for (unsigned k = 0; k < faces * 4u; ++k)
            corner_offsets[side][k] = (uint16_t)(who->indices[k] * sizeof(sat_projected_vertex_t));
        sat_example_must(faces - who->header->head_first <= MAX_HEAD_FACES ? SAT_OK : SAT_ERR_CAPACITY);
        for (unsigned k = 0; k < (faces - who->header->head_first) * 4u; ++k) {
            head_indices[side][k] = (uint16_t)(who->indices[who->header->head_first * 4u + k] -
                                               who->header->head_vertex_first);
            head_offsets[side][k] = (uint16_t)(head_indices[side][k] * sizeof(sat_projected_vertex_t));
        }
    }
    /* The queue reads no mesh vertex: the fighters arrive already projected. */
    static sat_vec3_t unused[1];
    for (int side = 0; side < 2; ++side) {
        const fighter_data_t* who = &cast[side];
        for (int out = 0; out < LOOKS; ++out) {
            const unsigned first = out == STANDING ? 0u
                                 : out == KNOCKED_OUT ? who->header->face_first : who->header->head_first;
            const uint16_t faces = (uint16_t)(out ? who->header->faces - first : who->header->faces_standing);
            sat_mesh_t* mesh = &meshes[side][out];
            mesh->vertices = unused;
            mesh->indices = (uint16_t*)(uintptr_t)(who->indices + first * 4u);
            /* The queue asks that every vertex of a mesh be projected. */
            mesh->vertex_cap = mesh->vertex_count = (uint16_t)(
                out == STANDING ? who->header->vertices_standing
                : out == KNOCKED_OUT ? who->header->vertices
                : who->header->vertices - who->header->head_vertex_first);
            if (out == CLOSE_UP) mesh->indices = head_indices[side];
            mesh->face_cap = mesh->face_count = faces;
            sat_example_must(sat_scene3d_material_programs_init(&compiled[side][out], materials[side] + first,
                                                                faces, posed.programs[side] + first, faces));
            sat_example_must(sat_scene3d_instance_binding_init(&bindings[side][out], mesh,
                                                               materials[side] + first, faces, face_materials));
            bindings[side][out].programs = &compiled[side][out];
            sat_scene3d_instance_t* in = &instances[side][out];
            in->mesh = mesh;
            in->materials = materials[side] + first;
            in->material_count = faces;
            in->face_materials = face_materials;
            in->validated_binding = &bindings[side][out];
            in->pre_projected = 1;
            in->cull_backfaces = SAT_SCENE3D_CULL_SCREEN;
            in->projected_offsets = out == CLOSE_UP ? head_offsets[side] : corner_offsets[side] + first * 4u;
            in->double_sided_faces = who->two_sided + first;
        }
        /* The eyeballs' commands as compiled above, and with the shut lids. */
        static sat_scene3d_material_t lids[2][2];
        static sat_scene3d_material_programs_t shut[2];
        const unsigned eye = who->header->eye_face, faces = who->header->faces;
        for (unsigned i = 0; i < 2u; ++i) {
            eyes[side][0][i] = posed.programs[side][eye + i];
            lids[side][i] = materials[side][eye + i];
            lids[side][i].texture = &textures[side][faces + i];
        }
        sat_example_must(sat_scene3d_material_programs_init(&shut[side], lids[side], 2, eyes[side][1], 2));
    }
    sat_example_must(sat_scene3d_faces_init(&queue, cold_faces, keys, order, FACES));
    sat_example_must(sat_scene3d_faces_use_projected_storage(&queue, queued, FACES));
}

static void begin_faces(void) {
    static const sat_vec3_t eye = {0, 0, 0}, forward = {0, 0, ONE};
    static const sat_mat4_t identity = {{ONE, 0, 0, 0, 0, ONE, 0, 0, 0, 0, ONE, 0, 0, 0, 0, ONE}};
    sat_example_must(sat_scene3d_faces_begin(&queue, &identity, &eye, &forward,
                                             METRES(50), SCREEN_WIDTH, SCREEN_HEIGHT));
}

static void submit_faces(int side, int look) {
    static sat_vec3_t unused_world[1];
    const unsigned first = look == CLOSE_UP ? cast[side].header->head_vertex_first : 0u;
    sat_example_must(sat_scene3d_faces_submit_instance(&queue, &instances[side][look],
        SAT_SCENE3D_SLOT_INHERIT, posed.screen[side] + first, unused_world));
}

static void draw_faces(int side, int look) {
    begin_faces();
    submit_faces(side, look);
    sat_example_must(sat_scene3d_faces_flush(&queue));
}

static void draw_fighters(const fighter_t* f) {
    begin_faces();
    for (int side = 0; side < 2; ++side)
        submit_faces(side, knocked_out(&f[side]) ? KNOCKED_OUT : STANDING);
    sat_example_must(sat_scene3d_faces_flush(&queue));
}

/* The knocked-out face, too small to read from the ring's side, in a panel
 * under the loser's life bar once the fall has landed. The head is drawn from
 * the front, a little turned towards the middle, over the fighter's own
 * projected corners: the next frame projects them again. */
static void draw_close_up(const fighter_t* f, int side) {
    enum { WIDE = 150, HIGH = 168, TOP = 86, MARGIN = 34, HEAD_HIGH = 136 };
    if (!knocked_out(f) || f->tick < clip_ticks(f) * 2u / 3u) return;
    const fighter_data_t* who = &cast[side];
    const unsigned first = who->header->head_first, end = who->header->faces;
    const int left = side ? SCREEN_WIDTH - MARGIN - 30 - WIDE : MARGIN;
    const int16_t x0 = (int16_t)(left - SCREEN_WIDTH / 2), y0 = TOP - SCREEN_HEIGHT / 2;
    for (int inset = 0; inset <= 3; inset += 3) {
        const int16_t a = x0 + inset, b = x0 + WIDE - inset, c = y0 + inset, d = y0 + HIGH - inset;
        const sat_polygon_cmd_t panel = {{a, b, b, a}, {c, c, d, d},
                                         hires_code[inset ? 6 << 10 | 3 << 5 | 3 : 24 << 10 | 22 << 5 | 20], 0};
        sat_example_must(sat_vdp1_draw_polygon(&panel));
    }

    int32_t low = INT32_MAX, high = INT32_MIN;
    for (unsigned k = first * 4u; k < end * 4u; ++k) {
        const int32_t z = who->vertices[who->indices[k]].z;
        if (z < low) low = z;
        if (z > high) high = z;
    }
    const int32_t scale = sat_fx16_div(HEAD_HIGH * ONE, high - low);
    /* 0.4 radians to one side; the dots are 11/10 as tall as wide. */
    const int32_t cosine = 60363, sine = side ? -25521 : 25521;
    const int32_t middle = (low + high) / 2;
    for (unsigned k = first * 4u; k < end * 4u; ++k) {
        const unsigned i = who->indices[k];
        const sat_vec3_t* v = &who->vertices[i];
        const int32_t across = mul(v->x, sine) - mul(v->y, cosine);
        const int32_t towards = mul(v->x, cosine) + mul(v->y, sine);
        posed.screen[side][i].x = (int16_t)(x0 + WIDE / 2 + (mul(mul(across, scale), ONE * 11 / 10) >> 16));
        posed.screen[side][i].y = (int16_t)(y0 + HIGH / 2 - (mul(v->z - middle, scale) >> 16));
        /* The hat (-12, prepare.py) goes over the forehead it sits on. */
        posed.screen[side][i].w = METRES(150) - towards + METRES(who->behind[i]) / 10 -
                                  (who->behind[i] == -12 ? METRES(6) : 0);
        /* Lit from the viewer and above, 0.82 and 0.57 of a unit. */
        const int16_t* n = who->normals[i];
        const int32_t dot = (n[0] * (mul(cosine, 53740) >> 2) + n[1] * (mul(sine, 53740) >> 2) +
                             n[2] * (37355 >> 2)) >> 14;
        posed.shade[side][i] = (uint16_t)(2 - clamp(((dot * 13) >> 14) - 6, -8, 2));
    }
    const uint16_t* shade = posed.shade[side];
    const uint16_t* k = who->indices + first * 4u;
    for (unsigned face = first; face < end; ++face, k += 4)
        posed.programs[side][face].command[3] = (uint16_t)(
            face_tables[side][face] + ((shade[k[0]] + shade[k[1]] + shade[k[2]] + shade[k[3]] + 4) >> 3) * 4);
    draw_faces(side, CLOSE_UP);
}

static void draw_shadow(int side) {
    const int32_t scale = sat_fx16_div(FOCAL * ONE, view.placed[side].z);
    /* Small shadows leave the VDP1 time to draw the whole list in one field. */
    const int32_t size = METRES(22);
    const int32_t wide = sat_fx16_mul(scale, ACROSS), high = scale * 2;
    const int16_t x = (int16_t)(sat_fx16_mul(wide, view.placed[side].x) >> 16);
    const int16_t y = (int16_t)(DRAW_Y * 2 + (sat_fx16_mul(high, EYE) >> 16));
    const int16_t w = (int16_t)(sat_fx16_mul(wide, size) >> 16);
    const int16_t h = (int16_t)(sat_fx16_mul(high, size) >> 18);
    sat_polygon_cmd_t shadow = {{(int16_t)(x - w), x, (int16_t)(x + w), x},
                                {y, (int16_t)(y - h), y, (int16_t)(y + h)},
                                hires_code[0], SAT_SPRITE_FLAG_MESH};
    sat_example_must(sat_vdp1_draw_polygon(&shadow));
}

/* Metres from a point to the layer's reference depth, straight ahead. */
/* Distance from the ring's middle to the platform's edge along the view: an
 * ellipse through the RBG0 map's sides, so that it changes smoothly in a turn. */
static int32_t platform_edge(void) {
    const sat_vec3_t v = {view.sine / 12, 0, view.cosine / 8};
    return sat_fx16_div(ONE, sat_vec3_length(&v));
}

/* The coordinate step the VDP2 will really use for a magnification: it has
 * eight fraction bits, and a scroll worked out from the exact value would
 * make the picture shake sideways as it grows. */
static int32_t zoom_step(int32_t zoom) {
    return (int32_t)(((1ull << 32) / (uint32_t)zoom) & ~0xFFull);
}

static struct {
    sat_vdp2_rotation_params_t floor;
    int32_t zoom, x, y;
    int32_t rail_x, rail_y, rail_zoom_x, rail_zoom_y;
    int32_t rail_scroll[RAIL_CELLS];
} backdrop;
static sat_vdp2_layer_config_t rail_layer;

/* Clip before dividing. An off-screen endpoint close to the eye can
 * project past the range of a signed 16.16 screen coordinate. */
static int32_t rail_endpoint(int32_t x, int32_t depth) {
    const int32_t limit = STAGE_WIDTH / 2 * depth;
    const int32_t projected = FOCAL * x;
    if (projected <= -limit) return -STAGE_WIDTH / 2 * ONE;
    if (projected >= limit) return STAGE_WIDTH / 2 * ONE;
    return sat_fx16_div(projected, depth);
}

/* Project the rail's ends, clipping to the view before estimating the
 * horizontal scale. The vertical cell table follows the line of its feet. */
static void project_rail(int32_t eye_x, int32_t eye_z) {
    const int side = view.sine < 0 ? -1 : 1;
    const int32_t dx = side * METRES(805) - eye_x;
    const int32_t half = STAGE_WIDTH / 2 * ONE;
    int32_t left = -half, right = half;
    const int32_t z0 = side * METRES(800) - eye_z;
    const int32_t z1 = -side * METRES(800) - eye_z;
    const int32_t depth0 = mul(dx, view.sine) + mul(z0, view.cosine);
    const int32_t depth1 = mul(dx, view.sine) + mul(z1, view.cosine);
    if (depth0 > 0) {
        const int32_t x = mul(dx, view.cosine) - mul(z0, view.sine);
        left = rail_endpoint(x, depth0);
    }
    if (depth1 > 0) {
        const int32_t x = mul(dx, view.cosine) - mul(z1, view.sine);
        right = rail_endpoint(x, depth1);
    }
    if (right <= left || side * dx <= 0 || (depth0 <= 0 && depth1 <= 0)) {
        backdrop.rail_x = 512 * ONE;
        backdrop.rail_y = 0;
        backdrop.rail_zoom_x = backdrop.rail_zoom_y = ONE;
        return;
    }

    /* Intersect the rays at either edge of the visible section with x = +/-8.05. */
    const int32_t a = left / FOCAL, b = right / FOCAL;
    const int32_t da = sat_fx16_div(dx, view.sine + mul(a, view.cosine));
    const int32_t db = sat_fx16_div(dx, view.sine + mul(b, view.cosine));
    const int32_t ua = RAIL_SCALE * side * (z0 - mul(da, view.cosine - mul(a, view.sine)));
    const int32_t ub = RAIL_SCALE * side * (z0 - mul(db, view.cosine - mul(b, view.sine)));
    const int32_t zoom_x = clamp(sat_fx16_div(right - left, ub - ua), ONE / 2, 2 * ONE);
    const int32_t zoom_y = clamp(sat_fx16_div(FOCAL * ONE / RAIL_SCALE, (da + db) / 2), ONE / 2, 2 * ONE);
    backdrop.rail_zoom_x = zoom_x;
    backdrop.rail_zoom_y = zoom_y;
    /* At a grazing angle the minimum zoom can stretch the rail. Keep the
     * visible endpoint fixed and let the rest run off the screen. */
    const int32_t step = zoom_step(mul(zoom_x, ACROSS));
    const int32_t origin = left == -half ? ub - mul(mul(right + half, ACROSS), step)
                                         : ua - mul(mul(left + half, ACROSS), step);
    backdrop.rail_x = (side > 0 ? 1024 * ONE : 0) + origin;
    backdrop.rail_y = HORIZON * ONE - SCREEN_HEIGHT * HORIZON / STAGE_HEIGHT * zoom_step(mul(zoom_y, DOWN));

    /* The rail base is at HORIZON in the map. In the view its height is
     * EYE * (FOCAL * sine + x * cosine) / dx below the horizon. */
    const int32_t slope = sat_fx16_div(mul(EYE, view.cosine), dx);
    const int32_t centre = sat_fx16_div(mul(EYE, FOCAL * view.sine), dx);
    for (int i = 0; i < RAIL_CELLS; ++i) {
        const int32_t x = mul((i * 8 + 4) * ONE, zoom_x) - half;
        backdrop.rail_scroll[i] = -sat_fx16_div(centre + mul(slope, x), zoom_y);
    }
}

/* Turn until the fighters stand side by side and back off as they part. */
static void move_camera(const fighter_t* f, unsigned elapsed) {
    static sat_angle16_t yaw = 0x8000u;
    static int32_t middle_x, middle_z;
    const int32_t ox = f[1].x - f[0].x, oz = f[1].z - f[0].z;
    /* Either side will do: the turn is never more than a quarter. */
    int16_t turn = (int16_t)(sat_atan2_16(-oz, ox) - yaw);
    if (turn > 0x4000 || turn < -0x4000) turn = (int16_t)(turn + 0x8000);
    const sat_vec3_t offset = {ox, 0, oz};
    /* Leave 85 cm at each side of the fighters as they move apart. */
    int32_t wanted = CAMERA_DISTANCE(sat_vec3_length(&offset));
    if (wanted < NEAREST) wanted = NEAREST;
    const int32_t target_x = f[0].x + ox / 2, target_z = f[0].z + oz / 2;
    /* Follow the pair's midpoint over several fields. A hit can move a
     * fighter a quarter metre in one tick, and the camera used to jump too. */
    while (elapsed--) {
        const int32_t step = clamp(turn / 24, -MAX_TURN_PER_FIELD, MAX_TURN_PER_FIELD);
        yaw = (sat_angle16_t)(yaw + step);
        turn = (int16_t)(turn - step);
        middle_x += (target_x - middle_x) / 6;
        middle_z += (target_z - middle_z) / 6;
        view.distance += (wanted - view.distance) / 16;
    }
    sat_sincos16(yaw, &view.sine, &view.cosine);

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
    params.xst = -STAGE_WIDTH / 2 * ONE;
    params.yst = FOCAL * ONE;
    params.dx = ONE * 10 / 11;          /* RBG0 stays 352 dots by 224 lines */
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
    /* The hall grows as the camera comes in, at the rate of the platform's far
     * edge, where it meets the floor: 1 with the camera farthest out. */
    const int32_t sideways = mul(middle_x, view.cosine) - mul(middle_z, view.sine);
    const int32_t edge = platform_edge();
    int32_t depth = edge + view.distance - mul(middle_x, view.sine) - mul(middle_z, view.cosine);
    if (depth < NEAREST) depth = NEAREST;
    const int32_t zoom = clamp(sat_fx16_div(edge + CAMERA_DISTANCE(FARTHEST_GAP), depth),
                               ONE, 2 * ONE);
    /* The zoom widens this angle's dots too. */
    const sat_angle16_t bearing = yaw + sat_atan2_16(sideways, mul(depth, zoom));
    backdrop.zoom = zoom;
    backdrop.x = (int32_t)bearing * PANORAMA_WIDTH - SCREEN_WIDTH / 2 * zoom_step(mul(zoom, ACROSS));
    /* Row HORIZON of the map stays on the screen's horizon. */
    backdrop.y = HORIZON * ONE - SCREEN_HEIGHT * HORIZON / STAGE_HEIGHT * zoom_step(mul(zoom, DOWN));
    project_rail(eye_x, eye_z);
}

/* Hands the camera to the VDP2. Only once the previous list's swap has been
 * asked for: the library then shows this with the list about to be submitted,
 * so the floor never moves before the feet on it. */
static void publish_backdrop(void) {
    static unsigned buffer;
    sat_example_must(sat_vdp1_wait_swap_requested());
    buffer ^= 0x100u;
    /* Keep the displayed VCS entries intact until the same swap that
     * publishes the next rotation table, scroll and zoom registers. */
    rail_layer.vertical_cell_scroll_address = RAIL_SCROLL + (buffer ? RAIL_TABLE_STRIDE : 0);
    sat_example_must(sat_vdp2_layer_configure(&rail_layer));
    sat_example_must(sat_vdp2_vertical_cell_scroll_write(SAT_VDP2_NBG1, 0, backdrop.rail_scroll, RAIL_CELLS));
    sat_example_must(sat_vdp2_rotation_write_params(PARAMS + buffer, &backdrop.floor, &backdrop.floor));
    sat_example_must(sat_vdp2_layer_set_zoom(SAT_VDP2_NBG0, mul(backdrop.zoom, ACROSS),
                                             mul(backdrop.zoom, DOWN)));
    sat_example_must(sat_vdp2_layer_set_scroll(SAT_VDP2_NBG0, backdrop.x, backdrop.y));
    sat_example_must(sat_vdp2_layer_set_zoom(SAT_VDP2_NBG1, mul(backdrop.rail_zoom_x, ACROSS),
                                             mul(backdrop.rail_zoom_y, DOWN)));
    sat_example_must(sat_vdp2_layer_set_scroll(SAT_VDP2_NBG1, backdrop.rail_x, backdrop.rail_y));
}

static void write_name(uint32_t address, uint32_t name) {
    const uint16_t words[2] = {(uint16_t)(name >> 16), (uint16_t)name};
    sat_example_must(sat_vdp2_vram_write_words(address / 2, words, 2));
}

static void setup_stage(void) {
    static uint32_t coefficients[STAGE_HEIGHT];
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
        }
    for (uint32_t i = 0; i < 32 * 32; ++i) write_name(BLANK_FLOOR + i * 4, 0);
    for (uint32_t i = 0; i < 32 * PANORAMA_COLUMNS; ++i) {
        const uint32_t x = i % PANORAMA_COLUMNS, y = i / PANORAMA_COLUMNS;
        const uint32_t cell = y * 64 + x % 64;
        const uint32_t name = y < PANORAMA_ROWS ? panorama_names[i] : 0;
        write_name(PANORAMA_NAMES + x / 64 * 0x4000 + cell * 4,
                   ((name & 0xFFFF0000u) + (PANORAMA_PALETTE << 16)) | (PANORAMA_CHARS / 32 + (name & 0xFFFFu)));
        const uint32_t near = y < PANORAMA_ROWS ? panorama_names[PANORAMA_ROWS * PANORAMA_COLUMNS + i] : 0;
        const uint16_t word = (uint16_t)(((near >> 16) << 12) | (near & 0x3FFu));
        sat_example_must(sat_vdp2_vram_write_words(NEAR_NAMES / 2 + x / 64 * 0x1000 + cell, &word, 1));
    }
    sat_example_must(sat_vdp2_palette_upload(floor_palette, 16, FLOOR_PALETTE * 16));
    sat_example_must(sat_vdp2_palette_upload(panorama_palette, 256, PANORAMA_PALETTE * 16));

    sat_vdp2_layer_config_t hall;
    sat_vdp2_layer_config_default(SAT_VDP2_NBG0, &hall);
    hall.pattern_name_words = 2;
    hall.plane_pages_x = 2;
    hall.priority = 3;
    hall.char_bank_mask = SAT_VDP2_BANK_B0;
    for (int i = 0; i < 4; ++i) hall.plane_address[i] = PANORAMA_NAMES + (i & 1) * 0x8000u;

    /* Hide the floor above the horizon to show the hall at its original height. */
    for (int y = 0; y < STAGE_HEIGHT; ++y) {
        const int below = y > HORIZON ? y - HORIZON : 1;
        coefficients[y] = sat_vdp2_rotation_coefficient(EYE * 64 / below, y <= HORIZON);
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
    floor.coefficients_a.enabled = 1;
    floor.table_address = PARAMS;
    for (uint32_t i = 0; i < 16; ++i)
        floor.plane_address[i] = i % 4 < 2 && i / 4 < 2 ? FLOOR_NAMES + (i / 4 * 2 + i % 4) * 0x1000u
                                                        : BLANK_FLOOR;
    sat_example_must(sat_vdp2_rotation_configure(&floor));
    sat_example_must(sat_vdp2_rotation_write_coefficients(COEFFICIENTS, coefficients, STAGE_HEIGHT));
    sat_example_must(sat_vdp2_layer_configure(&hall));
    hall.layer = SAT_VDP2_NBG1;
    hall.pattern_name_words = 1;
    hall.char_base_address = PANORAMA_CHARS;
    hall.palette = PANORAMA_PALETTE / 16;
    hall.priority = 4;
    hall.vertical_cell_scroll = 1;
    hall.vertical_cell_scroll_address = RAIL_SCROLL;
    for (int i = 0; i < 4; ++i) hall.plane_address[i] = NEAR_NAMES + (i & 1) * 0x4000u;
    rail_layer = hall;
    sat_example_must(sat_vdp2_layer_configure(&rail_layer));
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

/* Both files stay whole in the RAM cartridge, which the demo requires: every
 * motion frame is there, and what is read for each vertex and face is copied to
 * High Work RAM. Without a cartridge this stops on "NOT CONNECTED". */
static void load_fighters(void) {
    static sat_cd_device_t device;
    sat_example_must(sat_ram_cart_init());
    uint8_t* store[2] = {sat_ram_cart_alloc((P1_BYTES + 2047u) & ~2047u, 4u),
                         sat_ram_cart_alloc((P2_BYTES + 2047u) & ~2047u, 4u)};
    sat_example_must(store[0] && store[1] ? SAT_OK : SAT_ERR_CAPACITY);
    const sat_load_item_t files[2] = {{"P1.BIN", P1_BYTES, 0, 0, store[0]},
                                      {"P2.BIN", P2_BYTES, 0, 0, store[1]}};
    sat_example_must(sat_cd_mount_default(&cd_block, 0, 0, &device, 0u, &volume));
    sat_example_must(sat_load_files(&volume, files, 2, 0, 0, 0));
    for (int side = 0; side < 2; ++side) {
        fighter_data_t* who = &cast[side];
        sat_example_must(fighter_data_open(who, store[side]) ? SAT_OK : SAT_ERR_VERSION);
        const uint32_t vertices = who->header->vertices, faces = who->header->faces;
        sat_example_must(vertices <= MAX_VERTICES && faces <= MAX_FACES ? SAT_OK : SAT_ERR_CAPACITY);
        move_up(&who->vertices, hot[side].vertices, vertices * sizeof(sat_vec3_t));
        move_up(&who->normals, hot[side].normals, vertices * 6u);
        move_up(&who->bones, hot[side].bones, vertices);
        move_up(&who->behind, hot[side].behind, vertices);
        move_up(&who->indices, hot[side].indices, faces * 8u);
        move_up(&who->two_sided, hot[side].two_sided, faces);
    }
}

static void start(void) {
    const sat_video_config_t video = {SCREEN_WIDTH, SCREEN_HEIGHT, SAT_VIDEO_AUTO, 0};
    sat_example_must(sat_init(&video));
    load_fighters();
    setup_fighters();
    setup_hud(hires_code, HIRES_BANK);
    setup_stage();
    /* Without a Slave the loop runs whole on the Master. */
    const sat_parallel_config_t parallel = {SAT_PARALLEL_AUTO, 0, 0, 0, 60000};
    (void)sat_parallel_init(&parallel);
    /* The next frame is built while the VDP1 draws this one; each picture and
     * its VDP2 camera appear together, two fields or more apart. 704 x 448 is
     * interlaced: the library shows both fields of every list by itself. */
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
    static match_t match;
    static fighter_t fighters[2];

    start();
    const unsigned hz = sat_video_refresh_hz();
    start_round(fighters, &match, hz);
    const int music = start_music();
    if (music) sat_cdda_set_level(SAT_CDDA_LEVEL_MAX);

    uint32_t previous = sat_field_count();
    for (;;) {
        sat_pad_state_t first = {0}, second = {0};
        /* One INTBACK keeps a sidestep on port 1 from also steering port 2. */
        sat_example_must(sat_input_poll());
        sat_example_must(sat_pad_tap_state(0, 0, &first));
        sat_example_must(sat_pad_tap_state(1, 0, &second));

        const uint32_t field = sat_field_count();
        uint32_t elapsed = field - previous;
        previous = field;
        if (elapsed > 4u) elapsed = 4u;
        uint16_t pressed0 = first.pressed, pressed1 = second.pressed;
        for (uint32_t i = 0; i < elapsed; ++i) {
            simulate(fighters, &match, hz, &first, &second, pressed0, pressed1);
            pressed0 = pressed1 = 0;            /* a press acts once */
        }
        move_camera(fighters, elapsed);
        for (int side = 0; side < 2; ++side) view.shut[side] = eyes_shut(&fighters[side]);

        sat_example_must(sat_parallel_cache_sync_range(&view, sizeof view));
        sat_example_must(sat_parallel_for(0, 2, 1, transform_range, fighters,
                                          &posed, sizeof posed));
        sat_example_must(sat_begin_frame());
        draw_shadow(0);
        draw_shadow(1);
        draw_fighters(fighters);
        draw_hud(&match, hz);
        for (int side = 0; side < 2; ++side) draw_close_up(&fighters[side], side);
        publish_backdrop();
        sat_example_must(sat_end_frame());
    }
}
