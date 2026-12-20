# Synthetic phase confidence and exposure-time projection

[This offline experiment](../tools/af_phase_trial.py) starts with simulated signed defocus from five regions. It assumes an unmoving virtual lens. Values are arbitrary and have no conversion to GF50 position, distance, pixel disparity or sharpness. The script has no device interface. A missing estimate means defer to native AF and discard predictor history. The trial does not simulate native fallback accuracy.

## Method

Each scene uses 240 observations spaced 40 ms apart. Delivery takes 8, 16 or 24 ms. Exposure follows 16 ms later. Compare estimates against the simulated defocus for the same subject at exposure. Except for stationary and reversing scenes, a new moving subject arrives every 20 frames. Its signed defocus changes by eight units per frame. The reversing scene uses a triangular trajectory with the same speed.

1. The center baseline takes the first region. Both methods reject a wrong subject, a mismatched source time, age outside 0–80 ms and invalid values.
2. Fusion requires three distinct regions with contrast ≥0.35 and errors within six units of the median. Compute their contrast-weighted mean. A duplicate qualifying ID invalidates the group.
3. Projection uses the two latest consecutive fused estimates for the same subject. Require a 20–80 ms gap and at least three units of change. Limit extrapolation to one interval and ±12 units. Without a usable prior estimate, keep the current fusion.

Contrast is uniform over 0.55–1, or 0.05–0.50 in the weak scene. Independent Gaussian measurement noise has standard deviation equal to reciprocal contrast. The outlier case adds ±70 units to two random regions on every frame. The mixed case marks two regions per frame as stale or belonging to another subject. The invalid case marks all five. The thresholds are experimental assumptions.

## Results

Mean absolute errors below use only frames where **all three** methods returned an estimate. The two fallback columns count declined estimates across all 240 frames. Fusion and projection always agree on whether a measurement is available.

| Scene | Paired frames | Center | Fusion | Projected | Center fallback | Fusion fallback |
|---|---:|---:|---:|---:|---:|---:|
| Stationary | 240 | 1.05 | 0.46 | 0.46 | 0 | 0 |
| Motion | 240 | 6.37 | 6.48 | 1.19 | 0 | 0 |
| Outliers | 239 | 31.75 | 6.36 | 1.47 | 0 | 1 |
| Weak contrast | 54 | 6.67 | 6.10 | 5.31 | 0 | 186 |
| Mixed validity | 150 | 6.56 | 6.60 | 1.51 | 90 | 0 |
| Invalid | 0 | — | — | — | 240 | 240 |
| Reversals | 240 | 6.46 | 6.37 | 1.69 | 0 | 0 |

Fusion handles isolated outliers in this simulation. The linear motion assumption favors projection. Weak contrast forced fallback on 77.5% of frames. A common bias across regions or an incorrect target ID shared by a majority can still produce a confident error. Before combining estimates with [motor prediction](GF50_MOTOR.md), validate actual region timestamps, target association, contrast reliability and error sign. Correct for measured lens movement between observations and account for latency exactly once.

Run `python3 -m tools.af_phase_trial` for seeded JSON results and `python3 -m unittest discover -s tests -p 'test_af_phase_trial.py' -v` for controls.
