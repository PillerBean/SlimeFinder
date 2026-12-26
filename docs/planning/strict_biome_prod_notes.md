# strict-biome 生产化接入说明（Java 1.18+ GPU 群系权重）

分支：`feat/strict-biome-prod`（基于 integrated `feat/strict-backend` `a94d9db`）
前置研究/原型：`docs/research/gpu_biome_weight_feasibility_2026-12-26.md`、`tools/biome_gpu/`
范围：multi-farm exact + fast 严格 GPU 群系权重；Java 1.18+；default/amplified、large、single。

## 1. API

新头 `src/core/GpuBiomeWeight.h`：

```cpp
struct ChunkWeightRequest {
    int javaVersionId;   // BiomeMap::javaVersionOptions() id; Java 1.18+
    int64_t seed;
    int worldGenType;    // 0=DefaultOrAmplified, 1=LargeBiomes, 2=SingleBiome
    int singleBiomeId;   // only when worldGenType==2
    int weightY;         // -63 for multi-farm
    int scale;           // 1 or 4
    int originBlockX, originBlockZ;
    int w, h;            // cells, x fastest
    int stepX, stepZ;    // multi-farm: 16
    int weightPlatform;  // 0=Java spawn-weight table, 1=Bedrock
};
```

- `slime::GpuScan::chunkWeights(req, out, err)`（`src/core/SlimeEngine.h`，默认返回 false）。
  输出 `w*h` 个 `int64_t`，1e9 定点；逐格等于
  `llround(spawnWeight(biomeAtY(bx, weightY, bz, scale), platform) * 1e9)`，负 biome id / 非正 /
  非有限权重 → 0（与 `MultiFarmPlanner.cpp` 的 `chunkWeight` 量化逐位一致）。
- `slimegpu::GpuSession::chunkWeights(req, out, err)`（`src/gpu/GpuSession.h`）；
  `GpuScanAdapter` 转发。真实 GpuScan 需要 `cl_khr_fp64`；失败返回 false + 错误（严格模式不回退）。
- `computeGpuChunkWeightGrid(gpu, opts, minCX, minCZ, w, h, out, err, &cells)`
  （`src/core/MultiFarmGpuWeights.{h,cpp}`）：multi-farm 的 chunk 网格 → 1:1 chunk 中心权重，
  按 ≤2M cells/call tile 调 `GpuScan::chunkWeights`（输出 16MiB/块，低显存安全）。
- `MultiFarmOptions` 新增：`worldGenType`（0/1/2）、`singleBiomeId`、`weightY`（默认 -63）。
  严格模式（`gpuRequired=true`）下 exact 的整张 `chunkWeightGrid` 与 fast 的全局栅格/局部
  瓦片权重全部由 GPU 生成；非严格 / CPU 模式保持原 `chunkWeight` 回调路径不变。
- `MultiFarmResult` 新增：`gpuWeightUsed`、`gpuWeightCells`、`gpuWeightSkipReason`。
  严格模式完成不变量：`gpuWeightUsed && gpuWeightCells>0 && gpuWeightSkipReason.empty()`。
  失败阶段名：**`biome-weight`**（error 形如
  `strict GPU mode: biome-weight failed: <reason>`；fast 全局/局部与 exact 均同）。

## 2. GPU 实现

- `src/gpu/biome_kernel.cl`：原型 kernel 的生产版（仅 `biome_weights_grid`，输出 int64 定点权重）；
  kernel 支持 single-biome 快捷分支、scale 1 voronoi / 4 / 16 / 64（与 BiomeMap 的 clamp 一致）。
- 独立 OpenCL program（`biome_kernel_embed.h`，由 `scripts/build/embed_kernel.cmake` 以
  `KERNEL_PREFIX=kBiomeKernel` 嵌入）。**不并入 `slime_kernel.cl`**：该 kernel 需要
  `cl_khr_fp64` + `FP_CONTRACT OFF`，独立 program 使无 fp64 设备仍可用其余 GPU 内核，
  仅 selfCheck 的群系权重项失败。
