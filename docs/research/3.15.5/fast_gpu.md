# 3.15.5 FastFullMap 真实 GPU 加速：可行性 spike 与实现

日期：2026-12-06；分支：`fast-gpu-3155`（基线 `cd5aae7`，3.15.5 dev）。
范围：`src/core/MultiFarmFastPlanner.{h,cpp}`、`src/core/MultiFarmGpuLimits.h`、
`src/gpu/*`（无内核改动，复用既有 `window_scores`/`scan_java_words` 内核）、
`tools/bench/multi_farm_fast_probe.cpp`、快速档/多人农场测试、GUI 多人农场结果文本与自检。

结论先行：

- 快速档（FastFullMap）现在有**两条真实 GPU 路径**，GPU 启用且数据/预算允许时实际执行 GPU 工作，
  `gpuUsed` / `gpuScoreUsed` 如实反映；不满足条件时回退 CPU 并写明原因（不再"按设计纯 CPU"）：
  1. **全局栅格模式**（中等范围，`MultiFarmGpuLimits` 的上限内）：GPU 一次算出整张 8 格点阵
     256×256 加权窗口得分表，搜索期候选单窗口得分从 CPU 前缀和计算变成查表。实测最大收益
     **约 2.0× 墙钟**（half=1024 方块 / scatter=128 / K=2 收敛配置），位图预取也走 GPU。
  2. **局部栅格模式**（全图/超大范围）：GPU 把同批互相重叠的采样位置合并成"稠密瓦片"位图，
     群系权重回调按瓦片去重（从每位置 ~106 次降到瓦片 ~几百次），实测全图 5s 预算
     **采样位置 +116%**、得分 **+5.8%**；20s 预算采样位置 **+102%**、得分持平
     （两者都已到同一局部最优 28635.08）。
- **不能上 GPU 的部分（剩余差距）**：全图粗采样阶段（占全图预算 ~85%）的耗时 85~90% 是
  **串行群系权重回调**（cubiomes Java 群系生成，无 OpenCL 实现）；GPU 位图只能省掉约 1~2%
  （实测单位置稠密栅格 32×32 的一次 GPU 扫描固定开销 ~100~180 µs，而 CPU 史莱姆位图回调
  只有几 µs）。局部交换的并集得分仍由 CPU 计算（数据相关贪心，GPU 化收益为负）。
- GPU/CPU 结果**逐位一致**：两条 GPU 路径都只做整数运算（1e9 定点权重 × 区块面积），
  与 CPU 前缀和/逐区块累加同值；不改变采样顺序与归并顺序。
- 预算受限且未收敛时墙钟到达点仍会随速度变化（与 3.15.2 的"前缀确定性"口径一致）：
  GPU 更快 => 同一预算内处理更多位置，得分可能更高（全图 5s：25602.73 → 27093.92）；
  预算足够收敛时两种路径给出**完全相同**的方案（中等范围实测多组，见 §7）。

---

## 1. 可行性 spike（先做，再实现）

### 1.1 方法

`tools/bench/multi_farm_fast_probe.cpp` 新增两个环境变量（不注入时完全不触碰 OpenCL，
保持历史数据点可比）：

- `SLIME_MF_GPU=1`：注入真实 `GpuScan`（`slimegpu::createGpuScanAdapter`）；
- `SLIME_MF_GPU_MICRO=1`：只跑 GPU 微基准后退出（局部矩形扫描固定开销、窗口得分表吞吐、
  CPU 回调成本、CPU 前缀和评分成本、密度瓦片扫描、GPU/CPU 一致性探针）；
- `SLIME_MF_GPU_SMOKE=1`：轻量 GPU 状态探针（判断是否被其它进程降速，用于安排基准测量）。

