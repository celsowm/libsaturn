#!/usr/bin/env python3
"""Draw a converted fighter beside the game's own model, in the same poses.

    python examples/vf3_fight/host/compare.py wolf --clip 9 --frames 0,40,80 \
        --yaws 0,90,180,270 --out wolf.png

Each pair shows the original triangles (left) and the quads of the disc file
(right) as the demo draws them: same mirrored view, same one-sided quads and
depth bias.  Green inside the right body that the left one does not show is a
hole.  Faces are filled with the mean colour of their texture.

Reads generated/<fighter> and generated/disc; needs numpy and Pillow.
"""
import argparse
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

GENERATED = Path(__file__).resolve().parents[1] / "generated"
DISC = {"akira": "P1.BIN", "wolf": "P2.BIN"}
BONES = 18
WIDTH, HEIGHT, SCALE = 300, 420, 200     # pixels, pixels per metre
BACK = (0, 255, 0)


class Converted:
    """The disc file (fighter_data.h)."""

    def __init__(self, path):
        data = path.read_bytes()
        if data[:4] != b"VF3K":
            sys.exit("%s is not a VF3K file; convert the fighter again" % path)
        head = struct.unpack_from(">40I", data)
        vertices, faces, palettes = head[1:4]
        self.frames = head[4:14]
        records, luts, index, two, position, behind, bone = head[14:21]
        self.clips, self.standing, self.data = head[22:32], head[33], data
        self.index = np.frombuffer(data, ">u2", faces * 4, index).reshape(
            -1, 4).astype(int)[:self.standing]
        self.two_sided = np.frombuffer(data, "u1", faces, two)
        self.position = np.frombuffer(data, ">i4", vertices * 3,
                                      position).reshape(-1, 3) / 65536
        self.behind = np.frombuffer(data, "i1", vertices, behind).astype(float)
        self.bone = np.frombuffer(data, "u1", vertices, bone)
        lut = np.frombuffer(data, ">u2", palettes * 16, luts).reshape(-1, 16)
        self.colours = [self.colour(records + 12 * f, lut)
                        for f in range(self.standing)]

    def colour(self, record, lut):
        width, height, palette, _, at = struct.unpack_from(">4HI", self.data,
                                                           record)
        pixels = np.frombuffer(self.data, "u1", width * height // 2, at)
        codes = np.stack((pixels >> 4, pixels & 15), 1).ravel()
        solid = lut[palette][codes[codes != 0]].astype(int)
        if not len(solid):
            return None
        rgb = np.stack([solid >> s & 31 for s in (0, 5, 10)], -1) * 8
        return tuple(int(c) for c in rgb.mean(0))

    def pose(self, clip, frame):
        """World corners of each quad, and its depth bias in metres."""
        bones = np.frombuffer(self.data, ">i4", BONES * 12, self.clips[clip]
                              + frame // 2 * BONES * 48).reshape(
                                  BONES, 4, 3) / 65536
        m = bones[self.bone]
        world = np.einsum("vi,vij->vj", self.position, m[:, :3]) + m[:, 3]
        return world[self.index], -self.behind[self.index].mean(1) / 1000


class Original:
    """What host/extract_fighter.c wrote."""

    def __init__(self, folder):
        rows = np.fromfile(folder / "tris.bin", "<f4").reshape(-1, 3, 12)
        self.rows = rows[rows[:, 0, 9] < 2000]   # without the extra faces
        self.poses, data, at = [], (folder / "anim.bin").read_bytes(), 0
        while at < len(data):
            count = struct.unpack_from("<i", data, at)[0]
            clip = np.frombuffer(data, "<f4", count * 290, at + 4)
            self.poses.append(clip.reshape(count, 290)[:, 2:].reshape(
                count, BONES, 4, 4))
            at += 4 + count * 1160
        mean = {}
        for path in folder.glob("tex_*.raw"):
            pixels = np.fromfile(path, "u1").reshape(-1, 4)
            solid = pixels[pixels[:, 3] > 127]
            if len(solid):
                mean[int(path.stem.split("_")[1])] = tuple(
                    int(c) for c in solid[:, 2::-1].mean(0))
        self.colours = [mean.get(int(r[0, 8]), (150, 150, 150))
                        for r in self.rows]

    def pose(self, clip, frame):
        clip = self.poses[clip]
        bones = clip[min(frame // 2 * 2, len(clip) - 1)]
        m = bones[self.rows[:, :, 11].astype(int)]
        world = np.einsum("tvij,tvi->tvj", m[..., :3, :3], self.rows[..., :3])
        return world + m[..., 3, :3] - bones[0][3, :3] * [1, 0, 1]


def draw(faces, bias, colours, two_sided, yaw):
    """Painter's view.  The demo's screen is mirrored, hence -cos in right."""
    turn = np.radians(yaw)
    right = np.array([-np.cos(turn), 0, np.sin(turn)])
    toward = np.array([np.sin(turn), 0, np.cos(turn)])
    image = Image.new("RGB", (WIDTH, HEIGHT), BACK)
    pen = ImageDraw.Draw(image)
    for i in np.argsort((faces @ toward).mean(1) + bias):
        if colours[i] is None:
            continue
        xy = np.stack([WIDTH / 2 + faces[i] @ right * SCALE,
                       HEIGHT - 30 - faces[i][:, 1] * SCALE], 1)
        if two_sided is not None and not two_sided[i]:
            a, b = xy[2] - xy[0], xy[3] - xy[1]
            if a[0] * b[1] - b[0] * a[1] <= 0:
                continue
        pen.polygon([tuple(p) for p in xy], fill=colours[i])
    return image


def numbers(text):
    return [int(n) for n in text.split(",")]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("fighter", choices=sorted(DISC))
    ap.add_argument("--clip", type=int, default=0, help="0 is standing")
    ap.add_argument("--frames", type=numbers, default=[0])
    ap.add_argument("--yaws", type=numbers, default=[0, 90, 180, 270])
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()
    ours = Converted(GENERATED / "disc" / DISC[args.fighter])
    game = Original(GENERATED / args.fighter)
    if not 0 <= args.clip < min(len(ours.frames), len(game.poses)):
        ap.error("this fighter has %d clips" % len(ours.frames))
    if not all(0 <= f < len(game.poses[args.clip]) for f in args.frames):
        ap.error("clip %d has %d frames" % (args.clip,
                                            len(game.poses[args.clip])))
    sheet = Image.new("RGB", (2 * WIDTH * len(args.yaws),
                              HEIGHT * len(args.frames)))
    for row, frame in enumerate(args.frames):
        theirs = game.pose(args.clip, frame)
        quads, bias = ours.pose(args.clip, frame)
        for column, yaw in enumerate(args.yaws):
            pair = (("game", draw(theirs, 0, game.colours, None, yaw)),
                    ("saturn", draw(quads, bias, ours.colours,
                                    ours.two_sided, yaw)))
            for side, (name, image) in enumerate(pair):
                ImageDraw.Draw(image).text((6, 6), "%s  frame %d  yaw %d" % (
                    name, frame, yaw), fill=(0, 0, 0))
                sheet.paste(image, ((2 * column + side) * WIDTH, row * HEIGHT))
    sheet.save(args.out)
    print(args.out, sheet.size)
    return 0


if __name__ == "__main__":
    sys.exit(main())
