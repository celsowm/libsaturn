#!/usr/bin/env python3
"""Turns stage 08 of the user's own VF3tb dump into generated/stage_data.h.

    python convert.py <directory holding ST08.POL/TEX and ST08_E.POL/TEX>

The output holds Sega's data: it is git-ignored and must not be redistributed.
Floors become one top-down 4bpp picture for RBG0; everything else is merged into
textured panels for the CPU to draw into NBG0.
"""
import math
import struct
import sys
from collections import Counter
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw

UNIT = 12                  # world units per stage unit
FLOOR_Y = 0.2              # the lower floor, stage units
DECK_Y = 2.875             # the marble on both sides of the platform
# The platform between x = -8 and 8 is one profile along z: from the aisle up
# to the carpets. Each step starts at this |x| and lies at this height.
STEPS = [(0.0, 2.52), (1.6, 2.66), (2.0, 2.80), (2.4, 2.945), (3.6, 3.09), (4.0, 3.235), (4.4, 3.375)]
EXTENT = 24.0              # the floor picture covers -EXTENT..EXTENT on x and z
SIZE = 512
FINE = 2                   # floor samples per dot and axis
MAX_PANELS = 1500
ORBIT = 5.5                # main.c: RADIUS and EYE_HEIGHT, in stage units
EYE_Y = STEPS[-1][1] + 1.5
FOCAL = 280                # main.c: screen dots per unit of x/z
SECTORS = 64               # of the camera circle, each with its list of visible panels
MAX_SIDE = 255             # texels per panel side; main.c relies on it
TEXEL_BUDGET = 670 * 1024  # bytes of wall texture in Work RAM
SKY = [(0, 0, 0), (30, 22, 30), (60, 40, 36)]   # clear, upper and lower backdrop


def u16(d, o):
    return struct.unpack_from("<H", d, o)[0]


def u32(d, o):
    return struct.unpack_from("<I", d, o)[0]


