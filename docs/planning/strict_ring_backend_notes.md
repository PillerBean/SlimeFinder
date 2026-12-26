# 严格 GPU / CPU 单后端：单人环形（ring）实现与剩余缺口

日期：2026-12-26（续）
分支：`feat/strict-ring-weighted`（基线 `a94d9db`，含 `3a76d4a` 的 ring 严格化）
范围：`src/core/AfkPlanner.*`、`src/gui/mainwindow/MainWindowRingMap.inc`、
`src/core/SlimeEngine.h`、`src/gpu/{slime_kernel.cl,GpuSession.*,GpuScanAdapter.cpp}`、环形/GPU 自检测试。

## 1. 本轮新增：GPU 加权采样内核

`sample_ring_scores_weighted`（`src/gpu/slime_kernel.cl`）：与 `sample_ring_scores` 相同的
centers/kernel 定义（`kernSum` = +0.5 方块中心的 4 子偏移环带核之和），对每个命中区块再乘
该区块的千分比权重（`0..4000`，int32）：

```
weight(chunk x,z) =
  weightMilli[(floorDiv(z*16+8, weightStepBlocks) - weightOriginGZ) * weightW
            + (floorDiv(x*16+8, weightStepBlocks) - weightOriginGX)]
  （越界取 defaultWeightMilli = 1000，等价 CPU weightAt 越界返回 1.0）
outBlocks = Σ kern；outWsum = Σ kern × weightMilli（int32 累加，与 CPU sc 同口径）
```

- `weightStepBlocks=16` → 逐区块权重表；`64/128/256/...` → GUI `rankingGridScale` 群系网格
  （`floorDiv(bx, gs)` 映射与 GUI `weightAt` lambda 逐值一致）。
- API：`slime::WeightedSampleRingRequest` + `GpuScan::sampleRingScoresWeighted`
  → `GpuSession::sampleRingScoresWeighted` → `GpuScanAdapter` 同名转发。
- 严格自检：`GpuSession::selfCheck` 现在要求 **23** 个必需内核（含
  `sample_ring_scores_weighted`）；新增 `scCheckSampleRingWeighted`：
  Java+Bedrock × 6 中心（负坐标/跨相位边界）× 2 组权重网格（step=13 任意粗网格、step=64
  生产档；含负原点、越界默认权重、0/4000 权重、0/负核权）与 CPU 逐值对拍。
- `AfkPlanOptions::weightGrid`（`AfkWeightGrid`）：GUI 把已有粗粒度群系网格（gs/x0/z0/w/h/
  float 值）挂到 options；`AfkPlanner` 转 int32 千分比表后直接喂 GPU（与范围无关，很小）。

### 已 GPU 化的严格 ring 阶段

1. **加权流式/精确粗扫**（无种子、非抽样、窗口 >1024）：`sampleRingScoresWeighted`
   批量锚点（262144/批）+ 全局 top-M；逐值复现 CPU 散射 `kernSum × wm`（含 +0.5 几何与 int32
   溢出语义）。任意 `weightAt` 回调时按 `weightAt` 铺逐区块表（上限 64M 格；超过则严格报错，
   提示提供 `AfkWeightGrid`）；GUI 默认走 `AfkWeightGrid` 不受此上限。
2. **1 格精修 + 3×3 抛光**（`refineChunk` 的 GPU 版，严格模式）：对每个中心区块调用 256 次
   `sampleRingScores(Weighted)`（kernel = `subOffsetKernels[sidx]`，sidx=sz*16+sx），按 CPU 完全
   相同判据（crit 降序、`|sx-8|+|sz-8|` 升序、sidx 升序）选点；chunks/centroid 用与 CPU 相同
   公式（`isSlime`）。覆盖：种子模式（K3）、抽样/撒点、流式粗扫、加权流式粗扫、抛光。
3. **k3 上界复核** `k3UpperBoundSeeds`（严格模式）：36 个 offset 的 `w` 核切片走
   `sampleRingScores`，36 次采样 × seeds；与 CPU 同一张整数核，best 逐值一致、过滤集合/顺序一致。
4. 已有（`3a76d4a`）：精确小块级加权覆盖/精修（`annulusCoverage` + 权重前缀）、
   非加权流式粗扫（`sampleRingScores`）、采样/撒点、严格失败不回退、GUI `gpuRequired` 与
   指标/遥测；K3 预筛 GPU-only、无缓存/CPU 回退。

## 2. 严格 GPU 运行中仍为 CPU 的阶段（剩余）

1. **高度精修 / 高度种子候选**：`HeightRefiner`、`refineFixedHeightWeighted`、2D 加权种子排序
   （K3 预筛后的 top48 高度精修，GUI 中通常最耗时）。
