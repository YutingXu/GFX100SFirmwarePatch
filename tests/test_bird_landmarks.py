# SPDX-License-Identifier: GPL-3.0-only
import importlib.util
import unittest


@unittest.skipUnless(all(importlib.util.find_spec(k) for k in ("numpy", "PIL", "torch")),
                     "optional landmark training dependencies")
class LandmarkTests(unittest.TestCase):
    def test_absent_eye_has_no_training_peak(self):
        from tools.bird_landmarks import landmarks, torch, targets
        labels = landmarks({2: (.2, .5), 5: (.6, .5)})
        result = targets(torch.tensor(labels)[None])
        self.assertEqual(result[0, 1].sum().item(), 0)
        self.assertGreater(result[0, 0].max().item(), .8)

    def test_eye_must_be_near_head(self):
        from tools.bird_landmarks import decode, torch
        logits = torch.zeros(1, 2, 20, 20)
        logits[0, 0, 5, 10] = 5
        logits[0, 1, 5, 11] = 3
        logits[0, 1, 17, 16] = 6
        head, eye, _ = decode(logits)
        torch.testing.assert_close(head, torch.tensor([[.525, .275]]))
        torch.testing.assert_close(eye, torch.tensor([[.575, .275]]))
