"""A fighter's head from the arcade's own polygons: every piece keeps its place
and its picture, reduced where it shows least. Used by vf3_fight and vf3_head.

What differs between heads is one `AKIRA`/`WOLF` table: the eyeballs' mesh, the
triangles kept, the painter's offsets and where the face is."""
import numpy as np
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import connected_components
from scipy.spatial import cKDTree

import prepare
remesh = prepare.remesh

SKIN, EARS, SOCKETS, BALLS, HAIR = 1001, 1002, 1005, 1014, 1009
BAND = 1003                             # Akira's head band
# Triangles kept of each piece; the ones not listed stay whole.
MEDIUM = {1001: 300, 1003: 52, 1006: 50}
COMPACT = {1001: 134, BAND: "ring", 1004: 28, 1005: 8, 1006: 20, 1008: 8, HAIR: "outer"}
# Millimetres added to a piece's depth: the painter draws the eyes before the
# lids, the nape before the collar, and the headband after the hair and
# forehead it is tied over.
BEHIND = {SOCKETS: 24, BALLS: 16, 1008: 6, 1003: -45, 1004: 40}

# Below this many dots per metre the lids, rounded out to whole dots, would close
# over the eyes: they are drawn last instead, as tall as the opening.
SMALL = 200


def importance(triangles):
    """The eyes, nose and mouth are kept over the cheeks and neck, and so is the
    rim behind the jaw, where the skin meets the ears and the nape."""
    x, y, z = triangles.mean(1).T
    face = (x > 0.06) & (np.abs(y) < 0.05) & (z > 0.045) & (z < 0.158)
    eyes = face & (z > 0.11)
    return np.where(eyes, 150.0, np.where(face, 25.0, np.where((x < 0.045) & (z > 0.02), 60.0, 1.0)))


def wolf_importance(triangles):
    """The same for Wolf, whose face sits higher in its bone's space."""
    x, y, z = triangles.mean(1).T
    face = (x > 0.06) & (np.abs(y) < 0.055) & (z > 0.075) & (z < 0.205)
    eyes = face & (z > 0.155)
    return np.where(eyes, 150.0, np.where(face, 25.0, np.where((x < 0.045) & (z > 0.04), 60.0, 1.0)))


# `glare` pieces have a greenish highlight painted in; `hair` is loose strips.
AKIRA = dict(balls=BALLS, hair=HAIR, behind=BEHIND, importance=importance, glare=(SKIN, EARS, 1004),
             budgets=COMPACT)
WOLF = dict(balls=1012, hair=None, behind={1012: 16}, importance=wolf_importance, glare=(),
            budgets={SKIN: 150, 1003: 40, 1005: 24, 1006: 20})


def outer(index, corner):
    """Leaves out the smaller of the two crowns of hair, hidden by the other."""
    pairs = np.vstack([index[:, :2], index[:, 1:]])
    _, label = connected_components(coo_matrix((np.ones(len(pairs)), pairs.T), (len(corner),) * 2), directed=False)
    crowns = np.argsort(np.bincount(label[index[:, 0]]))[-2:]
    inner = min(crowns, key=lambda k: np.ptp(corner[label == k][:, 0]))
    return index[label[index[:, 0]] != inner]


def sheets(index, corner):
    """Quads of the hair, whose sheets are modelled once per side: the copies
    split the same four corners along the other diagonal, and one is enough."""
    n = np.cross(corner[index[:, 1]] - corner[index[:, 0]], corner[index[:, 2]] - corner[index[:, 0]])
    edges, found = {}, {}
    for t, f in enumerate(index):
        for k in range(3):
            edges.setdefault(frozenset((f[k], f[k - 1])), []).append(t)
    for sharing in edges.values():
        for i, t in enumerate(sharing):
            for u in sharing[:i]:
                corners = frozenset(index[t]) | frozenset(index[u])
                if len(corners) == 4 and n[t] @ n[u] > 0:
                    found.setdefault(corners, []).append((t, u))
    out, used = [], set()
    # Corners split both ways first, then any pair left, then lone triangles.
    for pairs in sorted(found.values(), key=len, reverse=True):
        free = [pair for pair in pairs if not used & set(pair)]
        if not free:
            continue
        for pair in free:
            used |= set(pair)
        t, u = (list(map(int, index[k])) for k in free[0])
        alone = next(k for k in range(3) if t[k] not in u)
        first, second, last = t[alone], t[(alone + 1) % 3], t[(alone + 2) % 3]
        out.append([first, second, next(k for k in u if k not in t), last])
    out += [[*map(int, index[t]), int(index[t][2])] for t in range(len(index)) if t not in used]
    return out


