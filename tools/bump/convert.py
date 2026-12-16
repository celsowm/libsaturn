#!/usr/bin/env python3
"""Deterministic LSBM v1 converter (Pillow only; no runtime image decoder)."""
import argparse
import hashlib
import json
import math
import struct
from collections import Counter
from pathlib import Path

from PIL import Image

ONE = 16384
HEADER = struct.Struct(">4s8H3I")
ENTRY = struct.Struct(">BBBBhhh")


def normalized(x, y, z):
    length = math.sqrt(x*x + y*y + z*z)
    if not length or not math.isfinite(length):
        raise ValueError("zero or nonfinite normal")
    return tuple(round(v * ONE / length) for v in (x, y, z))


def dimensions(width, height):
    if not 8 <= width <= 504 or width % 8 or not 1 <= height <= 255:
        raise ValueError("VDP1 dimensions: width 8..504 multiple of 8, height 1..255")


def source_samples(albedo, relief, *, height_map, strength=4.0,
                   normal_y="up", edge="clamp", alpha_threshold=128):
    w, h = albedo.size
    dimensions(w, h)
    if relief.size != (w, h):
        raise ValueError("albedo and relief dimensions differ")
    if not 0 <= alpha_threshold <= 255 or not math.isfinite(strength) or not 0 <= strength <= 1024:
        raise ValueError("invalid alpha threshold or strength")
    if normal_y not in ("up", "down") or edge not in ("clamp", "wrap"):
        raise ValueError("invalid orientation or edge mode")
    rgba = list(albedo.convert("RGBA").getdata())
    values = list(relief.convert("L" if height_map else "RGB").getdata())

    def at(x, y):
        if edge == "wrap":
            x, y = x % w, y % h
        else:
            x, y = max(0, min(w-1, x)), max(0, min(h-1, y))
        return values[y*w+x]

    samples = []
    for i, (r, g, b, a) in enumerate(rgba):
        if a < alpha_threshold:
            samples.append(None)
            continue
        if height_map:
            x, y = i % w, i // w
            dx = (at(x+1, y)-at(x-1, y)) * strength / 510.0
            dy = (at(x, y+1)-at(x, y-1)) * strength / 510.0
            n = normalized(-dx, -dy, 1.0)
        else:
            nr, ng, nb = values[i]
            # 128 is the exact neutral byte; clamp 0 to -127.
            nx, ny, nz = (max(-127, q-128) for q in (nr, ng, nb))
            # Runtime +Y points toward image bottom (A->D).
            n = normalized(nx, -ny if normal_y == "up" else ny, nz)
        samples.append((r, g, b, *n))
    return samples