- `src/gpu/GpuBiome.{h,cpp}`：用 cubiomes `setupGenerator/applySeed` 打包 per-seed noise/
  spline/btree 表；用 `spawnWeight`（Java/Bedrock）生成 256 项 int64 LUT；single-biome 无需表。
  `slime_gpu` 因此链接 `slime_core` + `cubiomes`（`cmake/Targets.cmake`），并把
  `third_party/cubiomes` 加入 include。
- `GpuSession` 会话内缓存 per-seed 表（key: javaVersionId, seed, worldGenType, singleBiomeId,
  weightPlatform）；输出缓冲按需增长；`chunkWeights` 与其它调用共用 `m_impl->mu` 串行化。
- `selfCheck`（`src/gpu/GpuSession.cpp`）：
  * `cl_khr_fp64` 必需项（缺失 → FAIL）；
  * 必需内核从 22 → **23**（新增 `biome_weights_grid`）；
  * `scCheckBiomeWeights`：7 组 × 535 样本，CPU 参考 = 真实 `BiomeMap::biomeAtY` +
    `spawnWeight`；覆盖 1.18.2/1.21.3/1.21.5/26.3、default/large/single、scale1 voronoi +
    scale4 Y=39/-55、Java+Bedrock LUT、负坐标、multi-farm chunk 中心；逐 int64 比较。
    报告行：`biome_weights_grid：Java 1.18+ 群系权重 GPU 与 CPU BiomeMap+spawnWeight 逐位一致…`。
  * 失败路径：`SLIME_GPU_DISABLE_KERNELS=biome_weights_grid` 也生效（selfCheck 点名缺失）。

## 3. Planner / GUI 接线

- exact（`MultiFarmPlanner.cpp`）：`gpuStrict` 时用 `computeGpuChunkWeightGrid` 生成整张
  `chunkWeightGrid`（按 tile；32M 格也分块）；非严格保持 CPU 循环。`biome-weight` 失败立即
  `failStage`；成功完成不变量新增 `gpuWeightUsed` / `gpuWeightCells == chunkCells`。
- fast（`MultiFarmFastPlanner.cpp`）：
  * 全局栅格 `buildGlobalGrid`：strict 时权重来自 GPU（前缀和/`gpuOpt->weights` 仅在史莱姆格
    保留权重，与 CPU `build()` 口径一致）；失败 `errOut="biome-weight: ..."`，调用方以
    `biome-weight` stage 失败。
  * 局部/全图/初始解：`buildGpuTileRegion` 在 `gpuRt.strict` 时整 tile bbox 由 GPU 生成权重，
    非史莱姆格清零，`RasterStorage::buildFromTile` 与 CPU 前缀和逐位一致；失败返回
    `biome-weight: ...`。
  * `result.gpuStrict` 在 fast 也回填（此前缺失，strict 结果标志不真实）；`gpuWeightUsed` 等
    在成功/失败出口均回填；strict 完整完成要求 weight 已用。
- GUI（`MainWindowMultiFarm.inc`，仅 3 行）：把已有 `multiWorldGen` / `weightY` 写入
  `opt.worldGenType` / `opt.singleBiomeId` / `opt.weightY`。其余 GUI 未动。
- 测试 fake 同步：`multi_farm_test.cpp`（MockGpu）、`multi_farm_fast_test.cpp`
  （SynthMockGpu）、`multi_farm_prune_equiv_test.cpp`（MockGpu）新增 `chunkWeights`；
  `strictGpuOptions` / `synthOptions` / `makeOptions` 设置 `javaVersionId=5`（1.18.2）。
  mock 的权重与各自 `chunkWeight` 回调同值，因此 strict 结果仍与 CPU 基线逐位一致。