def load(folder):
    records = np.fromfile(folder / "tris.bin", np.float32).reshape(-1, 3, 12).astype(float)
    records = records[records[:, 0, 9] >= 1000]
    textures = {}
    for file in folder.glob("tex_1*.raw"):
        _, key, w, h = file.stem.split("_")
        textures[int(key)] = np.fromfile(file, np.uint8).reshape(int(h), int(w), 4)
    return records, textures


def orient(records):
    """Winds every triangle towards the open side."""
    p = records[:, :, 0:3]
    n = np.cross(p[:, 1] - p[:, 0], p[:, 2] - p[:, 0])
    k = np.arange(300) + 0.5
    down, around = np.arccos(1 - k / 150), np.pi * (1 + 5 ** 0.5) * k
    rays = np.stack([np.cos(around) * np.sin(down), np.sin(around) * np.sin(down), np.cos(down)], 1)
    rays = rays[np.random.default_rng(1).permutation(300)]
    seen = prepare.openness(p, n / np.maximum(np.linalg.norm(n, axis=1), 1e-12)[:, None], rays)
    stored = (n * records[:, :, 3:6].sum(1)).sum(1) < 0
    clear = np.abs(seen[:, 0] - seen[:, 1]) > 0.05 * seen.sum(1)
    flip = np.where(clear, seen[:, 1] > seen[:, 0], stored)
    out = records.copy()
    out[flip] = out[flip][:, [0, 2, 1]]
    return out


def samples(part, textures, count, glare=(), seed=1):
    """Dense coloured points of one piece, transparent ones included."""
    rng = np.random.default_rng(seed)
    p, uv, key = part[:, :, 0:3], part[:, :, 6:8], part[:, 0, 8].astype(int)
    n = np.cross(p[:, 1] - p[:, 0], p[:, 2] - p[:, 0])
    area = np.linalg.norm(n, axis=1)
    pick = rng.choice(len(p), count, p=area / area.sum())
    a, b = np.sqrt(rng.random(count)), rng.random(count)
    w = np.stack([1 - a, a * (1 - b), a * b], 1)[:, :, None]
    st = (uv[pick] * w).sum(1) % 1.0
    image = textures[key[0]]
    h, wide = image.shape[:2]
    colour = image[np.minimum((st[:, 1] * h).astype(int), h - 1), np.minimum((st[:, 0] * wide).astype(int), wide - 1)]
    colour = colour[:, [2, 1, 0, 3]].astype(float)
    if part[0, 0, 9] in glare:
        lit = colour[:, 0] > 140
        colour[lit, 1] = np.minimum(colour[lit, 1], colour[lit, 0] * 0.80)
        colour[lit, 2] = np.maximum(colour[lit, 2], colour[lit, 0] * 0.55)
    return (p[pick] * w).sum(1), n[pick] / np.maximum(area[pick], 1e-12)[:, None], colour


