#!/usr/bin/env python3
"""Rebuild a static model with far fewer triangles, then repaint it.

simplify_model.py keeps the authored UVs, so it cannot collapse across texture
seams: hair built from loose strips, or a finger-by-finger hand, barely shrink.
This tool decimates positions only, or wraps a part in its convex hull, and
then paints every new triangle from the coloured surface of the original.

The parts file is JSON. Materials are matched by name (shell wildcards); each
material belongs to the first part that names it, and the rest form one more
part with the budget given by "rest":

    {"cell": 32, "rest": 290,
     "parts": [
       {"name": "fists", "materials": ["p5?"], "faces": 18, "shape": "hull",
        "split": 2},
       {"name": "face", "materials": ["skin"], "faces": 90, "paint": ["band"]}
     ]}

An optional "appearance" entry judges the result by its picture instead of by
geometry alone: the parts start "spare" times over budget, then each is merged
back to its own budget and its vertices moved while a simulated VDP1 drawing, "dots" tall, stays closest to
the original (see model_pipeline/appearance.py; numba makes it practical):

    "appearance": {"dots": 160, "spare": 1.4, "views": 32, "rounds": 12}

It lowers the measured error of a small, detailed piece (a head of 60 to 100
faces) but softens its features: look at the result, not at the number. For a
face, a few large quads laid out by hand around eyes and mouth look better. On a whole
2970-triangle fighter cut to about 490 it measured no better than leaving it out.

"faces" is per piece, "split" cuts a part into that many spatial clusters and
"paint" adds materials whose colours may be copied onto the part. The output is
a GLB with one atlas texture and a one-key "hold" clip, ready for
`import_model.py --target saturn`.
"""

from __future__ import annotations

import argparse
import fnmatch
import heapq
import io
import json
import math
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image
from scipy.spatial import ConvexHull, cKDTree

sys.path.insert(0, str(Path(__file__).resolve().parent))
from model_pipeline import appearance, model as model_mod  # noqa: E402
from model_pipeline.gltf import GltfError, parse_model  # noqa: E402

# How far apart two samples facing opposite ways count, as a fraction of the
# model diagonal: keeps the inside of a sleeve from being painted on the outside.
NORMAL_WEIGHT = 0.015
SAMPLES = 120000


def weld(triangles):
    """Triangle soup to shared vertices; degenerate faces are dropped."""
    points, index = np.unique(np.round(triangles.reshape(-1, 3), 4), axis=0, return_inverse=True)
    return points, [tuple(f) for f in index.reshape(-1, 3) if len(set(f)) == 3]


def decimate(points, faces, target, weights=None):
    """Quadric edge collapse on positions; open borders get quadrics of their own.

    weights (one per face) makes moving a face's surface cost that much more."""
    v = np.array(points, float)
    faces = [list(f) for f in faces]
    alive = [True] * len(faces)
    used = [set() for _ in v]
    quadric = np.zeros((len(v), 4, 4))
    edges = {}
    for i, face in enumerate(faces):
        a, b, c = v[face]
        normal = np.cross(b - a, c - a)
        area = np.linalg.norm(normal)
        for x in face:
            used[x].add(i)
        if area < 1e-12:
            continue
        normal /= area
        plane = np.append(normal, -normal @ a)
        for x in face:
            quadric[x] += np.outer(plane, plane) * area * (1 if weights is None else weights[i])
        for e in ((face[0], face[1]), (face[1], face[2]), (face[2], face[0])):
            edges.setdefault(tuple(sorted(e)), []).append(normal)
    for (a, b), normals in edges.items():
        if len(normals) != 1:
            continue
        along = v[b] - v[a]
        across = np.cross(along, normals[0])
        length = np.linalg.norm(across)
        if length < 1e-12:
            continue
        across /= length
        plane = np.append(across, -across @ v[a])
        border = np.outer(plane, plane) * np.linalg.norm(along) ** 2 * 4
        quadric[a] += border
        quadric[b] += border

    stamp = [0] * len(v)
    queue = []

    def push(a, b):
        q = quadric[a] + quadric[b]
        cost, place = min(((np.append(p, 1) @ q @ np.append(p, 1), tuple(p))
                           for p in (v[a], v[b], (v[a] + v[b]) / 2)), key=lambda item: item[0])
        heapq.heappush(queue, (cost + 1e-9 * np.linalg.norm(v[a] - v[b]), a, b,
                               stamp[a], stamp[b], place))

    for a, b in edges:
        push(a, b)
    count = len(faces)
    while count > target and queue:
        _, a, b, stamp_a, stamp_b, place = heapq.heappop(queue)
        if stamp[a] != stamp_a or stamp[b] != stamp_b:
            continue
        place = np.array(place)
        turned = False
        for i in used[a] ^ used[b]:
            face = faces[i]
            old = v[face]
            new = np.array([place if x in (a, b) else v[x] for x in face])
            before = np.cross(old[1] - old[0], old[2] - old[0])
            after = np.cross(new[1] - new[0], new[2] - new[0])
            if before @ after <= 0.1 * np.linalg.norm(before) * np.linalg.norm(after):
                turned = True
                break
        if turned:
            continue
        v[a] = place
        quadric[a] += quadric[b]
        stamp[a] += 1
        stamp[b] += 1
        for i in list(used[b]):
            if a in faces[i]:
                alive[i] = False
                count -= 1
                for x in faces[i]:
                    used[x].discard(i)
            else:
                faces[i][faces[i].index(b)] = a
                used[a].add(i)
        used[b] = set()
        for x in {y for i in used[a] for y in faces[i] if y != a}:
            push(a, x)
    return np.array([v[faces[i]] for i in range(len(faces)) if alive[i]]).reshape(-1, 3, 3)