- `gpu_selftest_test.cpp` / `kernel_selftest.cpp`：kernel 清单 23 项、可选清单 21 项；
  新增 biome 报告检查。

## 4. 验证（本机 AMD RX 6750 GRE / gfx1031, fp64）

- 构建：`cmake -S . -B build -G Ninja ...`；`cmake --build build -j 4` 全绿。
- `slime_gpu_selftest.exe --require-gpu` → **81 项检查，0 失败**。
- `slime_kernel_tests.exe --require-gpu --correct-only` → 21 项，0 失败。
- `slime_tests.exe --unit` → 单元测试全部通过。
- `slime_multi_farm_tests` / `slime_multi_farm_fast_tests` / `slime_multi_farm_prune_equiv_tests` /
  `slime_multi_farm_stream_tests` / `slime_multi_farm_tools_tests` / `slime_multi_farm_prune_tests` /
  `slime_multi_farm_predictor_tests` → 全部 exit 0。
- 真 GPU 探针 `build\slime_multi_farm_biome_gpu_probe.exe`（`tools/bench/multi_farm_biome_gpu_probe.cpp`）：
  **PASS 0 failures**。含：
  * selfCheck 470ms，`biome_weights_grid` 7 组 × 535 样本 parity；
  * 直接 `chunkWeights` 9 组（1.18.2/1.21.3/1.21.5/26.3、multi-farm 64×64、far ±250k、
    scale4 Y=39/-55、large、single、Bedrock LUT）逐 int64 一致；
  * strict exact 1.18.2 seed42（256/64/K2）：CPU 19.0ms / GPU 12.1ms；`weightCalls cpu=2401,
    gpu=0`；`gpuWeightCells=2401`；plan 与 CPU 基线逐位一致；
  * strict fast/global 1.21.3（512/128/K2，budget 0）：CPU 203ms / GPU 173ms；
    `weightCalls cpu=757, gpu=0`；`gpuWeightCells=7424`；plan 逐位一致；
  * strict exact large_biomes 1.21.3 与 single_biome swamp 26.3：均逐位一致、CPU 权重 0 次；
  * strict fast/local（4096/128/K2, budget 300ms）：`gpuWeightCells=172176`、CPU 权重/slime
    回调 0 次、`gpuScoreUsed=1`（结果 complete=false 属预算语义）。
- 原型研究中的 parity/性能数据仍适用（见 research 报告：multi-farm 1M chunk CPU 3.2–5.0s →
  GPU 44.3ms kernel+3ms read；ring 916×916 CPU 0.43–0.72s → 27.5ms）。

## 5. 剩余边界 / 已知未做

- **旧版加权环形**（Java 1.0–1.17.1，21 个选项）仍走 layers CPU；本次仅 Java 1.18+ GPU
  群系权重。strict GPU 下旧版加权环形的现状见 strict-ring 工作流（其大范围加权粗扫当前
  本来就会显式中止）；不属本次范围。
- **环形粗权重网格 gs clamp / 索引 bug**（`BiomeMap.cpp:397`、`MainWindowRingMap.inc:353,
  1377-1383`）仍在；本次未改 ring。GPU kernel 复刻了 clamp 口径；ring 接入前应先修口径。
- **fast 档仍有 CPU 阶段**：候选抽样/排序、局域交换/并集评分、工具人覆盖、调度/归并；本次只
  消除了群系权重这一块（strict fast 仍非"全阶段 GPU"，与 strict-backend 先前范围一致）。
- selfCheck / actual GPU 仅本机 AMD 验证；无 `cl_khr_fp64` 的设备会 selfCheck 失败（仅 CPU
  模式可用）；NVIDIA/Intel 未测。`FP_CONTRACT OFF` 保留；本机去掉也过（原研究）。
- 像素级工具/地图/AfkDialog 的 GPU 群系采样未做；只做权重网格 API + multi-farm。
- 未改 CMake 默认构建/发布；未发布。