环境：AMD Ryzen 5 5600（6C/12T，12 线程）、AMD Radeon RX 6750 GRE 10GB（gfx1031，18 CU，
OpenCL 2.0 AMD-APP 3652.0）、Windows 11、Release（/O2 /openmp）、
`SlimeEngine` 真实 Java 判定 + `BiomeMap`+`spawnWeight` 真实权重回调。

### 1.2 微基准数据（安静机器，单次运行 3 组取中位数量级）

| 项目 | 实测 | 含义 |
| --- | --- | --- |
| GPU 会话初始化（含内核编译） | 1.4~1.8 s（争用时可达 14 s） | 一次性成本，与精确档相同，不计入搜索墙钟 |
| GPU `scan_java_words` 35×35 区块矩形（单位置局部栅格大小） | **173~178 µs/次** | 固定开销主导（大矩形 1M 区块仅 0.6 ms） |
| GPU 稠密瓦片 48×48 区块 | 101~134 µs/次 | 单簇一次调用；簇内位置越多越摊销 |
| GPU `window_scores` 66,049 候选 / 21,609 格栅格 | 2.5 ms（扫描 0.5 ms + 表 2.0 ms） | 32M 候选/秒（含回读） |
| 同上 263,169 候选 | 2.5 ms | 116M 候选/秒 |
| 同上 1,050,625 候选 | 7.8 ms | 141M 候选/秒 |
| 同上 4,198,401 候选（32 MB 表） | 22.2 ms | 194M 候选/秒 |
| CPU 单位置局部栅格构建（35×35，含 124 次权重回调） | **360~394 µs/次** | 全图粗采样主要成本；权重 ≈ 397 µs 中 390 µs |
| CPU 单窗口候选评分（前缀和，1089 候选/位置） | 15.1 µs/位置（13.9 ns/候选） | 全局模式候选阶段的主体；3.15.2 文档 48 ns/候选是含候选收集/有序池插入的整段口径 |
| GPU/CPU 一致性探针（表 66,049 项、瓦片栅格 64 位置） | 全部逐位一致 | 见 `fastGpuScoreTableParity` / `fastGpuTileRasterParity` |

### 1.3 可行性判断

1. **逐位置 GPU 位图预取（全图粗采样）不可行**：一次 35×35 矩形 GPU 扫描 173 µs，
   而 CPU 侧同区域的史莱姆回调只要几 µs（`isSlimeChunkJava` 约 4~5 ns/区块）；
   权重回调（3.2 µs/史莱姆区块，~106 次/位置）才是大头，GPU 无法替代
   （Java 群系生成没有 OpenCL 实现）。=> 全图粗采样不逐位置上 GPU。
2. **全局栅格模式的窗口得分表高度可行**：`window_scores` 内核吞吐 32M~194M 候选/秒，
   而 CPU 逐位置候选前缀和是 13.9 ns/候选 × 每位置 ~1 千候选（≈15 µs/位置，实际含收集
   ≈50 µs/位置）。整张表 8 B/候选，4.2M 候选仅 32 MB、22 ms —— 用主机内存换掉候选阶段。
3. **局部模式只有"稠密批次瓦片"有净收益**：同批位置互相重叠时，把并集 bbox 做成一个
   GPU 位图瓦片 + 一次权重去重，权重视图从 `位置数 × ~106` 降到 `瓦片史莱姆区块数`；
   尾段铺开（相邻位置间距 8 格）与细化末端（间距 ≤ 数十格）正是这种稠密批次。
   批内位置彼此相距很远（粗采样阶梯）时 bbox 巨大、无共享收益，自动回退 CPU。

### 1.4 规模/内存上限（安全边界）

