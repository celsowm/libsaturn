"""remesh_model.py keeps budgets, outward winding and the source colours."""
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
try:
    import numpy as np
    import remesh_model
except ModuleNotFoundError:           # scipy, numpy or Pillow are optional
    remesh_model = None


def cube(divisions):
    """A cube of side 2 as triangle soup, every face finely subdivided."""
    triangles = []
    step = np.linspace(-1.0, 1.0, divisions + 1)
    for axis in range(3):
        for sign in (-1.0, 1.0):
            for i in range(divisions):
                for j in range(divisions):
                    quad = []
                    for a, b in ((i, j), (i + 1, j), (i + 1, j + 1), (i, j + 1)):
                        p = [0.0, 0.0, 0.0]
                        p[axis] = sign
                        p[(axis + 1) % 3] = step[a]
                        p[(axis + 2) % 3] = step[b]
                        quad.append(p)
                    if sign < 0:
                        quad.reverse()
                    triangles += [quad[:3], [quad[0], quad[2], quad[3]]]
    return np.array(triangles)


def outward(triangles):
    normal = np.cross(triangles[:, 1] - triangles[:, 0], triangles[:, 2] - triangles[:, 0])
    return (normal * triangles.mean(1)).sum(1) > 0


@unittest.skipIf(remesh_model is None, 'remesh_model needs numpy, scipy and Pillow')
class RemeshModelTests(unittest.TestCase):
    def test_decimation_reaches_the_budget_and_keeps_the_winding(self):
        new = remesh_model.decimate(*remesh_model.weld(cube(6)), 12)
        self.assertEqual(len(new), 12)
        self.assertTrue(outward(new).all())
        self.assertAlmostEqual(float(np.abs(new).max()), 1.0, places=3)

    def test_hull_is_wound_outwards(self):
        points = np.unique(cube(3).reshape(-1, 3), axis=0)
        new = remesh_model.hull(points, 12)
        self.assertLessEqual(len(new), 12)
        self.assertTrue(outward(new).all())

    def test_split_separates_two_clusters(self):
        pair = np.concatenate([cube(1) - [5, 0, 0], cube(1) + [5, 0, 0]])
        pieces = remesh_model.split(pair, 2)
        self.assertEqual([len(p) for p in pieces], [12, 12])
        self.assertLess(pieces[0][:, :, 0].max(), 0)

    def test_rebuilt_file_reads_back_with_the_source_colour(self):
        # Red on the top half of the image, blue below: a flipped v shows.
        texture = np.zeros((4, 4, 3), np.uint8)
        texture[:2, :, 0] = 200
        texture[2:, :, 2] = 200
        soup = cube(4)
        normals = np.zeros_like(soup)
        for i, t in enumerate(soup):
            n = np.cross(t[1] - t[0], t[2] - t[0])
            normals[i] = n / np.linalg.norm(n)
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / 'in.glb'
            output = Path(folder) / 'out.glb'
            parts = Path(folder) / 'parts.json'
            remesh_model.write_glb(source, soup.reshape(-1, 3).astype(np.float32),
                                   normals.reshape(-1, 3).astype(np.float32),
                                   np.tile(np.float32([[0, 0], [1, 0], [0.5, 0.3]]), (len(soup), 1)), texture)
            parts.write_text(json.dumps({'cell': 8, 'rest': 12}), encoding='utf-8')
            self.assertEqual(remesh_model.main(['--input', str(source), '--output', str(output),
                                                '--parts', str(parts)]), 0)
            result = remesh_model.Source(output)
            self.assertEqual(len(result.corners), 12)
            colour = result.textures[0][:8, :8, :3]
            self.assertTrue((colour == [200, 0, 0]).all())


@unittest.skipIf(remesh_model is None, 'remesh_model needs numpy, scipy and Pillow')
class AppearanceTests(unittest.TestCase):
    def setUp(self):
        from model_pipeline import appearance
        self.a = appearance
        # A cube, red but for one blue side; two triangles per side.
        self.soup = cube(1)
        self.keys = np.array([1 if (t[:, 1] > 0.99).all() else 0 for t in self.soup])
        self.textures = {0: np.full((1, 1, 4), 255) * [1, 0, 0, 1], 1: np.full((1, 1, 4), 255) * [0, 0, 1, 1]}
        self.judge = appearance.Judge(self.soup, np.zeros((12, 3, 2)), self.keys, self.textures,
                                      appearance.make_views(6, 8.0))

    def model(self, divisions):
        points, faces = remesh_model.weld(cube(divisions))
        faces = np.array([[a, b, c, c] for a, b, c in faces])
        grey = np.full((8, 8, 4), 128.0)
        grey[..., 3] = 255
        return points, faces, [grey] * len(faces)

    def test_the_drawing_covers_the_original(self):
        points, faces, grey = self.model(1)
        drawn = self.judge.draw(points, faces, self.a._layout(grey)) >= 0
        self.assertTrue(drawn[self.judge.target[..., 3] > 0.999].all())
        self.assertFalse(drawn[self.judge.target[..., 3] == 0].mean() > 0.02)

    def test_refining_meets_the_budget_and_paints_the_original_colours(self):
        points, faces, grey = self.model(2)
        before = self.judge.score(points, faces, grey)
        new_points, new_faces, textures, owner = self.a.refine(
            self.judge, points, faces, grey, budget=30, rounds=2, candidates=8)
        self.assertLessEqual(len(new_faces), 30)
        self.assertEqual(len(new_faces), len(textures))
        self.assertEqual(len(new_faces), len(owner))
        self.assertLess(self.judge.score(new_points, new_faces, textures), before / 4)
        self.assertTrue(outward(new_points[new_faces][:, :3]).all())

    def test_each_part_keeps_its_own_budget(self):
        points, faces, grey = self.model(2)
        part = np.arange(len(faces)) * 2 // len(faces)
        _, new_faces, _, owner = self.a.refine(
            self.judge, points, faces, grey, budget=[24, 16], rounds=0, candidates=8, group=part)
        self.assertEqual((part[owner] == 0).sum(), 24)
        self.assertLessEqual((part[owner] == 1).sum(), 16)


if __name__ == '__main__':
    unittest.main()
