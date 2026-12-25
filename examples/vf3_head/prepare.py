#!/usr/bin/env python3
"""Builds generated/head.h: Akira's head at three levels of detail.

    python examples/vf3_head/prepare.py [akira's dump dir]

It reads what vf3_fight's extract_fighter wrote for akira. Nothing generated is committed.
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image
from scipy.cluster.vq import kmeans2
from scipy.spatial import cKDTree

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "vf3_fight"))
sys.dont_write_bytecode = True
import head as akira  # noqa: E402
fight = akira.prepare

DOTS = 560                              # dots per metre at the usual zoom
RING = 130                              # and at the size of the fight, 320 wide
# In hi-res a dot is a code of one 256-colour palette and has no Gouraud: each
# texture gets a table per level of light. The head takes this many colours, to
# leave the rest for the body.
COLOURS, FIRST = 120, 2                 # codes 0 and 1: nothing, and the text
LIGHTS = (0, -3, -6, -8, -11)           # the Gouraud range of main.c, in 5 bits


def lit(luts):
    """The tables' colours at every level of light: tables, lights, 15, RGB."""
    rgb = np.array(luts, int).reshape(-1, 16)[:, 1:]
    rgb = np.stack([rgb & 31, rgb >> 5 & 31, rgb >> 10 & 31], -1)
    return np.clip(rgb[:, None] + np.array(LIGHTS)[None, :, None, None], 0, 31).astype(float)


def shared(tables):
    """One palette for all the tables, and the codes that replace their colours."""
    every = np.vstack([lit(t).reshape(-1, 3) for t in tables])
    some = every[np.random.default_rng(1).choice(len(every), min(len(every), 20000), False)]
    centres, _ = kmeans2(some, COLOURS, iter=25, minit="++", seed=1)
    tree = cKDTree(centres)
    rgb = np.clip(np.round(centres), 0, 31).astype(int)
    return [0x8000 | r | g << 5 | b << 10 for r, g, b in rgb], [tree.query(lit(t))[1] + FIRST for t in tables]


def emit(name, title, model):
    points, normals, faces, images, both, behind = model
    out, luts, bytes_ = [], [], 0
    texture = []
    for i, image in enumerate(images):
        h, w = image.shape[:2]
        tile = Image.fromarray(np.clip(image[..., :3], 0, 255).astype(np.uint8)).quantize(15, dither=Image.Dither.NONE)
        table = (tile.getpalette()[:45] + [0] * 45)[:45]
        luts += [0] + [0x8000 | table[k] >> 3 | (table[k + 1] >> 3) << 5 | (table[k + 2] >> 3) << 10 for k in range(0, 45, 3)]
        code = np.array(tile, np.uint8) + 1
        code[image[..., 3] == 0] = 0
        code = code.reshape(-1)
        packed = code[0::2] << 4 | code[1::2]
        bytes_ += len(packed)
        out.append("static const uint8_t %s_tex%d[%d] = {%s};" % (name, i, len(packed), ",".join(map(str, packed))))
        texture.append("{%s_tex%d,%d,%d,%d,SAT_MODEL_TEXTURE_LUT4,%d}" % (name, i, w, h, i, w * h))
    n = len(faces)
    out.append("static const sat_model_texture_asset_t %s_textures[%d] = {%s};" % (name, n, ",\n".join(texture)))
    out.append("static const uint16_t %s_luts[%d] = {%s};" % (name, len(luts), fight.words(luts)))
    out.append("static const uint16_t %s_indices[%d] = {%s};" % (name, n * 4, fight.words([k for f in faces for k in f])))
    out.append("static const uint16_t %s_face_textures[%d] = {%s};" % (name, n, fight.words(range(n))))
    out.append("static const sat_vec3_t %s_vertices[%d] = {%s};" % (name, len(points), ",".join(
        "{%d,%d,%d}" % tuple(np.round(p * 65536).astype(int)) for p in points)))
    out.append("static const int16_t %s_normals[%d][3] = {%s};" % (name, len(points), ",".join(
        "{%d,%d,%d}" % tuple(np.round(p * 16384).astype(int)) for p in normals)))
    out.append("static const uint8_t %s_two_sided[%d] = {%s};" % (name, n, ",".join(map(str, both))))
    out.append("static const int8_t %s_behind[%d] = {%s};" % (name, n, ",".join(map(str, behind))))
    out.append("static const sat_model_asset_t %s_asset = {\n"
               "    .vertices = %s_vertices, .vertex_count = %d, .indices = %s_indices, .face_count = %d,\n"
               "    .face_texture_indices = %s_face_textures, .textures = %s_textures, .texture_count = %d,\n"
               "    .luts_rgb555 = %s_luts, .lut_count = %d};" % (name, name, len(points), name, n, name, name, n, name, n))
    print("%s: %d faces, %d vertices, %d texture bytes" % (title, n, len(points), bytes_ + n * 32))
    return "\n".join(out), n, len(points), luts


def main():
    source = Path(sys.argv[1]) if len(sys.argv) > 1 else HERE.parent / "vf3_fight" / "generated" / "akira"
    records, textures = akira.load(source)
    whole = akira.orient(records)
    models = [(name, title, akira.build(whole, textures, budgets, dots)) for name, title, budgets, dots in
              (("full", "ORIGINAL", {}, DOTS), ("middle", "MEDIUM", akira.MEDIUM, DOTS), ("small", "FIGHT", akira.COMPACT, DOTS),
               ("ring", "RING", akira.COMPACT, RING), ("fine", "RING", akira.COMPACT, 2 * RING))]
    text, counts, tables = ["/* Generated: Akira's head, one bone's space (x forward, z up). */"], [], []
    for name, title, model in models:
        code, n, v, luts = emit(name, title, model)
        text.append(code)
        counts.append((n, v))
        tables.append(luts)
    palette, codes = shared(tables)
    text.append("static const uint16_t palette[%d] = {%s};" % (COLOURS, fight.words(palette)))
    for (name, _, _), code in zip(models, codes):
        text.append("static const uint8_t %s_codes[%d][LIGHTS][15] = {%s};" % (name, len(code), ",".join("{%s}" % ",".join("{%s}" % ",".join(map(str, row)) for row in face) for face in code)))
    text.append("#define HEAD_FACES %d\n#define HEAD_VERTICES %d" % (
        max(n for n, _ in counts), max(v for _, v in counts)))
    text.append("static const head_t heads[%d] = {%s};" % (len(models), ",\n".join(
        '{"%s", &%s_asset, %s_normals, %s_two_sided, %s_behind, %s_codes}' % (t, n, n, n, n, n) for n, t, _ in models)))
    (HERE / "generated").mkdir(exist_ok=True)
    (HERE / "generated" / "head.h").write_text("\n".join(text) + "\n", encoding="ascii")


if __name__ == "__main__":
    main()
