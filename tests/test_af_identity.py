# SPDX-License-Identifier: GPL-3.0-only
import importlib.util
import sys
import unittest

from tools.af_identity import Search, box96


TAP = (2048, 2048)
MARKER = (*TAP, 1024, 1024, 800)
STRONG = (800, (36, 36, 24, 24))
WEAK = (110, STRONG[1])


class ContinuationTests(unittest.TestCase):
    def test_weak_support_requires_visible_lock_and_expires(self):
        rows = [WEAK]
        probe = Search("vehicle", "support", lambda im: list(rows))
        self.assertFalse(probe(None, 0, TAP, None))
        rows[:] = [STRONG]
        self.assertEqual(probe(None, 120, TAP, None), rows)
        rows[:] = [WEAK]
        self.assertFalse(probe(None, 240, TAP, None))
        self.assertEqual(probe(None, 360, TAP, MARKER), rows)
        self.assertFalse(probe(None, 480, TAP, MARKER))

    def test_geometry_and_cold_start(self):
        rows = [WEAK]
        probe = Search("vehicle", "gated", lambda im: list(rows))
        self.assertFalse(probe(None, 0, TAP, None))
        rows[:] = [STRONG, STRONG]
        self.assertFalse(probe(None, 120, TAP, None))
        rows[:] = [STRONG]
        self.assertEqual(probe(None, 240, TAP, None), rows)
        rows[:] = [(890, (0, 0, 12, 12))]
        self.assertFalse(probe(None, 360, TAP, MARKER))
        rows[:] = [WEAK]
        self.assertFalse(probe(None, 840, TAP, None))
        self.assertIsNone(probe.last)

    def test_invalid_selection(self):
        self.assertEqual(box96(MARKER), STRONG[1])
        for policy in ("reuse", "memory", "unknown"):
            with self.assertRaises(ValueError):
                Search("animal", policy, None)

    @unittest.skipUnless(importlib.util.find_spec("numpy"), "requires NumPy")
    def test_memory_rejects_impostor_and_reuse_is_bounded(self):
        import numpy as np
        feature = np.array([1., 0.])
        def encode(_, boxes):
            return np.stack([feature]*len(boxes))
        probe = Search("vehicle", "reuse", lambda im: [STRONG], encode)
        self.assertEqual(probe(None, 0, TAP, None), [STRONG])
        self.assertEqual(probe(None, 120, TAP, MARKER), [STRONG])
        self.assertEqual(probe.counts["detections"], 1)
        self.assertEqual(probe(None, 240, TAP, MARKER), [STRONG])
        self.assertEqual(probe.counts["detections"], 2)
        feature[:] = (0., 1.)
        self.assertFalse(probe(None, 360, TAP, MARKER))
        self.assertEqual(probe.counts["rejected"], 1)
        self.assertEqual(probe.strong_ms, 240)
        self.assertEqual(probe(None, 840, TAP, None), [STRONG])
        self.assertEqual(probe.counts["reused"], 1)


@unittest.skipUnless(sys.version_info >= (3, 10) and all(importlib.util.find_spec(k)
                     for k in ("torch", "numpy", "PIL")), "optional training libraries")
class AppearanceTests(unittest.TestCase):
    def test_pruning_and_fake_quantization(self):
        import torch
        from tools.af_embedding import Descriptor, prune
        torch.set_num_threads(1)
        torch.manual_seed(421)
        teacher = Descriptor(True).eval()
        net = prune(teacher)
        self.assertEqual([c.out_channels for c, _ in net.layers], [8, 16, 24, 32])
        net.quant = True
        x = torch.randn((3, 3, 32, 32))
        z = net(x)
        self.assertEqual(tuple(z.shape), (3, 16))
        torch.testing.assert_close(z.norm(dim=1), torch.ones(3))
        z.sum().backward()
        for param in net.parameters():
            self.assertTrue(torch.isfinite(param.grad).all())