2. **严格 1 格统计** `measureStrictForCandidates`（逐格 `isSlime` + 逐格 `weightAt`）。
3. **可刷怪面积投影** `previewSlimeFarmProjection`、Bedrock 多层农场 `BedrockFarmAnalyzer`、
   AFK 联合精修（GUI 的 ±16 邻域 refine）。
4. **群系权重网格** `prepareRingWeightGrid` / `BiomeMap`（加权输入；CPU 生成后上传）。
5. **占用图/前缀和构建**：`annulusCoverage` 的现有接口要求 `pref2d`；精确小块级路径的
   occupancy + 加权前缀仍 CPU 构建。
6. **GPU 精修的元数据**：`gpuRefineChunks` 的 chunks/centroid 复算（每候选 (2k+1)² 次 `isSlime`）
   与 `subK32` 转换仍 CPU（只影响展示/打平；数值已由 GPU 给出）。
7. **k3 核表 `w` 预处理**（36×16×16×289 距离判定，约数 ms～几十 ms）仍 CPU。
8. **预筛 host 侧**：`GpuScanAdapter::prescanSeeds` 的 8M 命中上限仍会升阈值/跳 band（`src/gpu`，
   无 truncated 标志）；`PrescanParams` 无 `gpuRequired` 字段（ring worker 用 `gpuStrict` 门控）。
9. 最终排序/去重/截断、结果文案、UI 刷新（宿主工作）。

## 3. 验证

- `slime_tests --unit 50`：新增/更新 fake GPU 测试：加权/非加权精确、散射/流式采样、
  加权流式（逐区块表与 `AfkWeightGrid`）、**种子模式 GPU 精修+抛光**、**k3 GPU 过滤** 全 parity；
  annulus/sample/加权采样/k3 失败均严格报错不回退。
- `slime_gpu_selftest --require-gpu`：81 项全过（23 必需内核；加权采样 24 个块数+加权分对拍）。
- `slime_kernel_tests --require-gpu`：23 项全过（含 `sample_ring_scores_weighted`）。
- 真实 GPU ring probe：range 20（annulus 513 次）与 range 200（`sampleRingScoresWeighted`
  513 次；权重网格 28×28 step=256）均成功，候选与 CPU 模式逐字段一致：
  range20 `(-135,44) 7303/7232.779014`、`(-228,-34) 7182/7112.942472`；
  range200 `(-1610,-831) 9965/9251.455231`、`(-1616,-797) 9689/9086.949694`。
- range 1000（GPU prescan 3 seeds）：GPU 精修/k3 结果与加入 GPU refine 前的 CPU refine 结果一致
  （`(15460,11123) 10550/10336.327294`、`(4671,-13107) 10526/10311.040619`），sample calls 1060。
  （CPU 模式 range 1000 的 CPU 正方形预筛会找到 4000 个种子，与 GPU prescan 的 3 个不同；
  预筛来源差异属既有行为，不是本次加权/精修改动。）
- `slime_tests --unit` 全量、ring synthetic、afk cancel、i18n、`SlimeFinder` 构建通过。

## 4. 2026-12-26 续：严格统计 / 高度精修 / 环形权重网格 GPU 化

分支 `feat/strict-ring-height`（基于 `3bd0956`）。

### 4.1 新增 API / 内核（fp64 biome program；必需内核 24 → 30）

- `GpuScan::ringStrictStats(RingStrictStatsRequest, RingStrictStatsResult, err)`：
  严格 1 格统计。逐候选 1:4 群系权重窗口由 `ring_biome_weight_windows` 一次批量生成
  （同 `BiomeWeightGrid::weightAt` 坐标），`ring_strict_stats` 按 CPU 完全相同的
  dz 升序 / 两段 x 升序、且复刻 `measureStrictForCandidates` 的分带 double 求和顺序
  累加 blocks / coveredWeight，并按 `countChunksInAnnulus` 同口径统计 coveredChunks。
  支持 Java 1.18+（或 single-biome）加权、unweighted、Bedrock；旧版 Java 加权仍为 CPU 残差。
- `GpuScan::refineRingHeights(RingHeightBatchRequest, vector<RingHeightGpuResult>, err)`：
  批量高度精修（同 `HeightRefiner::refine` 语义，含粗4→±4 细1、tie 规则、等高带）。
  流水线：`ring_biome_weight_windows`（N 个 1:4 窗口，sampleY 可按候选：farmLayer=baseY+H）
  → `ring_slime_chunks_batch` → `ring_blocks_batch`（每候选按 CPU 块序生成紧凑块表）
  → `ring_height_eval_batch`（粗扫 / ±4 细扫 / `fixedHeight>=0` 时 `refineFixedHeightWeighted`
  精确 2D 环带）→ `ring_height_profile_batch`（H=0..24 profile + counts）。
  `refineRingHeight`（单候选）为批量 N=1 的包装。
