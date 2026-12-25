"""Appearance-guided reduction: judge a low-polygon model by the picture the
VDP1 makes of it, next to the original averaged down to the same dots.

Geometric error (quadrics) says nothing about how a face of a few dots looks
once corners are rounded and texels skipped. Here every candidate is drawn as
the VDP1 would, from many angles, and kept only if the picture gets closer.
The drawing takes one texel per dot, so the best texture for a given shape has
a closed form: each texel is the mean of the original's dots it lands on. The
search therefore only has to move and merge vertices.

Faces are quads (A, B, C, D) seen counter-clockwise from outside; a triangle
repeats a corner. Colours are RGB, 0-255; textures are square RGBA arrays.
"""
from __future__ import annotations

import numpy as np

try:
    from numba import njit, prange
except ModuleNotFoundError:             # same results, far slower
    prange = range

    def njit(*args, **_):
        return args[0] if args and callable(args[0]) else (lambda f: f)

SHAPE = 160.0 ** 2      # a dot missing, or drawn outside the outline
HOLE = 12.0             # times SHAPE, for a dot missing well inside the outline
PRIOR = 0.25            # how strongly a texel keeps its first colour
OVERSAMPLE = 6


def make_views(count, dots, seed=0, pitch=(0.1, 0.22), roll=(0.0, 0.15), distances=(1.0, 0.8)):
    """[(rotation, dots per unit, sub-dot offset)]: every yaw, z up, varied tilt."""
    rng = np.random.default_rng(seed)
    views = []
    for i in range(count):
        yaw = 2 * np.pi * (i + rng.random()) / count
        p, r = rng.normal(*pitch), rng.normal(*roll)
        toward = np.array([np.cos(yaw), np.sin(yaw), 0.0])
        right, up = np.array([-toward[1], toward[0], 0.0]), np.array([0.0, 0.0, 1.0])
        toward, up = toward * np.cos(p) + up * np.sin(p), up * np.cos(p) - toward * np.sin(p)
        right, up = right * np.cos(r) + up * np.sin(r), up * np.cos(r) - right * np.sin(r)
        views.append((np.array([right, up, toward]), dots * distances[i % len(distances)], rng.random(2)))
    return views


def posed_views(poses, dots, seed=0, tilt=0.05, distances=(1.0, 0.8)):
    """One view per pose, a 3 x 3 matrix whose rows are the model's axes in a
    world with y up and z away from the camera, turned to an even spread of
    angles. Better than make_views for a part that a skeleton tilts: diagonals
    are what the VDP1 draws worst, so they must be in the views."""
    rng = np.random.default_rng(seed)
    views = []
    for i, k in enumerate(rng.permutation(len(poses))):
        yaw, p = 2 * np.pi * (i + rng.random()) / len(poses), rng.normal(0, tilt)
        turn = np.array([[np.cos(yaw), 0, np.sin(yaw)], [0, 1, 0], [-np.sin(yaw), 0, np.cos(yaw)]])
        lean = np.array([[1, 0, 0], [0, np.cos(p), np.sin(p)], [0, -np.sin(p), np.cos(p)]])
        axes = np.asarray(poses[k], float)
        axes = axes / np.linalg.norm(axes, axis=1, keepdims=True)
        rotation = np.diag([1.0, 1.0, -1.0]) @ lean @ turn @ axes.T
        views.append((rotation, dots * distances[i % len(distances)], rng.random(2)))
    return views