def twiddled(x, y, w, h):
    side = min(w, h)
    index = ((x if w > h else y) // side) * side * side
    bit = 0
    while (1 << bit) < side:
        index |= ((y >> bit) & 1) << (bit * 2)
        index |= ((x >> bit) & 1) << (bit * 2 + 1)
        bit += 1
    return index


def texel(fmt, v):
    """RGBA from ARGB1555, RGB565 or ARGB4444."""
    if fmt == 0:
        return ((v >> 10 & 31) << 3, (v >> 5 & 31) << 3, (v & 31) << 3, 255 if v & 0x8000 else 0)
    if fmt == 1:
        return ((v >> 11 & 31) << 3, (v >> 5 & 63) << 2, (v & 31) << 3, 255)
    return ((v >> 8 & 15) * 17, (v >> 4 & 15) * 17, (v & 15) * 17, (v >> 12) * 17)


def textures(pol, tex):
    out = []
    table = u32(pol, 0x14)
    for i in range(u16(pol, 0x0E)):
        dims, flags, offset = struct.unpack_from("<III", pol, table + i * 16)
        w, h, fmt, layout = dims & 0xFFFF, dims >> 16, flags & 0xFF, flags >> 8 & 0xFF
        pixels = [(128, 128, 128, 255)] * (w * h)
        if fmt <= 2 and layout in (1, 3, 9, 13):
            for y in range(h):
                for x in range(w):
                    if layout == 3:
                        code = tex[offset + 2048 + (twiddled(x & ~1, y & ~1, w, h) >> 2)]
                        at = offset + code * 8 + ((x & 1) * 2 + (y & 1)) * 2
                    else:
                        at = offset + 2 * (y * w + x if layout == 9 else twiddled(x, y, w, h))
                    pixels[y * w + x] = texel(fmt, u16(tex, at))
        out.append((w, h, pixels))
    return out


def sample(texture, u, v):
    if texture is None:
        return (150, 150, 150, 255)
    w, h, pixels, flip = texture
    x, y = math.floor(u * w), math.floor(v * h)
    # A flipped axis mirrors every other copy: the carpets' gold edge is drawn
    # on one side of the texture only.
    if flip & 2 and x // w & 1:
        x = -1 - x
    if flip & 1 and y // h & 1:
        y = -1 - y
    return pixels[y % h * w + x % w]


def triangles(path_pol, path_tex):
    """Yields (mesh key, texture, three (position, normal, uv) corners)."""
    pol = path_pol.read_bytes()
    bank = textures(pol, path_tex.read_bytes())
    slots = [u32(pol, u32(pol, 0x10) + i * 4) for i in range(u16(pol, 0x0C))]
    starts = sorted({s & ~1 for s in slots if s & 1})
    seen, flipped = {}, {}
    for number, start in enumerate(starts):
        end = starts[number + 1] if number + 1 < len(starts) else len(pol)
        pos = start + 0x18
        while pos + 8 <= end and u32(pol, pos) != 0:
            index, size = u32(pol, pos + 0x20), u32(pol, pos + 0x4C)
            flip = u32(pol, pos + 8) >> 17 & 3        # PowerVR TSP word: flip V, flip U
            texture = None if index == 0xFFFFFFFF else flipped.setdefault(
                (index, flip), bank[index] + (flip,))
            cursor, stop = pos + 0x50, pos + 0x50 + size
            while cursor < stop:
                kind, count = struct.unpack_from("<II", pol, cursor)
                cursor += 8
                records = []
                for _ in range(count * 3 if kind & 8 else count):
                    second = u32(pol, cursor + 4)
                    if second & 0x7F800000 == 0x7F800000 and second & 0x007FFFFF:
                        records.append(seen[cursor - (0xFFFFFFF8 - second)])
                        seen[cursor] = records[-1]
                        cursor += 8
                    else:
                        f = struct.unpack_from("<8f", pol, cursor)
                        records.append((f[0:3], f[3:6], f[6:8]))
                        seen[cursor] = records[-1]
                        cursor += 32
                step = 3 if kind & 8 else 1
                for i in range(0, len(records) - 2, step):
                    yield (path_pol.name, pos), texture, records[i:i + 3]
            pos = stop


def is_floor(tri):
    """0: lower floor, 1: carpets, 2: other levels, None: something else."""
    ys = [c[0][1] for c in tri]
    if max(ys) - min(ys) > 0.05 or sum(c[1][1] for c in tri) < 1.5:
        return None
    if abs(ys[0] - FLOOR_Y) < 0.15:
        return 0
    # The marble aisle between the carpets is at 2.52.
    if 2.45 <= ys[0] <= 3.45 and max(abs(c[0][2]) for c in tri) <= 8.05:
        return 1 if ys[0] >= STEPS[-1][1] - 0.05 and min(abs(c[0][0]) for c in tri) >= 4.3 else 2
    return None


GRID = SIZE * FINE
# The floor picture holds two maps; main.c, plane(), undoes them.
SPLIT = 240                # rows above: the lower floor, below: the platform top


def rasterise_floor(layer, height, texture, tri, which):
    if which:                                         # z across at 32 dots a unit, x down at 17
        pts = [((c[0][2] + 8) * 32 * FINE, (SPLIT + (c[0][0] + 8) * 17) * FINE) for c in tri]
    else:                                             # x across at 32/3, z down at 5
        pts = [((c[0][0] + EXTENT) * GRID / (2 * EXTENT), (c[0][2] + EXTENT) * 5 * FINE) for c in tri]
    rows = (SPLIT * FINE, GRID) if which else (0, SPLIT * FINE)
    (x0, y0), (x1, y1), (x2, y2) = pts
    area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)
    if abs(area) < 1e-6:
        return
    y_world = tri[0][0][1]
    for py in range(max(rows[0], int(min(y0, y1, y2))), min(rows[1], int(max(y0, y1, y2)) + 1)):
        for px in range(max(0, int(min(x0, x1, x2))), min(GRID, int(max(x0, x1, x2)) + 1)):
            x, y = px + 0.5, py + 0.5
            a = ((x1 - x) * (y2 - y) - (x2 - x) * (y1 - y)) / area
            b = ((x2 - x) * (y0 - y) - (x0 - x) * (y2 - y)) / area
            c = 1 - a - b
            if min(a, b, c) < -1e-4 or y_world < height[py * GRID + px]:
                continue
            u = a * tri[0][2][0] + b * tri[1][2][0] + c * tri[2][2][0]
            v = a * tri[0][2][1] + b * tri[1][2][1] + c * tri[2][2][1]
            r, g, bl, alpha = sample(texture, u, v)
            if alpha >= 128:
                layer[py * GRID + px] = (r, g, bl)
                height[py * GRID + px] = y_world