- `GpuScan::chunkWeights` 允许 scale ∈ {1,4,16,64}；`ringWeightWindows` 复用其 per-seed
  表/缓存（首次调 1×1 预热；同一 fp64 program）。
- 环形粗权重网格（`prepareRingWeightGrid`）在 GUI 严格 GPU 下由 `chunkWeights` 生成
  （复刻 `BiomeMap::genAreaAtY` 的 gs clamp：gs=64/16 真粗采样；gs>64 按 scale=4/step=4）；
  其它版本/非严格保持 CPU；严格失败即中止（不写 cache、不回退）。
- `AfkGpuActivity` 新增 `statsCalls / heightCalls / weightGridCalls`（真实成功调用计数）；
  `finishRingSearch` 打印 `ringStrictStats / ringHeightRefine / ringWeightGrid` 实际阶段。

### 4.2 自检 parity（`slime_gpu_selftest --require-gpu`：83 项全过）

- `环形权重网格（genAreaAtY 口径）`：5 组 × 88 格（gs=16/64 粗采样、gs=256→scale4、
  large、single）与 CPU `genAreaAtY` 逐 int64 一致。
- `ring_strict_stats`：4 组 × 12 候选（Java 1.21.3 加权 R128、26.3 single R64、1.21.5
  unweighted、Bedrock R48）与 `measureStrictForCandidates`：blocks/chunks 逐项一致，
  weight 容差 1e-5（分带求和；量化为 1e9 float→double）。
- `ring_height_*`：6 组（rad0/rad16/farmLayer Y=-39/远坐标 rad16/unweighted/固定高度 2D）
  与 `HeightRefiner::refine` / `refineFixedHeightWeighted`：中心、H、等高带、coveredBlocks
  逐项一致；面积容差 1e-3（1e9 权重定点量化）。

### 4.3 真实 GPU probe（AMD RX 6750 GRE；`SLIME_RING_PROBE`，strict）

- range 20：严格统计 58.8ms（CPU 114ms）；高度精修 140.8ms（CPU 5823.8ms，同机负载波动大；
  首轮基线 468ms）；总耗时 1.056s（CPU 模式 8.307s，该次 CPU 高度异常慢）。
  blocks/权重/H/hBlocks 与 CPU 一致（`7303 / 7232.779014 / H=24 / 7533`）；
  **最终 x 相差 1 格**（GPU `(-136,44)` vs CPU `(-135,44)`，effArea 7511.471 vs 7511.712）——
  高度阶段排序/tie 顺序的已知残差（候选 coveredWeight 极近时 joint top12 顺序可能不同），
  待做权重 double 化或排序容差。
- range 200：严格统计 22.2ms；高度精修 4 个 batch 合计 176.4ms（CPU 1230.1ms，约 7×）；
  结果与 CPU 逐字段一致：`(-1610,-831) 9965 / 9251.455231 / H=24 / effArea=9830.518 /
  hBlocks=10119`。
- 首轮缓存未命中 + 进程冷启动时严格统计含 GPU 群系表构建（~250ms），之后稳定 <60ms；
  环形粗权重网格缓存命中时不会构建 per-seed 表，故首次严格统计里才付这笔一次成本。

### 4.4 仍为 CPU 的残差

- `previewSlimeFarmProjection`（可刷怪面积投影，~500ms）：740 行顺序布局模拟（平台裁剪/
  门/棋盘/陷阱/2.08³ 碰撞）+ 每候选 ≤5 高度 ×3 架构；GPU 化需整套几何构建 kernel（未做）。
- `BedrockFarmAnalyzer`（基岩多层农场，仅 Bedrock）与 AFK 联合精修的候选排序/归并。
- `approximateAnnulusWeight` 4000 种子 2D 加权排序 + `refineFixedHeightWeighted` 前的 CPU 排序
  （GPU 已覆盖固定高度 2D 精修本体；种子排序里的逐种子 1:4 群系采样仍是 CPU）。
- 严格统计/高度精修的旧版 Java（1.0–1.17.1）加权：GPU 群系 multi-noise 只覆盖 1.18+。
- `measureStrictForCandidates` 的 coveredWeight 与 CPU 仍有 ≤1e-9 级差（1e9 定点→float），
  可能在 coveredWeight 极近的候选上造成排序/tie 顺序漂移（见 range20 x 差 1 格）。
- k3 `w` 表构建、GPU refine/polish 的 chunks/centroid 元数据、最终排序/去重/截断仍 CPU。