@njit(cache=True)
def _depth_draw(x, y, d, uv, key, start, sides, texels, size):
    depth = np.full((size, size), -1e9)
    out = np.zeros((size, size, 4))
    for i in range(len(x)):
        area = (x[i, 1] - x[i, 0]) * (y[i, 2] - y[i, 0]) - (x[i, 2] - x[i, 0]) * (y[i, 1] - y[i, 0])
        if abs(area) < 1e-9:
            continue
        w, h = sides[key[i], 0], sides[key[i], 1]
        for py in range(max(0, int(y[i].min())), min(size, int(y[i].max()) + 2)):
            for px in range(max(0, int(x[i].min())), min(size, int(x[i].max()) + 2)):
                gx, gy = px + 0.5, py + 0.5
                a = ((x[i, 1] - gx) * (y[i, 2] - gy) - (x[i, 2] - gx) * (y[i, 1] - gy)) / area
                b = ((x[i, 2] - gx) * (y[i, 0] - gy) - (x[i, 0] - gx) * (y[i, 2] - gy)) / area
                c = 1 - a - b
                if a < -1e-6 or b < -1e-6 or c < -1e-6:
                    continue
                z = a * d[i, 0] + b * d[i, 1] + c * d[i, 2]
                if z <= depth[py, px]:
                    continue
                u = (a * uv[i, 0, 0] + b * uv[i, 1, 0] + c * uv[i, 2, 0]) % 1.0
                v = (a * uv[i, 0, 1] + b * uv[i, 1, 1] + c * uv[i, 2, 1]) % 1.0
                at = start[key[i]] + min(int(v * h), h - 1) * w + min(int(u * w), w - 1)
                if texels[at, 3] < 128:
                    continue
                depth[py, px] = z
                out[py, px, :3] = texels[at, :3]
                out[py, px, 3] = 1.0
    return out


def reference(corners, uvs, keys, textures, view, centre, size):
    """(size, size, 4): the original's mean colour and coverage in every dot."""
    rotation, dots, offset = view
    names = sorted(textures)
    sides = np.array([(textures[n].shape[1], textures[n].shape[0]) for n in names])
    start = np.concatenate([[0], np.cumsum(sides.prod(1))[:-1]])
    texels = np.concatenate([np.asarray(textures[n], float).reshape(-1, 4) for n in names])
    p = (corners - centre) @ rotation.T
    k = OVERSAMPLE
    big = _depth_draw((p[..., 0] * dots + size / 2 + offset[0]) * k, (size / 2 + offset[1] - p[..., 1] * dots) * k,
                      p[..., 2], uvs, np.searchsorted(names, keys), start, sides, texels, size * k)
    big = big.reshape(size, k, size, k, 4)
    cover = big[..., 3].mean((1, 3))
    out = np.zeros((size, size, 4))
    out[..., :3] = big[..., :3].mean((1, 3)) / np.maximum(cover, 1e-9)[..., None]
    out[..., 3] = cover
    return out


def importance(picture):
    """Weight per dot: small features count for more than plain areas."""
    colour = picture[..., :3] * picture[..., 3:]
    padded = np.pad(colour, ((2, 2), (2, 2), (0, 0)), mode="edge")
    window = np.lib.stride_tricks.sliding_window_view(padded, (5, 5), axis=(0, 1))
    contrast = np.abs(colour - window.mean((-1, -2))).mean(-1)
    return picture[..., 3] * (1 + 3 * np.minimum(contrast / 40, 1))


@njit(cache=True)
def _plot(out, x, y, value):
    if 0 <= y < out.shape[0] and 0 <= x < out.shape[1]:
        out[y, x] = value


