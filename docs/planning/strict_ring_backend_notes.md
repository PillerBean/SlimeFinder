# 严格 GPU / CPU 单后端：单人环形（ring）实现与剩余缺口

日期：2026-12-26
范围：`src/core/AfkPlanner.*`、`src/gui/mainwindow/MainWindowRingMap.inc`、环形测试。
分支：`feat/strict-ring`（基线 `682baca`）。

## 1. 已落地的严格语义

- `MainWindowRingMap.inc` 在 `o.gpuScan = gpuScanForNewRun()` 后立即
  `o.gpuRequired = (o.gpuScan != nullptr)`；`state->options.gpuActivity/gpuError`
  指向 `RingSearchResult` 内的观测/错误缓冲，随 `AfkPlanOptions` 按值复制共享。
- `AfkPlanner::plan` / `planChunkCoarse` 入口：`gpuRequired` 时校验
  GPU 会话非空、`available()`、`isGpuDevice()`，且拒绝 `cache` 输入；失败写
  `gpuError` 并返回空（GUI 在 `finishRingSearch` 中以错误反馈/进度流水显示，**不回退 CPU**）。
- 预筛（K3 / phase）：`gpuRequired` 时跳过种子缓存、缓存位图预筛、CPU 正方形预筛；
  只调 `prescanSeeds`。失败（非取消）立即中止。取消、范围小于 15×15 窗口、
  GPU 成功但“没有候选/没有分散种子”按语义空结果处理（继续 GPU 规划，不记失败）。
- 环形覆盖（`annulusCoverage`）：
  - 非加权：沿用 `occ.sum` 前缀；
  - **加权**：传入 `wt.sum`（千分比整数前缀，0..4000），`annulus_cov` 只对前缀值做环带求和，
    与 CPU `annulusRows(occ,&wt,…)` 逐值一致（同一条 `annulusBoth`/`DiskRows` 几何）。
- 加权小窗口路由：`plan()` 对加权模式在窗口 ≤ `min(maxWindowBlocks,1024)` 时走
  `planExactBlockLevel`（CPU 与 GPU 走同一路径），因此加权小块级覆盖可与 CPU 逐位对比。
  `forceCoarse` / 大窗口仍走区块级粗扫（回归表期望值不变）。
- 精确路径（小窗口）：粗扫 `annulusCoverage`；`gpuRequired` 时 ±coarseStep 的 1 格精修
  也走 GPU `annulusCoverage`（加权两次调用：occ + wt；非加权一次）。
- 采样/撒点（>20M 采样与 fast 撒点）：`sampleRingScores`；严格模式下不再因 `opt.cache`
  跳过 GPU（`gpuScoreCenters`），失败即中止，CPU 抽样分支不可达。
- 无种子、非抽样的大范围/精确粗扫（非加权，`gpuRequired`）：用 `sampleRingScores`
  在粗扫锚点格批量打分（262144 中心/批），全局 top-M 堆与 CPU 卷积 top-M 数学等价
  （`kernSum` 逐项一致）；GPU 失败立即中止。
- 指标：`AfkGpuActivity` 记录 `prescanUsed/coverageUsed/sampleUsed/calls/failures` 与
  `busyDepth`；`ringSearchUsesGpuNow()` 由 busy 驱动（仅 GPU 内核执行期间显示 GPU，
  CPU 精修/统计期间不冒充 GPU）；进度来源区分 CPU 预筛/缓存/GPU，快速/精确档有 GPU
  覆盖/采样时来源为 GPU；遥测与耗时样本按实际 GPU 阶段上报（不再把 CPU 预筛/缓存位图标 GPU）。

## 2. 严格 GPU 运行中仍为 CPU 的阶段（本分支未消除）

以下阶段没有 GPU 实现、且不在 `SampleRingRequest`/`AnnulusCoverageRequest` 的现有能力内；
本分支保留其为 CPU 计算（**未静默伪装成 GPU**），要满足“全部计算在 GPU”还需新内核：

1. **区块精修 `refineChunk` + 抛光**（`planChunkCoarse` 的种子/抽样/流式路径以及加权
   区块粗扫的 1 格精修）：CPU 建 (2k+1)² 窗口占用并累加 256 个子偏移核。K3 默认路径
   （`seedCandidates` 非空）目前只把 `prescanSeeds` 放 GPU，之后精修/抛光仍 CPU。
