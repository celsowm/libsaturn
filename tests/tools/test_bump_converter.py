#!/usr/bin/env python3
import sys
import unittest
import tempfile
import subprocess
import json
from pathlib import Path
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "bump"))
import convert as c


def fixture():
    a = Image.new("RGBA", (16, 8), (100, 150, 200, 255))
    n = Image.new("RGB", a.size)
    for y in range(8):
        for x in range(16):
            n.putpixel((x, y), (255 if x < 8 else 0, 128, 128))
    a.putpixel((0, 0), (0, 0, 0, 0))
    return a, n


class ConverterTest(unittest.TestCase):
    def test_opposing_normals_and_alpha(self):
        a, n = fixture()
        blob, report = c.convert(a, n, limit=63, height_map=False)
        fields = c.HEADER.unpack_from(blob)
        self.assertEqual(fields, (b"LSBM", 1, 32, 16, 8, 64, 2, 1, 10, 32, 52, 128))
        self.assertEqual(blob[52], 0)
        self.assertNotEqual(blob[53], blob[60])
        self.assertEqual(report["occupied_entries"], 2)
        self.assertAlmostEqual(report["normal_max_degrees"], 0, places=5)
        self.assertEqual(c.convert(a, n, limit=63, height_map=False)[0], blob)
        e0 = c.ENTRY.unpack_from(blob, 32)
        e1 = c.ENTRY.unpack_from(blob, 42)
        self.assertEqual({e0[4], e1[4]}, {-c.ONE, c.ONE})

    def test_quantization_limits(self):
        a = Image.new("RGBA", (32, 16))
        h = Image.new("L", a.size)
        for i in range(512):
            xy = (i%32, i//32)
            a.putpixel(xy, (i%256, i//2, i*17%256, 255))
            h.putpixel(xy, i*11%256)
        for limit in (63, 127):
            b, r = c.convert(a, h, limit=limit, height_map=True, edge="wrap")
            self.assertEqual(r["occupied_entries"], limit)
            self.assertEqual(len(b), 32+10*limit+512)
            self.assertTrue(all(1 <= i <= limit for i in b[-512:]))
            self.assertEqual(c.convert(a, h, limit=limit, height_map=True, edge="wrap")[0], b)

    def test_orientation_and_edges(self):
        a = Image.new("RGB", (8, 2), (255, 255, 255))
        n = Image.new("RGB", a.size, (128, 255, 128))
        up = c.source_samples(a, n, height_map=False, normal_y="up")
        down = c.source_samples(a, n, height_map=False, normal_y="down")
        self.assertEqual(up[0][4], -c.ONE)
        self.assertEqual(down[0][4], c.ONE)
        h = Image.new("L", a.size)
        for x in range(8):
            for y in range(2):
                h.putpixel((x,y), x*32)
        clamp = c.source_samples(a,h,height_map=True,edge="clamp")
        wrap = c.source_samples(a,h,height_map=True,edge="wrap")
        self.assertLess(clamp[0][3], 0)
        self.assertGreater(wrap[0][3], 0)

    def test_invalid_inputs(self):
        a,n = fixture()
        with self.assertRaises(ValueError):
            c.convert(a, n.resize((8,8)), limit=63, height_map=False)
        with self.assertRaises(ValueError):
            c.convert(a, n, limit=62, height_map=False)
        with self.assertRaises(ValueError):
            c.convert(a, Image.new("RGB", a.size, (128,128,128)), limit=63, height_map=False)
        with self.assertRaises(ValueError):
            c.convert(Image.new("RGBA", a.size), n, limit=63, height_map=False)
        with self.assertRaises(ValueError):
            c.convert(a.resize((15,8)), n.resize((15,8)), limit=63, height_map=False)

    def test_cli_report(self):
        a,n = fixture()
        with tempfile.TemporaryDirectory() as directory:
            d = Path(directory)
            a.save(d/"a.png"); n.save(d/"n.png")
            subprocess.run([sys.executable, str(ROOT/"tools/bump/convert.py"),
                "--albedo",str(d/"a.png"),"--normal",str(d/"n.png"),
                "--entries","63","--output",str(d/"out.lsbm"),
                "--report",str(d/"report.json")], check=True)
            report = json.loads((d/"report.json").read_text())
            self.assertEqual(report["occupied_entries"],2)
            self.assertEqual(report["output_bytes"],180)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--fixture":
        a,n = fixture()
        Path(sys.argv[2]).write_bytes(c.convert(a,n,limit=63,height_map=False)[0])
    else:
        unittest.main()
