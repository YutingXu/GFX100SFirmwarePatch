# SPDX-License-Identifier: GPL-3.0-only
"""Offline signed-defocus fusion, with arbitrary units and no hardware interface."""
from dataclasses import dataclass
import json
import math
import random
from statistics import mean, median


@dataclass(frozen=True)
class Sample:
    region: int
    source_ms: int
    target: int
    error: float
    contrast: float


@dataclass(frozen=True)
class Estimate:
    source_ms: int
    target: int
    error: float


def usable(s, now, source, target):
    return (0 <= now-source <= 80 and s.source_ms == source and s.target == target
            and target > 0 and 0 <= s.region < 5 and math.isfinite(s.error)
            and 0 <= s.contrast <= 1)


def fuse(samples, now, source, target):
    """Require a majority of distinct, consistent high-contrast regions.

    None means defer to native AF and clear predictor history.
    """
    valid = [s for s in samples if usable(s, now, source, target) and s.contrast >= .35]
    if len(valid) < 3 or len({s.region for s in valid}) != len(valid):
        return None
    mid = median(s.error for s in valid)
    group = [s for s in valid if abs(s.error-mid) <= 6]
    if len(group) < 3:
        return None
    error = sum(s.error*s.contrast for s in group)/sum(s.contrast for s in group)
    return Estimate(source, target, error)


def forecast(previous, current, now, exposure_delay):
    """One short, bounded projection for an unmoving virtual lens."""
    if (not current or not 0 <= now-current.source_ms <= 80
            or not 0 <= exposure_delay <= 40):
        return None
    if not previous or previous.target != current.target:
        return current.error
    dt = current.source_ms-previous.source_ms
    delta = current.error-previous.error
    if not 20 <= dt <= 80 or abs(delta) < 3:
        return current.error
    lead = min(now-current.source_ms+exposure_delay, dt)
    return current.error + max(-12, min(12, delta*lead/dt))


SCENES = ("static", "motion", "outliers", "weak", "mixed", "invalid", "turns")


def observations(scene, rng, frames=240):
    def plane(t, segment):
        if scene == "static":
            return 20
        if scene == "turns":
            return 60-abs(t % 1200-600)/5
        # Constant slope in each independent 20-frame subject segment.
        return (t - 800*segment - 400)/5

    for i in range(frames):
        source = i*40
        now = source+rng.choice((8, 16, 24))
        target = 1 if scene in ("static", "turns") else i//20+1
        rows = []
        bad = rng.sample(range(5), 2)
        for k in range(5):
            stamp, identity = source, target
            contrast = rng.uniform(.55, 1)
            if scene == "weak":
                contrast = rng.uniform(.05, .5)
            error = plane(source, i//20)+rng.gauss(0, 1/contrast)
            if scene == "outliers" and k in bad:
                error += rng.choice((-70, 70))
            if scene in ("mixed", "invalid") and (scene == "invalid" or k in bad):
                if k % 2:
                    identity += 1
                else:
                    stamp -= 120
                error += 80
            rows.append(Sample(k, stamp, identity, error, contrast))
        # Total age plus exposure delay stays within one frame.
        yield rows, now, source, target, plane(now+16, i//20)


def compare(scene, seed):
    previous = None
    results = {k: [] for k in ("center", "fusion", "projection")}
    paired = {k: [] for k in results}
    count = 0
    for rows, now, source, target, truth in observations(scene, random.Random(seed)):
        count += 1
        center = rows[0].error if usable(rows[0], now, source, target) else None
        current = fuse(rows, now, source, target)
        values = dict(center=center, fusion=current.error if current else None,
                      projection=forecast(previous, current, now, 16))
        previous = current
        for key, value in values.items():
            if value is not None:
                results[key].append(abs(value-truth))
        if None not in values.values():
            for key, value in values.items():
                paired[key].append(abs(value-truth))
    return {key: dict(samples=count, fallback=count-len(errors),
                      mae=mean(errors) if errors else None,
                      paired=len(paired[key]),
                      paired_mae=mean(paired[key]) if paired[key] else None)
            for key, errors in results.items()}


def trial():
    return dict(synthetic=True, units="arbitrary signed defocus",
                scenes={name: compare(name, 700+i) for i, name in enumerate(SCENES)})


if __name__ == "__main__":
    print(json.dumps(trial(), indent=2))