def hull(points, target):
    """The convex hull, wound outwards, then decimated."""
    shape = ConvexHull(points)
    centre = points[shape.vertices].mean(0)
    triangles = points[shape.simplices]
    for i, (a, b, c) in enumerate(triangles):
        if np.cross(b - a, c - a) @ ((a + b + c) / 3 - centre) < 0:
            triangles[i] = triangles[i][[0, 2, 1]]
    return decimate(*weld(triangles), target)


def split(triangles, pieces):
    """Spatial k-means on triangle centres, seeded along the widest axis."""
    if pieces <= 1:
        return [triangles]
    centres = triangles.mean(1)
    axis = np.ptp(centres, axis=0).argmax()
    order = np.argsort(centres[:, axis])
    seeds = centres[order[np.linspace(0, len(order) - 1, pieces).astype(int)]]
    for _ in range(20):
        label = np.argmin([np.linalg.norm(centres - s, axis=1) for s in seeds], axis=0)
        seeds = np.array([centres[label == k].mean(0) if (label == k).any() else seeds[k]
                          for k in range(pieces)])
    return [triangles[label == k] for k in range(pieces) if (label == k).any()]


class Source:
    """The original surface: corners, outward normals, UVs and textures."""

    def __init__(self, path):
        model = model_mod.from_gltf(parse_model(path), Path(path).stem)
        index = np.array(model.triangles)
        self.corners = np.array(model.vertices, float)[index]
        self.uvs = np.array(model.uvs, float)[index]
        self.uvs[:, :, 1] = 1.0 - self.uvs[:, :, 1]     # the reader puts v=0 at the bottom
        self.material = np.array(model.tri_materials)
        self.names = [m.get("name", "") for m in model.materials]
        self.textures = []
        for entry in model.materials:
            if "texture" in entry:
                t = model.textures[entry["texture"]]
                self.textures.append(np.array(t.pixels_rgba, np.uint8).reshape(t.height, t.width, 4))
            else:
                self.textures.append(np.full((1, 1, 4), 180, np.uint8))
        face = np.cross(self.corners[:, 1] - self.corners[:, 0], self.corners[:, 2] - self.corners[:, 0])
        if model.normals:
            stored = np.array(model.normals, float)[index].mean(1)
            flip = (face * stored).sum(1) < 0
            self.corners[flip] = self.corners[flip][:, [0, 2, 1]]
            self.uvs[flip] = self.uvs[flip][:, [0, 2, 1]]
        points = self.corners.reshape(-1, 3)
        self.diagonal = float(np.linalg.norm(points.max(0) - points.min(0)))

    def cloud(self, selected, rng):
        """Opaque coloured points, spread by area over the selected triangles."""
        corners, uvs = self.corners[selected], self.uvs[selected]
        material = self.material[selected]
        cross = np.cross(corners[:, 1] - corners[:, 0], corners[:, 2] - corners[:, 0])
        area = np.linalg.norm(cross, axis=1)
        pick = rng.choice(len(corners), SAMPLES, p=area / area.sum())
        root, other = np.sqrt(rng.random(SAMPLES)), rng.random(SAMPLES)
        weight = np.stack([1 - root, root * (1 - other), root * other], 1)
        position = (corners[pick] * weight[:, :, None]).sum(1)
        normal = cross[pick] / np.maximum(area[pick], 1e-12)[:, None]
        uv = (uvs[pick] * weight[:, :, None]).sum(1) % 1.0
        colour = np.zeros((SAMPLES, 4), np.uint8)
        for m in np.unique(material[pick]):
            where = material[pick] == m
            texture = self.textures[m]
            height, width = texture.shape[:2]
            colour[where] = texture[np.minimum((uv[where, 1] * height).astype(int), height - 1),
                                    np.minimum((uv[where, 0] * width).astype(int), width - 1)]
        opaque = colour[:, 3] > 127
        return position[opaque], normal[opaque], colour[opaque, :3]