def fill_gaps(picture):
    """The platform top has floor only under the carpets and their ends. The
    empty dots show along the canvas's cut and through gaps between panels:
    next to a floor they repeat its edge, further away they get a patch of the
    marble at one end of the platform (16 dots in from the edge of the map)."""
    empty, bleed = (8, 6, 6), 4
    patch = [[picture[(SPLIT + 4 + j) * SIZE + 14 + i] for i in range(32)] for j in range(48)]
    floor = picture[SPLIT * SIZE:]
    for y in range(SPLIT, SIZE):
        for x in range(SIZE):
            if floor[(y - SPLIT) * SIZE + x] != empty:
                continue
            near = [floor[(y + d - SPLIT) * SIZE + x] for k in range(1, bleed + 1) for d in (-k, k)
                    if SPLIT <= y + d < SIZE]
            picture[y * SIZE + x] = next((c for c in near if c != empty), patch[(y - SPLIT) % 48][x % 32])


def panels(tris):
    """Merges the triangles of one mesh that share an axis plane and touch."""
    groups = {}
    for mesh, texture, tri in tris:
        n = [sum(c[1][i] for c in tri) / 3 for i in range(3)]
        axis = max(range(3), key=lambda i: abs(n[i]))
        sign = 1 if n[axis] >= 0 else -1
        plane = sum(c[0][axis] for c in tri) / 3
        groups.setdefault((mesh, axis, sign, round(plane * 4)), []).append((texture, tri, plane))
    out = []
    for (_, axis, sign, _), members in groups.items():
        parts = []                                   # [vertex set, members]
        for member in members:
            keys = {tuple(round(v, 2) for v in c[0]) for c in member[1]}
            joined = [keys, [member]]
            for part in parts[:]:
                if part[0] & keys:
                    joined[0] |= part[0]
                    joined[1] += part[1]
                    parts.remove(part)
            parts.append(joined)
        for keys, part in parts:
            points = [c[0] for _, tri, _ in part for c in tri]
            lo = [min(p[i] for p in points) for i in range(3)]
            hi = [max(p[i] for p in points) for i in range(3)]
            if all(abs(p[0]) <= 19.55 and abs(p[2]) <= 8.0 and p[1] <= (3.4 if abs(p[0]) <= 8.3 else 2.9)
                   for p in points):
                continue        # buried inside the deck plane
            plane = sum(m[2] for m in part) / len(part)
            # One-sided, and the camera never leaves its circle.
            reach = (EYE_Y, EYE_Y) if axis == 1 else (-ORBIT, ORBIT)
            if (sign > 0 and plane >= reach[1]) or (sign < 0 and plane <= reach[0]):
                continue
            lo[axis] = hi[axis] = plane
            u_axis, v_axis = tex_axes(axis)
            for low, high in split_at_deck(lo, hi, axis):
                size = (high[u_axis] - low[u_axis]) * (high[v_axis] - low[v_axis])
                wlo, whi = world(low), world(high)
                if size < 0.2 or wlo[u_axis] == whi[u_axis] or wlo[v_axis] == whi[v_axis]:
                    continue
                out.append(dict(lo=low, hi=high, axis=axis, sign=sign, size=size,
                                solid=axis == 2 and abs(abs(plane) - 8.0) < 0.05 and
                                low[1] < 0.5 and high[1] > DECK_Y - 0.4,
                                tris=[(texture, tri) for texture, tri, _ in part]))
    out.sort(key=lambda p: -p["size"])
    return out[:MAX_PANELS]


def split_at_deck(lo, hi, axis):
    """Cuts a wall that crosses the deck plane in two. main.c draws what is
    below the plane before the deck and what is above it after, which is the
    right order from any eye above the deck; one tall panel cannot be both."""
    if axis == 1 or lo[1] >= DECK_Y or hi[1] <= DECK_Y + 2 / UNIT:
        return [(lo, hi)]
    upper = ([lo[0], DECK_Y, lo[2]], hi)
    if lo[1] > DECK_Y - 0.4:
        return [upper]                               # only a sliver is below
    return [(lo, [hi[0], DECK_Y, hi[2]]), upper]


