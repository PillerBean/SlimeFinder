# biome_gpu — standalone GPU biome-weight feasibility prototype

> Standalone research tool. Not wired into the app's CMake targets, planners,
> GUI or `GpuSession`. See `docs/research/gpu_biome_weight_feasibility_2026-12-26.md`
> for the full report, evidence and recommendation.

## What is here

| file | purpose |
|---|---|
| `biome_gpu_kernel.cl` | OpenCL port of cubiomes' Java **1.18+** overworld sampler: 6 double-perlin climate noises, continentalness spline, climate→biome tree, 1:1 3D voronoi, `genBiomeNoise3D` coarse path, and a 256-entry spawn-weight LUT. Outputs biome ids and `double` weights. |
| `biome_gpu_probe.cpp` | Host reference/parity/benchmark harness. Uses real `slime::BiomeMap` + `spawnWeight` as ground truth, and cubiomes `setupGenerator`/`applySeed` to build per-seed noise tables for upload. |
| `biome_ocl_info.cpp` | Enumerates OpenCL GPU devices with `cl_khr_fp64`, OpenCL C version, memory/limits. |
| `build_biome_gpu.cmd` | Standalone MSVC build (outputs to `build_biome_gpu/`, which is gitignored). |

## Build / run (from the repo root, on Windows)

```bat
tools\biome_gpu\build_biome_gpu.cmd
build_biome_gpu\biome_ocl_info.exe
build_biome_gpu\biome_gpu_probe.exe                 :: full parity suite (57 cases) + benchmarks
build_biome_gpu\biome_gpu_probe.exe --quick --no-bench
build_biome_gpu\biome_gpu_probe.exe --debug         :: dump intermediates for a mismatch
```

Environment: `BIOME_GPU_BUILD_OPTS` overrides the OpenCL build options (default
`-cl-std=CL2.0`; `-cl-std=CL1.2` also compiles and passes on the tested AMD card).

## Scope / requirements

- **Java 1.18+ only** (all 14 current 1.18+ options; default + large biomes;
  single-biome is a constant). Java 1.0–1.17.1 uses cubiomes' layer stack and is
  **not** ported.
- Requires a GPU with `cl_khr_fp64` and IEEE double semantics. Parity is
  bit-exact on the tested AMD RX 6750 GRE (gfx1031), including `double` spawn
  weights; **NVIDIA/Intel are untested** — a production integration must gate on
  `cl_khr_fp64` + a parity self-check.
- The kernel replicates `BiomeMap::genAreaAtY`'s scale handling exactly,
  including the existing clamp of scales outside `{1,4,16,64}` to 4. See the
  report (§4): the ring's coarse weight grid is affected by that clamp today.
- `biome_gpu_kernel.cl` uses `#pragma OPENCL FP_CONTRACT OFF` for cross-vendor
  safety (on the tested AMD driver parity also passed without it).
- Weight LUT is platform-agnostic; the probe builds the **Java** LUT. For
  Bedrock≥1.18 weighted ring the same kernel can take `spawnWeight(id, Bedrock)`
  as the LUT (biome map is the Java 1.18+ one).