| 项 | 上限 | 依据 |
| --- | --- | --- |
| 全局窗口得分表 | ≤ **8,388,608 候选**（64 MB 主机表） | 4.2M 候选已 32 MB/22 ms；再大主机内存收益比下降；同时受显存自适应上限约束（10 GB 卡为 32M，主机 64 MB 更紧） |
| 表可用范围 | searchHalf ≲ **11,300 方块** 且全局栅格可行 | 候选数 `(2H/8+1)² ≤ 8M` |
| 表构建预算门控 | 估计耗时 ≤ max(预算×30%, 60 ms)；不限时 ≤ 30 s | 保守模型 20M 候选/秒（实测 32M~194M）+ 回读 5 GB/s；超限则本预算不用 GPU 表（只影响是否用 GPU，不影响结果） |
| 全局栅格（既有上限） | ≤ 5,000,000 区块格 / 64 MB | 与 3.15.2 相同；全局栅格可行范围 searchHalf ≲ 17,700 方块 |
| 局部瓦片 | ≤ **2,097,152 区块格**（约 17 B/格峰值） | 实测瓦片扫描/权重成本；超过则拆簇或回退 CPU |
| 瓦片收益门槛 | 并集 bbox ≤ 逐位置栅格面积之和的 60%，且估计节省 > GPU 固定开销×1.5 | `fastGpuTileWorthwhile`；避免"瓦片比逐位置权重调用更多"的反向优化 |

因此生产路径分层：

- `H ≲ 11.3k` 方块（且全局栅格可行、预算许可）：GPU 窗口得分表 + GPU 位图（**主加速路径**）；
- `11.3k ≲ H ≲ 17.7k`：GPU 位图（全局栅格）+ CPU 评分表/候选前缀和（`gpuUsed=1, gpuScoreUsed=0`，
  结果文本写明原因）；
- `H ≳ 17.7k`（含全图 30M）：局部模式，GPU 稠密瓦片（尾段/细化末端）+ 粗采样 CPU；
- 其余：CPU（GPU 未启用/不可用/数据放不下/预算太小）。

---

## 2. 实现（生产路径 vs 回退）

核心改动都在 `MultiFarmFastPlanner.cpp`（Qt/OpenCL 无关，只依赖 `slime::GpuScan` 接口）：

### 2.1 全局栅格模式：GPU 窗口得分表（生产）

1. 规划阶段（`planFastWork` 之后、建栅格之前）计算 8 格点阵候选范围
   `[ceilDiv(cx-searchHalf,8) .. floorDiv(cx+searchHalf,8)]`，按 §1.4 上限/预算门控决定
   `globalGpuTableWanted`；
2. `buildGlobalGrid` 增加可选 GPU 位图（`scanRectWords` 一次覆盖整个全局栅格；失败自动 CPU 回调），
   以及可选的 int64 权重数组（供 `window_scores` 使用；表算完立即释放）；
3. `GpuScan::windowScores` 一次算出整表（与 CPU 前缀和/逐区块累加逐位同值）；
4. `evaluateFastPosition` 的候选评分改为表查询（`gpuScoreTable->contains/at`），
   表未覆盖/无 GPU 时退回原 `raster.singleWindowScore`；
5. 诊断回填：`gpuUsed`（GPU 位图）、`gpuScoreUsed`（GPU 表）、`gpuBitmapCells`、
   `gpuScoreCandidates`、`gpuBitmapSkipReason`、`gpuScoreSkipReason`；profile 输出
   `gpu_wait_us/gpu_table_us/gpu_cands/gpu_cells/...`。

### 2.2 局部栅格模式：GPU 稠密瓦片（生产）

1. 每批位置先按空间重叠贪心聚簇（`clusterDenseTileTasks`，确定性；单元素簇不产出）；
2. 每个簇：并集 bbox 一次 GPU `scanRectWords` 位图 + 一次按区块去重的 `chunkWeight` 回调
   （`buildGpuDenseTile`）；瓦片上限/收益门槛见 §1.4；
3. 簇内每个位置用 `RasterStorage::buildFromTile` 从共享瓦片重建自己的
   `[小方形 ± 窗口]` 位图与前缀和（与 `build()` 逐位一致）；
4. 不满足条件/GPU 失败/取消：逐位置 CPU 构建（原路径），失败原因写入结果诊断；
5. 位置评估、归并、进度、取消、确定性语义完全不变（瓦片只是"更快的栅格构建"）。

