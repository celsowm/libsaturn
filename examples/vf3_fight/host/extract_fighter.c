/* Host tool: writes one VF3tb fighter as textured triangles in bone space
 * (tris.bin), its textures, and the 18 bone matrices of each retail motion clip
 * (anim.bin). Build against the vf3 decompilation; not part of the Saturn
 * program.
 *
 *   extract_fighter <decomp dir> <output dir> <fighter>
 *
 * Everything that differs between fighters is one row of `fighters` below. */
#include <SDL3/SDL.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "native/fighter_view.h"
#include "native/matrix.h"
#include "media/pvr_texture.h"
#include "native/motion_pose.h"
#include "media/mt.h"

/* The decompilation's composition tables. Both files name a private helper
 * model_for_slot, so each gets its own name here. */
#define model_for_slot akira_model_for_slot
#include "native/akira_parts.c"
#undef model_for_slot
#define model_for_slot wolf_model_for_slot
#include "native/wolf_parts.c"
#undef model_for_slot

enum { PART_NONE, PART_HEAD, PART_BODY };          /* the tables' `source` */
enum { MESH_CAPACITY = WOLF_MESH_CAPACITY, CLOTH_PANELS = 4 };

typedef struct { uint8_t source, slot, meshes; } part_t;

typedef struct {
    const char *name;
    const char *body, *head;            /* POL and TEX names in extract/gamedata */
    const char *motions;                /* pair file that holds this fighter's clips */
    uint8_t kind, costume;              /* as the native port numbers them */
    void (*parts)(part_t out[VF3_NATIVE_ATTACHMENT_COUNT]);
    part_t hands;                       /* on wrist rows 5 and 9 */
    const vf3_fighter_mesh_seam *seams; /* per row, or NULL */
    /* Chain heads of simulated cloth, drawn here in their rest shape. */
    struct { uint32_t node; uint8_t row; } cloth[CLOTH_PANELS];
    /* Captured pose that only fixes the order triangles are written in; NULL: none. */
    const char *order_matrices, *order_scene;
    void (*loose_pieces)(FILE *out, const char *root, vf3_fighter_view *body,
                         const unsigned char *rob, vf3_fighter_view *face,
                         const unsigned char *head, unsigned costume);  /* or NULL */
} fighter_t;

#define PARTS(function, map)                                                     \
    static void function(part_t out[VF3_NATIVE_ATTACHMENT_COUNT])                \
    {                                                                            \
        for (size_t i = 0; i < sizeof map / sizeof map[0]; ++i)                  \
            out[i] = (part_t){(uint8_t)map[i].source, map[i].slot, map[i].mesh_count}; \
    }
PARTS(akira_parts, akira_selector_map)
PARTS(wolf_parts, wolf_selector_map)

static unsigned char *load(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "missing %s\n", path); exit(1); }
    fseek(f, 0, SEEK_END); *size = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *data = malloc(*size);
    if (fread(data, 1, *size, f) != *size) exit(1);
    fclose(f);
    return data;
}

static float matrices[VF3_NATIVE_ATTACHMENT_COUNT][16], scene[16];

static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
static const float mirrored[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 1};
enum { LEFT_WRIST_ROW = 9 };

static const PolModel *slot_model(const vf3_fighter_view *view, uint32_t slot)
{
    return akira_model_for_slot(view, slot);
}

/* The face a knockout shows, as MOTHEAD's event selects it (mode 8), and the
 * one with the eyelids shut, the fourth of a blink's slots. */
enum { FACE_SLOT = 1, KNOCKOUT_FACE_SLOT = 14, SHUT_FACE_SLOT = 7,
       KNOCKOUT_FACE_TAG = 2000, SHUT_FACE_TAG = 3000 };