def staircase(tris):
    """The platform's treads and risers and the side decks, in the order main.c
    paints them: from the lowest up. Seen from above, a higher surface always
    hides a lower one. The top level, the carpets, belongs to RBG0. The camera
    stays over the platform, so the outer faces are never seen."""
    near = [(texture, tri) for _, texture, tri in tris
            if all(abs(c[0][2]) <= 8.3 and 2.2 <= c[0][1] <= 3.45 for c in tri)]

    def facing(axis, sign, low, high):
        return [(texture, tri) for texture, tri in near
                if sign * sum(c[1][axis] for c in tri) > 2.0 and
                all(low <= c[0][1] <= high for c in tri)]

    def tread(left, right, y):
        part = [t for t in facing(1, 1, y - 0.05, y + 0.05)
                if min(c[0][0] for c in t[1]) < right and max(c[0][0] for c in t[1]) > left]
        for z in range(-8, 8, 4):                     # in pieces, for finer textures
            out.append(dict(lo=[left, y, z], hi=[right, y, z + 4], axis=1, sign=1, tris=part))

    out, decks = [], False
    for number, (x, y) in enumerate(STEPS):
        if not decks and y > DECK_Y:
            decks = True
            for left, right in ((-19.55, -13.8), (-13.8, -8.0), (8.0, 13.8), (13.8, 19.55)):
                tread(left, right, DECK_Y)
        top = number + 1 == len(STEPS)
        end = 8.0 if top else STEPS[number + 1][0]
        for side in (-1, 1) if number else ():
            below = STEPS[number - 1][1]
            part = [t for t in facing(0, -side, below - 0.05, y + 0.05)
                    if all(abs(c[0][0] - side * x) < 0.15 for c in t[1])]
            for z in range(-8, 8, 4):
                out.append(dict(lo=[side * x, below, z], hi=[side * x, y, z + 4], axis=0, sign=-side,
                                tris=part))
        if top:
            break
        for side in ((-1, 1) if number else (0,)):
            tread(*((min(side * x, side * end), max(side * x, side * end)) if side else (-end, end)), y)
    for panel in out:
        panel.update(size=1e9, solid=True)
    return out


def is_rail(tri):
    """The posts and chains along x = -8 and 8, above the deck."""
    return all(7.8 <= abs(c[0][0]) <= 8.3 and abs(c[0][2]) <= 8.1 and 3.38 <= c[0][1] <= 6.0
               for c in tri)


def rails(tris):
    """Each rail flattened onto one plane, once for each side it is seen from."""
    out = []
    for side in (-1, 1):
        part = [(texture, tri) for _, texture, tri in tris if side * tri[0][0][0] > 0]
        if not part:
            continue
        top = max(c[0][1] for _, tri in part for c in tri)
        for sign in (-1, 1):
            for z in (-8, 0):
                out.append(dict(lo=[side * 8.05, STEPS[-1][1], z], hi=[side * 8.05, top, z + 8], axis=0,
                                sign=sign, size=1e9, tris=part, thin=True))
    return out


def tex_axes(axis):
    """(u, v) world axes of a panel's texture: walls run sideways and down."""
    return (0, 2) if axis == 1 else (2 - axis, 1)


def wanted_density(panel):
    """Texels per stage unit that match the screen where the panel comes
    closest to the camera, but no more than the original texture holds.
    0 for a panel that is never in view."""
    lo, hi, axis = panel["lo"], panel["hi"], panel["axis"]
    sides = [[lo[i] + (hi[i] - lo[i]) * k / n for k in range(n + 1)]
             for i in range(3) for n in [min(16, max(2, math.ceil(hi[i] - lo[i]))) if i != axis else 1]]
    sides[axis] = sides[axis][:1]
    closest = 1e9
    for step in range(48):
        s, c = math.sin(step * math.pi / 24), math.cos(step * math.pi / 24)
        eye = (-s * ORBIT, EYE_Y, -c * ORBIT)
        if (eye[axis] - lo[axis]) * panel["sign"] <= 0:
            continue
        for x in sides[0]:
            for z in sides[2]:
                rx, rz = x - eye[0], z - eye[2]
                depth = rx * s + rz * c
                # Wider than the view at the widest zoom.
                if not 0.9 < depth < closest or abs(rx * c - rz * s) > depth + 0.5:
                    continue
                if any(-0.75 * depth - 0.5 < y - EYE_Y < 0.65 * depth + 0.5 for y in sides[1]):
                    closest = depth
    if closest == 1e9:
        return 0
    u_axis, v_axis = tex_axes(axis)
    source = 0
    for texture, tri in panel["tris"]:
        if texture is None:
            continue
        p = [(c[0][u_axis], c[0][v_axis]) for c in tri]
        t = [(c[2][0] * texture[0], c[2][1] * texture[1]) for c in tri]
        area = [abs((q[1][0] - q[0][0]) * (q[2][1] - q[0][1]) -
                    (q[2][0] - q[0][0]) * (q[1][1] - q[0][1])) for q in (p, t)]
        if area[0] > 1e-3:
            source = max(source, math.sqrt(area[1] / area[0]))
    return min(FOCAL / max(closest, 2.0), max(source, 2.0))


