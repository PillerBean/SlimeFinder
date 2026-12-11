# QML ring-search quality and timing baseline

Date: 2026-12-11  
Build: SlimeFinder v3.18.0.0 QML (`feat/qml-ui-foundation`)  
Seed: `12345`, Java, single farm (ring 24..128 blocks, target 5)  
Source config: `ringCoarseStep = 4`

This record exists to keep the QML search wiring close to the historical
ring benchmark results and to catch silent "fast but worse" regressions.

## End-to-end search

| Mode | Range (chunks) | Result (covered blocks) | Actual time | Historical record |
|---|---:|---:|---:|---:|
| 快速 (scatter) | 1,875,000 | 11,046 | 0.083 s | 10,977–11,302 / 1.28–1.50 s |
| 平衡 (K3 + prescan) | 1,875,000 | **14,742** | 50.5 s | 14,739–14,742 / 217–220 s |
| 精确 | > 4,000,000 cells | refused with explicit message | — | planner limit |
| 平衡，GPU 关闭 | 999 | 10,526 | CPU exact scan | 10,550 (GPU on, same range) |

Quality is inside the historical range for both fast and balanced mode.
The K3 result reproduces the historical seed-12345 reference exactly
(14,742 covered blocks, weight 14,218.8).  Time is faster on this machine but
does not trade away quality.

The exact mode intentionally refuses ranges above the 4M-cell planner limit
instead of silently falling back to sampling.

GPU-off K3 regression: the old fallback changed `scanStride` to 0 (fast scatter),
which dropped the same-range result from ~10,550 to ~10,820 at a much smaller
range.  The fallback now keeps `scanStride = 1` for K3, so GPU-off quality stays
within 0.2% of the GPU result; the cost is CPU search time.

## Synthetic planner quality

`build\slime_ring_synthetic_tests.exe`:

```text
STRATEGY square8   mean=1.003 worst=1.000 below95=0
STRATEGY kernel8   mean=1.003 worst=1.000 below95=0
STRATEGY hybrid8   mean=1.003 worst=1.000 below95=0
STRATEGY square32  mean=1.003 worst=1.000 below95=0
STRATEGY kernel32  mean=1.003 worst=1.000 below95=0
STRATEGY hybrid32  mean=1.003 worst=1.000 below95=0
MODE-BENCH exact_ms=449.2 exact_blocks=46796 fast_ms=41.7 fast_blocks=46796
SYNTHETIC-RING OK failures=0 known_gaps=3 traps=12
```

The strategy mean/worst values are identical to the 2026-11-21 quality
baseline (`mean=1.003 worst=1.000`).  `MODE-BENCH` asserts that the exact path
does not lose blocks against the coarse path while remaining slower on the same
map.

## Regression guards

- `ring_synthetic_test.cpp` fails if any strategy mean drops below 0.99 or
  worst below 0.95.
- `MODE-BENCH` fails if exact mode returns fewer blocks than the coarse path.
- QML `start()` refuses exact mode if `(2*radius+1)^2 > 4,000,000`, avoiding a
  misleading sampled result.