/* `tag` + mesh names the piece for prepare.py: 1000 and up is the head. */
static void emit(FILE *out, vf3_fighter_view *view, unsigned package, unsigned tag, uint32_t mesh_index,
                 uint32_t row, const float place[16], const vf3_fighter_mesh_seam *seams)
{
    const PolMesh *mesh = &view->scene.meshes[mesh_index];
    for (uint32_t i = 0; i < mesh->index_count; ++i) {
        const uint32_t at = mesh->first_index + i;
        const PolMeshVertex *v = &view->scene.vertices[view->scene.indices[at]];
        uint32_t use = mesh->linked ? v->attachment : row;
        float w[3] = {v->x, v->y, v->z}, n[3] = {v->nx, v->ny, v->nz};
        const vf3_fighter_mesh_seam *seam = mesh->linked || !seams ? NULL : &seams[row];
        for (size_t k = 0; seam && k < seam->point_count; ++k) {
            const float side = seam->mirror_z ? -1.0f : 1.0f;
            const vf3_fighter_seam_point *edge = &seam->points[k];
            if (fabsf(w[0] - edge->source[0]) > 0.0001f || fabsf(w[1] - edge->source[1]) > 0.0001f ||
                fabsf(w[2] * side - edge->source[2]) > 0.0001f) continue;
            w[0] = edge->target[0]; w[1] = edge->target[1]; w[2] = edge->target[2] * side;
            use = seam->target_attachment;
            break;
        }
        float q[3], m[3], length = 0;
        for (unsigned j = 0; j < 3; ++j) {
            q[j] = w[0] * place[j] + w[1] * place[4 + j] + w[2] * place[8 + j] + place[12 + j];
            m[j] = n[0] * place[j] + n[1] * place[4 + j] + n[2] * place[8 + j];
            length += m[j] * m[j];
        }
        length = length > 0 ? 1.0f / sqrtf(length) : 0;
        const float record[12] = {q[0], q[1], q[2], m[0] * length, m[1] * length, m[2] * length,
                                  v->u, v->v,
                                  mesh->texture_index == POL_TEXTURE_NONE ? -1.0f
                                      : (float)(package * 1000u + mesh->texture_index),
                                  (float)(tag + mesh_index), (float)mesh->normal_texcoord, (float)use};
        fwrite(record, sizeof record, 1, out);
    }
}

/* Loose pieces: what the game hangs on a fighter and animates (Akira's head band
 * and belt ends, Wolf's long hair) or lays on the head (Wolf's hat). These are
 * their places in one upright frame of the retail opening (flycast capture, in
 * which both stand), each held rigid on its bone. */
enum { TAIL_FRAME = 149, RECORD_BYTES = 80, HEAD_BONE = 1, HIPS_BONE = 11, EYE_SLOT = 16, HEAD_TAG = 200 };

static void relative(const float piece[16], const float bone[16], float out[16])
{
    memset(out, 0, 16 * sizeof *out);
    for (unsigned r = 0; r < 4; ++r)
        for (unsigned j = 0; j < 3; ++j)
            for (unsigned k = 0; k < 3; ++k)
                out[r * 4 + j] += (piece[r * 4 + k] - (r == 3 ? bone[12 + k] : 0)) * bone[j * 4 + k];
    out[15] = 1;
}

static uint32_t slot_start(const unsigned char *pol, unsigned slot)
{
    uint32_t raw;
    memcpy(&raw, pol + 0x30 + slot * 4u, 4);
    return raw & ~1u;
}

