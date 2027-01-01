/* A fighter as prepare.py's blob() packs it in P1.BIN / P2.BIN. Offsets are
 * bytes from the start of the file; everything is big-endian, as the SH-2 is. */
#ifndef FIGHTER_DATA_H
#define FIGHTER_DATA_H

#include <stdint.h>

#define FIGHTER_MAGIC 0x5646334Bu           /* "VF3K" */
#define FIGHTER_CLIPS 10

typedef struct {
    uint16_t width, height;                 /* 4-bit codes, two to a byte */
    uint16_t lut, pad;                      /* which colour table */
    uint32_t texels;
} fighter_texture_t;

typedef struct {
    uint32_t magic, vertices, faces, luts;
    uint32_t clip_frames[FIGHTER_CLIPS];
    uint32_t textures, lut_words, indices, two_sided, positions, behind, bones, normals;
    uint32_t clips[FIGHTER_CLIPS];
    /* Faces run: those of the face a knockout hides, everything else, those
     * of the face it shows. Vertices follow the same order. Standing draws the
     * first `faces_standing`; knocked out, from `face_first` to the end. The
     * knocked-out head alone is from `head_first` to the end, and uses the
     * vertices from `head_vertex_first` to the end and no others. */
    uint32_t face_first, faces_standing, vertices_standing, head_first, head_vertex_first;
    /* The eyeballs are the faces `eye_face` and the one after it. Two texture
     * records past the last face hold the shut eyelids drawn in their place. */
    uint32_t eye_face;
    /* The motion frames of the win pose on which the eyes are shut, the second
     * one excluded. */
    uint32_t shut_from, shut_to;
} fighter_header_t;

typedef struct {
    const fighter_header_t* header;
    const uint8_t* file;                    /* what texture records point into */
    const fighter_texture_t* textures;
    const uint16_t* luts;                   /* 16 RGB555 entries a table */
    const uint16_t* indices;                /* 4 a face */
    const uint8_t* two_sided;
    const sat_vec3_t* vertices;
    const int8_t* behind;                   /* millimetres, for the painter only */
    const uint8_t* bones;                   /* one a vertex */
    const int16_t (*normals)[3];            /* 2.14 */
    const int32_t (*clips[FIGHTER_CLIPS])[18][12];
} fighter_data_t;

/* Returns 0 when the file is not one of prepare.py's. */
static inline int fighter_data_open(fighter_data_t* out, const uint8_t* file) {
    const fighter_header_t* h = (const fighter_header_t*)file;
    if (h->magic != FIGHTER_MAGIC) return 0;
    out->header = h;
    out->file = file;
    out->textures = (const fighter_texture_t*)(file + h->textures);
    out->luts = (const uint16_t*)(file + h->lut_words);
    out->indices = (const uint16_t*)(file + h->indices);
    out->two_sided = file + h->two_sided;
    out->vertices = (const sat_vec3_t*)(file + h->positions);
    out->behind = (const int8_t*)(file + h->behind);
    out->bones = file + h->bones;
    out->normals = (const int16_t (*)[3])(file + h->normals);
    for (int c = 0; c < FIGHTER_CLIPS; ++c) out->clips[c] = (const int32_t (*)[18][12])(file + h->clips[c]);
    return 1;
}

#endif