@njit(cache=True)
def _vdp1(points, faces, sides, start, opaque, rotation, dots, ox, oy, out):
    """Texel index of every dot (-1: none), drawn far to near by the VDP1's rules."""
    size = out.shape[0]
    out[:] = -1
    n = len(points)
    sx, sy, depth = np.empty(n, np.int64), np.empty(n, np.int64), np.empty(n)
    for i in range(n):
        a, b, c = points[i]
        sx[i] = int(np.floor((rotation[0, 0] * a + rotation[0, 1] * b + rotation[0, 2] * c) * dots + size / 2 + ox))
        sy[i] = int(np.floor(size / 2 + oy - (rotation[1, 0] * a + rotation[1, 1] * b + rotation[1, 2] * c) * dots))
        depth[i] = rotation[2, 0] * a + rotation[2, 1] * b + rotation[2, 2] * c
    hand = 0.0                          # a mirrored view shows faces the other way round
    for k in range(3):
        hand += rotation[0, k] * (rotation[1, (k + 1) % 3] * rotation[2, (k + 2) % 3] -
                                  rotation[1, (k + 2) % 3] * rotation[2, (k + 1) % 3])
    far = np.empty(len(faces))
    for f in range(len(faces)):
        far[f] = depth[faces[f, 0]] + depth[faces[f, 1]] + depth[faces[f, 2]] + depth[faces[f, 3]]
    for f in np.argsort(far):
        a, b, c, d = faces[f]
        if ((sx[c] - sx[a]) * (sy[d] - sy[b]) - (sy[c] - sy[a]) * (sx[d] - sx[b])) * hand >= 0:
            continue
        side = sides[f]
        steps = max(abs(sx[d] - sx[a]), abs(sy[d] - sy[a]), abs(sx[c] - sx[b]), abs(sy[c] - sy[b]))
        for k in range(steps + 1):
            along = k / max(steps, 1)
            x0 = int(np.floor(sx[a] + (sx[d] - sx[a]) * along + 0.5))
            y0 = int(np.floor(sy[a] + (sy[d] - sy[a]) * along + 0.5))
            x1 = int(np.floor(sx[b] + (sx[c] - sx[b]) * along + 0.5))
            y1 = int(np.floor(sy[b] + (sy[c] - sy[b]) * along + 0.5))
            row = start[f] + (k * side // (steps + 1)) * side
            dx, dy = abs(x1 - x0), abs(y1 - y0)
            gx, gy = (1 if x1 > x0 else -1), (1 if y1 > y0 else -1)
            length = max(dx, dy)
            error, x, y = length // 2, x0, y0
            for j in range(length + 1):
                texel = row + j * side // (length + 1)
                if opaque[texel]:
                    _plot(out, x, y, texel)
                if j == length:
                    break
                error -= min(dx, dy)
                turn = error < 0
                if turn:
                    error += length
                if dx >= dy:
                    x += gx
                    if turn:                # the extra dot that closes a diagonal
                        if opaque[texel]:
                            _plot(out, x, y, texel)
                        y += gy
                else:
                    y += gy
                    if turn:
                        if opaque[texel]:
                            _plot(out, x, y, texel)
                        x += gx


@njit(cache=True, parallel=True)
def _draw_all(points, faces, sides, start, opaque, rotations, dots, offsets, out):
    for v in prange(len(rotations)):
        _vdp1(points, faces, sides, start, opaque, rotations[v], dots[v], offsets[v, 0], offsets[v, 1], out[v])


@njit(cache=True)
def _fit(drawn, target, weight, prior, shape, prior_weight):
    """(error with the best texture, that texture)."""
    count = len(prior)
    total, summed = np.zeros(count), np.zeros((count, 3))
    error = 0.0
    for v in range(drawn.shape[0]):
        for y in range(drawn.shape[1]):
            for x in range(drawn.shape[2]):
                texel, cover = drawn[v, y, x], target[v, y, x, 3]
                if texel < 0:
                    error += cover * cover * shape * (HOLE if cover > 0.999 else 1.0)
                    continue
                error += (1 - cover) * (1 - cover) * shape
                w = weight[v, y, x]
                total[texel] += w
                for k in range(3):
                    c = target[v, y, x, k]
                    summed[texel, k] += w * c
                    error += w * c * c
    best = prior.copy()
    for i in range(count):
        if total[i] > 0:
            for k in range(3):
                top = summed[i, k] + prior_weight * prior[i, k]
                error += prior_weight * prior[i, k] ** 2 - top * top / (total[i] + prior_weight)
                best[i, k] = top / (total[i] + prior_weight)
    return error, best


@njit(cache=True)
def _compare(drawn, target, weight, texels, shape):
    error = 0.0
    for v in range(drawn.shape[0]):
        for y in range(drawn.shape[1]):
            for x in range(drawn.shape[2]):
                texel, cover = drawn[v, y, x], target[v, y, x, 3]
                if texel < 0:
                    error += cover * cover * shape * (HOLE if cover > 0.999 else 1.0)
                    continue
                error += (1 - cover) * (1 - cover) * shape
                for k in range(3):
                    error += weight[v, y, x] * (target[v, y, x, k] - texels[texel, k]) ** 2
    return error


class Judge:
    """The original as seen from `views`, against which models are drawn."""

    def __init__(self, corners, uvs, keys, textures, views):
        flat = np.asarray(corners, float).reshape(-1, 3)
        self.centre = (flat.min(0) + flat.max(0)) / 2
        reach = np.linalg.norm(flat - self.centre, axis=1).max()
        self.size = int(np.ceil(2 * reach * max(v[1] for v in views))) + 6
        self.target = np.stack([reference(np.asarray(corners, float), np.asarray(uvs, float), keys, textures, v,
                                          self.centre, self.size) for v in views])
        self.weight = np.stack([importance(t) for t in self.target])
        self.rotations = np.array([v[0] for v in views])
        self.dots = np.array([v[1] for v in views], float)
        self.offsets = np.array([v[2] for v in views])
        self.drawn = np.empty((len(views), self.size, self.size), np.int32)

    def draw(self, points, faces, layout):
        _draw_all(points - self.centre, faces, *layout[:3], self.rotations, self.dots, self.offsets, self.drawn)
        return self.drawn

    def score(self, points, faces, textures):
        """Mean error per dot of the original, with the textures as given."""
        layout = _layout(textures)
        drawn = self.draw(np.asarray(points, float), np.asarray(faces, np.int64), layout)
        return _compare(drawn, self.target, self.weight, layout[3], SHAPE) / self.target[..., 3].sum()

    def picture(self, points, faces, textures, view, back=90.0):
        layout = _layout(textures)
        drawn = self.draw(np.asarray(points, float), np.asarray(faces, np.int64), layout)[view]
        return np.where(drawn[..., None] < 0, back, layout[3][drawn])


def _layout(textures):
    sides = np.array([len(t) for t in textures], np.int64)
    start = np.concatenate([[0], np.cumsum(sides ** 2)[:-1]]).astype(np.int64)
    flat = np.concatenate([np.asarray(t, float).reshape(-1, 4) for t in textures])
    return sides, start, flat[:, 3] >= 128, flat[:, :3].copy()


def _normals(points, faces):
    p = points[faces]
    n = np.cross(p[:, 2] - p[:, 0], p[:, 3] - p[:, 1])
    return n / np.maximum(np.linalg.norm(n, axis=1), 1e-12)[:, None]


def refine(judge, points, faces, textures, budget=None, rounds=60, reach=None, seed=1, pinned=(), log=None,
           candidates=None, group=None):
    """Merges vertices down to `budget` faces, then moves the rest, keeping only
    what brings the drawing closer to the original. With `group`, the part number
    of each face, `budget` lists one budget per part.

    `reach` is the farthest a vertex may travel (default: three dots). Vertices
    in `pinned` stay; `candidates` limits each merge to the shortest few, which
    large models need. Returns (points, faces, textures, index of each face in
    the input); vertices left unused are not removed.
    """
    rng = np.random.default_rng(seed)
    points, faces = np.array(points, float), np.array(faces, np.int64)
    textures = [np.array(t, float) for t in textures]
    owner, pinned = np.arange(len(faces)), set(pinned)
    group = np.zeros(len(faces), int) if group is None else np.asarray(group)
    if budget is not None:
        budget = np.atleast_1d(budget)
    dot = 1 / judge.dots.max()
    reach = 3 * dot if reach is None else reach
    layout = _layout(textures)

    def error(p, f, l):
        return _fit(judge.draw(p, f, l), judge.target, judge.weight, l[3], SHAPE, PRIOR)[0]

    def travel(p, f, l, amount, step):
        """`amount` tries per vertex, `step` narrowing to a third of a dot."""
        now, used = error(p, f, l), [v for v in np.unique(f) if v not in pinned]
        facing = _normals(p, f)             # of the start: small turns must not add up
        touching = {v: np.nonzero((f == v).any(1))[0] for v in used}
        for i in range(amount):
            spread = step * (0.33 * dot / step) ** (i / max(amount - 1, 1))
            for v in rng.permutation(used):
                old = p[v].copy()
                p[v] += rng.normal(0, spread, 3)
                away = p[v] - home[v]
                if np.linalg.norm(away) > reach or \
                        ((_normals(p, f[touching[v]]) * facing[touching[v]]).sum(1) < 0.5).any():
                    p[v] = old
                    continue
                new = error(p, f, l)
                if new < now:
                    now = new
                else:
                    p[v] = old
        return now

    home, start = points.copy(), _normals(points, faces)
    while budget is not None:
        excess = np.bincount(group[owner], minlength=len(budget)) - budget
        if (excess <= 0).all():
            break
        best = None
        options = []
        for a, b, c, d in faces[excess[group[owner]] > 0]:
            # Pressing a quad flat takes two merges, a triangle one.
            corners = list(dict.fromkeys((a, b, c, d)))
            if len(corners) == 3:
                pairs = [((corners[k - 1], corners[k]),) for k in range(3)]
            else:
                pairs = [((a, b), (d, c)), ((a, d), (b, c))]
            for flat in pairs + [tuple((y, x) for x, y in pair) for pair in pairs]:
                if not any(drop in pinned for _, drop in flat):
                    options.append((sum(np.linalg.norm(points[x] - points[y]) for x, y in flat), flat))
        options.sort(key=lambda option: option[0])
        for limit in (candidates, None) if candidates else (None,):
            for _, flat in options[:limit]:
                merged = faces
                for keep, drop in flat:
                    merged = np.where(merged == drop, keep, merged)
                live = np.array([len(set(f)) >= 3 and f[0] != f[2] and f[1] != f[3] for f in merged])
                gone = ~live
                lost = np.bincount(group[owner[gone]], minlength=len(budget))
                if not gone.any() or (lost > np.maximum(excess + 1, 0) * (excess > 0)).any():
                    continue
                if any(len(set(f)) >= 3 for f in merged[gone]):          # folded, not flattened
                    continue
                turned = _normals(points, merged[live])     # neither at once nor merge by merge
                if ((turned * _normals(points, faces[live])).sum(1) < 0.3).any() or \
                        ((turned * start[owner[live]]).sum(1) < 0.3).any():
                    continue
                kept = _layout([textures[i] for i in np.nonzero(live)[0]])
                cost = error(points, merged[live], kept) / gone.sum() ** 0.5
                if best is None or cost < best[0]:
                    best = (cost, merged[live], live)
            if best is not None:
                break
        if best is None:
            break
        faces, live = best[1], best[2]
        textures = [t for t, l in zip(textures, live) if l]
        owner = owner[live]
        layout = _layout(textures)
        if log and len(faces) % 5 == 0:
            log("%d faces" % len(faces))
    travel(points, faces, layout, rounds, 1.5 * dot)
    _, best = _fit(judge.draw(points, faces, layout), judge.target, judge.weight, layout[3], SHAPE, PRIOR)
    for i, (first, side) in enumerate(zip(layout[1], layout[0])):
        textures[i][..., :3] = np.clip(best[first:first + side * side], 0, 255).reshape(side, side, 3)
    return points, faces, textures, owner
