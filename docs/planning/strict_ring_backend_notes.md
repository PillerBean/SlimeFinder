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