def share_texels(baked):
    """The hall repeats itself: panels that look the same use one texture.
    Returns the index of the texture each panel uses."""
    kept, use = {}, []
    for index, (w, h, texels) in enumerate(baked):
        for other in kept.setdefault((w, h), []):
            limit, total = 8 * 3 * w * h, 0
            for a, b in zip(texels, baked[other][2]):
                if a is None or b is None:
                    total += 0 if a is b else 200
                else:
                    total += abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2])
                if total > limit:
                    break
            else:
                use.append(other)
                break
        else:
            kept[(w, h)].append(index)
            use.append(index)
    return use


def extent(panel, scale):
    u_axis, v_axis = tex_axes(panel["axis"])
    density = panel["density"] * scale
    return tuple(min(MAX_SIDE, max(2, round((panel["hi"][i] - panel["lo"][i]) * density)))
                 for i in (u_axis, v_axis))


def bake(panel, scale):
    """(width, height, texels) with None where the panel has no surface."""
    u_axis, v_axis = tex_axes(panel["axis"])
    w, h = extent(panel, scale)
    sw, sh = w * 2, h * 2                          # 2x2 samples per texel
    lo, hi = panel["lo"], panel["hi"]
    colour = [None] * (sw * sh)
    nearest = [-1e9] * (sw * sh)
    for texture, tri in panel["tris"]:
        pts = []
        for c in tri:
            x = (c[0][u_axis] - lo[u_axis]) / (hi[u_axis] - lo[u_axis]) * sw
            y = (c[0][v_axis] - lo[v_axis]) / (hi[v_axis] - lo[v_axis]) * sh
            pts.append((x, sh - y if v_axis == 1 else y))
        (x0, y0), (x1, y1), (x2, y2) = pts
        area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)
        if abs(area) < 1e-6:
            continue
        for py in range(max(0, int(min(y0, y1, y2))), min(sh, int(max(y0, y1, y2)) + 1)):
            for px in range(max(0, int(min(x0, x1, x2))), min(sw, int(max(x0, x1, x2)) + 1)):
                x, y = px + 0.5, py + 0.5
                a = ((x1 - x) * (y2 - y) - (x2 - x) * (y1 - y)) / area
                b = ((x2 - x) * (y0 - y) - (x0 - x) * (y2 - y)) / area
                c = 1 - a - b
                if min(a, b, c) < -1e-4:
                    continue
                depth = panel["sign"] * (a * tri[0][0][panel["axis"]] + b * tri[1][0][panel["axis"]] +
                                         c * tri[2][0][panel["axis"]])
                if depth < nearest[py * sw + px]:
                    continue
                u = a * tri[0][2][0] + b * tri[1][2][0] + c * tri[2][2][0]
                v = a * tri[0][2][1] + b * tri[1][2][1] + c * tri[2][2][1]
                rgba = sample(texture, u, v)
                if rgba[3] >= 128:
                    colour[py * sw + px] = rgba[:3]
                    nearest[py * sw + px] = depth
    texels = []
    for y in range(h):
        for x in range(w):
            hit = [colour[(2 * y + j) * sw + 2 * x + i] for j in (0, 1) for i in (0, 1)]
            hit = [c for c in hit if c is not None]
            texels.append(tuple(sum(c[i] for c in hit) // len(hit) for i in range(3))
                          if len(hit) >= (1 if panel.get("thin") else 2) else None)
    if panel.get("solid"):
        # A tread stops just short of the next riser: carry its rows across.
        # Then mirror the nearest rows into whatever is left open, or the floor
        # shows through.
        for y in range(h):
            row = texels[y * w:y * w + w]
            for x in range(w):
                near = [row[k] for k in (x - 1, x + 1, x - 2, x + 2) if 0 <= k < w and row[k]]
                if row[x] is None and near:
                    texels[y * w + x] = near[0]
        for x in range(w):
            column = [y for y in range(h) if texels[y * w + x] is not None]
            source = {y: texels[y * w + x] for y in column}
            for y in range(h):
                if column and y not in source:
                    edge = min(column, key=lambda k: abs(k - y))
                    texels[y * w + x] = source.get(2 * edge - y, source[edge])
    return w, h, texels


def world(point):
    """World units; heights keep eighths, or the steps come out uneven."""
    return (round(point[0] * UNIT), round((point[1] - FLOOR_Y) * UNIT * 8) / 8, round(point[2] * UNIT))


def close_joints(corners, found, first):
    """Stairs lean a little and rounding opens gaps of a unit between a riser
    and its treads: stretch the riser to meet them."""
    treads = [c for c, p in zip(corners[first:], found[first:]) if p["axis"] == 1 and p["sign"] > 0]
    for (lo, hi), panel in list(zip(corners, found))[first:]:
        axis = panel["axis"]
        if axis == 1:
            continue
        along = 2 - axis
        for low, high in treads:
            if (min(abs(low[axis] - lo[axis]), abs(high[axis] - lo[axis])) > 1 or
                    min(hi[along], high[along]) <= max(lo[along], low[along])):
                continue
            if 0 < low[1] - hi[1] <= 2:
                hi[1] = low[1]
            elif 0 < lo[1] - low[1] <= 2:
                lo[1] = low[1]


def outline(points, s, c, focal, size):
    """A world-unit polygon as main.c projects it, in picture dots."""
    view = []
    eye = world((-s * ORBIT, EYE_Y, -c * ORBIT))
    for x, y, z in points:
        rx, rz = x - eye[0], z - eye[2]
        view.append((rx * c - rz * s, eye[1] - y, rx * s + rz * c))
    out = []
    for a, b in zip(view[-1:] + view[:-1], view):
        if (a[2] >= 12) != (b[2] >= 12):
            t = (12 - a[2]) / (b[2] - a[2])
            out.append(tuple(a[i] + (b[i] - a[i]) * t for i in range(3)))
        if b[2] >= 12:
            out.append(b)
    return [(size[0] / 2 + p[0] * focal / p[2], size[0] * 100 / 320 + p[1] * focal / p[2]) for p in out]


def visibility(corners, found, opaque, steps):
    """The sectors each panel is seen from. Walks each view front to back in
    main.c's painting order reversed and keeps what is not yet covered."""
    size, focal = (960, 672), 600                     # the widest zoom at 3 dots a dot, for slivers
    eye_y = world((0, EYE_Y, 0))[1]
    top = world((0, STEPS[-1][1], 0))[1]
    deck = world((0, DECK_Y, 0))[1] + 2
    carpets = [[(x, top, z) for x, z in ((a, -96), (b, -96), (b, 96), (a, 96))]
               for a, b in ((round(STEPS[-1][0] * UNIT), 96), (-96, -round(STEPS[-1][0] * UNIT)))]
    seen = [0] * len(found)
    samples = SECTORS * 4
    for sample in range(samples):
        s, c = math.sin(sample * 2 * math.pi / samples), math.cos(sample * 2 * math.pi / samples)
        eye = (-s * ORBIT * UNIT, eye_y, -c * ORBIT * UNIT)
        sectors = 1 << sample // 4 | (1 << (sample // 4 - 1) % SECTORS if sample % 4 == 0 else 0)

        def key(i):
            lo, hi = corners[i]
            return sum(max(abs(lo[k] - eye[k]), abs(hi[k] - eye[k])) ** 2 for k in range(3))

        loose = sorted(range(steps, len(found)), key=key)
        order = ([i for i in loose if corners[i][1][1] > deck] + [-1, -2] +
                 list(range(steps - 1, -1, -1)) + [i for i in loose if corners[i][1][1] <= deck])
        free = Image.new("1", size, 1)
        for i in order:
            if i < 0:
                points = carpets[i]
            else:
                lo, hi = corners[i]
                axis = found[i]["axis"]
                if (eye[axis] - lo[axis]) * found[i]["sign"] <= 0:
                    continue
                u, v = ((0, 2) if axis == 1 else (2 - axis, 1))
                points = []
                for a, b in ((lo[u], lo[v]), (hi[u], lo[v]), (hi[u], hi[v]), (lo[u], hi[v])):
                    p = [0, 0, 0]
                    p[axis], p[u], p[v] = lo[axis], a, b
                    points.append(p)
            shape = outline(points, s, c, focal, size)
            if len(shape) < 3:
                continue
            x0, x1 = max(0, int(min(p[0] for p in shape))), min(size[0], int(max(p[0] for p in shape)) + 1)
            y0, y1 = max(0, int(min(p[1] for p in shape))), min(size[1], int(max(p[1] for p in shape)) + 1)
            if x0 >= x1 or y0 >= y1:
                continue
            mask = Image.new("1", (x1 - x0, y1 - y0))
            ImageDraw.Draw(mask).polygon([(x - x0, y - y0) for x, y in shape], fill=1)
            window = free.crop((x0, y0, x1, y1))
            if i >= 0 and not seen[i] >> sample // 4 & 1 or sample % 4 == 0:
                if i >= 0 and ImageChops.logical_and(window, mask).getbbox():
                    seen[i] |= sectors
            if i < 0 or opaque[i]:
                free.paste(0, (x0, y0), mask)
    return seen


def quantise(colours, count, kmeans=0):
    strip = Image.new("RGB", (len(colours), 1))
    strip.putdata(colours)
    q = strip.quantize(count, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE, kmeans=kmeans)
    flat = q.getpalette()
    palette = [tuple(flat[i * 3:i * 3 + 3]) for i in range(max(q.getdata()) + 1)]
    return palette, list(q.getdata())


def rgb555(c):
    return 0x8000 | (c[2] >> 3) << 10 | (c[1] >> 3) << 5 | c[0] >> 3


def main():
    source = Path(sys.argv[1])
    here = Path(__file__).resolve().parent / "generated"
    here.mkdir(exist_ok=True)
    layer = [None] * (GRID * GRID)
    height = [-1e9] * (GRID * GRID)
    rest, everything = [], []
    for stem in ("ST08", "ST08_E"):
        for mesh, texture, tri in triangles(source / (stem + ".POL"), source / (stem + ".TEX")):
            which = is_floor(tri)
            everything.append((mesh, texture, tri))
            if which is None:
                rest.append((mesh, texture, tri))
            elif which < 2:
                rasterise_floor(layer, height, texture, tri, which)

    picture, kinds = [], ([], [])
    for py in range(SIZE):
        for px in range(SIZE):
            hit = [layer[(py * FINE + j) * GRID + px * FINE + i]
                   for j in range(FINE) for i in range(FINE)]
            hit = [c for c in hit if c is not None]
            colour = tuple(sum(c[k] for c in hit) // len(hit) for k in range(3)) if hit else None
            if colour:
                kinds[py >= SPLIT].append(colour)
            picture.append(colour or (8, 6, 6))
    fill_gaps(picture)
    image = Image.new("RGB", (SIZE, SIZE))
    image.putdata(picture)
    image.save(here / "floor_preview.png")
    # Damped area: in full, the sunlit patches would merge into one white;
    # without it, rare tints would take colours from the marble.
    colours = []
    for kind, share in zip(kinds, (7, 7)):
        spread = [c for c, n in sorted(Counter(kind).items()) for _ in range(max(1, round(n ** 0.7)))]
        colours += quantise(spread, share, kmeans=4)[0]
    # The dark end of the hall gets its own entry, or it dithers.
    colours = [(8, 6, 6)] + colours
    chosen = Image.new("P", (1, 1))
    chosen.putpalette([v for c in colours + colours[:1] * (256 - len(colours)) for v in c])
    dots = []                                         # only the marble gains from dithering
    for box, dither in (((0, 0, SIZE, SPLIT), Image.Dither.FLOYDSTEINBERG),
                        ((0, SPLIT, SIZE, SIZE), Image.Dither.NONE)):
        dots += [1 + (i if i < len(colours) else 0) for i in
                 image.crop(box).quantize(palette=chosen, dither=dither).getdata()]
    floor_palette = [(0, 0, 0)] + colours

    rail = [t for t in rest if is_rail(t[2])]
    steps = staircase(everything)
    fixed = steps + rails(rail)
    found = fixed + panels([t for t in rest if not is_rail(t[2])])
    for panel in found:
        panel["density"] = wanted_density(panel)
    steps = [p for p in steps if p["density"]]
    found = [p for p in found if p["density"]]
    corners = [(list(world(p["lo"])), list(world(p["hi"]))) for p in found]
    close_joints(corners, found, 0)
    opaque = [None not in bake(p, 0.25)[2] for p in found]
    seen = visibility(corners, found, opaque, len(steps))
    print("panels: %d, seen: %d, in view on average: %d" %
          (len(found), sum(map(bool, seen)), sum(bin(v).count("1") for v in seen) // SECTORS), flush=True)
    steps = [p for p, v in zip(steps, seen) if v]
    found, corners, seen = zip(*[t for t in zip(found, corners, seen) if t[2]])
    # Shrink until the textures left after sharing fit. The start is a little
    # above where this stage lands, to save a few slow rounds.
    scale = 0.525
    while True:
        baked = [bake(p, scale) for p in found]
        use = share_texels(baked)
        total = sum(w * h for i, (w, h, _) in enumerate(baked) if use[i] == i)
        print("scale %.2f: %d texels" % (scale, total), flush=True)
        if total <= TEXEL_BUDGET:
            break
        scale *= min(0.97, math.sqrt(TEXEL_BUDGET / total) * 0.99)
    opaque = [c for i, (_, _, texels) in enumerate(baked) if use[i] == i
              for c in texels if c is not None]
    wall_palette, indices = quantise(opaque, 256 - len(SKY))
    wall_palette = SKY + wall_palette
    indices = iter(indices)

    offsets, stream = [], []
    for i, (w, h, texels) in enumerate(baked):
        if use[i] != i:
            offsets.append(offsets[use[i]])
            continue
        rows = [0 if c is None else next(indices) + len(SKY) for c in texels]
        offsets.append(len(stream))
        stream += [rows[y * w + x] for x in range(w) for y in range(h)]   # column by column
    stream += [0] * (len(stream) & 1)

    lines = ["/* Generated by convert.py from the user's own VF3tb files. Do not commit. */",
             "/* Heights, here and in the panels, are eighths of a world unit. */",
             "#define STAGE_DECK_HEIGHT %d" % round((DECK_Y - FLOOR_Y) * UNIT * 8),
             "#define STAGE_TOP_HEIGHT %d" % round((STEPS[-1][1] - FLOOR_Y) * UNIT * 8),
             "#define STAGE_CARPET_X %d" % round(STEPS[-1][0] * UNIT),
             "#define STAGE_EXTENT %d" % round(EXTENT * UNIT),
             "/* The first STAGE_STEPS panels are the staircase in painting order. */",
             "#define STAGE_STEPS %d" % len(steps),
             "#define STAGE_PLATFORM %d" % (8 * UNIT),
             "#define STAGE_PANELS %d" % len(found)]
    for name, palette, count in (("floor", floor_palette, 16), ("wall", wall_palette, 256)):
        padded = palette + [(0, 0, 0)] * (count - len(palette))
        lines.append("static const uint16_t stage_%s_palette[%d] = {%s};" %
                     (name, count, ",".join("0x%04X" % (rgb555(c) if i else 0) for i, c in enumerate(padded))))
    words = ["0x%04X" % (dots[i] << 12 | dots[i + 1] << 8 | dots[i + 2] << 4 | dots[i + 3])
             for i in range(0, SIZE * SIZE, 4)]
    lines.append("static const uint16_t stage_floor[%d] = {" % len(words))
    lines += [",".join(words[i:i + 16]) + "," for i in range(0, len(words), 16)]
    lines.append("};")
    lines.append("/* Palette indices, one column after another. */")
    lines.append("static const uint8_t stage_texels[%d] = {" % len(stream))
    lines += [",".join(map(str, stream[i:i + 32])) + "," for i in range(0, len(stream), 32)]
    lines.append("};")
    lines.append("/* low corner; high corner; normal axis and sign; texture size and offset. */")
    lines.append("static const stage_panel_t stage_panels[STAGE_PANELS] = {")
    for panel, (lo, hi), (w, h, _), offset in zip(found, corners, baked, offsets):
        lines.append("{{%d,%d,%d},{%d,%d,%d},%d,%d,%d,%d,%d}," %
                     (lo[0], round(lo[1] * 8), lo[2], hi[0], round(hi[1] * 8), hi[2],
                      panel["axis"], panel["sign"], w, h, offset))
    lines.append("};")
    words = (len(found) + 31) // 32
    lines.append("/* One bit per panel that can be seen from each sector of the circle. */")
    lines.append("#define STAGE_SECTORS %d" % SECTORS)
    lines.append("static const uint32_t stage_visible[STAGE_SECTORS][%d] = {" % words)
    for sector in range(SECTORS):
        bits = [sum((seen[w * 32 + b] >> sector & 1) << b for b in range(32) if w * 32 + b < len(found))
                for w in range(words)]
        lines.append("{" + ",".join("0x%08X" % b for b in bits) + "},")
    lines.append("};")
    (here / "stage_data.h").write_text("\n".join(lines) + "\n", encoding="ascii")
    print("panels: %d, textures: %d, texels: %d at %.2f of the wanted density, wall colours: %d" %
          (len(found), len(set(use)), len(stream), scale, len(wall_palette) - len(SKY)))


if __name__ == "__main__":
    main()