static void akira_tails(FILE *out, const char *root, vf3_fighter_view *body, const unsigned char *rob,
                  vf3_fighter_view *face, const unsigned char *head,
                       unsigned costume)
{
    char path[600];
    size_t size, cloth_size;
    snprintf(path, sizeof path, "%s/extract/analysis/intro_all_head_parts/reference_title_hair.bin", root);
    const unsigned char *capture = load(path, &size);
    snprintf(path, sizeof path, "%s/extract/analysis/intro_all_head_parts/reference_title_cloth.bin", root);
    const unsigned char *cloth = load(path, &cloth_size);
    /* The hips' matrix is the one the frame's cloth panels were drawn with. */
    float hips[16] = {0};
    for (size_t at = 0; at + 88 <= cloth_size;) {
        uint32_t header[6];
        memcpy(header, cloth + at, sizeof header);
        if (header[0] == TAIL_FRAME && header[1] == costume) {
            memcpy(hips, cloth + at + 24, sizeof hips);
            break;
        }
        at += 88 + header[5] * 24u;
    }
    /* The head turns with its eyeballs, which sit in two fixed sockets. */
    float skull[16] = {0};
    const uint32_t anchor = slot_start(head, 3);
    unsigned eyes = 0;
    for (size_t at = 0; at + RECORD_BYTES <= size && eyes < 2; at += RECORD_BYTES) {
        uint32_t header[4];
        float eye[16], socket[16];
        memcpy(header, capture + at, sizeof header);
        if (header[0] != TAIL_FRAME || header[1] != costume || header[2] != slot_start(head, EYE_SLOT) - anchor)
            continue;
        memcpy(eye, capture + at + 16, sizeof eye);
        const uint16_t ahead[2] = {0};
        vf3_native_eye_matrix(identity, costume, eyes, ahead, socket);
        for (unsigned k = 0; k < 12; ++k)
            skull[k] = eye[k];
        for (unsigned j = 0; j < 3; ++j)
            skull[12 + j] += 0.5f * (eye[12 + j] - (socket[12] * eye[j] + socket[13] * eye[4 + j] +
                                                    socket[14] * eye[8 + j]));
        ++eyes;
    }
    /* Only Akira has body pieces (and a cloth panel to take the hips from). */
    if (eyes != 2) exit(22);
    unsigned pieces = 0;
    for (size_t at = 0; at + RECORD_BYTES <= size; at += RECORD_BYTES) {
        uint32_t header[4];
        float piece[16], place[16];
        memcpy(header, capture + at, sizeof header);
        if (header[0] != TAIL_FRAME || header[1] != costume)
            continue;
        memcpy(piece, capture + at + 16, sizeof piece);
        for (unsigned slot = 17; slot <= 20; ++slot) {
            if (header[2] != slot_start(head, slot) - anchor)
                continue;
            const PolModel *model = slot_model(face, slot);
            relative(piece, skull, place);
            for (uint32_t m = 0; model && m < model->mesh_count; ++m, ++pieces)
                emit(out, face, 1, HEAD_TAG, model->first_mesh + m, HEAD_BONE, place, akira_seams);
        }
        for (unsigned slot = 63; slot <= 65; ++slot) {
            if (hips[15] != 1.0f || header[2] != (0x80000000u | slot_start(rob, slot)))
                continue;
            const PolModel *model = slot_model(body, slot);
            relative(piece, hips, place);
            for (uint32_t m = 0; model && m < model->mesh_count; ++m, ++pieces)
                emit(out, body, 0, 0, model->first_mesh + m, HIPS_BONE, place, akira_seams);
        }
    }
    printf("tail pieces %u\n", pieces);
}

static void textures(const char *dir, const unsigned char *pol, size_t pol_size,
                     const unsigned char *tex, size_t tex_size, unsigned package)
{
    PolTextureDesc d[256];
    uint32_t count = 0;
    pol_textures(pol, (uint32_t)pol_size, d, 256, &count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t *pixels = malloc((size_t)d[i].width * d[i].height * 4);
        if (vf3_pvr_texture_decode(tex, tex_size, &d[i], pixels, (size_t)d[i].width * d[i].height) == 0) {
            char path[600];
            snprintf(path, sizeof path, "%s/tex_%u_%u_%u.raw", dir, package * 1000u + i, d[i].width, d[i].height);
            FILE *f = fopen(path, "wb");
            fwrite(pixels, 4, (size_t)d[i].width * d[i].height, f);
            fclose(f);
        }
        free(pixels);
    }
}