### 2.3 回退与诚实性

- `opts.gpu == nullptr` 或 `available()==false`：**不调用任何 GPU 接口**，所有 GPU 字段为 false/0；
- GPU 存在但本次用不上（范围超过表上限、预算门控拒绝、局部模式没有稠密批次、GPU 调用失败）：
  `gpuRequested=true`，`gpuUsed/gpuScoreUsed` 按实际使用置位，`*SkipReason` 写明原因；
- GUI 结果文本按 `gpuUsed/gpuScoreUsed + 原因` 渲染（快速档专用文案：GPU 窗口评分表 / GPU 局部瓦片 /
  已启用但本次回退）；不再出现"快速档按设计纯 CPU"的旧文案；
- 日志同样输出 `tier/used/score/bitmapCells/scoreCandidates/reason`。

### 2.4 测试/诊断钩子

`MultiFarmFastPlanner.h` 新增两个不跑完整搜索的一致性探针（供单测/参考机验证）：

- `fastGpuScoreTableParity(opts, err)`：构建全局栅格 + GPU 表，再逐项用 CPU 逐区块整数求和重算，
  返回是否全部逐位一致；
- `fastGpuTileRasterParity(opts, batchPositions, err)`：同一批相互重叠的小方形分别用 GPU 瓦片与
  CPU 回调构建栅格，逐位比较位图与前缀和。

纯函数上限/收益门槛在 `MultiFarmGpuLimits.h`（`fastGpuScoreTableCandidateLimit` /
`fastGpuScoreTableEstUs` / `fastGpuTileWorthwhile` / `kFastGpuTileMaxCells` 等），可单测。

---

## 3. 确定性、预算与取消

- **逐位一致**：GPU 路径与 CPU 路径对同一批被评估位置给出完全相同的 `int64` 得分
  （窗口得分 = Σ 区块面积×1e9 定点权重，两条路径都是整数加/乘；候选/并集选择规则不变）。
  预算足够收敛时，两种路径输出相同方案集（同分顺序也相同）。
- **预算受限（未收敛）**：与 3.15.2 相同的"前缀确定性"——已处理位置序列完全由参数决定，
  墙钟在批次边界到期；GPU 更快意味着同一预算内处理更多位置（全图 5s 实测 +116%），
  因此**预算受限运行的得分可以不相等**（这是"更快"本身的结果，不是数值不一致）。
  固定小/中预算的确定性测试应在"预算足够收敛"的配置上对比（见 §5 测试）。
- **取消**：GPU 调用是一次同步调用（表构建可能 1~500 ms、瓦片 0.1~几 ms），调用前/后都有
  取消/预算检查；全图小预算下主搜索仍按硬截止返回，初始可行解兜底不变。
  GPU 建表受"构建额度 ≤ 预算 30%（≥60 ms）"门控，避免小预算被预处理拖爆（200 ms 预算 +
  66k 候选实测预估 3.3 ms，允许；4.2M 候选预估 210 ms，200 ms 预算拒绝并回退 CPU 表）。
- **质量语义**：快速档仍是启发式采样，GPU 只改变速度；不引入随机数、不改变采样顺序/归并顺序。

---

## 4. GPU 诊断字段（结果 / 探针）

| 字段 | 含义（v3.15.5 起快速档也适用） |
| --- | --- |
| `gpuRequested` | 调用方注入了 GpuScan |
| `gpuUsed` | 本次真的用 GPU 物化了位图（全局栅格预取 或 局部稠密瓦片） |
| `gpuScoreUsed` | 本次真的用 GPU 窗口得分表 |
| `gpuBitmapCells` | GPU 实际物化的区块格数（全局栅格 + 各稠密瓦片累计） |
| `gpuScoreCandidates` | GPU 窗口得分表候选数（仅 `gpuScoreUsed` 时非 0） |
| `gpuBitmapSkipReason` / `gpuScoreSkipReason` | 请求了 GPU 但本次没用的原因（英文诊断，供日志/结果文本） |

