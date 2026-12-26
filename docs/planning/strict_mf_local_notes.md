# strict multi-farm local search on GPU (v3.19.y, strict-mf-local)

Branch `feat/strict-mf-local` (worktree `C:\Temp\sf_wt_mf2`), commit `4e81739` (+ probe/bench follow-up).
Merged with fast2's `fast_eval_positions` onto `feat/strict-merge` (base `b1d6632`): required
kernels are now **28** = 24 base + `fast_eval_positions` + 3 mf-local; optional = 26.
No Release / no package publication.

## What moved to the GPU

Old strict exact pipeline: GPU bitmap + biome-weight grid + window-score table + top-K pool,
then CPU `microPrefix` build + per-position local swap + exact union scoring (inclusion-exclusion
for K<=8, chunk-mask OR for K>8), CPU prune/offer, CPU initial/final `buildScoreMap`, CPU tools.

New stage `local-search` (strict only, `gpuRequired=true`):

| kernel (slime_kernel.cl) | role |
|---|---|
| `multi_farm_micro_prefix_rows` | builds 8-block microcell weight rows from packed slime words + 1e9 weights (`microcell = 64*w` when slime && w>0) |
| `multi_farm_micro_prefix_cols` | accumulates rows into the 2D int64 prefix (same values as CPU `buildMicrocellWeightPrefix`) |
| `multi_farm_local_search` | one work-item per small-square position: initial selection 0..pick-1, two passes, si/ci ascending, commit only on `v > best`; exact union score by a sweep line over window x-boundaries decomposing the union into disjoint microcell rectangles (four prefix reads each). Works for any K<=32 (no 2^K blow-up), so K>8 uses the same kernel. |

Top-K kernel widened from poolN<=32 to poolN<=64 (local arrays `[32*64]`, private lists `[64]`),
so strict now accepts K<=16 (poolN=max(K+8,4K)<=64); K>16 remains an explicit
`candidate-pool ... poolN` error. `multi_farm_micro_prefix_rows/_cols` + `multi_farm_local_search`
are required kernels (selfCheck list 24 -> 27 pre-merge, **28** after merging fast2's
`fast_eval_positions`; `multi_farm_top_candidates` parity now also covers poolN=64).

API (`core/SlimeEngine.h`, `GpuSession`, `GpuScanAdapter`):
- `slime::MultiFarmLocalSearchRequest { slimeWords, wpr, chunkWeights, regionMinCX/CZ, regionW/H,
  poolIndices, nxMin, nzMin, nxCount, positionCount, pick, poolN }`
- `GpuScan::multiFarmLocalSearch(req, outScores, outPicks, err)` (default returns false;
  `GpuSession::multiFarmLocalSearch` implements it; adapter forwards).
- Planner (`MultiFarmPlanner.cpp`): `runGpuLocalSearchBatch` validates output size, distinct pool
  slots, and `maxSingle <= score <= sumSingles`; strict batch loop runs top-K -> local search ->
  existing prune/offer merge. CPU `microPrefix` is no longer built in strict mode. `fullCoverPrefix`
  + prune counts are unchanged, so strict (threads=1) `prunedPositions` still equals the CPU serial
  path. Results: `gpuLocalSearchUsed`, `gpuLocalSearchPositions`, `gpuLocalSearchUs`,
  `gpuLocalSearchSkipReason`; profile line adds `gpu_local=`, `gpu_local_pos=`, `gpu_local_us=`.
- Non-strict / CPU paths unchanged: GPU local search is only called under `gpuRequired`; relaxed GPU
  runs keep CPU micro/IE scoring and never claim `gpuLocalSearchUsed`.

## Parity / tests

- `slime_gpu_selftest --require-gpu`: ALL PASS (83 checks). selfCheck now: 27 required kernels;
  `multi_farm_local_search` parity vs CPU greedy + CPU mask-OR union for 2 grids (sparse weights
  incl. 0/negative + all-slime tie case) x pick/poolN {1/16, 2/16, 8/32, 10/40, 12/48, 16/64} x 4
  positions (48 positions), plus 81-candidate single-window prefix parity.
- `slime_kernel_tests --require-gpu`: ALL PASS (23 checks; embedded kernel checksum matches).
- `slime_multi_farm_tests`: OK. New cases: strict K=9/12/16 bit-identical to CPU baseline; K=17 gate
  error; strict/relaxed local-search failure injection (single + chunked mid-run) with no CPU
  fallback; low-vram; 403225-position run; prune-count equality.
- `slime_multi_farm_prune_equiv_tests`: OK (pruned=3999). Strict threads=1 prune count equals CPU;
  strict plans/ties bit-identical; non-strict GPU path has no local-search claim.
- `slime_multi_farm_prune_tests`: OK.
- `slime_multi_farm_biome_gpu_probe` (real GPU, real biome weights): PASS 0 failures; strict exact
  plans bit-identical to CPU baseline for 256/64/K2, large-biomes, single-biome; zero CPU
  weight/slime callbacks.

## Measured delta (RX 6750 GRE 10GB, real biome weights, `SLIME_MULTI_PROFILE=1`)

`SLIME_MF_EXACT_BENCH=searchHalf,scatterHalf,K` probe section (new):

| config | CPU baseline total | strict GPU total | GPU topK | GPU local search | CPU `eval` (local) |
|---|---|---|---|---|---|
| 1024/256/K4 (37,249 pos) | 151.4 ms | 152.8 ms | 110.7 ms | 5.27 ms | 41 ms (cand 265 ms thread-sum) |
| 1024/256/K8 (37,249 pos) | 517.4 ms | 613.9 ms | 399.5 ms | 129.9 ms | 349 ms wall / 2092 ms thread-sum |
| 256/64/K2 (2,401 pos, probe exact) | 17.4 ms | 13.9 ms | ~ | 0.94 ms | 1-2 ms |

Local-swap stage drops from 349 ms wall (2092 ms thread-sum) to 130 ms at K=8, and 41 ms -> 5.3 ms
at K=4. Remaining dominant GPU cost is top-K (400 ms at K=8); before this change strict GPU also
paid the CPU local stage, so K=8 strict total should drop by roughly the local delta (observed
current strict 614 ms vs CPU baseline 517 ms; topK is the bottleneck). CPU baseline has no GPU
topK overhead, so strict GPU is not always faster than CPU at these sizes.

## Remaining CPU stages (not failure fallbacks)

- `fullCoverPrefix` construction + upper-bound pruning decisions (needed to keep `prunedPositions`
  bit-identical to CPU serial; ~O(cw*ch), small).
- slime bitmap expansion / row-band tiling for CPU `slimeGrid` (strict window-score tiling uses it).
- initial fixed solution `buildScoreMap`; final plan `buildScoreMap` + `tools`/AFK coverage greedy
  (`buildMultiFarmTools`, ~30-50 ms in K=8 run).
- light validation + `offerPicks` tie/plan bookkeeping.
- Scatter > 20,000 distance prefilter (`kMaxCandidates`) still rejects in strict mode
  (`candidate-pool ... 20000`): top-K kernel still accepts one rectangle per position, no round-disc
  mask / distance threshold. Needs per-position row-mask or distance-threshold top-K kernel.
- K>16 (poolN>64) remains an explicit candidate-pool error.
- Large grids whose micro prefix exceeds 256 MiB (or GPU VRAM) fail strict local-search explicitly.
