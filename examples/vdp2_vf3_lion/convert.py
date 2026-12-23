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
from pathlib import Path

from PIL import Image

UNIT = 12                  # world units per stage unit
FLOOR_Y = 0.2              # the lower floor, stage units
DECK_Y = 3.2               # one plane for the ring (3.375) and side decks (2.875)
EXTENT = 24.0              # the floor picture covers -EXTENT..EXTENT on x and z
SIZE = 512
MAX_PANELS = 1500
ORBIT = 15.0               # main.c: RADIUS and EYE_HEIGHT, in stage units
EYE_Y = DECK_Y + 32 / UNIT
MAX_SIDE = 128             # texels per panel side; main.c relies on it
TEXEL_BUDGET = 384 * 1024  # bytes of wall texture in Work RAM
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
    w, h, pixels = texture
    return pixels[int(math.floor(v * h)) % h * w + int(math.floor(u * w)) % w]


def triangles(path_pol, path_tex):
    """Yields (mesh key, texture, three (position, normal, uv) corners)."""
    pol = path_pol.read_bytes()
    bank = textures(pol, path_tex.read_bytes())
    slots = [u32(pol, u32(pol, 0x10) + i * 4) for i in range(u16(pol, 0x0C))]
    starts = sorted({s & ~1 for s in slots if s & 1})
    seen = {}
    for number, start in enumerate(starts):
        end = starts[number + 1] if number + 1 < len(starts) else len(pol)
        pos = start + 0x18
        while pos + 8 <= end and u32(pol, pos) != 0:
            index, size = u32(pol, pos + 0x20), u32(pol, pos + 0x4C)
            texture = None if index == 0xFFFFFFFF else bank[index]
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
    """0: lower floor, 1: deck, None: something NBG0 has to draw."""
    ys = [c[0][1] for c in tri]
    if max(ys) - min(ys) > 0.05 or sum(c[1][1] for c in tri) < 1.5:
        return None
    if abs(ys[0] - FLOOR_Y) < 0.15:
        return 0
    # The marble aisle between the carpets is at 2.52.
    if 2.45 <= ys[0] <= 3.45 and max(abs(c[0][2]) for c in tri) <= 8.05:
        return 1
    return None


def rasterise_floor(layer, height, texture, tri):
    pts = [((c[0][0] + EXTENT) * SIZE / (2 * EXTENT), (c[0][2] + EXTENT) * SIZE / (2 * EXTENT))
           for c in tri]
    (x0, y0), (x1, y1), (x2, y2) = pts
    area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)
    if abs(area) < 1e-6:
        return
    y_world = tri[0][0][1]
    for py in range(max(0, int(min(y0, y1, y2))), min(SIZE, int(max(y0, y1, y2)) + 1)):
        for px in range(max(0, int(min(x0, x1, x2))), min(SIZE, int(max(x0, x1, x2)) + 1)):
            x, y = px + 0.5, py + 0.5
            a = ((x1 - x) * (y2 - y) - (x2 - x) * (y1 - y)) / area
            b = ((x2 - x) * (y0 - y) - (x0 - x) * (y2 - y)) / area
            c = 1 - a - b
            if min(a, b, c) < -1e-4 or y_world < height[py * SIZE + px]:
                continue
            u = a * tri[0][2][0] + b * tri[1][2][0] + c * tri[2][2][0]
            v = a * tri[0][2][1] + b * tri[1][2][1] + c * tri[2][2][1]
            r, g, bl, alpha = sample(texture, u, v)
            if alpha >= 128:
                layer[py * SIZE + px] = (r, g, bl)
                height[py * SIZE + px] = y_world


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
            if all(abs(p[0]) <= 19.55 and abs(p[2]) <= 8.0 and p[1] <= 3.4 for p in points):
                continue        # buried inside the deck plane
            plane = sum(m[2] for m in part) / len(part)
            # One-sided, and the camera never leaves its circle.
            reach = (EYE_Y, EYE_Y) if axis == 1 else (-ORBIT, ORBIT)
            if (sign > 0 and plane >= reach[1]) or (sign < 0 and plane <= reach[0]):
                continue
            lo[axis] = hi[axis] = plane
            u_axis, v_axis = tex_axes(axis)
            size = (hi[u_axis] - lo[u_axis]) * (hi[v_axis] - lo[v_axis])
            wlo, whi = world(lo), world(hi)
            if size < 0.2 or wlo[u_axis] == whi[u_axis] or wlo[v_axis] == whi[v_axis]:
                continue
            out.append(dict(lo=lo, hi=hi, axis=axis, sign=sign, size=size,
                            tris=[(texture, tri) for texture, tri, _ in part]))
    out.sort(key=lambda p: -p["size"])
    return out[:MAX_PANELS]