推进器/日志：`SLIME_MULTI_PROFILE=1` 的 `[multi-fast-profile]` 行新增
`gpu_nonempty/gpu/gpu_score/gpu_wait_us/gpu_table_us/gpu_cands/gpu_cells/gpu_tile_batches/gpu_tile_pos`。

---

## 5. 测试

新增/更新（`slime_multi_farm_fast_tests`、`slime_multi_farm_tests`，均不依赖真实显卡）：

1. **GPU/CPU 逐位等价**：与合成世界一致的 `GpuScan` mock（位图/窗口得分按同一世界计算）：
   - 不限时中等范围收敛：两路径方案集逐个相同（含同分顺序）、`gpuUsed/gpuScoreUsed=true`、
     GPU 接口确实被调用、诊断计数 >0 且无跳过原因；
   - 固定预算但预算内收敛（2 s）：两边 complete 且方案逐位相同；
2. **GPU 未注入=零使用**：`opts.gpu=nullptr` 时 GPU 适配器调用次数 0、全部 GPU 字段 false/0、
   无跳过原因；
3. **全图局部模式行为**：注入 GPU 时仍返回合法方案、预算受控；确实没有全局窗口得分表
   （`gpuScoreUsed=false` 且有原因）；稠密瓦片用上时 `gpuBitmapCells>0`，没用上时必须有原因
   （不伪造 gpuUsed）；
4. **一致性探针**：`fastGpuScoreTableParity`、`fastGpuTileRasterParity` 在 mock 上返回 true；
   纯函数上限/收益门槛边界断言；
5. 既有回归全部保留（预算/取消/非空/收敛/估计/并行=串行）。
6. GUI 自检（`SLIME_SELFTEST=1`，GPU 关/开）新增"快速档注入 GPU + 回退如实报告"断言；
   `SLIME_MULTI_PROBE=1 SLIME_MULTI_MODE=1` 的快速档 GPU 断言改为：
   GPU 可用时必须 `gpuRequested=1` 且"实际使用"或"明确回退原因"至少一个。

---

## 6. 复现命令

```powershell
# 构建（Qt6/VC 环境见 scripts/build/configure.cmd）
scripts\build\configure.cmd; scripts\build\build.cmd

# GPU 微基准 / 快速 GPU 状态探针 / 一致性探针（真实 GPU；不注入时完全离线）
$env:SLIME_MF_GPU='1'; $env:SLIME_MF_GPU_MICRO='1'; build\slime_multi_farm_fast_probe.exe
$env:SLIME_MF_GPU='1'; $env:SLIME_MF_GPU_SMOKE='1'; build\slime_multi_farm_fast_probe.exe

# 中等范围 GPU 开/关对照（收敛，方案应完全一致）
$env:SLIME_MF_MODE='fast'; $env:SLIME_MF_SEARCH_HALF='1024'; $env:SLIME_MF_SCATTER_HALF='128'
$env:SLIME_MF_K='2'; $env:SLIME_MF_BUDGET_MS='2000,0'; $env:SLIME_MF_REPEAT='2'
$env:SLIME_MF_GPU='0'; $env:SLIME_MULTI_PROFILE='1'; build\slime_multi_farm_fast_probe.exe
$env:SLIME_MF_GPU='1'; build\slime_multi_farm_fast_probe.exe
# 结构行：[MF] rep=... / [MF] gpu requested=... used=... score=...

# 全图 GPU 开/关对照（预算受限：比较同预算内位置数与得分）
$env:SLIME_MF_SEARCH_HALF='30000000'; $env:SLIME_MF_SCATTER_HALF='128'; $env:SLIME_MF_K='4'
$env:SLIME_MF_BUDGET_MS='5000,20000'
$env:SLIME_MF_GPU='0'; build\slime_multi_farm_fast_probe.exe
$env:SLIME_MF_GPU='1'; build\slime_multi_farm_fast_probe.exe

# 测试
build\slime_multi_farm_fast_tests.exe
build\slime_multi_farm_tests.exe
build\slime_tests.exe --unit
build\slime_kernel_tests.exe
build\k3_prescan_parity_probe.exe
py -3 tests\reference\verify_against_reference.py
```

