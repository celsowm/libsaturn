#!/usr/bin/env python3
"""Builds generated/ from data the user owns: the Lion stage and two fighters.

    python examples/vf3_fight/prepare.py <vf3 gamedata dir> akira=<dir> wolf=<dir>

Each <dir> is what extract_fighter wrote for that fighter; the first one named
plays on port 1.

Nothing generated is committed.
"""
import math, struct, sys
from pathlib import Path

import numba
import numpy as np
from PIL import Image, ImageDraw
from scipy.cluster.vq import kmeans2
from scipy.spatial import cKDTree

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
OUT = HERE / "generated"
sys.path.insert(0, str(HERE.parent / "vdp2_vf3_lion"))
sys.path.insert(0, str(ROOT / "tools"))
sys.dont_write_bytecode = True
import remesh_model as remesh  # noqa: E402
import convert as C  # noqa: E402  (the stage reader)

# Camera, shared with main.c: screen dots, metres. FOCAL dots per radian make
# the panorama exactly 2048 dots round.
FOCAL, EYE, HORIZON = 2048 / math.tau, 1.20, 110
FLOOR_Y = 2.88                    # the platform; its low steps become paint
FLOOR_X, FLOOR_Z = 12.0, 8.0      # the floor picture is one quarter, mirrored
FLOOR_SIZE = 512
PANORAMA, PANORAMA_ROWS = 2048, 168
BACK = 1.7                        # soften the size of the distant hall


def stage_triangles(source):
    found = []
    for name in ("ST08", "ST08_E"):
        found += C.triangles(source / (name + ".POL"), source / (name + ".TEX"))
    return found


def texels(texture, u, v):
    if texture is None:
        return np.tile(np.array([150, 150, 150, 255], np.uint8), (len(u), 1))
    w, h, pixels, flip = texture
    key = id(pixels)
    if key not in texels.cache:
        texels.cache[key] = np.array(pixels, np.uint8).reshape(h, w, 4)
    x, y = np.floor(u * w).astype(int), np.floor(v * h).astype(int)
    if flip & 2:
        x = np.where(x // w & 1, -1 - x, x)
    if flip & 1:
        y = np.where(y // h & 1, -1 - y, y)
    return texels.cache[key][y % h, x % w]


texels.cache = {}


def floor_picture(triangles):
    """One quarter of the platform from above, highest surface on top."""
    n = FLOOR_SIZE * 2
    height, image = np.full((n, n), -1e9), np.zeros((n, n, 3))
    for _, texture, corners in triangles:
        p = np.array([c[0] for c in corners])
        if sum(c[1][1] for c in corners) <= 1.5 or p[:, 1].max() > 3.6 or p[:, 1].min() < 2.4:
            continue
        X = p[:, 0] / FLOOR_X * n
        Y = p[:, 2] / FLOOR_Z * n
        x0, x1 = max(0, int(X.min())), min(n, int(X.max()) + 2)
        y0, y1 = max(0, int(Y.min())), min(n, int(Y.max()) + 2)
        area = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0])
        if x0 >= x1 or y0 >= y1 or abs(area) < 1e-9:
            continue
        gx, gy = np.meshgrid(np.arange(x0, x1) + .5, np.arange(y0, y1) + .5)
        w0 = ((X[1] - gx) * (Y[2] - gy) - (X[2] - gx) * (Y[1] - gy)) / area
        w1 = ((X[2] - gx) * (Y[0] - gy) - (X[0] - gx) * (Y[2] - gy)) / area
        w = np.stack([w0, w1, 1 - w0 - w1], -1)
        up = w @ p[:, 1]
        inside = (w >= -1e-6).all(-1) & (up > height[y0:y1, x0:x1])
        if not inside.any():
            continue
        uv = w[inside] @ np.array([c[2] for c in corners])
        colour = texels(texture, uv[:, 0], uv[:, 1])
        solid = colour[:, 3] >= 128
        rows, columns = np.nonzero(inside)
        rows, columns = rows[solid] + y0, columns[solid] + x0
        height[rows, columns] = up[inside][solid]
        image[rows, columns] = colour[solid, :3]
    return image.reshape(FLOOR_SIZE, 2, FLOOR_SIZE, 2, 3).mean((1, 3)), (height > -1e8)[::2, ::2]