def rebuild(source, config):
    """[(part name, new triangles, source mask its colours come from)]."""
    names = [source.names[m] for m in source.material]

    def matching(patterns):
        return np.array([any(fnmatch.fnmatchcase(n, p) for p in patterns) for n in names])

    taken = np.zeros(len(names), bool)
    parts = []
    for part in config.get("parts", []):
        own = matching(part["materials"]) & ~taken
        if not own.any():
            raise GltfError(f"part '{part['name']}' matches no material")
        taken |= own
        paint = own | matching(part.get("paint", []))
        shape = part.get("shape", "surface")
        if shape not in ("surface", "hull"):
            raise GltfError(f"part '{part['name']}': shape must be 'surface' or 'hull'")
        for piece in split(source.corners[own], int(part.get("split", 1))):
            if shape == "hull":
                new = hull(np.unique(np.round(piece.reshape(-1, 3), 4), axis=0), int(part["faces"]))
            else:
                new = decimate(*weld(piece), int(part["faces"]))
            parts.append((part["name"], new, paint))
    if (~taken).any():
        if "rest" not in config:
            raise GltfError('some materials are in no part and there is no "rest" budget')
        parts.append(("rest", decimate(*weld(source.corners[~taken]), int(config["rest"])), ~taken))
    return parts


def match_appearance(source, parts, budgets, options):
    """Merges and moves the parts' vertices to look like the source."""
    points, faces, owner = [], [], []
    for p, (_, new, _) in enumerate(parts):
        own, index = weld(new)
        faces.extend([a + len(points), b + len(points), c + len(points), c + len(points)] for a, b, c in index)
        owner.extend([p] * len(index))
        points.extend(own)
    height = float(np.ptp(source.corners[:, :, 1]))             # glTF is y up, the views z up
    turn = np.array([[0, 0, 1], [1, 0, 0], [0, 1, 0]], float)
    views = appearance.make_views(int(options.get("views", 32)), float(options["dots"]) / height)
    judge = appearance.Judge(source.corners @ turn.T, source.uvs, source.material,
                             dict(enumerate(source.textures)), views)
    blank = np.full((8, 8, 4), 128.0)
    blank[..., 3] = 255
    points, faces, _, kept = appearance.refine(
        judge, np.array(points) @ turn.T, faces, [blank] * len(faces), budgets,
        rounds=int(options.get("rounds", 12)), candidates=24, group=owner)
    points, owner = points @ turn, np.array(owner)[kept]
    return [(name, points[faces[owner == p][:, :3]], mask) for p, (name, _, mask) in enumerate(parts)]


def paint(source, parts, cell, seed=1):
    """One atlas cell per triangle; returns (positions, normals, uvs, atlas)."""
    rng = np.random.default_rng(seed)
    total = sum(len(new) for _, new, _ in parts)
    if total * 3 > 65535:
        raise GltfError("too many triangles for one 16-bit indexed primitive")
    side = math.ceil(math.sqrt(total))
    atlas = np.zeros((side * cell, side * cell, 3), np.uint8)
    low, high = 1.0, cell - 1.0
    grid = np.arange(cell) + 0.5
    x, y = np.meshgrid(grid, grid)
    u = np.clip((x - low) / (high - low), 0, 1)
    v = np.clip((y - low) / (high - low), 0, 1)
    over = np.maximum(u + v - 1, 0) / 2          # texels past the hypotenuse
    u, v = u - over, v - over
    bary = np.stack([1 - u - v, u, v], -1).reshape(-1, 3)
    weight = NORMAL_WEIGHT * source.diagonal
    positions, normals, uvs = [], [], []
    n = 0
    for _, new, mask in parts:
        where, facing, colour = source.cloud(mask, rng)
        tree = cKDTree(np.hstack([where, facing * weight]))
        for triangle in new:
            normal = np.cross(triangle[1] - triangle[0], triangle[2] - triangle[0])
            normal /= max(np.linalg.norm(normal), 1e-12)
            texels = bary @ triangle
            _, near = tree.query(np.hstack([texels, np.tile(normal * weight, (len(texels), 1))]))
            row, column = divmod(n, side)
            atlas[row * cell:(row + 1) * cell, column * cell:(column + 1) * cell] = \
                colour[near].reshape(cell, cell, 3)
            positions.extend(triangle)
            normals.extend([normal] * 3)
            for du, dv in ((low, low), (high, low), (low, high)):
                uvs.append(((column * cell + du) / (side * cell), (row * cell + dv) / (side * cell)))
            n += 1
    positions = np.array(positions, np.float32)
    _, index = np.unique(np.round(positions, 4), axis=0, return_inverse=True)
    summed = np.zeros((index.max() + 1, 3))
    np.add.at(summed, index.reshape(-1), np.array(normals))
    smooth = summed[index.reshape(-1)]
    smooth /= np.maximum(np.linalg.norm(smooth, axis=1, keepdims=True), 1e-9)
    return positions, smooth.astype(np.float32), np.array(uvs, np.float32), atlas