---

## 7. 实测性能（2026-12-06，安静机器，12 线程；同一配置 GPU 关/开背靠背）

环境：Ryzen 5 5600（6C/12T）、RX 6750 GRE 10GB、Windows 11、Release。
`elapsed_ms` 为 `planMultiFarm` 墙钟（不含 GPU 会话初始化 ~1.4~1.8 s 一次性成本）。

### 7.1 中等范围（全局栅格模式，均收敛 -> 方案必须一致）

| 配置 | 预算 | GPU 关 | GPU 开 | 加速比 | 方案 |
| --- | --- | --- | --- | --- | --- |
| half=1024, scatter=128, K=2 | 2000 ms | 668~740 ms | 375~391 ms | **1.8~1.9×** | 完全一致（19016.265165，complete=1） |
| half=1024, scatter=128, K=2 | 不限时 | 547~813 ms | 371~374 ms | **1.5~2.2×** | 完全一致 |
| half=512, scatter=128, K=4 | 不限时 | 234~246 ms | 200~205 ms | **1.15~1.2×** | 完全一致（25176.265166） |
| half=2048, scatter=64, K=2 | 5000 ms / 不限时 | 1725~1955 ms | 1651~1798 ms | **1.04~1.09×** | 完全一致（16830.827179） |
| GUI 探针小范围 half=256, scatter=64, K=2 | 0.5 h（收敛） | 96 ms | 100~220 ms* | ~1.0× | 完全一致 |

\* 0.1 s 级小任务被 GPU 建表/位图固定开销抵消；其中一次 220 ms 为机器争用异常值，
重测 100 ms（planner 内 `gpu_wait_us=1.7 ms`）。小范围收益 ≈ 0（不为负）。

逐阶段（half=1024/scatter=128/K=2 不限时典型值，线程累计时间）：
CPU 候选评分 2,588 ms、并集评分 2,597 ms、合并 37 ms、总 740 ms；
GPU 表后候选评分 647 ms（查表）、并集评分 2,501 ms（不变）、总 372 ms。
=> 该配置下"候选单窗口评分"是 GPU 能吃掉的主要部分；并集评分（K 点局域交换）仍在 CPU。

**较大中等范围（预算受限，比较同预算吞吐）**：half=8192, scatter=128, K=2, 20 s 预算：
采样位置 2,078,396 → **3,127,674（+50.5%）**，最优分相同（20926.859284），
GPU 表构建 23 ms（4,198,401 候选）。

### 7.2 全图（half=30,000,000, scatter=128, K=4；局部栅格模式，预算受限）

| 预算 | GPU | 墙钟 | 采样位置 | 得分 | GPU 稠密瓦片 |
| --- | --- | --- | --- | --- | --- |
| 5 s | 关 | 5000 ms | 11,639 | 25602.732522 | — |
| 5 s | 开 | 5001 ms | **25,143（+116%）** | **27093.920214（+5.8%）** | 260 批 / 15,094 位置 / 530,678 区块格 |
| 20 s | 关 | 20001 ms | 48,265 | 28635.076916 | — |
| 20 s | 开 | 20001 ms | **97,481（+102%）** | 28635.076916（持平） | 906 批 / 54,843 位置 / 2,110,362 区块格 |

- 20 s 两者都已到达同一局部最优（与 3.15.2 文档 §7.3 的 28635.08 一致；5 s 的 GPU 关
  25602.73 也复现文档值），GPU 的收益体现为**同预算下 2× 采样覆盖**；