def characters(codes):
    """16x16 characters of a code picture, row by row."""
    h, w = codes.shape
    return codes.reshape(h // 16, 16, w // 16, 16).transpose(0, 2, 1, 3).reshape(-1, 16, 16)


def merge_characters(chars, palette, room):
    """Gives the characters that look most alike one drawing until they fit."""
    colour = np.vstack([[0, 0, 0], palette])[chars]
    look = colour.reshape(-1, 4, 4, 4, 4, 3).mean((2, 4)).reshape(len(chars), -1)
    detail = colour.reshape(-1, 16, 16, 3).std((1, 2))
    look = np.hstack([look, detail * 4])
    holes = (chars == 0).mean((1, 2)) * 1e4
    gap = ((look[:, None] - look[None]) ** 2).sum(-1) + np.abs(holes[:, None] - holes[None]) ** 2
    np.fill_diagonal(gap, np.inf)
    owner, members, left = np.arange(len(chars)), np.ones(len(chars)), len(chars)
    while left > room:
        a, b = np.unravel_index(gap.argmin(), gap.shape)
        if members[a] < members[b]:
            a, b = b, a
        owner[owner == b] = a
        members[a] += members[b]
        gap[b, :] = gap[:, b] = np.inf
        left -= 1
    kept, names = np.unique(owner, return_inverse=True)
    return chars[kept], names


def pack(chars):
    """8x8 cells in the order the VDP2 reads them, four dots a word."""
    cells = chars.reshape(-1, 2, 8, 2, 8).transpose(0, 1, 3, 2, 4).reshape(-1, 4).astype(int)
    return cells[:, 0] << 12 | cells[:, 1] << 8 | cells[:, 2] << 4 | cells[:, 3]


def rail_picture(triangles):
    """Unroll the two rails at 30 dots per metre, viewed from inside the ring."""
    rails = C.rails([t for t in triangles if C.is_rail(t[2])])
    image = np.full((PANORAMA_ROWS, PANORAMA, 3), -1.0)
    for side, start in ((-1, 0), (1, 1024)):
        halves = []
        for panel in rails:
            if panel["sign"] != -side or panel["lo"][0] * side < 0:
                continue
            panel["density"] = 30
            width, height, pixels = C.bake(panel, 1)
            halves.append(np.array([c if c is not None else (-1, -1, -1) for c in pixels])
                          .reshape(height, width, 3))
        rail = np.hstack(halves)
        if side > 0:
            rail = rail[:, ::-1]
        image[HORIZON - height:HORIZON, start:start + 2 * width] = rail
    return image


def panorama_picture(triangles):
    """Everything round the platform, seen from its middle, one vertical plane per column."""
    triangles = [t for t in triangles if not C.is_rail(t[2])]
    # Include the floor behind RBG0 so the hall reaches the platform at every zoom.
    P = np.array([[c[0] for c in t[2]] for t in triangles], float)
    N = np.array([[c[1] for c in t[2]] for t in triangles], float).sum(1)
    UV = np.array([[c[2] for c in t[2]] for t in triangles], float)
    eye = FLOOR_Y + EYE
    front = ((np.array([0, eye, 0]) - P[:, 0]) * N).sum(1) > 0
    keep, P, UV = [t for t, f in zip(triangles, front) if f], P[front], UV[front]
    across, down = PANORAMA * 2, PANORAMA_ROWS * 2
    image = np.zeros((down, across, 3))
    slope = -((np.arange(down) + .5) / 2 - HORIZON) / FOCAL          # rise per metre
    for c in range(across):
        turn = math.tau * (c + .5) / across
        s, k = math.sin(turn), math.cos(turn)
        r = P[:, :, 0] * s + P[:, :, 2] * k
        side = P[:, :, 0] * k - P[:, :, 2] * s
        hit = (side.max(1) > 0) & (side.min(1) <= 0) & (r.max(1) > .5)
        index = np.nonzero(hit)[0]
        side, r, h, uv = side[index], r[index], P[index, :, 1], UV[index]
        # The corner alone on its side of the plane has both crossing edges.
        above = side > 0
        lone = np.where(above.sum(1) == 1, above.argmax(1), (~above).argmax(1))
        row = np.arange(len(index))
        ends = []
        for step in (1, 2):
            o = (lone + step) % 3
            t = side[row, lone] / (side[row, lone] - side[row, o])
            ends.append([v[row, lone] + (v[row, o] - v[row, lone]) * (t if v.ndim == 2 else t[:, None])
                         for v in (r, h, uv)])
        (r0, h0, uv0), (r1, h1, uv1) = ends
        with np.errstate(divide="ignore", invalid="ignore"):
            t = ((slope[:, None] * (r0 + BACK)) - (h0 - eye)) / ((h1 - h0) - slope[:, None] * (r1 - r0))
        far = r0 + t * (r1 - r0)
        far = np.where((t >= 0) & (t <= 1) & (far > .5), far, np.inf)
        waiting = np.arange(down)
        for _ in range(5):
            if not len(waiting) or not len(index):
                break
            best = far[waiting].argmin(1)
            seen = np.isfinite(far[waiting, best])
            waiting, best = waiting[seen], best[seen]
            again = []
            for g in np.unique(best):
                at = waiting[best == g]
                w = t[at, g][:, None]
                q = uv0[g] + (uv1[g] - uv0[g]) * w
                colour = texels(keep[index[g]][1], q[:, 0], q[:, 1])
                solid = colour[:, 3] >= 128
                image[at[solid], c] = colour[solid, :3]
                far[at[~solid], g] = np.inf
                again.extend(at[~solid])
            waiting = np.array(again, int)
    return image.reshape(PANORAMA_ROWS, 2, PANORAMA, 2, 3).mean((1, 3))


def cluster(points, weights, count, rounds=12, seed=3):
    """Weighted k-means; returns the centres."""
    rng = np.random.default_rng(seed)
    centres = points[rng.choice(len(points), count, p=weights / weights.sum(), replace=len(points) < count)]
    for _ in range(rounds):
        near = cKDTree(centres).query(points)[1]
        total = np.bincount(near, weights, count)
        for k in range(3):
            centres[:, k] = np.where(total > 0, np.bincount(near, weights * points[:, k], count) /
                                     np.maximum(total, 1e-9), centres[:, k])
    return centres


def rgb555(colour):
    c = np.clip(np.round(np.asarray(colour) / 255 * 31), 0, 31).astype(int)
    return int(0x8000 | c[0] | c[1] << 5 | c[2] << 10)


def write_stage(triangles):
    floor, solid = floor_picture(triangles)
    flat = floor[solid]
    shades, counts = np.unique(np.round(flat / 8).astype(int), axis=0, return_counts=True)
    # Small areas keep their colours: the carpets' gold edge above all.
    floor_colours = cluster(shades * 8.0, counts ** 0.5, 15)
    codes = np.where(solid, cKDTree(floor_colours).query(floor)[1] + 1, 0)

    floor_chars, floor_names = merge_characters(characters(codes), floor_colours, 1024 - 1)
    packed = pack(np.concatenate([np.zeros((1, 16, 16), int), floor_chars]))

    picture = np.stack((panorama_picture(triangles), rail_picture(triangles)))
    rows, columns = PANORAMA_ROWS // 8, PANORAMA // 8
    cells = picture.reshape(2, rows, 8, columns, 8, 3).transpose(0, 1, 3, 2, 4, 5).reshape(-1, 64, 3)
    solid = cells[..., 0] >= 0
    solid[:rows * columns] = True
    cells = np.maximum(cells, 0)
    # Skip empty cells in the transparent layer when choosing palettes.
    visible = solid.any(1)
    cells, solid = cells[visible], solid[visible]
    # 16 palettes of 15 colours: cells move to the palette that suits them best.
    look = np.concatenate([cells.mean(1), cells.std(1)], 1)
    middle = np.argsort(look[:, :3].sum(1))
    owner = np.zeros(len(cells), int)
    owner[middle] = np.arange(len(cells)) * 16 // len(cells)
    palettes = np.zeros((16, 15, 3))
    for _ in range(8):
        for k in range(16):
            own = cells[(owner == k)[:, None] & solid]
            if len(own):
                own = own[:: max(1, len(own) // 6000)].copy()
                palettes[k] = cluster(own, np.ones(len(own)), 15, 6)
        errors = np.stack([(cKDTree(q).query(cells.reshape(-1, 3))[0] ** 2).reshape(-1, 64).sum(1)
                           for q in palettes])
        owner = errors.argmin(0)
    patterns, names = {bytes(32): 0}, []
    for cell, k in zip(cells, owner):
        code = cKDTree(palettes[k]).query(cell)[1]
        code = np.where(solid[len(names)], code + 1, 0).astype(np.uint8)
        data = (code[0::2] << 4 | code[1::2]).tobytes()
        names.append((k, patterns.setdefault(data, len(patterns))))
    # NBG1 uses one-word names, so its 1024 patterns must come first.
    # NBG0 can address all 4096 patterns in B0.
    indices = np.array([n for _, n in names])
    foreground = np.arange(len(indices)) >= rows * columns
    detail = cells.std(1).sum(1)
    detail[17 * columns:rows * columns] *= 0.25
    priority = np.bincount(indices, weights=detail, minlength=len(patterns))
    priority[0] = np.inf
    near = np.unique(indices[foreground])
    if len(near) >= 1024:
        raise ValueError("NBG1 needs more than 1024 patterns")
    priority[near] = np.inf
    keep = np.argsort(-priority, kind="stable")[:4096]
    tiles = np.frombuffer(b"".join(patterns), np.uint8).reshape(-1, 32)[keep]
    codes_by_tile = np.stack((tiles >> 4, tiles & 15), axis=-1).reshape(-1, 64)
    remap = np.full(len(patterns), -1, int)
    remap[keep] = np.arange(len(keep))
    mapped = remap[indices]
    # Reuse similar opaque patterns for the remaining hall cells.
    opaque = np.flatnonzero((codes_by_tile != 0).all(1))
    for k, palette in enumerate(palettes):
        missing = (owner == k) & (mapped < 0)
        if not missing.any():
            continue
        samples = palette[codes_by_tile[opaque] - 1].reshape(-1, 192)
        nearest = cKDTree(samples).query(cells[missing].reshape(-1, 192))[1]
        mapped[missing] = opaque[nearest]
    names = list(zip(owner, mapped))
    full_names = [(0, 0)] * len(visible)
    for i, name in zip(np.flatnonzero(visible), names):
        full_names[i] = name
    names = full_names
    preview = np.array([np.vstack([[0, 0, 0], palettes[k]])[codes_by_tile[n]] for k, n in names])
    preview = preview.reshape(2, rows, columns, 8, 8, 3).transpose(0, 1, 3, 2, 4, 5).reshape(-1, PANORAMA, 3)
    Image.fromarray(np.clip(preview, 0, 255).astype(np.uint8)).save(OUT / "panorama.png")
    top = np.vstack([[0, 0, 0], floor_colours])
    Image.fromarray(np.clip(top[codes], 0, 255).astype(np.uint8)).save(OUT / "floor.png")

    chars = np.frombuffer(tiles.tobytes(), ">u2")
    out = ["/* Generated from the user's own stage data. */",
           "#define PANORAMA_ROWS %d\n#define PANORAMA_COLUMNS %d" % (rows, columns),
           "static const uint16_t floor_palette[16] = {\n%s};" % words([0] + [rgb555(c) for c in floor_colours]),
           "/* 16x16 characters, 32 to a row: a quarter of the floor. 0 is blank. */",
           "static const uint16_t floor_names[1024] = {\n%s};" % words((floor_names + 1).tolist()),
           "static const uint16_t floor_dots[%d] = {\n%s};" % (len(packed), words(packed.tolist())),
           "static const uint16_t panorama_palette[256] = {\n%s};" % words(
               [v for q in palettes for v in [0] + [rgb555(c) for c in q]]),
           "/* palette << 16 | pattern */",
           "static const uint32_t panorama_names[%d] = {%s};" % (len(names), ",".join(
               "0x%X" % (k << 16 | n) for k, n in names)),
           "static const uint16_t panorama_dots[%d] = {\n%s};" % (len(chars), words(chars.tolist()))]
    (OUT / "stage.h").write_text("\n".join(out) + "\n", encoding="ascii")
    print("stage: %d patterns, %d bytes" % (len(keep), len(chars) * 2))


def words(values, per_line=12):
    text = ["0x%04X" % (v & 0xFFFF) for v in values]
    return ",\n".join("    " + ", ".join(text[i:i + per_line]) for i in range(0, len(text), per_line))


# Loose pieces (see extract_fighter.c): the ends of the belt and of the head band,
# and the jacket's front and back flaps. Each flap is stored twice, outside and
# lining on the same corners. Only the outside is kept and, like the body, it
# is culled when it faces away: in 448 lines the VDP1 has one field to draw.
BAND_ENDS = (215, 216, 217, 218)
# Wolf's: the three pieces of his long hair, and his hat (crown and band).
WOLF_HAIR, WOLF_HAT = (213, 214, 215), (216, 217)
# His belt's band and buckle, a thin ring that a reduction breaks up.
WOLF_BELT = (110, 111)
ENDS = (95, 96, 97) + BAND_ENDS
FLAPS, LININGS = (116,), (114, 115, 117)
LOOSE = ENDS + FLAPS

# Triangle budgets by mesh key (see extract_fighter.c): below about 250 the two
# fists lose their shape, while the body still matches the original at 720,
# and head_mesh() rebuilds the head. The shins and the wraps under them have
# their own: reduced with the rest, the legs turn into boxes and the wraps
# into slivers.
SHINS, ANKLES = (90, 94), (88, 89, 92, 93)
PARTS = (("ends", ENDS, 32, "surface"), ("flaps", FLAPS, 16, "surface"),
         ("fist", (51, 52), 162, "surface"), ("fist", (53, 54), 88, "surface"),
         # The skin bridging the joints (the linked meshes) is kept whole.
         ("skin", tuple(range(98, 114)), 0, "whole"), ("shin", SHINS, 170, "surface"),
         ("ankle", ANKLES, 0, "whole"), ("body", None, 364, "surface"))
# The neckline: height, then the sideways span of the chest it leaves bare. The
# skin goes on under the vest, where the painter's order lets one cross the other.
NECKLINE = ((1.09, 0.050, 0.060), (1.12, 0.040, 0.092), (1.16, 0.026, 0.122), (1.20, 0.022, 0.150), (1.23, -0.02, 0.19))
CLIP_NAMES = ("IDLE", "WALK", "STEP_IN", "STEP_OUT", "GUARD", "PUNCH", "KICK", "HIT", "WIN", "KNOCKOUT")
KNOCKOUT_FACE = 2000                   # mesh keys from here: the face a knockout shows
SHUT_FACE = 3000                       # and from here: the face with its eyes shut


def read_clips(path):
    data, at, clips = path.read_bytes(), 0, []
    while at < len(data):
        frames = struct.unpack_from("<i", data, at)[0]
        at += 4
        clip = []
        for _ in range(frames):
            clip.append(np.frombuffer(data, np.float32, 288, at + 8).reshape(18, 4, 4).astype(float))
            at += 8 + 1152
        clips.append(clip)
    return clips


def tone(colour, gain):
    """Scales the skin alone: red near its maximum would leave the light only
    green to add, and the body's skin is brighter than the face's."""
    c = np.asarray(colour, float)
    skin = (c[:, 0] > 140) & (c[:, 0] > c[:, 1] + 15) & (c[:, 1] > c[:, 2] + 10) & (c[:, 1] > 90)
    return np.where(skin[:, None], c * gain, c)


def trim_chest(triangles):
    """Ends the chest's skin at the neckline and brings it just in front."""
    t = triangles.copy()
    height, left, right = np.array(NECKLINE).T
    low = t[..., 1] < height[-1]
    y = np.maximum(t[..., 1], height[0])
    x = np.clip(t[..., 0], np.interp(y, height, left), np.interp(y, height, right))
    t[..., 0], t[..., 1] = np.where(low, x, t[..., 0]), y
    t[..., 2] -= np.where(low, 0.012, 0)               # z falls towards the front
    area = np.linalg.norm(np.cross(t[:, 1] - t[:, 0], t[:, 2] - t[:, 0]), axis=1)
    return t[area > 1e-6]


def pectorals(points):
    """Shade for the chest's bind pose: the line between the pectorals and under
    each one. The picture's own lines are too faint for a few dots."""
    x, y = points[:, 0], points[:, 1]
    across = x - np.interp(y, (1.09, 1.16, 1.20), (0.055, 0.074, 0.084))
    edge = y - (1.235 + 0.55 * np.maximum(np.abs(across) - 0.035, 0))
    under = np.exp(-((edge + 0.004) / 0.010) ** 2)
    between = np.exp(-(across / 0.007) ** 2) * np.where(edge > 0, y < 1.31, 0.6 * (y > 1.12))
    light = np.exp(-((edge - 0.030) / 0.018) ** 2)
    shade = np.maximum(0.26 * under, 0.18 * between)
    return 1 + 0.05 * light[:, None] - shade[:, None] * (0.8, 1.0, 1.1)


def ribbon(records, ends):
    """Makes one ribbon of the head band's end.

    It comes as four separate squares with gaps between them, which the game
    animates and this demo lays still on the back. Their short edges, in order
    down the band, are joined into a strip.
    """
    mine = np.isin(records[:, 0, 9].astype(int), ends)
    corners = records[mine].reshape(-1, 12)
    middle = corners[:, :3].mean(0)
    axis = np.linalg.svd(corners[:, :3] - middle)[2][0]
    axis *= -np.sign(axis[2]) or 1                     # head bone space: z up, so downwards
    across = np.cross(axis, (0, 1, 0))
    edges = []
    for mesh in ends:
        own = corners[corners[:, 9].astype(int) == mesh]
        own = own[np.unique(np.round(own[:, :3], 4), axis=0, return_index=True)[1]]
        own = own[np.argsort((own[:, :3] - middle) @ axis)]
        for pair in (own[:2], own[2:]):
            edges.append(pair[np.argsort(pair[:, :3] @ across)])
    edges.sort(key=lambda edge: (edge[:, :3].mean(0) - middle) @ axis)
    strip = []
    for upper, lower in zip(edges, edges[1:]):
        for triangle in ((upper[0], upper[1], lower[1]), (upper[0], lower[1], lower[0])):
            strip.append(np.array(triangle))
            strip[-1][:, 9] = upper[0, 9]
    return np.concatenate([records[~mine], np.array(strip, records.dtype)])


def drape(world, bone, meshes, world_front_to_back, ends, loose):
    """Lays the head band's ends on the back.

    The game animates them; held rigid on the head they would hang through the
    torso. Below the neck each corner moves out onto the jacket and follows its
    bone instead. Returns the corners moved.
    """
    back = world_front_to_back
    back[1] = 0
    back /= np.linalg.norm(back)
    side = np.array([back[2], 0, -back[0]])
    torso = (meshes < 200) & ~np.isin(meshes, loose)
    body, bones = world[torso].reshape(-1, 3), bone[torso].reshape(-1)
    band = np.isin(meshes, ends)
    top = world[band][..., 1].max()
    moved = []
    for t, k in zip(*np.nonzero(np.repeat(band[:, None], 3, 1))):
        q = world[t, k]
        near = np.nonzero((np.abs(body[:, 1] - q[1]) < 0.045) & (np.abs((body - q) @ side) < 0.07))[0]
        if q[1] > top - 0.07 or not len(near):
            continue
        out = near[np.argmax(body[near] @ back)]
        world[t, k] = q + back * max(0, body[out] @ back + 0.02 - q @ back)
        bone[t, k] = bones[out]
        moved.append(tuple(np.round(world[t, k], 4)))
    return set(moved)


def brimmed_hat(crown, band, segments):
    """A hat rebuilt from the original's measures (head bone space, z up): the
    brim as a ring, then the crown's wall and its top. Reducing the original to
    so few triangles tears the brim, which leaves a cap. Returns the triangles,
    the brim's first; their colours are still read from the original."""
    crown, band = crown.reshape(-1, 3), band.reshape(-1, 3)
    centre = (band[:, :2].max(0) + band[:, :2].min(0)) / 2
    def spread(points):
        offset = points[:, :2] - centre
        return np.hypot(*offset.T), np.arctan2(offset[:, 1], offset[:, 0])
    def ring(points, width):
        """Radius and height of the outermost point in each direction."""
        radius, angle = spread(points)
        found = []
        for k in range(segments):
            off = np.abs((angle - 2 * np.pi * k / segments + np.pi) % (2 * np.pi) - np.pi)
            near = np.nonzero(off < width * np.pi / segments)[0]
            best = near[radius[near].argmax()]
            found.append((radius[best], points[best, 2]))
        return found
    def at(radius, height, k):
        turn = 2 * np.pi * k / segments
        return [centre[0] + radius * np.cos(turn), centre[1] + radius * np.sin(turn), height]
    top = crown[:, 2].max()
    edge = ring(crown, 1.0)
    foot = ring(band[band[:, 2] < np.median(band[:, 2])], 1.5)
    # The crown's upper edge: what stands above the band, within its width.
    widest = max(r for r, _ in foot)
    upper = ring(crown[(crown[:, 2] > top - 0.045) & (spread(crown)[0] < widest)], 1.5)
    brim = [at(*edge[k], k) for k in range(segments)]
    base = [at(*foot[k], k) for k in range(segments)]
    lid = [at(*upper[k], k) for k in range(segments)]
    apex = [centre[0], centre[1], top - 0.008]
    flat, wall, cover = [], [], []
    for k in range(segments):
        n = (k + 1) % segments
        flat += [[base[k], brim[k], brim[n]], [base[k], brim[n], base[n]]]
        wall += [[base[k], base[n], lid[n]], [base[k], lid[n], lid[k]]]
        cover.append([lid[k], lid[n], apex])
    return np.array(flat + wall + cover)


def under_hat(hat, points):
    """True where a point of the head (bone space, z up) is above the brim: the
    hat is rigid on the head, so that part of the skull never shows."""
    rim = np.unique(np.round(hat.reshape(-1, 3), 4), axis=0)
    radius = np.hypot(*(rim[:, :2] - rim[:, :2].mean(0)).T)
    rim = rim[radius > np.quantile(radius, 0.6)]
    plane = np.linalg.lstsq(np.column_stack([rim[:, :2], np.ones(len(rim))]), rim[:, 2], rcond=None)[0]
    return points[:, 2] > points[:, :2] @ plane[:2] + plane[2] - 0.012


def surface(raw, textures):
    """Coloured points of the original model in its bind pose."""
    rng = np.random.default_rng(1)
    corners, uvs, key = raw["p"], raw["uv"], raw["texture"]
    cross = np.cross(corners[:, 1] - corners[:, 0], corners[:, 2] - corners[:, 0])
    area = np.linalg.norm(cross, axis=1)
    pick = rng.choice(len(corners), 160000, p=area / area.sum())
    root, other = np.sqrt(rng.random(len(pick))), rng.random(len(pick))
    weight = np.stack([1 - root, root * (1 - other), root * other], 1)
    position = (corners[pick] * weight[:, :, None]).sum(1)
    uv = (uvs[pick] * weight[:, :, None]).sum(1) % 1.0
    colour = np.full((len(pick), 4), 180, np.uint8)
    for k in np.unique(key[pick]):
        if k not in textures:
            continue
        where = key[pick] == k
        image = textures[k]
        h, w = image.shape[:2]
        colour[where] = image[np.minimum((uv[where, 1] * h).astype(int), h - 1),
                              np.minimum((uv[where, 0] * w).astype(int), w - 1)]
    opaque = colour[:, 3] > 127
    normal = cross[pick] / np.maximum(area[pick], 1e-12)[:, None]
    return position[opaque], normal[opaque], colour[opaque][:, [2, 1, 0]], pick[opaque]


def akira_colours(colour, mesh, points):
    """The skin evened out between pieces, and the pectorals drawn in."""
    original = colour
    colour = tone(colour, (0.86, 0.90, 0.99))
    # The hands' pictures are bluer than the arms'; the palms too grey for tone().
    hands = np.isin(mesh, (51, 52, 53, 54))
    colour[hands] = original[hands] * (0.87, 0.84, 0.84)
    colour[mesh == 75] *= (0.98, 0.93, 0.98)
    return np.clip(colour * np.where((mesh == 75)[:, None], pectorals(points), 1), 0, 255)


def wolf_colours(colour, mesh, points):
    """Lifts the hat. A shaded face loses the same amount of red, green and
    blue, so its dark brown would turn wine red and then black."""
    return np.clip(np.where(np.isin(mesh, WOLF_HAT)[:, None], colour * 1.2 + 48, colour), 0, 255)


# Everything the converter does differently for one fighter. The mesh keys are
# the ones extract_fighter wrote (the head's start at 1000).
FIGHTERS = {
    "akira": dict(
        parts=PARTS, head="AKIRA", head_tone=(0.97, 1.01, 0.98), recolour=akira_colours, chest=75,
        # The head pieces a knockout swaps (face and eyeballs), and what takes
        # their place: the other face, keyed as the skin it replaces, and mouth.
        face=(1001, 1014), knockout={2010: 1001, 2011: 2011, 2012: 2012},
        loose=LOOSE, linings=LININGS, band=BAND_ENDS, flap=116, lining=114, hat=()),
    "wolf": dict(
        # Both hands are the same three meshes. The linked skin (126-141) stays whole.
        parts=(("hat", WOLF_HAT, 8, "brim"), ("hair", WOLF_HAIR, 24, "surface"),
               ("fist", (56, 57, 58), 180, "surface"),
               ("skin", tuple(range(126, 142)), 0, "whole"), ("belt", WOLF_BELT, 0, "whole"),
               ("body", None, 390, "surface")),
        head="WOLF", head_tone=(0.96, 0.96, 0.96), recolour=wolf_colours, chest=None,
        face=(1001, 1012), knockout={2008: 1001, 2010: 2010, 2011: 2011},
        loose=WOLF_HAT + WOLF_HAIR, linings=(), band=WOLF_HAIR, flap=None, lining=-1, hat=WOLF_HAT),
}


HEAD_BONE = 1
HEAD_DOTS = 260                         # a metre of head on screen, camera close
TABLES = 256                            # colour tables a fighter may use
HIRES_COLOURS, HIRES_FIRST = 250, 2     # codes 0 and 1: nothing, and the text; 254 is a shadow


def pair_quads(index, points, group):
    """Merges neighbouring triangles into quads, flattest and squarest first."""
    normals = np.cross(points[index[:, 1]] - points[index[:, 0]], points[index[:, 2]] - points[index[:, 0]])
    normals /= np.maximum(np.linalg.norm(normals, axis=1), 1e-12)[:, None]
    edges = {}
    for t, f in enumerate(index):
        for k in range(3):
            edges[(f[k], f[(k + 1) % 3])] = (t, f[(k + 2) % 3])
    found = []
    for (q, r), (t, p) in edges.items():
        other = edges.get((r, q))
        if other is None or other[0] <= t or group[t].tobytes() != group[other[0]].tobytes():
            continue
        u, s = other
        corners = (p, q, s, r)
        flat = float(normals[t] @ normals[u])
        mean = normals[t] + normals[u]
        mean /= max(np.linalg.norm(mean), 1e-12)
        square, convex = 0.0, True
        for i in range(4):
            a = points[corners[i - 1]] - points[corners[i]]
            b = points[corners[(i + 1) % 4]] - points[corners[i]]
            convex &= float(np.cross(b, a) @ mean) > 0
            square += abs(float(a @ b)) / max(np.linalg.norm(a) * np.linalg.norm(b), 1e-12)
        if convex and flat > 0.5:
            found.append((flat - 0.25 * square, t, u, corners))
    used, quads = set(), []
    for _, t, u, corners in sorted(found, key=lambda c: -c[0]):
        if t not in used and u not in used:
            used |= {t, u}
            quads.append((t, [int(c) for c in corners]))
    for t, f in enumerate(index):
        if t not in used:
            quads.append((t, [int(f[0]), int(f[1]), int(f[2]), int(f[2])]))
    return quads


@numba.njit(parallel=True, fastmath=True)
def openness(p, facing, rays):
    """How much open space each side (front, back) of every triangle sees."""
    seen, e1, e2 = np.zeros((len(p), 2)), p[:, 1] - p[:, 0], p[:, 2] - p[:, 0]
    for i in numba.prange(len(p)):
        for k in range(len(rays)):
            d = rays[k]
            # Spread the start points over the triangle.
            a, b = (k * 0.7548776662) % 1.0, (k * 0.5698402910) % 1.0
            if a + b > 1:
                a, b = 1 - a, 1 - b
            a, b = 0.04 + 0.88 * a, 0.04 + 0.88 * b
            c = p[i, 0] + e1[i] * a + e2[i] * b
            lean = d[0] * facing[i, 0] + d[1] * facing[i, 1] + d[2] * facing[i, 2]
            hit = False
            for j in range(len(p)):
                if j == i:
                    continue
                f, g = e1[j], e2[j]
                q0, q1, q2 = d[1] * g[2] - d[2] * g[1], d[2] * g[0] - d[0] * g[2], d[0] * g[1] - d[1] * g[0]
                det = f[0] * q0 + f[1] * q1 + f[2] * q2
                if abs(det) < 1e-14:
                    continue
                t0, t1, t2 = c[0] - p[j, 0, 0], c[1] - p[j, 0, 1], c[2] - p[j, 0, 2]
                u = (t0 * q0 + t1 * q1 + t2 * q2) / det
                if u < 0 or u > 1:
                    continue
                r0, r1, r2 = t1 * f[2] - t2 * f[1], t2 * f[0] - t0 * f[2], t0 * f[1] - t1 * f[0]
                v = (d[0] * r0 + d[1] * r1 + d[2] * r2) / det
                if v >= 0 and u + v <= 1 and (g[0] * r0 + g[1] * r1 + g[2] * r2) / det > 2e-4:
                    hit = True
                    break
            if not hit:
                seen[i, 0 if lean > 0 else 1] += abs(lean)
    return seen


def turn_outwards(local, bone, clips, flip):
    """Corrects `flip` from what is visible, and finds triangles seen from both sides.

    The skin over the joints is bound to two bones, and its stored normals often
    point into the body: culled by them, a shoulder shows the stage behind it.
    """
    count = 160
    k = np.arange(count) + 0.5
    down, around = np.arccos(1 - 2 * k / count), math.pi * (1 + math.sqrt(5)) * k
    rays = np.stack([np.cos(around) * np.sin(down), np.cos(down), np.sin(around) * np.sin(down)], 1)
    rays = rays[np.random.default_rng(1).permutation(count)]
    seen = np.zeros((len(local), 2))
    for clip in clips:
        for frame in (len(clip) // 2,):
            matrix = clip[frame][bone]
            p = np.einsum("tvij,tvi->tvj", matrix[:, :, :3, :3], local) + matrix[:, :, 3, :3]
            n = np.cross(p[:, 1] - p[:, 0], p[:, 2] - p[:, 0])
            seen += openness(p, n / np.maximum(np.linalg.norm(n, axis=1), 1e-12)[:, None], rays)
    total, least = seen.sum(1), seen.min(1)
    clear = np.abs(seen[:, 0] - seen[:, 1]) > 0.05 * total
    return np.where(clear, seen[:, 1] > seen[:, 0], flip), least > np.maximum(0.1 * total, 6)


def opens_holes(points, bone, quads, two_sided, clips, least=200):
    """Winds reduced faces as they are seen, and finds those that culling would
    turn into holes.

    A reduced face can point away from the eye where the surface it replaces
    did not. Every clip is drawn from eight sides. A face mostly seen from its
    back is wound the other way round; one still found, after that, on dots that
    culling leaves empty is to be drawn from both sides. `points` are in bone
    space. Returns the quads and a mask of the latter.
    """
    size, scale = (300, 420), 200
    views = []                                         # per view: screen corners, painter's order
    corners = np.array([four for _, four in quads])
    for clip in clips:
        for frame in range(0, len(clip), max(1, len(clip) // 6)):
            matrix = clip[frame][bone]
            world = np.einsum("vij,vi->vj", matrix[:, :3, :3], points) + matrix[:, 3, :3]
            world[:, [0, 2]] -= clip[frame][0][3, [0, 2]]
            for yaw in np.arange(8) * math.pi / 4:
                right = np.array([-math.cos(yaw), 0, math.sin(yaw)])      # as the game projects: x right, looking +z
                toward = np.array([math.sin(yaw), 0, math.cos(yaw)])
                xy = np.stack([size[0] / 2 + world @ right * scale,
                               size[1] - 30 - world[:, 1] * scale], 1)
                views.append((xy, np.argsort((world @ toward)[corners].mean(1), kind="stable")))

    def faces_away(xy, four):
        q = xy[four]
        return ((q[:, 2, 0] - q[:, 0, 0]) * (q[:, 3, 1] - q[:, 1, 1]) -
                (q[:, 3, 0] - q[:, 1, 0]) * (q[:, 2, 1] - q[:, 0, 1])) <= 0

    def draw(xy, order, faces):
        image = Image.new("I", size)
        pen = ImageDraw.Draw(image)
        for f in order:
            if faces[f]:
                pen.polygon([tuple(v) for v in xy[corners[f]]], fill=int(f) + 1)
        return np.asarray(image)

    dots = np.zeros((2, len(quads)), int)              # seen from the front, from the back
    every = np.ones(len(quads), bool)
    for xy, order in views:
        seen = draw(xy, order, every)
        count = np.bincount(seen[seen > 0] - 1, minlength=len(quads))
        away = faces_away(xy, corners)
        dots[0] += np.where(away, 0, count)
        dots[1] += np.where(away, count, 0)
    turned = (dots[1] > 3 * dots[0]) & ~np.array(two_sided, bool)
    quads = [(t, ([four[0], four[3], four[2], four[1]] if four[2] != four[3]
                  else [four[0], four[2], four[1], four[1]]) if back else four)
             for (t, four), back in zip(quads, turned)]
    corners = np.array([four for _, four in quads])
    lost = np.zeros(len(quads), int)
    for xy, order in views:
        whole = draw(xy, order, every)
        culled = draw(xy, order, np.array(two_sided, bool) | ~faces_away(xy, corners))
        behind = whole[(culled == 0) & (whole > 0)]
        lost += np.bincount(behind - 1, minlength=len(quads))
    print("wound the other way", turned.sum())
    return quads, lost >= least


def head_tile(image, skin_tone):
    """A head texture's colours and the dots that are solid."""
    red, green, blue = np.moveaxis(image[..., :3], 2, 0)
    skin = np.clip((red - 90) / 50, 0, 1) * np.clip((red - blue) / red.clip(1) * 5 - 0.5, 0, 1)
    shown = np.clip(image[..., :3] * (0.94 + (np.array(skin_tone) - 0.94) * skin[..., None]), 0, 255)
    return shown, image[..., 3] != 0


def share_luts(tiles):
    """4-bit codes for every texture, faces of a like look sharing a table.

    A fighter with a table of its own for each face would not leave the VDP1
    room for the other: 704 x 448 keeps six darkened copies of every table."""
    def look(tile):
        colour = tile[0][tile[1]] if tile[1].any() else np.zeros((1, 3))
        order = colour[np.argsort(colour.sum(1))]
        return np.concatenate([part.mean(0) for part in np.array_split(np.resize(order, (max(len(order), 4), 3)), 4)])
    features = np.array([look(t) for t in tiles])
    count = min(TABLES, len(tiles))
    _, label = kmeans2(features, count, iter=40, minit="++", seed=1)
    used, owner = np.unique(label, return_inverse=True)
    luts, palettes = [], []
    for k in range(len(used)):
        own = [tiles[i][0][tiles[i][1]] for i in np.nonzero(owner == k)[0]]
        colour = np.vstack(own + [np.zeros((0, 3))]).astype(np.uint8)
        if not len(colour):
            colour = np.zeros((1, 3), np.uint8)
        tile = Image.fromarray(colour[None]).quantize(15, dither=Image.Dither.NONE)
        table = np.array((tile.getpalette()[:45] + [0] * 45)[:45]).reshape(15, 3)
        palettes.append(table)
        luts += [0] + [0x8000 | r >> 3 | (g >> 3) << 5 | (b >> 3) << 10 for r, g, b in table.tolist()]
    packed = []
    for (colour, solid), k in zip(tiles, owner):
        codes = cKDTree(palettes[k]).query(colour.reshape(-1, 3))[1].astype(np.uint8) + 1
        codes[~solid.reshape(-1)] = 0                       # code 0 is transparent
        packed.append(codes[0::2] << 4 | codes[1::2])
    return luts, packed, [int(k) for k in owner]


def hires_colours(body, face):
    """704 x 448 has 256 colours for all the VDP1 draws: the palette, and the
    code closest to every RGB555 colour. main.c darkens the tables with it."""
    def lit(luts):
        rgb = np.array(luts, int).reshape(-1, 16)[:, 1:].reshape(-1)
        rgb = np.stack([rgb & 31, rgb >> 5 & 31, rgb >> 10 & 31], -1)
        return np.vstack([np.clip(rgb + g + np.array([0, 0, 2 * (g < 0)]), 0, 31) for g in range(2, -9, -2)])
    pick = np.random.default_rng(1)
    some = [every[pick.choice(len(every), min(len(every), n), False)].astype(float)
            for every, n in ((lit(body), 14000), (lit(face), 14000))]
    centres, _ = kmeans2(np.vstack(some), HIRES_COLOURS, iter=30, minit="++", seed=1)
    centres = np.clip(np.round(centres), 0, 31).astype(int)
    every = np.arange(32768)
    codes = cKDTree(centres).query(np.stack([every & 31, every >> 5 & 31, every >> 10], -1))[1] + HIRES_FIRST
    return [0x8000 | r | g << 5 | b << 10 for r, g, b in centres], codes


def build_fighter(folder, who):
    import head                                         # it imports this file

    records = np.fromfile(folder / "tris.bin", np.float32).reshape(-1, 3, 12).astype(float)
    others = records[records[:, 0, 9] >= KNOCKOUT_FACE]
    records = records[records[:, 0, 9] < KNOCKOUT_FACE]
    inward = (np.cross(others[:, 1, :3] - others[:, 0, :3], others[:, 2, :3] - others[:, 0, :3])
              * others[:, :, 3:6].sum(1)).sum(1) < 0
    others[inward] = others[inward][:, [0, 2, 1]]
    knocked = others[others[:, 0, 9] < SHUT_FACE]
    closed = others[others[:, 0, 9] >= SHUT_FACE]
    # Preview extracts can omit the loose pieces that need a pose capture.
    keys = records[:, 0, 9].astype(int)
    parts = [part for part in who["parts"]
             if part[0] not in ("ends", "hat", "hair") or np.isin(keys, part[1]).any()]
    if len(parts) != len(who["parts"]):
        print("Preview without", ", ".join(part[0] for part in who["parts"] if part not in parts))
        who = dict(who, parts=parts,
                   band=who["band"] if np.isin(keys, who["band"]).any() else (),
                   hat=who["hat"] if np.isin(keys, who["hat"]).any() else ())
    front = records[records[:, 0, 9].astype(int) == who["lining"]]
    records = records[~np.isin(records[:, 0, 9].astype(int), who["linings"])]
    if who["band"] == BAND_ENDS:
        records = ribbon(records, BAND_ENDS)
    clips = read_clips(folder / "anim.bin")
    bind = clips[0][0]
    bone = records[:, :, 11].astype(int)
    matrix = bind[bone]                      # rows 0-2 are the axes, row 3 the origin
    local = records[:, :, 0:3]
    world = np.einsum("tvij,tvi->tvj", matrix[:, :, :3, :3], local) + matrix[:, :, 3, :3]
    normal = np.einsum("tvij,tvi->tvj", matrix[:, :, :3, :3], records[:, :, 3:6])
    face = np.cross(world[:, 1] - world[:, 0], world[:, 2] - world[:, 0])
    flip = (face * normal.sum(1)).sum(1) < 0
    body = records[:, 0, 9] < 1000                     # head_mesh() orients the head
    # The loose pieces would hide the body from the test, and need none: both
    # their sides show.
    loose = np.isin(records[:, 0, 9].astype(int), who["loose"])
    outward, both = flip.copy(), loose.copy()
    outward[~loose], both[~loose] = turn_outwards(local[~loose], bone[~loose], clips[:-1], flip[~loose])
    print("turned outwards", (body & (outward != flip)).sum(), "two-sided", (body & both).sum())
    flip = np.where(body, outward, flip)
    for array in (world, normal, bone, records):
        array[flip] = array[flip][:, [0, 2, 1]]
    draped = set()
    if who["band"]:
        # Which way is back: from a jacket's lining to its flap, or, with no
        # flap, from the eyes to the middle of the head.
        keys = records[:, 0, 9].astype(int)
        if who["flap"]:
            lining = bind[front[:, :, 11].astype(int)]
            front_to_back = (world[keys == who["flap"]].reshape(-1, 3).mean(0) -
                             (np.einsum("tvij,tvi->tvj", lining[:, :, :3, :3], front[:, :, 0:3]) +
                              lining[:, :, 3, :3]).reshape(-1, 3).mean(0))
        else:
            balls = keys == getattr(head, who["head"])["balls"]
            front_to_back = (world[(keys > 1000) & ~balls].reshape(-1, 3).mean(0) -
                             world[balls].reshape(-1, 3).mean(0))
        draped = drape(world, bone, keys, front_to_back, who["band"], who["loose"])
    raw = {"p": world, "uv": records[:, :, 6:8], "texture": records[:, 0, 8].astype(int)}
    textures = {}
    for file in folder.glob("tex_*.raw"):
        _, key, w, h = file.stem.split("_")
        textures[int(key)] = np.fromfile(file, np.uint8).reshape(int(h), int(w), 4)
    points, facing, colour, owner = surface(raw, textures)
    meshes = records[:, 0, 9].astype(int)
    colour = who["recolour"](np.asarray(colour, float), meshes[owner], points)

    # Every original mesh is a rigid piece: simplified on its own it keeps its
    # open rims, so pieces still overlap at the joints when they bend.
    # head_mesh() rebuilds the head, so its meshes (1001 and up) must not fall
    # into the "everything else" part: a second head would be drawn through it.
    triangles, group, sheets, taken, rows = [], [], [], meshes > 1000, []
    hatted, plain = [], []                             # per triangle: hat or belt; hat or hair
    worn = []                                          # per triangle: on the head, the hat
    for name, keys, budget, shape in who["parts"]:
        own = ~taken if keys is None else np.isin(meshes, keys)
        taken |= own
        if shape == "brim":                            # budget: how many sides
            frame = bind[HEAD_BONE]
            shape_local = brimmed_hat(local[meshes == keys[0]], local[meshes == keys[1]], budget)
            pieces = [(own, shape_local @ frame[:3, :3] + frame[3, :3])]
        elif shape == "hull":
            pieces = [(own, remesh.hull(np.unique(np.round(world[own].reshape(-1, 3), 4), axis=0), budget))]
        elif shape == "whole":
            pieces = [(own, world[own])]
        else:
            pieces = []
            for k in np.unique(meshes[own]):
                piece = own & (meshes == k)
                share = max(8, round(budget * piece.sum() / own.sum()))
                # The pectorals are relief: in 704 x 448 a face has one light,
                # so a reduced chest is a flat plate. It keeps its triangles.
                pieces.append((piece, trim_chest(world[piece]) if k == who["chest"]
                               else remesh.decimate(*remesh.weld(world[piece]), share)))
        for piece, new in pieces:
            paint = piece
            near = cKDTree(world[piece].reshape(-1, 3))
            rows.extend(bone[piece].reshape(-1)[near.query(new.reshape(-1, 3))[1]])
            triangles.extend(new)
            # Reduced pieces are closed enough; only the kept skin has loose sheets.
            if shape == "brim":                        # seen from above and below
                sheets.extend([True] * (2 * budget) + [False] * (len(new) - 2 * budget))
            else:
                # The belt's and the head band's ends are ribbons.
                sheets.extend(both[piece] if shape == "whole" else [name == "ends"] * len(new))
            group.extend([paint] * len(new))
            hatted.extend([name in ("hat", "belt")] * len(new))
            plain.extend([name in ("hat", "hair")] * len(new))
            worn.extend([name == "hat"] * len(new))
        print(name, sum(len(n) for _, n in pieces))
    triangles = np.array(triangles)

    corners = np.column_stack([np.round(triangles.reshape(-1, 3), 4), rows])
    vertices, index = np.unique(corners, axis=0, return_inverse=True)
    index = index.reshape(-1, 3)
    order = np.argsort(vertices[:, 3], kind="stable")          # vertices grouped by bone
    rows, vertices = vertices[order, 3].astype(int), vertices[order, :3]
    index = np.argsort(order)[index]
    bound = np.array([np.linalg.solve(bind[r, :3, :3].T, p - bind[r, 3, :3]) for p, r in zip(vertices, rows)])

    # Smooth normals: shared by every corner at one position, whatever its bone.
    face_normals = np.cross(vertices[index[:, 1]] - vertices[index[:, 0]],
                            vertices[index[:, 2]] - vertices[index[:, 0]])
    _, place = np.unique(np.round(vertices, 3), axis=0, return_inverse=True)
    place = place.reshape(-1)
    summed = np.zeros((place.max() + 1, 3))
    for k in range(3):
        np.add.at(summed, place[index[:, k]], face_normals)
    smooth = summed[place]
    smooth /= np.maximum(np.linalg.norm(smooth, axis=1), 1e-12)[:, None]
    bound_normals = np.array([np.linalg.solve(bind[r, :3, :3].T, n) for n, r in zip(smooth, rows)])

    quads = pair_quads(index, vertices, group)
    sheets = [set(index[t]) for t in np.nonzero(sheets)[0]]
    two_sided = [int(any(sheet <= set(four) for sheet in sheets)) for _, four in quads]
    quads, holes = opens_holes(bound, rows, quads, two_sided, clips[:-1])
    two_sided = [int(t or h) for t, h in zip(two_sided, holes)]
    print("two-sided against holes", sum(holes), "of", len(quads))
    trees = {}
    tiles = []
    for first, four in quads:
        paint, quad = group[first], vertices[four]
        key = paint.tobytes()
        if key not in trees:
            use = paint[owner]
            trees[key] = (cKDTree(np.hstack([points[use], facing[use] * 0.03])), colour[use])
        tree, colours = trees[key]
        n = np.cross(quad[2] - quad[0], quad[3] - quad[1])
        n /= max(np.linalg.norm(n), 1e-12)
        longest = max(np.linalg.norm(quad[i] - quad[i - 1]) for i in range(4))
        side = 16 if longest > 0.055 and not plain[first] else 8
        # The VDP1 maps the pattern onto A, B, C, D. Each texel averages 3 x 3
        # samples so small details do not turn into noise.
        step = (np.arange(side * 3) + 0.5) / (side * 3)
        u, v = np.meshgrid(step, step)
        top = quad[0] + (quad[1] - quad[0]) * u[..., None]
        bottom = quad[3] + (quad[2] - quad[3]) * u[..., None]
        texel = top + (bottom - top) * v[..., None]
        _, near = tree.query(np.hstack([texel.reshape(-1, 3), np.tile(n * 0.03, (u.size, 1))]))
        mean = colours[near].reshape(side, 3, side, 3, 3).mean((1, 3))
        tiles.append((np.clip(mean * 0.96, 0, 255), np.ones((side, side), bool)))

    face = getattr(head, who["head"])
    skull = head.orient(records[records[:, 0, 9] >= 1000])
    swapped = np.isin(skull[:, 0, 9].astype(int), who["face"])
    other = knocked[np.isin(knocked[:, 0, 9], list(who["knockout"]))]    # its ears stay
    meshes_of_it = other[:, 0, 9].copy()
    for mesh, key in who["knockout"].items():
        other[meshes_of_it == mesh, :, 9] = key
    other = head.orient(np.concatenate([skull[~swapped], other]))[(~swapped).sum():]
    # The mouth's inside is thinner than its polygons are worth.
    budgets = dict(face["budgets"])
    budgets.update({key: 24 for key in who["knockout"].values() if key >= KNOCKOUT_FACE})
    resting = [-100 if tuple(np.round(p, 4)) in draped else 0 for p in vertices]
    for v in np.unique(index[np.array(hatted)]):
        resting[v] = -12                               # the hat and belt paint over what they sit on
    depth = resting
    # Quads and vertices are one of: the face a knockout hides, the body, the
    # rest of the head, or the face a knockout shows. The file keeps them in that
    # order, so that standing, knocked out and the head alone are each one run.
    HIDDEN, BODY, HEAD, SHOWN = range(4)
    group_of_quad = [HEAD if worn[first] else BODY for first, _ in quads]
    group_of_vertex = np.full(len(vertices), BODY)
    for (_, four), which in zip(quads, group_of_quad):
        if which == HEAD:
            group_of_vertex[four] = HEAD
    group_of_vertex = group_of_vertex.tolist()
    is_head = [False] * len(quads)
    for which, part in ((HIDDEN, skull[swapped]), (HEAD, skull[~swapped]), (SHOWN, other)):
        points, turned, shell, images, sheets, behind = head.build(part, textures, budgets, HEAD_DOTS, face)
        shown = np.ones(len(shell), bool)
        if who["hat"]:
            hidden = under_hat(records[np.isin(records[:, 0, 9].astype(int), who["hat"]), :, :3], points)
            shown = ~np.array([hidden[four].all() for four in shell])
        first = len(vertices)
        depth = depth + [0] * len(points)
        for four, push in zip(shell, behind):
            for k in four:
                depth[first + k] = push
        vertices = np.vstack([vertices, points])
        bound, bound_normals = np.vstack([bound, points]), np.vstack([bound_normals, turned])
        rows = np.concatenate([rows, [HEAD_BONE] * len(points)])
        group_of_vertex += [which] * len(points)
        two_sided += [sheet for sheet, seen in zip(sheets, shown) if seen]
        for four, image, seen in zip(shell, images, shown):
            if not seen:
                continue
            quads.append((0, [first + k for k in four]))
            tiles.append(head_tile(image, who["head_tone"]))
            group_of_quad.append(which)
            is_head.append(True)
        print("head quads", shown.sum())
        if which == HIDDEN:
            # head.build puts the eyeballs' two quads last. While the fighter
            # blinks they show what the shut face has there instead.
            eyes = len(quads) - 2
            # The shut face is several meshes: each is sampled from its own texture.
            area = np.linalg.norm(np.cross(closed[:, 1, :3] - closed[:, 0, :3],
                                           closed[:, 2, :3] - closed[:, 0, :3]), axis=1)
            parts = [head.samples(closed[own], textures, max(1, int(120000 * area[own].sum() / area.sum())),
                                  (closed[own][0, 0, 9],) if face["glare"] else ())
                     for own in (closed[:, 0, 8] == texture for texture in np.unique(closed[:, 0, 8]))]
            p, n, colour = (np.concatenate(column) for column in zip(*parts))
            tree = cKDTree(np.hstack([p, n * 0.01]))
            lids = [head_tile(head.picture(tree, colour, vertices[quads[f][1]], HEAD_DOTS, True),
                              who["head_tone"]) for f in (eyes, eyes + 1)]

    faces, count = len(quads), len(vertices)
    tiles += lids                                       # two textures with no face of their own
    by_face = np.argsort(group_of_quad, kind="stable")
    by_vertex = np.argsort(group_of_vertex, kind="stable")
    moved = np.argsort(by_vertex)                       # old vertex number -> new
    print("%d triangles in %d quads" % (len(triangles), faces))
    luts, packed, owners = share_luts(tiles)
    frames = [clip[0::2] for clip in clips]
    textures = [(t[1].shape[1], t[1].shape[0], k, data) for t, data, k in zip(tiles, packed, owners)]
    assert by_face.tolist().index(eyes + 1) == by_face.tolist().index(eyes) + 1
    return dict(
        faces=faces, vertices=count,
        face_first=group_of_quad.count(HIDDEN), faces_standing=faces - group_of_quad.count(SHOWN),
        head_first=group_of_quad.count(HIDDEN) + group_of_quad.count(BODY),
        head_vertex_first=group_of_vertex.count(HIDDEN) + group_of_vertex.count(BODY),
        vertices_standing=count - group_of_vertex.count(SHOWN),
        eye_face=by_face.tolist().index(eyes),
        shut=struct.unpack("<2i", (folder / "lids.bin").read_bytes()),
        head=np.array(is_head + [True] * len(lids))[np.concatenate([by_face, [faces, faces + 1]])],
        textures=[textures[f] for f in by_face] + textures[faces:],
        luts=luts,
        indices=moved[np.array([four for _, four in quads])[by_face]].ravel(),
        two_sided=np.array(two_sided)[by_face],
        positions=np.round(bound * 65536)[by_vertex],
        behind=np.array(depth)[by_vertex],
        bones=rows[by_vertex], normals=np.clip(np.round(bound_normals * 16384), -32767, 32767)[by_vertex],
        clips=[np.array([[np.round(np.concatenate(
            [m[0, :3], m[1, :3], m[2, :3], m[3, :3] - [frame[0][3][0], 0, frame[0][3][2]]]) * 65536)
            for m in frame] for frame in clip]) for clip in frames])


def blob(fighter):
    """One fighter as main.c reads it from the disc: fighter_header_t in
    fighter_data.h, the texture records, the arrays, then the texels."""
    sections = []                       # each starts on a 4-byte boundary
    def put(array, kind):
        data = np.asarray(array).astype(kind).tobytes()
        sections.append(data + bytes(-len(data) % 4))
    put(fighter["luts"], ">u2")
    put(fighter["indices"], ">u2")
    put(fighter["two_sided"], "u1")
    put(fighter["positions"], ">i4")
    put(fighter["behind"], "i1")
    put(fighter["bones"], "u1")
    put(fighter["normals"], ">i2")
    for clip in fighter["clips"]:
        put(clip, ">i4")

    header_bytes = 40 * 4
    records = header_bytes                              # one per face
    at = records + 12 * len(fighter["textures"])
    offsets = []
    for data in sections:
        offsets.append(at)
        at += len(data)
    table, texels = [], []
    for width, height, lut, data in fighter["textures"]:
        data = data.tobytes()
        table.append(struct.pack(">4HI", width, height, lut, 0, at))
        texels.append(data + bytes(-len(data) % 4))
        at += len(texels[-1])
    header = [0x5646334B, fighter["vertices"], fighter["faces"], len(fighter["luts"]) // 16]
    header += [len(clip) for clip in fighter["clips"]]
    header += [records] + offsets
    header += [fighter[k] for k in ("face_first", "faces_standing", "vertices_standing", "head_first", "head_vertex_first", "eye_face")]
    header += fighter["shut"]
    assert len(header) * 4 == header_bytes
    return struct.pack(">40I", *header) + b"".join(table + sections + texels)


def write_fighters(sides):
    """P1.BIN and P2.BIN for the disc, and fighter.h with what both share."""
    fighters = []
    for name, folder in sides:
        print("==", name)
        fighters.append(build_fighter(folder, FIGHTERS[name]))
    body, face = [], []
    for fighter in fighters:
        lut = np.array(fighter["luts"]).reshape(-1, 16)
        owner = [t[2] for t in fighter["textures"]]
        owner = np.array(owner)
        body.extend(lut[owner[~fighter["head"]]])
        face.extend(lut[owner[fighter["head"]]])
    palette, codes = hires_colours(body, face)
    disc = OUT / "disc"
    disc.mkdir(exist_ok=True)
    sizes = []
    for side, fighter in enumerate(fighters):
        data = blob(fighter)
        (disc / ("P%d.BIN" % (side + 1))).write_bytes(data)
        sizes.append(len(data))
        print("P%d: %d faces, %d vertices, %d colour tables, %d bytes" % (
            side + 1, fighter["faces"], fighter["vertices"], len(fighter["luts"]) // 16, len(data)))
    out = ["/* Generated: what the two fighters on the disc share. */",
           "enum { HIRES_FIRST = %d };" % HIRES_FIRST,
           "static const uint16_t hires_palette[%d] = {%s};" % (len(palette), words(palette)),
           "static const uint8_t hires_code[32768] = {%s};" % ",".join(map(str, codes)),
           "enum { %s };" % ", ".join("CLIP_" + n for n in CLIP_NAMES),
           "#define MAX_VERTICES %d" % max(f["vertices"] for f in fighters),
           "#define MAX_FACES %d" % max(f["faces"] for f in fighters),
           "#define MAX_HEAD_FACES %d" % max(f["faces"] - f["head_first"] for f in fighters)]
    out += ["#define P%d_BYTES %du" % (i + 1, n) for i, n in enumerate(sizes)]
    (OUT / "fighter.h").write_text("\n".join(out) + "\n", encoding="ascii")


if __name__ == "__main__":
    OUT.mkdir(exist_ok=True)
    if "--fighter-only" not in sys.argv:
        write_stage(stage_triangles(Path(sys.argv[1])))
    if "--stage-only" not in sys.argv:
        sides = [a.split("=", 1) for a in sys.argv[2:] if "=" in a]
        if len(sides) != 2:
            sys.exit("usage: prepare.py <gamedata> <name>=<dump dir> <name>=<dump dir>")
        write_fighters([(name, Path(folder)) for name, folder in sides])