2. **高度精修 / 高度种子候选**（`HeightRefiner`、`refineFixedHeightWeighted`、2D 加权排序）。
3. **严格 1 格统计** `measureStrictForCandidates`（逐格 `isSlime` + 逐格 `weightAt`）。
4. **可刷怪面积投影** `previewSlimeFarmProjection`、Bedrock 多层农场 `BedrockFarmAnalyzer`。
5. **群系权重网格** `prepareRingWeightGrid` / `BiomeMap`（加权覆盖的输入）。
6. **占用图/前缀和构建**：`annulusCoverage` 的现有接口要求调用方传 `pref2d`，CPU 负责
   铺占用图与二维前缀（加权还需逐格 `weightAt`）；GPU 只做环带求和。
7. **H1/H1-phase 预筛的 host 侧 rare-hit 预处理与 top-K 排序**（`src/gpu` 层 + 适配器）。
8. **K3 上界复核** `k3UpperBoundSeeds`。

## 3. 严格模式下明确失败（未回退 CPU）的路径

- 加权、无种子、非抽样、窗口 > 1024 方块（走区块级流式加权粗扫）：现有
  `sampleRingScores` 只接受统一核，没有逐区块权重输入；`annulusCoverage` 的加权前缀
  需要整窗前缀（大范围不可行）。→ `gpuError` 明确要求 `weightedSampleRingScores`。
- 任意 `annulusCoverage` / `sampleRingScores` 调用失败（严格模式）。
- GPU 预筛失败（非取消/非语义空）。
- 缺 GPU 会话、`available()==false`、非物理 GPU、严格模式传 `cache` 输入。

## 4. 请求的 GPU 层能力（未改 `src/gpu/*`）

### 4.1 加权采样内核（消除“加权流式粗扫”失败 + 加权采样捷径）

```c
__kernel void sample_ring_scores_weighted(
    int version, long worldSeed,
    __global const int* centers, int count,      // x,z 交错（区块坐标）
    __global const int* kern, int k, int kk,     // (2k+1)^2 权重（kernSum / 子偏移核）
    __global const int* chunkWeightsMilli,       // [regionH][wpr*64] 或 [regionH][regionW]
    int wpr, int regionMinCX, int regionMinCZ, int regionW, int regionH,
    __global long* outBlocks, __global long* outWsum);
```

每个中心：对 (dj,di)∈[-k,k]²，若 `slime(center+offset)`：
`outBlocks += kern`，`outWsum += kern * chunkWeightsMilli[offset]`（0..4000）。
权重表越界按 1000（或由调用方保证窗口覆盖）。这样：
- 加权流式粗扫可用锚点批量打分（与 CPU 散射卷积逐项一致）；
- 加权采样/撒点可用加权核（若希望采样阶段也按权重，而非当前 CPU 采样口径）。

### 4.2 区块精修内核（消除 `refineChunk` 的 256×kk² CPU 累加）

```c
__kernel void refine_chunks(
    int version, long worldSeed,
    __global const int* centers, int count,      // 候选所在区块
    int k, int kk,
    __global const short* subKernelsT,           // kk*kk*256 int16，现有 subOffsetKernelsT
    __global const int* chunkWeightsMilli, int wpr, int regionMinCX, int regionMinCZ,
    int regionW, int regionH,                    // 加权时非空；非加权用 0/1
    __global int* outBlocks, __global long* outWsum,
    __global int* outBestX, __global int* outBestZ); // 中心区块内最佳 1 格偏移（tie: |sx-8|+|sz-8|）
```

每 work-group 处理一个中心区块：读 (2k+1)² 占用与权重、对 256 个子偏移累加；
输出选定 (x,z) 的 blocks/wsum。可一次覆盖 K3 种子精修与 9 格抛光。

### 4.3 其他（如要求“全 GPU”）

- `prescanSeeds` 的 8M 命中上限：`src/gpu/GpuScanAdapter.cpp` 目前会升阈值/跳过 band
  （质量降级且无 truncated 标记）。需要按命中数分块/流式回传，并暴露截断标志；
  `PrescanParams` 没有 `gpuRequired` 字段（本分支在 ring worker 侧用 `gpuStrict` 门控）。
- 严格 1 格统计 / 高度 / 投影 / 群系权重 / 前缀和：分别需要对应 GPU 内核或前缀内核。