def write_glb(path, positions, normals, uvs, atlas):
    blob = bytearray()
    views, accessors = [], []

    def view(data):
        blob.extend(b"\0" * (-len(blob) % 4))
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)})
        blob.extend(data)
        return len(views) - 1

    def accessor(array, kind, component, bounds=False):
        entry = {"bufferView": view(array.tobytes()), "componentType": component,
                 "count": len(array), "type": kind}
        if bounds:
            entry["min"] = np.atleast_1d(array.min(0)).tolist()
            entry["max"] = np.atleast_1d(array.max(0)).tolist()
        accessors.append(entry)
        return len(accessors) - 1

    png = io.BytesIO()
    Image.fromarray(atlas, "RGB").convert("RGBA").save(png, "PNG")
    image = view(png.getvalue())
    primitive = {"attributes": {"POSITION": accessor(positions, "VEC3", 5126, True),
                                "NORMAL": accessor(normals, "VEC3", 5126),
                                "TEXCOORD_0": accessor(uvs, "VEC2", 5126)},
                 "indices": accessor(np.arange(len(positions), dtype=np.uint16), "SCALAR", 5123),
                 "material": 0}
    times = accessor(np.array([0.0, 1.0], np.float32), "SCALAR", 5126, True)
    moves = accessor(np.zeros((2, 3), np.float32), "VEC3", 5126)
    document = {
        "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0}], "meshes": [{"primitives": [primitive]}],
        "materials": [{"name": "atlas", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}],
        "textures": [{"source": 0}], "images": [{"bufferView": image, "mimeType": "image/png"}],
        "animations": [{"name": "hold", "samplers": [{"input": times, "output": moves}],
                        "channels": [{"sampler": 0, "target": {"node": 0, "path": "translation"}}]}],
        "accessors": accessors, "bufferViews": views,
    }
    blob.extend(b"\0" * (-len(blob) % 4))
    document["buffers"] = [{"byteLength": len(blob)}]
    text = json.dumps(document).encode()
    text += b" " * (-len(text) % 4)
    with open(path, "wb") as out:
        out.write(struct.pack("<4sII", b"glTF", 2, 28 + len(text) + len(blob)))
        out.write(struct.pack("<I4s", len(text), b"JSON") + text)
        out.write(struct.pack("<I4s", len(blob), b"BIN\0") + blob)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--input", required=True, help="static .glb or .gltf")
    parser.add_argument("--output", required=True, help="rebuilt .glb")
    parser.add_argument("--parts", required=True, help="JSON budgets (see the module text)")
    args = parser.parse_args(argv)
    try:
        config = json.loads(Path(args.parts).read_text(encoding="utf-8"))
        source = Source(args.input)
        look = config.get("appearance")
        parts = rebuild(source, config)
        if look:
            budgets = [len(new) for _, new, _ in parts]
            spare = float(look.get("spare", 1.4))
            for part in config.get("parts", []):
                part["faces"] = round(part["faces"] * spare)
            config["rest"] = round(config.get("rest", 0) * spare)
            parts = match_appearance(source, rebuild(source, config), budgets, look)
        positions, normals, uvs, atlas = paint(source, parts, int(config.get("cell", 32)))
        write_glb(args.output, positions, normals, uvs, atlas)
    except (GltfError, OSError, KeyError, json.JSONDecodeError) as error:
        print(f"remesh_model: error: {error}", file=sys.stderr)
        return 1
    for name, new, _ in parts:
        print(f"{name}: {len(new)} triangles")
    print(f"total: {len(source.corners)} -> {len(positions) // 3} triangles, atlas {atlas.shape[1]}x{atlas.shape[0]}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