static void animations(const char *root, const char *dir, const fighter_t *who)
{
    char path[600];
    size_t size, head_size;
    snprintf(path, sizeof path, "%s/extract/gamedata/%s", root, who->motions);
    unsigned char *data = load(path, &size);
    snprintf(path, sizeof path, "%s/extract/gamedata/MOTHEAD.BIN", root);
    unsigned char *head = load(path, &head_size);
    MtFile motions;
    static vf3_native_motion_bank bank;
    if (mt_parse(data, (uint32_t)size, &motions) != 0 ||
        vf3_native_motion_bank_load(&bank, &motions, who->kind) != 0 ||
        vf3_native_motion_bank_load_events(&bank, head, head_size) != 0) exit(20);
    vf3_native_pose_workspace *workspace = vf3_native_pose_workspace_create();
    static const vf3_native_pose_state poses[] = {
        VF3_NATIVE_POSE_IDLE, VF3_NATIVE_POSE_ADVANCE, VF3_NATIVE_POSE_STEP_FORWARD,
        VF3_NATIVE_POSE_STEP_BACK, VF3_NATIVE_POSE_GUARD_HOLD, VF3_NATIVE_POSE_PUNCH,
        VF3_NATIVE_POSE_KICK, VF3_NATIVE_POSE_HIT, VF3_NATIVE_POSE_WIN, VF3_NATIVE_POSE_KNOCKOUT};
    /* The frames of the win pose on which its MOTHEAD events hold the eyes shut:
     * the last two of the four eyelid slots, 6 and 7. */
    int32_t shut[2] = {0, 0};
    snprintf(path, sizeof path, "%s/anim.bin", dir);
    FILE *out = fopen(path, "wb");
    for (unsigned c = 0; c < sizeof poses / sizeof poses[0]; ++c) {
        const vf3_native_pose_state pose = poses[c];
        const int32_t frames = bank.streams[pose].cycle;
        vf3_native_motion_player player = {0};
        fwrite(&frames, 4, 1, out);
        for (int32_t f = 0; f < frames; ++f) {
            vf3_native_fighter fighter = {0};
            fighter.fighter_kind = who->kind;
            fighter.pose = pose;
            fighter.pose_frame = (uint32_t)f;
            fighter.facing = 1;
            fighter.strikes = bank.strikes;
            if (pose == VF3_NATIVE_POSE_PUNCH || pose == VF3_NATIVE_POSE_KICK) {
                fighter.action = pose == VF3_NATIVE_POSE_PUNCH ? VF3_NATIVE_ACTION_PUNCH : VF3_NATIVE_ACTION_KICK;
                fighter.action_frame = f;
            }
            float height, m[VF3_NATIVE_ATTACHMENT_COUNT][16];
            unsigned period;
            if (vf3_native_motion_player_step(&player, &bank, &fighter) != 0 ||
                vf3_native_fight_motion_pose(workspace, &fighter, &player, 1.0f, &height, m, NULL) != 0) exit(21);
            const float step = vf3_native_motion_step_distance(&bank, pose, (uint32_t)f, &period);
            if (pose == VF3_NATIVE_POSE_WIN && player.face_slot >= 6 && player.face_slot <= 7) {
                if (!shut[1]) shut[0] = f;
                shut[1] = f + 1;
            }
            fwrite(&height, 4, 1, out);
            fwrite(&step, 4, 1, out);
            fwrite(m, sizeof m, 1, out);
        }
        printf("clip %u: %d frames\n", c, (int)frames);
    }
    fclose(out);
    snprintf(path, sizeof path, "%s/lids.bin", dir);
    out = fopen(path, "wb");
    fwrite(shut, sizeof shut, 1, out);
    fclose(out);
    printf("eyes shut in the win pose: frames %d to %d\n", (int)shut[0], (int)shut[1]);
}

static const fighter_t fighters[] = {
    {
        .name = "akira", .body = "ROB_AKI", .head = "MKAO_AKI", .motions = "MTAKIWOL.BIN",
        .kind = 0, .costume = 0, .parts = akira_parts, .hands = {PART_BODY, 34, 4},
        .seams = akira_seams,
        .cloth = {{0x5120, 11}, {0x4400, 11}},             /* the jacket's flaps */
        .order_matrices = "akira_s47_waist_matrices.bin",
        .order_scene = "akira_s47_waist_scene.bin",
        .loose_pieces = akira_tails,
    },
    {
        .name = "wolf", .body = "ROB_WO2", .head = "MKAO_WO2", .motions = "MTAKIWOL.BIN",
        .kind = 7, .costume = 20, .parts = wolf_parts, .hands = {PART_BODY, 33, 3},
        .loose_pieces = akira_tails,              /* hair and hat */
    },
};

