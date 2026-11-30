# SPDX-License-Identifier: CERN-OHL-S-2.0
import unittest

from build123d import Box, Pos

import params as p
import spacer


def slice_box(part, z):
    """Bounding box of the part's cross-section in a thin layer at height z.
    Solid & Box, not Compound & Box, which returns an empty Compound in
    build123d 0.11."""
    hit = part.solids()[0] & Pos(0, 0, z) * Box(20, 20, 0.02)
    return hit.bounding_box()


class TestSpacer(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.part = spacer.spacer()

    def test_one_valid_solid(self):
        self.assertTrue(self.part.is_valid)
        self.assertEqual(len(self.part.solids()), 1)

    def test_height_and_diameter(self):
        bb = self.part.bounding_box()
        self.assertAlmostEqual(bb.min.Z, 0, places=3)
        self.assertAlmostEqual(bb.max.Z, p.POST_H, places=3)
        self.assertAlmostEqual(bb.size.X, p.POST_D, places=3)
        self.assertAlmostEqual(bb.size.Y, p.POST_D, places=3)

    def test_post_and_tape_fill_the_gap(self):
        self.assertAlmostEqual(p.GAP, 6.44, places=6)
        self.assertLessEqual(abs(p.POST_H + p.TAPE - p.GAP), 0.2)

    def test_flat_tape_end_and_chamfered_screen_end(self):
        bed = slice_box(self.part, 0.02)
        self.assertAlmostEqual(bed.size.X, p.POST_D, delta=0.01)
        top = slice_box(self.part, p.POST_H - 0.02)
        self.assertAlmostEqual(top.size.X, p.POST_D - 2 * p.CHAMFER, delta=0.06)

    def test_clears_the_pads_the_label_and_the_edge(self):
        r = p.POST_D / 2
        self.assertGreaterEqual(p.CENTRE_Y - r - p.J4_PAD_EDGE_Y, 3.0)
        self.assertGreaterEqual(p.LABEL_TOP_Y - (p.CENTRE_Y + r), 3.0)
        self.assertGreaterEqual(p.BOARD_RIGHT_X - (p.CENTRE_X + r), 3.0)

    def test_lands_on_the_screen(self):
        self.assertAlmostEqual(p.SCREEN_TOP_Y, 57.27, places=6)
        self.assertGreaterEqual(p.CENTRE_Y - p.POST_D / 2 - p.SCREEN_TOP_Y, 3.0)


if __name__ == "__main__":
    unittest.main()