def tex_axes(axis):
    """(u, v) world axes of a panel's texture: walls run sideways and down."""
    return (0, 2) if axis == 1 else (2 - axis, 1)


def extent(panel, density):
    u_axis, v_axis = tex_axes(panel["axis"])
    return tuple(min(MAX_SIDE, max(2, round((panel["hi"][i] - panel["lo"][i]) * density)))
                 for i in (u_axis, v_axis))


def bake(panel, density):
    """(width, height, texels) with None where the panel has no surface."""
    u_axis, v_axis = tex_axes(panel["axis"])
    w, h = extent(panel, density)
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
                          if len(hit) >= 2 else None)
    return w, h, texels


def world(point):
    return (round(point[0] * UNIT), round((point[1] - FLOOR_Y) * UNIT), round(point[2] * UNIT))


def quantise(colours, count):
    strip = Image.new("RGB", (len(colours), 1))
    strip.putdata(colours)
    q = strip.quantize(count, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    flat = q.getpalette()
    palette = [tuple(flat[i * 3:i * 3 + 3]) for i in range(max(q.getdata()) + 1)]
    return palette, list(q.getdata())


def rgb555(c):
    return 0x8000 | (c[2] >> 3) << 10 | (c[1] >> 3) << 5 | c[0] >> 3


def main():
    source = Path(sys.argv[1])
    here = Path(__file__).resolve().parent / "generated"
    here.mkdir(exist_ok=True)
    layers = [[(20, 14, 14)] * (SIZE * SIZE) for _ in range(2)]
    heights = [[-1e9] * (SIZE * SIZE) for _ in range(2)]
    rest = []
    for stem in ("ST08", "ST08_E"):
        for mesh, texture, tri in triangles(source / (stem + ".POL"), source / (stem + ".TEX")):
            which = is_floor(tri)
            if which is None:
                rest.append((mesh, texture, tri))
            else:
                rasterise_floor(layers[which], heights[which], texture, tri)

    # The deck rectangle: where set A shows, and what the window follows.
    deck_x = (-19.55, 19.55)
    deck_z = (-8.0, 8.0)
    picture = []
    for py in range(SIZE):
        z = (py + 0.5) * 2 * EXTENT / SIZE - EXTENT
        for px in range(SIZE):
            x = (px + 0.5) * 2 * EXTENT / SIZE - EXTENT
            deck = deck_x[0] <= x <= deck_x[1] and deck_z[0] <= z <= deck_z[1]
            picture.append(layers[1 if deck else 0][py * SIZE + px])
    image = Image.new("RGB", (SIZE, SIZE))
    image.putdata(picture)
    image.save(here / "floor_preview.png")
    quantised = image.quantize(15, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    flat = quantised.getpalette()
    floor_palette = [(0, 0, 0)] + [tuple(flat[i * 3:i * 3 + 3]) for i in range(15)]
    dots = [d + 1 for d in quantised.getdata()]

    found = panels(rest)
    density = 14.0
    while sum(w * h for w, h in (extent(p, density) for p in found)) > TEXEL_BUDGET:
        density *= 0.93
    baked = [bake(p, density) for p in found]
    opaque = [c for _, _, texels in baked for c in texels if c is not None]
    wall_palette, indices = quantise(opaque, 256 - len(SKY))
    wall_palette = SKY + wall_palette
    indices = iter(indices)

    offsets, stream = [], []
    for w, h, texels in baked:
        rows = [0 if c is None else next(indices) + len(SKY) for c in texels]
        offsets.append(len(stream))
        stream += [rows[y * w + x] for x in range(w) for y in range(h)]   # column by column
    stream += [0] * (len(stream) & 1)

    lines = ["/* Generated by convert.py from the user's own VF3tb files. Do not commit. */",
             "#define STAGE_DECK_HEIGHT %d" % round((DECK_Y - FLOOR_Y) * UNIT),
             "#define STAGE_DECK_X %d" % round(deck_x[1] * UNIT),
             "#define STAGE_DECK_Z %d" % round(deck_z[1] * UNIT),
             "#define STAGE_EXTENT %d" % round(EXTENT * UNIT),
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
    for panel, (w, h, _), offset in zip(found, baked, offsets):
        lines.append("{{%d,%d,%d},{%d,%d,%d},%d,%d,%d,%d,%d}," %
                     (world(panel["lo"]) + world(panel["hi"]) +
                      (panel["axis"], panel["sign"], w, h, offset)))
    lines.append("};")
    (here / "stage_data.h").write_text("\n".join(lines) + "\n", encoding="ascii")
    print("panels: %d, texels: %d at %.1f per stage unit, wall colours: %d" %
          (len(found), len(stream), density, len(wall_palette) - len(SKY)))


if __name__ == "__main__":
    main()