- GPU 同步等待总计 5 s 时 58.7 ms、20 s 时 212 ms（约 1% 墙钟），稠密瓦片本身很便宜；
- 串行栅格构建吞吐：5 s 时 CPU 4620 ms/11,639 = 0.397 ms/位置 → GPU 4330 ms/25,143 =
  0.172 ms/位置（**2.3×**）；粗采样位置仍逐位置 CPU（~0.45 ms/位置）。

### 7.3 与"不能上 GPU 的部分"的量化对照

- 全图粗采样位置：局部栅格构建 ~360~394 µs 中约 390 µs 是 ~106 次权重回调（3.2 µs/次），
  GPU 位图最多省 ~5 µs（1.5%）；因此粗采样吞吐基本不变，GPU 收益全部来自"同批重叠位置共享权重
  的稠密瓦片"与全局模式的候选评分表。
- GUI 默认 scatter=64（候选点阵 289）时并集评分占优，GPU 表只提升 ~5% —— 说明下一步若要继续
  加速中范围，需要把"K 点局域交换并集得分"GPU 化（或改用精确档的容斥/微格前缀和思路），
  本轮未做（数据相关贪心 + 逐位置状态，GPU 化收益/复杂度不划算）。

---

## 8. 验证记录（2026-12-06）

- 全量构建（`cmake --build build`）通过；
- `slime_tests --unit` 通过；`slime_multi_farm_fast_tests` OK（新增 §5 的 GPU 等价/回退/一致性/上限用例）；
  `slime_multi_farm_tests` OK（快速档 GPU 注入断言更新）；其余多农场测试（tools/stream/prune/prune_equiv）通过；
- `slime_kernel_tests` ALL PASS；`k3_prescan_parity_probe` 全部一致；
  `tests/reference/verify_against_reference.py` 通过（失败 0）；
- GUI 自检（`scripts\qa\gui_selftest.ps1`）GPU 关/开均 `[UI315] ALL PASS`（exit 0）；
- `SLIME_MULTI_PROBE=1 SLIME_MULTI_MODE=1` 快速档：
  - GPU 可用：`used=1 score=1`、`gpu_assert=PASS`、`UI_OK=1`，结果文本含 GPU 行；
  - GPU 关闭：`requested=0 used=0 score=0`、文本"未启用，本次使用 CPU"、PASS；
  - 假适配器（所有能力返回 false）：快速档如实回退并给出原因，不伪造 gpuUsed；
- `check_ui_text.py`（三语言）OK。

## 9. 限制与后续

1. 全图粗采样仍受串行群系权重回调限制（~85% 全图时间），GPU 无法消除；本轮的 2× 全图采样
   提升来自尾段/细化的稠密瓦片，粗采样率基本不变。
2. 全局窗口得分表上限 8M 候选（约 searchHalf ≤ 11.3k 方块）；更大的全局栅格范围只启用 GPU
   位图、候选评分回退 CPU（结果正确，原因如实展示）。
3. 并集得分（K 点局域交换）仍为 CPU；GUI 默认 scatter 较小时它是主要成本，因此 GPU 表收益
   有限（实测 ~5%）。若要继续加速，可评估"微格前缀和/容斥"CPU 优化或新的 GPU 并集评分内核。
4. GPU 建表是一次同步调用：极小预算（如 200 ms）在 8M 候选规模下会被预算门控拒绝（回退 CPU 表），
   4M 级候选在 2 s 预算下允许。GPU 调用不可中途取消，响应性由调用前/后的检查与门控保证。
5. 实测墙钟对机器争用敏感（共享开发机）：GPU 初始化/小内核在其它进程占用 GPU 时可慢一个数量级；
   本文性能数据取自 GPU `SLIME_MF_GPU_SMOKE` 正常（scan 1M ≈ 0.6 ms、window 66k ≈ 2 ms）的时段。