int main(int argc, char **argv)
{
    const fighter_t *who = NULL;
    for (size_t i = 0; argc == 4 && i < sizeof fighters / sizeof fighters[0]; ++i)
        if (strcmp(argv[3], fighters[i].name) == 0)
            who = &fighters[i];
    if (!who) {
        fprintf(stderr, "usage: extract_fighter <decomp dir> <output dir> <fighter>\nfighters:");
        for (size_t i = 0; i < sizeof fighters / sizeof fighters[0]; ++i)
            fprintf(stderr, " %s", fighters[i].name);
        fputc('\n', stderr);
        return 2;
    }
    const char *root = argv[1], *dir = argv[2];
    char path[600];
    size_t n, rob_n, robt_n, head_n, headt_n;
    memcpy(scene, identity, sizeof scene);
    for (unsigned row = 0; row < VF3_NATIVE_ATTACHMENT_COUNT; ++row)
        memcpy(matrices[row], identity, sizeof matrices[row]);
    if (who->order_matrices) {
        snprintf(path, sizeof path, "%s/extract/analysis/%s", root, who->order_matrices);
        FILE *order = fopen(path, "rb");
        if (order) {
            if (fread(matrices, sizeof matrices, 1, order) != 1) return 1;
            fclose(order);
            snprintf(path, sizeof path, "%s/extract/analysis/%s", root, who->order_scene);
            unsigned char *data = load(path, &n);
            if (n != sizeof scene) return 1;
            memcpy(scene, data, n);
            free(data);
        } else {
            /* The optional capture sorts the queue. emit() writes bone-local
             * vertices, so the identity pose is sufficient for extraction. */
            fprintf(stderr, "Using identity pose for mesh order (missing %s)\n", path);
        }
    }
#define DATA(name, ext) (snprintf(path, sizeof path, "%s/extract/gamedata/%s.%s", root, name, ext), path)
    unsigned char *rob = load(DATA(who->body, "POL"), &rob_n);
    unsigned char *robt = load(DATA(who->body, "TEX"), &robt_n);
    unsigned char *head = load(DATA(who->head, "POL"), &head_n);
    unsigned char *headt = load(DATA(who->head, "TEX"), &headt_n);
    vf3_fighter_view body, face;
    /* Non-null stand-ins: with a raster given, no SDL object is created. */
    int stand_in;
    /* All 13 skin nodes (waist, shoulders, elbows, knees), where the native
     * port's fight view only loads the three of the waist. */
    PolLinkNode links[POL_FIGHTER_LINK_COUNT + 2 * CLOTH_PANELS];
    if (pol_fighter_links(rob, (uint32_t)rob_n, links) != 0) return 2;
    uint32_t link_count = POL_FIGHTER_LINK_COUNT;
    for (unsigned panel = 0; panel < CLOTH_PANELS && who->cloth[panel].node; ++panel) {
        const uint32_t node = who->cloth[panel].node;
        const uint8_t row = who->cloth[panel].row;
        uint32_t next;
        memcpy(&next, rob + node + 0x2c, 4);
        links[link_count++] = (PolLinkNode){node, row, POL_LINK_NEW_CHAIN};
        links[link_count++] = (PolLinkNode){next, row, 0};
    }
    if (vf3_fighter_view_init_linked((SDL_Renderer *)&stand_in, rob, (uint32_t)rob_n, robt, robt_n,
                                     (vf3_fighter_raster *)&stand_in, links,
                                     link_count, &body) != 0) return 3;
    if (vf3_fighter_view_init_faces((SDL_Renderer *)&stand_in, head, (uint32_t)head_n, headt, headt_n,
                                    (vf3_fighter_raster *)&stand_in,
                                    (1u << FACE_SLOT) | (1u << KNOCKOUT_FACE_SLOT) | (1u << SHUT_FACE_SLOT),
                                    &face) != 0) return 4;
    snprintf(path, sizeof path, "%s/tris.bin", dir);
    FILE *out = fopen(path, "wb");
    if (!out) { fprintf(stderr, "cannot write %s\n", path); return 1; }
    vf3_fighter_mesh_draw draws[MESH_CAPACITY];
    size_t count = 0;
    part_t parts[VF3_NATIVE_ATTACHMENT_COUNT] = {{0}};
    who->parts(parts);
    /* The 18 rows of the table, then the two hands. */
    for (size_t e = 0; e < VF3_NATIVE_ATTACHMENT_COUNT + 2; ++e) {
        const part_t part = e < VF3_NATIVE_ATTACHMENT_COUNT ? parts[e] : who->hands;
        const uint32_t row = e < VF3_NATIVE_ATTACHMENT_COUNT ? (uint32_t)e
                             : e == VF3_NATIVE_ATTACHMENT_COUNT ? 5u : 9u;
        if (part.source == PART_NONE) continue;
        vf3_fighter_view *view = part.source == PART_HEAD ? &face : &body;
        const PolModel *model = slot_model(view, part.slot);
        if (!model || model->mesh_count < part.meshes) return 5;
        for (uint32_t m = 0; m < part.meshes; ++m)
            if (vf3_fighter_view_queue_mesh(draws, &count, MESH_CAPACITY, view,
                    model->first_mesh + m, row, matrices, scene) != 0) return 6;
    }
    if (vf3_fighter_view_queue_links(draws, &count, MESH_CAPACITY, &body, matrices, scene) != 0) return 7;
    if (vf3_fighter_view_queue_face(draws, &count, MESH_CAPACITY, &face, matrices, scene) != 0) return 8;
    for (size_t i = 0; i < count; ++i) {
        const unsigned package = draws[i].view == &face;
        /* Both wrists are given one closed hand: the left arm's (row 9) is its
         * mirror image, or the fighter has two hands of one side. */
        const int mirror = draws[i].attachment_index == LEFT_WRIST_ROW &&
                           !draws[i].view->scene.meshes[draws[i].mesh_index].linked;
        emit(out, draws[i].view, package, package * 1000u, draws[i].mesh_index, draws[i].attachment_index,
             mirror ? mirrored : identity, who->seams);
    }
    /* The other two faces, each to take the place of the one above. */
    static const struct { uint8_t slot; uint16_t tag; } others[] = {
        {KNOCKOUT_FACE_SLOT, KNOCKOUT_FACE_TAG}, {SHUT_FACE_SLOT, SHUT_FACE_TAG}};
    for (size_t o = 0; o < sizeof others / sizeof others[0]; ++o) {
        size_t meshes = 0;
        face.face_slot = others[o].slot;
        if (vf3_fighter_view_queue_face(draws, &meshes, MESH_CAPACITY, &face, matrices, scene) != 0) return 11;
        for (size_t i = 0; i < meshes; ++i)
            emit(out, &face, 1, others[o].tag, draws[i].mesh_index, draws[i].attachment_index,
                 identity, who->seams);
    }
    face.face_slot = 0;
    /* The eyeballs are a model of their own, set in two sockets of the head. */
    const PolModel *eye = slot_model(&face, EYE_SLOT);
    if (!eye) return 9;
    for (unsigned side = 0; side < 2; ++side) {
        const uint16_t ahead[2] = {0};
        float socket[16], place[16];
        vf3_native_eye_matrix(identity, who->costume, side, ahead, socket);
        for (uint32_t m = 0; m < eye->mesh_count; ++m)
        {
            memcpy(place, identity, sizeof place);
            memcpy(place + 12, socket + 12, 3 * sizeof *place);
            emit(out, &face, 1, 1000u, eye->first_mesh + m, HEAD_BONE, place, who->seams);
        }
    }
    if (who->loose_pieces)
        who->loose_pieces(out, root, &body, rob, &face, head, who->costume);
    fclose(out);
    textures(dir, rob, rob_n, robt, robt_n, 0);
    textures(dir, head, head_n, headt, headt_n, 1);
    animations(root, dir, who);
    printf("meshes %zu\n", count);
    return 0;
}