def quantize(samples, limit):
    """Weighted median split in RGB + Q14 normal space, stable ties.

    Normal component range is scaled by 1/64 for split selection, so
    opposing normals span 512 feature units versus 255 for a color.
    Unique tuples are sorted; a histogram weights both split and centroid.
    """
    hist = Counter(s for s in samples if s is not None)
    if not hist:
        raise ValueError("texture contains no opaque texels")
    boxes = [sorted(hist)]

    def axis_score(box):
        spans = [(max(s[a] for s in box)-min(s[a] for s in box)) *
                 (64 if a < 3 else 1) for a in range(6)]
        axis = max(range(6), key=lambda a: spans[a])
        return spans[axis], axis

    while len(boxes) < limit:
        choices = [(axis_score(box)[0], -i, i)
                   for i, box in enumerate(boxes) if len(box) > 1]
        if not choices:
            break
        _, _, i = max(choices)
        box = boxes[i]
        _, axis = axis_score(box)
        ordered = sorted(box, key=lambda s: (s[axis], s))
        total = sum(hist[s] for s in ordered)
        acc = 0
        split = 1
        for j, s in enumerate(ordered[:-1], 1):
            acc += hist[s]
            split = j
            if acc * 2 >= total:
                break
        boxes[i:i+1] = [ordered[:split], ordered[split:]]

    entries, mapping = [], {}
    for index, box in enumerate(boxes, 1):
        total = sum(hist[s] for s in box)
        sums = [sum(s[a]*hist[s] for s in box) for a in range(6)]
        rgb = tuple((v + total//2)//total for v in sums[:3])
        # Opposing normals may cancel exactly. Choose the most frequent
        # source normal, then lexicographically smallest on a tie.
        normal = (normalized(*sums[3:]) if any(sums[3:]) else
                  min(box, key=lambda s: (-hist[s], s))[3:])
        entries.append((*rgb, *normal))
        mapping.update((s, index) for s in box)
    pattern = bytes(0 if s is None else mapping[s] for s in samples)
    return entries, pattern, hist, mapping


def error_report(entries, hist, mapping):
    count = sum(hist.values())
    squared = 0
    angles = []
    for s, weight in hist.items():
        e = entries[mapping[s]-1]
        squared += weight * sum((s[a]-e[a])**2 for a in range(3))
        a, b = s[3:], e[3:]
        dot = sum(x*y for x, y in zip(a, b)) / math.sqrt(
            sum(x*x for x in a)*sum(y*y for y in b))
        angle = math.degrees(math.acos(max(-1, min(1, dot))))
        angles.append((angle, weight))
    angles.sort()
    acc = 0
    p95 = 0.0
    for angle, weight in angles:
        acc += weight
        if acc*100 >= count*95:
            p95 = angle
            break
    return {"opaque_texels": count, "rgb_rms": math.sqrt(squared/(count*3)),
            "normal_mean_degrees": sum(a*n for a, n in angles)/count,
            "normal_p95_degrees": p95, "normal_max_degrees": angles[-1][0]}


def convert(albedo, relief, *, limit, **options):
    if limit not in (63, 127):
        raise ValueError("entries must be 63 or 127")
    samples = source_samples(albedo, relief, **options)
    entries, pattern, hist, mapping = quantize(samples, limit)
    w, h = albedo.size
    offset = HEADER.size + ENTRY.size * len(entries)
    header = HEADER.pack(b"LSBM", 1, HEADER.size, w, h, limit+1,
                         len(entries), 1, ENTRY.size, HEADER.size,
                         offset, len(pattern))
    table = b"".join(ENTRY.pack(*e[:3], 0, *e[3:]) for e in entries)
    blob = header + table + pattern
    report = error_report(entries, hist, mapping)
    report.update({"width": w, "height": h, "capacity": limit+1,
                   "occupied_entries": len(entries), "pattern_bytes": len(pattern),
                   "output_bytes": len(blob),
                   "color_policy": "byte-domain-rgb888-v1",
                   "normal_convention": "x-right-y-down-z-out",
                   "sha256": hashlib.sha256(blob).hexdigest()})
    return blob, report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--albedo", type=Path, required=True)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--height", type=Path)
    group.add_argument("--normal", type=Path)
    parser.add_argument("--strength", type=float, default=4.0)
    parser.add_argument("--edge", choices=("clamp", "wrap"), default="clamp")
    parser.add_argument("--normal-y", choices=("up", "down"), default="up")
    parser.add_argument("--alpha-threshold", type=int, default=128)
    parser.add_argument("--entries", type=int, choices=(63, 127), required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    try:
        relief = args.height or args.normal
        with Image.open(args.albedo) as a, Image.open(relief) as r:
            if a.format != "PNG" or r.format != "PNG":
                raise ValueError("only PNG sources are accepted")
            blob, report = convert(a, r, limit=args.entries,
                height_map=args.height is not None, strength=args.strength,
                edge=args.edge, normal_y=args.normal_y,
                alpha_threshold=args.alpha_threshold)
        report["albedo_sha256"] = hashlib.sha256(args.albedo.read_bytes()).hexdigest()
        report["relief_sha256"] = hashlib.sha256(relief.read_bytes()).hexdigest()
        report["settings"] = {"height_map": args.height is not None,
            "strength": args.strength, "edge": args.edge, "normal_y": args.normal_y,
            "alpha_threshold": args.alpha_threshold, "entries": args.entries}
        args.output.write_bytes(blob)
        if args.report:
            args.report.write_text(json.dumps(report, indent=2, sort_keys=True)+"\n",
                                   encoding="utf-8")
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
