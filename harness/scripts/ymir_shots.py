#!/usr/bin/env python3
"""Run a program in the Ymir probe, take screenshots and measure its frame rate.

    python3 harness/scripts/ymir_shots.py vf3_fight --pad kick.pad \
        --shots 400 700 1000-1200:50 --out /tmp/fight --ram-cart 4m
    python3 harness/scripts/ymir_shots.py --cue game.cue --bin game.app.bin \
        --map game.map --shots 600 --out /tmp/game

The first form takes an example built with build-example.sh.  A pad script has
one "FRAME BUTTONS" line per change, such as "300 C" and "306 NONE".

Writes OUT/<frame>.png, OUT/sheet.png and OUT/probe.log.  The frame rate counts
the fields whose picture changed, so a still scene reads low: measure while
something moves.  Ymir does not model VDP1 running out of time; Mednafen does.
"""
import argparse
import collections
import csv
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROBE = ROOT / "harness" / "build" / "ymir-baseline" / "probe"
BIOS = ROOT / "bios" / "firmware" / "mpr-17933.bin"
BOOT_FRAMES = 90


def frames(text):
    """"700" or "1000-1200:50" """
    if "-" not in text:
        return [int(text)]
    span, _, step = text.partition(":")
    first, last = map(int, span.split("-"))
    return list(range(first, last + 1, int(step or 10)))


def slave_entry(path):
    for line in path.read_text(errors="replace").splitlines():
        words = line.split()
        if words and words[-1] == "_saturn_slave_entry":
            return words[0]
    return None


def cadence(path, first, last):
    """(frames per second, {fields a picture stayed: times})"""
    with open(path, newline="") as stream:
        rows = list(csv.DictReader(stream))[first:last]
    changed = [i for i, row in enumerate(rows) if int(row["changed_pixels"])]
    gaps = [b - a for a, b in zip(changed, changed[1:])]
    if not gaps:
        return None, {}
    return 60.0 * len(gaps) / sum(gaps), dict(sorted(
        collections.Counter(gaps).items()))


def contact_sheet(out, shots, columns):
    from PIL import Image, ImageDraw
    images = [(f, Image.open(out / ("%d.png" % f)).convert("RGB"))
              for f in shots]
    width, height = max(i.width for _, i in images), max(
        i.height for _, i in images)
    columns = min(columns, len(images))
    sheet = Image.new("RGB", (columns * width,
                              (len(images) + columns - 1) // columns * height))
    for n, (frame, image) in enumerate(images):
        ImageDraw.Draw(image).text((4, image.height - 14), str(frame),
                                   fill=(255, 0, 255))
        sheet.paste(image, (n % columns * width, n // columns * height))
    sheet.save(out / "sheet.png")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("example", nargs="?", help="name of a built example")
    ap.add_argument("--cue", type=Path)
    ap.add_argument("--bin", type=Path)
    ap.add_argument("--map", type=Path, help="link map, for the slave CPU")
    ap.add_argument("--pad", type=Path)
    ap.add_argument("--shots", nargs="+", type=frames, default=[])
    ap.add_argument("--frames", type=int, help="length of the run")
    ap.add_argument("--measure", nargs=2, type=int, metavar=("FIRST", "LAST"),
                    help="fields the frame rate is taken from")
    ap.add_argument("--ram-cart", choices=("none", "1m", "4m"), default="none")
    ap.add_argument("--bios", type=Path, default=BIOS)
    ap.add_argument("--columns", type=int, default=4)
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()
    if args.example:
        base = ROOT / "build" / args.example
        args.cue = args.cue or base.with_suffix(".cue")
        args.bin = args.bin or Path(str(base) + ".app.bin")
        args.map = args.map or base.with_suffix(".map")
    if not args.cue or not args.bin:
        ap.error("name an example, or give --cue and --bin")
    for path in (PROBE, args.bios, args.cue, args.bin, args.pad):
        if path and not path.exists():
            ap.error("missing " + str(path))
    shots = sorted({f for group in args.shots for f in group})
    length = args.frames or (shots[-1] + 10 if shots else 900)
    args.out.mkdir(parents=True, exist_ok=True)
    table = args.out / "video.csv"
    command = [PROBE, "--boot-mode", "injection", "--iso", args.cue,
               "--bios", args.bios, "--bin", args.bin,
               "--boot-frames", BOOT_FRAMES, "--frames", length,
               "--ram-cart", args.ram_cart, "--video-observations", table,
               "--out", args.out / "probe.json"]
    entry = slave_entry(args.map) if args.map and args.map.exists() else None
    if entry:
        command += ["--slave-reset-entry", entry]
    if args.pad:
        command += ["--pad-script", args.pad]
    for frame in shots:
        command += ["--screenshot",
                    "%d:%s" % (frame, args.out / ("%d.png" % frame))]
    with open(args.out / "probe.log", "w") as log:
        code = subprocess.run([str(c) for c in command], stdout=log,
                              stderr=subprocess.STDOUT).returncode
    if code:
        sys.exit("probe failed (%d); see %s" % (code, args.out / "probe.log"))
    first, last = args.measure or (60, length)
    rate, gaps = cadence(table, first, last)
    print("frame rate: " + ("nothing moved" if rate is None else
                            "%.1f  (fields per picture: %s)" % (rate, gaps)))
    taken = [f for f in shots if (args.out / ("%d.png" % f)).exists()]
    if taken:
        contact_sheet(args.out, taken, args.columns)
        print("%d screenshots, %s" % (len(taken), args.out / "sheet.png"))
    return 0 if taken == shots else 1


if __name__ == "__main__":
    sys.exit(main())