def picture(tree, colour, quad, dots, features=False):
    """One face's texture, a texel per dot it covers. With features, dark samples
    count for more: brows and mouth are thinner than a dot and would wash out."""
    wide = max(np.linalg.norm(quad[1] - quad[0]), np.linalg.norm(quad[2] - quad[3])) * dots
    high = max(np.linalg.norm(quad[3] - quad[0]), np.linalg.norm(quad[2] - quad[1])) * dots
    across, down = int(np.clip(round(wide), 1, 32)), int(np.clip(round(high), 1, 32))
    fine = 4
    u, v = np.meshgrid((np.arange(across * fine) + 0.5) / (across * fine), (np.arange(down * fine) + 0.5) / (down * fine))
    u, v = u[..., None], v[..., None]
    spot = (quad[0] * (1 - u) + quad[1] * u) * (1 - v) + (quad[3] * (1 - u) + quad[2] * u) * v
    n = np.cross(quad[2] - quad[0], quad[3] - quad[1])
    n /= max(np.linalg.norm(n), 1e-12)
    _, near = tree.query(np.hstack([spot.reshape(-1, 3), np.tile(n * 0.01, (u.size, 1))]))
    cell = colour[near].reshape(down, fine, across, fine, 4)
    solid = cell[..., 3:] > 127
    share = solid.mean((1, 3))
    weight = solid * (1.02 - cell[..., :3].mean(-1, keepdims=True) / 255) ** 1.5 if features else solid
    fill = (cell[..., :3] * weight).sum((1, 3)) / np.maximum(weight.sum((1, 3)), 1e-6)
    out = np.dstack([fill, np.where(share[..., 0] > 0.45, 255, 0)])
    return widen(out)


def widen(image):
    """VDP1 patterns are a multiple of 8 dots wide: repeats columns to fit."""
    h, w = image.shape[:2]
    full = (w + 7) // 8 * 8
    return image[:, (np.arange(full) * w) // full]


def eye(part, textures, dots):
    """An eyeball as one quad: its forty triangles would be two dots each."""
    p, n, colour = samples(part, textures, 40000)
    out = part[:, :, 0:3].reshape(-1, 3)
    middle = (out.min(0) + out.max(0)) / 2
    facing = np.array([1.0, 0.35 * np.sign(middle[1]), 0.0])
    facing /= np.linalg.norm(facing)
    up = np.array([0.0, 0.0, 1.0])
    # Right as seen from outside, so the corners wind like the other faces.
    right = np.cross(facing, up)
    front = n @ facing > 0.1
    p, colour = p[front], colour[front]
    a, b, d = (p - middle) @ right, (p - middle) @ up, (p - middle) @ facing
    half, tall, depth = np.abs(a).max() * 0.8, np.abs(b).max() * 0.9, np.percentile(d, 80)
    if dots < SMALL:
        tall *= 0.45                                    # what the lids leave open
    quad = np.array([middle + facing * depth + right * x * half + up * y * tall
                     for x, y in ((-1, 1), (1, 1), (1, -1), (-1, -1))])
    size = (24, 16)
    u, v = np.meshgrid((np.arange(size[0]) + 0.5) / size[0] * 2 - 1, 1 - (np.arange(size[1]) + 0.5) / size[1] * 2)
    gap, near = cKDTree(np.stack([a, b], 1)).query(np.stack([u.ravel() * half, v.ravel() * tall], 1), k=12)
    image = np.dstack([colour[near][..., :3].mean(1).reshape(size[1], size[0], 3),
                       np.where(gap[:, 0] < 0.0008, 255, 0).reshape(size[1], size[0])])
    if half * 2 * dots < 12:                            # small on screen: 8 x 4
        solid = (image[..., 3:] > 0).reshape(4, 4, 8, 3, 1)
        share = solid.mean((1, 3))
        fill = (image[..., :3].reshape(4, 4, 8, 3, 3) * solid).sum((1, 3)) / np.maximum(solid.sum((1, 3)), 1)
        fill *= 0.8                                     # or the white outshines the iris
        image = np.dstack([fill, np.where(share[..., 0] > 0.4, 255, 0)])
    return quad, image


def ring(triangles):
    """A head band's outer face, rebuilt as a strip round the head: reduced to
    a handful of triangles, the original broke at the sides and lost its back."""
    points = np.unique(np.round(triangles.reshape(-1, 3), 5), axis=0)
    middle = (points.max(0) + points.min(0)) / 2
    out = points[:, :2] - middle[:2]
    angle, radius = np.degrees(np.arctan2(out[:, 1], out[:, 0])) % 360, np.hypot(*out.T)
    stations = []
    for a in np.sort(angle):                # the original's own cuts, 20 degrees apart
        if not stations or (a - stations[-1] >= 20 and stations[0] + 360 - a >= 10):
            stations.append(a)
    edge = []
    for a in stations:
        near = np.abs((angle - a + 180) % 360 - 180) < 10
        t, r = np.radians(angle[near].mean()), radius[near].max()
        x, y = middle[:2] + r * np.array([np.cos(t), np.sin(t)])
        edge.append((np.array([x, y, points[near, 2].max()]), np.array([x, y, points[near, 2].min()])))
    strip = []
    for (top, low), (top_next, low_next) in zip(edge, edge[1:] + edge[:1]):
        for tri in ((top, low, low_next), (top, low_next, top_next)):
            n = np.cross(tri[1] - tri[0], tri[2] - tri[0])
            outward = (np.mean(tri, axis=0) - middle)[:2]
            strip.append(tri if n[:2] @ outward > 0 else (tri[0], tri[2], tri[1]))
    return np.array(strip)


def build(records, textures, budgets, dots, who=AKIRA):
    """Corners, normals, quads, pictures, two-sided marks and depth offsets;
    dots is how many of them a metre covers on screen."""
    points, normals, faces, images, both, behind = [], [], [], [], [], []

    def add(corners, turned, quads, pictures, two, push):
        first = len(points)
        points.extend(corners)
        normals.extend(turned)
        faces.extend([[first + int(k) for k in four] for four in quads])
        images.extend(pictures)
        both.extend([two] * len(quads))
        behind.extend([push] * len(quads))

    for key in np.unique(records[:, 0, 9]).astype(int):
        part = records[records[:, 0, 9] == key]
        if key == who['balls']:
            for side in (1, -1):
                quad, image = eye(part[np.sign(part[:, :, 1].mean(1)) == side], textures, dots)
                n = np.cross(quad[2] - quad[0], quad[3] - quad[1])
                add(quad, [n / np.linalg.norm(n)] * 4, [[0, 1, 2, 3]], [image], 0,
                    -14 if dots < SMALL else who['behind'][key])
            continue
        triangles = part[:, :, 0:3]
        hair = key == who['hair']
        if budgets.get(key) == "ring":
            triangles = ring(triangles)
        elif not hair and key in budgets and budgets[key] < len(part):
            triangles = remesh.decimate(*remesh.weld(triangles), budgets[key],
                                        who['importance'](triangles) if key == SKIN else None)
        corner, index = np.unique(np.round(triangles.reshape(-1, 3), 5), axis=0, return_inverse=True)
        index = index.reshape(-1, 3)
        index = index[(index[:, 0] != index[:, 1]) & (index[:, 1] != index[:, 2]) & (index[:, 0] != index[:, 2])]
        p, n, colour = samples(part, textures, 120000, who['glare'])
        tree = cKDTree(np.hstack([p, n * 0.01]))
        turned = np.zeros_like(corner)
        flat = np.cross(corner[index[:, 1]] - corner[index[:, 0]], corner[index[:, 2]] - corner[index[:, 0]])
        for k in range(3):
            np.add.at(turned, index[:, k], flat)
        if hair:                            # loose strips: lit as one round shape
            turned = corner - [-0.01, 0, 0.17]
        turned /= np.maximum(np.linalg.norm(turned, axis=1), 1e-12)[:, None]
        quads, pictures = [], []
        if hair:
            if key in budgets:
                index = outer(index, corner)
            joined = sheets(index, corner)              # drawn two-sided
        else:
            joined = [four for _, four in prepare.pair_quads(index, corner, np.zeros((len(index), 1)))]
        for four in joined:
            q = corner[four]
            if four[2] != four[3] and np.linalg.norm(q[1] - q[0]) < np.linalg.norm(q[3] - q[0]):
                four = four[1:] + four[:1]              # the long side along the texture's width
                q = corner[four]
            image = picture(tree, colour, q, dots, key == SKIN and dots < SMALL)
            if (image[..., 3] > 0).any():
                quads.append(four)
                pictures.append(image)
        used, quads = np.unique(quads, return_inverse=True)
        quads = quads.reshape(-1, 4)
        corner, turned = corner[used], turned[used]
        add(corner, turned, quads, pictures, int(hair), who['behind'].get(key, 0))
        print("  %d: %d triangles, %d quads" % (key, len(index), len(quads)))
    return np.array(points), np.array(normals), faces, images, both, behind
