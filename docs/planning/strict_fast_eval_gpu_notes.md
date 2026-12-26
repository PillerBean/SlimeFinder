# strict-fast-eval：快速全图档 GPU 候选池 / 局域交换 / 并集评分

分支：`feat/strict-fast-local`（基于 integrated `feat/strict-backend` `3bd0956`）。
范围：`MultiFarmSearchMode::FastFullMap` 的严格 GPU 路径（`gpuRequired=true`）。
状态：**已实现并验证**（提交 `2a639df`；严格 **全局栅格模式** 已接入并整段 GPU 化；
局部/全图模式本轮仍沿用既有 CPU `evaluateFastPosition`，见 §6 残余清单）。

## 1. 背景：4.1s 的 profile 里 CPU 还在做什么

`half=128 chunks / scatter=64 nether / K=4`（内部 `searchHalf=2048, scatterHalf=512`，
`threads=12`，全局栅格模式 `global=1`，`cap=16641`，`samples=148960`，`gens=9`，
`refine_levels=4`）的既有 profile：

```text
[multi-fast-profile] total=4129ms global_build=25ms build=0ms batch_wall=3847ms eval_wall=3847ms
cand=22092ms masks=4887ms score=17602ms merge=177ms samples=148960 gens=9 refine_levels=4
polish=0 final=0 cap=16641 global=1 step0=2048 threads=12 batch=394 planned=149325
gpu_wait_us=43433 gpu_table_us=43034 gpu_cands=263169 gpu_cells=80384 gpu_score_calls=1 strict=1
```

（cand/masks/score 为线程累计；12 线程下与 `eval_wall=3847ms` 对得上。）

GPU 已经完成：位图（slime words）、群系权重（Java 1.18+ `biome_weights_grid`）、
整张 8 格点阵窗口得分表（`window_scores`，263,169 候选，一次 43ms）。剩余 CPU：

| 阶段 | 线程累计 | 内容 |
|---|---:|---|
| `cand` | 22,092 ms | 每位置扫描 `sampledCount` 个候选（默认 16641），维护 (score DESC, nz ASC, nx ASC) 的 top-`poolN` 插入表 |
| `masks` | 4,887 ms | 构造 `gridCellWeight`（chunk 网格，slime?weight:0）、`poolN` 个候选的 mask 引用 |
| `score` | 17,602 ms | 2 轮局域交换：`pick*(poolN-pick)` 次 trial，每次 `scoreOnly` 求并集掩码加权 popcount |

这三段全部是位置内、纯整数、确定性计算，位置之间互相独立；适合整体搬到 GPU。

## 2. CPU 语义（必须逐位复刻）

`evaluateFastPosition`（`src/core/MultiFarmFastPlanner.cpp`）对每个 `SmallRect small`：

1. 候选点阵：`nMinX=ceilDiv(small.minX,8)`, `nMaxX=floorDiv(small.maxX,8)`（z 同理），
   `nxCount=nMaxX-nMinX+1`, `nzCount=nMaxZ-nMinZ+1`, `total=nxCount*nzCount`。
   `total < portalCount` → 该位置无效。
2. 抽样步长：`total > candidateCap` 时
   `stride = floor(sqrt(total/candidateCap))`，随后 `while (stride>1 && sampleCount(stride)<portalCount) --stride`；
   若仍不足则 `stride=1`。`sampleCount(s)=((nxCount-1)/s+1)*((nzCount-1)/s+1)`。
   `sampledCount<portalCount` → 无效。
   `pick=min(portalCount,sampledCount)`；`poolN=min(sampledCount,max(pick+8,pick*4))`。
3. 候选池：按 `nz` 外层、`nx` 内层、步长 `stride` 抽样；比较序
   **(singleScore DESC, nz ASC, nx ASC)**（等价于抽样 flat 索引 `s=iz*snx+ix` ASC），
   取前 `poolN` 个并保持该序。得分来自 GPU 窗口得分表。
4. 并集评分：候选 `c` 的窗口为 256×256 方块 `[cx-128,cx+128) × [cz-128,cz+128)`，
   `cx=nx*8`。`scoreOnly(S) = Σ_chunks weight_chunk × popcount(union of 窗口 ∩ chunk)`。
   `gridCellWeight` 只在史莱姆区块上非 0（`slime?weight:0`）。
5. 局域交换：`sel=[0..pick-1]`；`best=scoreOnly(sel)`；最多 2 轮：
   每轮按 `si=0..pick-1`、`ci=0..poolN-1`（跳过 `ci∈sel`）的固定顺序枚举
   `trial = sel; trial[si]=ci`；遇到**第一个** `scoreOnly(trial) > best` 即接受
   （`sel=trial; best=scoreOnly(trial)`）并结束本轮；本轮无改进即整体结束。
6. 输出：`picks[i] = candidate[sel[i]]`（顺序按槽位），`out.score=best`。

## 3. GPU 设计：`fast_eval_positions` 单内核，一 work-group 一位置

关键化简（与 CPU 掩码逐位等价）：

- 8 方块子格（subcell）坐标 = block/8（向下取整）。候选窗口恰为
  `[nx-16, nx+16) × [nz-16, nz+16)` 的 32×32 子格方块（因 `cx=nx*8` 且 256=32×8）。
- 每个子格面积 64 方块且完全落在一个区块内 ⇒ 子格权重 `SW=64×w_chunk`。
- 子格二维前缀和 `P[z*(prefW+1)+x] = Σ_{zz<z,xx<x} SW`（`z` 行主序，`x` 连续）。
  任一子格矩形加权面积 4 次查表 O(1)。
- 并集面积用**容斥**：`score(S)=Σ_{∅≠T⊆S} (-1)^{|T|+1} area(∩_{i∈T} window_i)`。
  窗口同轴对齐，交集仍是矩形（可能空）；`pick≤8` 时至多 255 个子集。
  整数、无原子、无浮点。
- 候选池：work-group 32 线程，行主序外循环 + `ix=tid; ix+=32` 合并访存；
  每线程维护私有有序 top-`poolN`（`poolN≤32`），写入 local 列表后 5 轮两两归并
  （与 `multi_farm_top_candidates` 相同的确定性归并树）。
- 局域交换：`pick` 与 `poolN` 在本批所有位置相同（候选数只依赖 `center mod 8` 与
  `scatterHalf`，同一 run 内恒定）。一轮的全部 `pick*(poolN-pick)` 个 trial 由
  **32 线程并行**计算（一线程 1~2 个 trial，`t` 顺序 = (si,ci) 顺序）；各线程记录
  “自己负责的 trial 中序号最小且 `score>best` 的”，barrier 后 tid0 取全局最小 t，
  即 CPU 的“第一个改进 trial”。最多 2 轮，与 CPU 的 `for pass<2` 一致。

### kernel 契约（`src/gpu/slime_kernel.cl`）

```c
// 每个 work-group 处理一个位置；local size = 32。
// meta: positionCount × 17 个 int32，字段顺序见 core/FastEvalGpu.h FastEvalMeta。
//   nMinX,nMaxX,nMinZ,nMaxZ, stride,pick,poolN,scoreOff,scoreNxMin,scoreNzMin,scoreNxCount,
//   prefOff,prefBaseX,prefBaseZ,prefW,prefH,weightOff
// scores: 连接的各位置窗口得分表（shared 模式下共用同一张表，scoreOff=0）。
// prefix: 连接的各位置子格前缀和；shared 模式下共用同一份（prefOff=0，
//         prefBase=2*gridMinC，prefW=2*gridW，prefH=2*gridH）。
// 输出：outScores[p]；outPicks[(p*pickStride+i)*2 + {0,1}] = (nx,nz)；
//       outValid[p]（1=有效，0=候选不足；pick=0 表示宿主已判定无效）。
__kernel void fast_eval_positions(
    __global const long* scores,
    __global const long* prefix,
    __global const int* meta,
    const int positionCount,
    const int pickStride,
    __global long* outScores,
    __global int* outPicks,
    __global int* outValid);
```

约束/门限（宿主保证，内核防御）：`1 ≤ pick ≤ 8`、`1 ≤ poolN ≤ 32`、`stride ≥ 1`；
`sampledCount ≥ pick`；得分表与权重网格覆盖候选窗口（几何恒成立）。超出（例如 `K>8`、
`poolN>32`）的批次**沿用既有** CPU `evaluateFastPosition`（不是 GPU 阶段回退：位图/权重/
窗口得分表仍全部为 GPU；结果与旧路径逐位一致），并在 profile 与诊断中如实记录。

### 宿主数据准备

- **前缀**：全局栅格模式在窗口得分表建好后一次构建，覆盖整个全局 chunk 栅格
  `[grid.minCX..][grid.minCZ..]`（`prefW=2*grid.w`, `prefH=2*grid.h`），所有位置共享；
用 `gridGpu.weights`（GPU 生成、已按史莱姆区清零）在宿主一次性构建（O(cells) 数据准备）。
局部（全图）模式按位置构建的路径内核/API/selfCheck 已支持，但 planner 本轮未接线。
- **得分表**：全局模式直接复用 `gpuScoreTableStorage`（`scoreNxMin/NzMin/Count`=
  整表几何），`scoreOff=0`；局部模式拼接 `localScoreData[i]`。
- **权重**：全局模式 `gridGpu.weights`；局部模式拼接各位置 `RasterStorage.weight`
  （`RasterStorage::buildFromTile` 顺手保留的 `w*h` 网格）。
- **元数据**：`FastEvalMeta` 由宿主按 `fastEvalGeom()` 填充；`fastEvalGeom` 与 CPU
  `evaluateFastPosition` 共用，采样步长/`pick`/`poolN` 公式只保留一份。

### GpuSession / GpuScan API

- `slime::FastEvalMeta` / `slime::FastEvalRequest`（`src/core/FastEvalGpu.h`）。
- `GpuScan::fastEvalPositions(req, outScores, outPicks, outValid, err)`（默认返回 false）。
- `GpuSession::fastEvalPositions(...)`：上传 meta/scores/prefix，启动
  `fast_eval_positions`，回读三组输出；单次 `m_impl->mu` 串行；失败返回 false+err。
- `GpuScanAdapter` 转发。
- 新内核计入**必需内核**并加入 selfCheck（`scCheckFastEval`：合成表/权重，逐位置对比
  CPU 参考实现的 pool + 2 轮交换 + 并集分；覆盖负原点、stride>1、pick=1/2/4/8、
  tie 顺序、invalid 位置、shared 前缀模式）。
- 严格模式：`fastEvalPositions` 调用失败/尺寸不符 → `abortState.fail("fast eval ...")`
  → `failStrict("...")`，**不**改走 CPU `evaluateFastPosition`（K>8 的门限除外，见上）。

### Planner 接线（`MultiFarmFastPlanner.cpp`）

- 全局栅格严格分支：批量 `results/picks` 就绪后，若该批 `pick≤8 && poolN≤32` 且
  `gpuFastEvalAllowed`：构建 meta 并一次 `opts.gpu->fastEvalPositions(...)`；
  `outScores→results[i].score`、`outPicks→picks`、`outValid→results[i].valid`、
  `pickCount=pick`；否则走原 OpenMP CPU `evaluateFastPosition`。
- 局部（全图）严格分支：同一 API 的 per-position 模式（见上）。
- 采样/细化顺序、计数、归并、`merger.offerSample`、工具人后处理完全不变；
  因此严格 GPU 计划应与 CPU 快速档逐位一致（含 tie 顺序）。
- 诊断：`MultiFarmResult::gpuFastEvalUsed/gpuFastEvalPositions/gpuFastEvalUs`；
  `[multi-fast-profile]` 追加 `fast_eval`、`fast_eval_pos`、`fast_eval_skip`。

## 4. 保留在 CPU 的阶段（本轮之后）

- `merger.offerSample`：仅对「新最优/同分」样本执行 `buildScoreMap` + `buildTools`
  + 工具人集合覆盖（GPU 位图/权重/得分为输入；profile 中 `merge=177ms`）。
- 初始可行解（中心小方形、一次 `buildScoreMap`/`buildTools`）。
- 采样调度、区域 keepTop/归并、进度/取消、结果格式化。
- `K>8` / `poolN>32` 批次的候选+局域交换（旧 CPU `evaluateFastPosition`，逐位不变）。
- 局部（全图）模式的逐位置候选+局域交换+并集：本轮**未接线**（kernel/API 的 per-position
  前缀模式已实现并通过 selfCheck，`RasterStorage` 尚未保留 `weight` 网格、planner 未填
  per-position meta）；全图局部模式整段仍为既有 CPU `evaluateFastPosition`（GPU 位图/权重/
  窗口得分表不变；`fastEvalSkipReason` 写明原因）。
- 前缀和构建仍在宿主（O(cells) 一次性；后续可加 `fast_weight_prefix` GPU 内核）。

## 5. 验收

- `slime_multi_farm_fast_tests`：strict global 计划与 CPU 逐位一致；`gpuFastEvalUsed`
  且位置数 > 0；注入 `fastEvalPositions` 失败 → 严格计划失败（error 点名 fast eval，
  无 CPU eval）。
- `slime_gpu_selftest --require-gpu` / `slime_kernel_tests --require-gpu --correct-only`
  更新必需内核数（24→25；与 strict-mf-local 合并后为 28）并通过。
- 真 GPU 探针 `slime_multi_farm_biome_gpu_probe`：strict fast global/local 通过、
  `gpuFastEvalUsed`；strict 计划与 CPU 基线逐位一致。
- profile 对比（half128/scatter64/K4）：cand/masks/score 从 CPU 线程累计移出，
  `fast_eval` GPU 墙钟与总耗时记录在交付说明。

## 6. 实现与实测结果（2026-12-26，AMD RX 6750 GRE / OpenCL 2.0）

提交：`2a639df`（内核/API/planner/selfCheck/tests）；本文档提交 `a3bca38`。

新增文件/接口：

- `src/core/FastEvalGpu.h`：`FastEvalMeta`（17×int32，与内核 meta 布局 static_assert）、
  `FastEvalRequest`、`kFastEvalMaxPick=8`、`kFastEvalMaxPool=32`。
- `src/gpu/slime_kernel.cl`：`fast_eval_positions`（+ `fev_better` / `fev_union_score`）。
- `src/gpu/GpuSession.{h,cpp}`：`fastEvalPositions`、内核创建/释放、selfCheck
  `scCheckFastEval`（真实 GPU 对拍：共享/逐位置前缀 × 10 组位置，K=1/2/4/8、
  stride=1/2/4、poolN=16/25/32、并列分/负原点/invalid；18 个有效位置逐项一致）。
- `src/gpu/GpuScanAdapter.cpp`：转发。
- `src/core/SlimeEngine.h`：`GpuScan::fastEvalPositions`（默认 false）。
- `src/core/MultiFarmFastPlanner.cpp`：`FastEvalGeom fastEvalGeom()`（CPU/GPU 共用，
  采样步长/pick/poolN 单公式）、`buildFastEvalSubcellPrefix()`（宿主、z 前缀约定
  `P[z][x]=Σ_{zz<z,xx<x}`）、严格全局分支整批 GPU eval；`gpuRt.fastEval*` / profile。
- `src/core/MultiFarmPlanner.h`：`gpuFastEvalUsed/Positions/Us/SkipReason`。
- 测试：`multi_farm_fast_test.cpp`（SynthMockGpu 增加 CPU 参考 `fastEvalPositions`；
  strict global/low-vram 断言 `gpuFastEvalUsed` 与位置计数；fast-eval 失败注入 →
  `ok=false` + error 点名 `fast GPU evaluation`；K=9/poolN>32 退回既有 CPU eval 且
  plan 与 CPU 基线逐位一致）；`gpu_selftest_test.cpp` / `kernel_selftest.cpp`（fast2 单独为
  25 个必需内核、23 个可选；与 strict-mf-local 合并后为 28 个必需、26 个可选）。

### 验证

- `slime_gpu_selftest --require-gpu`：**83 项检查 0 失败**（含 `fast_eval_positions` parity）。
- `slime_kernel_tests --require-gpu --correct-only`：**21 项 0 失败**（嵌入源码与磁盘一致）。
- `slime_multi_farm_fast_tests`：**OK**（strict global 与 CPU 基线逐位一致；low-vram 分块
  score table + GPU fast-eval 仍逐位一致；失败注入/K>8 边界/全图 strict 现有断言全过）。
- 真 GPU 探针 `slime_multi_farm_biome_gpu_probe`：**PASS 0 failures**（含 512/128/K2
  strict fast/global：CPU 337.5 ms → GPU 237.4 ms，`gpuFastEvalPositions=9556`，
  `gpuFastEvalUs=85870`；local 300ms 预算路径仍 306ms、CPU eval、无 CPU 回调）。

### profile 配置：half=128 chunks / scatter=64 nether / K=4 / threads=12 / budget 0（1.21.3 seed42）

同一配置 CPU 基线 vs strict GPU（`SLIME_MULTI_PROFILE=1`）：

| 指标 | CPU 基线 | strict GPU（本轮） | 历史 GPU（`3bd0956` 记录） |
|---|---:|---:|---:|
| total | 18,772 ms | **1,560 ms** | 4,129 ms |
| cand（线程累计） | 113,967 ms | **0** | 22,092 ms |
| masks（线程累计） | — | **0** | 4,887 ms |
| score（线程累计） | — | **0** | 17,602 ms |
| merge | — | 323 ms | 177 ms |
| gpu_wait | — | 1,170 ms | 43 ms |
| `gpuFastEvalPositions` | — | 149,055 | — |
| `gpuFastEvalUs` | — | 1,166,915 µs | — |
| plan | — | **与 CPU 基线逐位一致** | — |

行（GPU）：`fast_eval=1 fast_eval_pos=149055 fast_eval_us=1166915 fast_eval_cpu_pos=0
fast_eval_skip=-`，`gpu_score_calls=1 gpu_table_us=2507`，`strict=1`。

**clean rebuild 复验**（本机 ninja 的 `/showIncludes` 为中文前缀，`ninja -t deps` 记录不到头文件
依赖，所以改了头文件必须 `cmake --build build --target clean` 后全量重建；否则旧目标文件
与新 `GpuScan` vtable / `MultiFarmResult` 布局不一致，会访问冲突）：`cmake --build build
--target clean && cmake --build build -j 4` 全绿（468 步）。clean 后重跑：
`slime_gpu_selftest --require-gpu` 83/0；`slime_kernel_tests --require-gpu --correct-only`
21/0；`slime_tests --unit` 全部通过；`slime_multi_farm_fast_tests` / `_tests` /
`_prune_equiv_tests` / `_stream_tests` / `_tools_tests` 全 OK；真 GPU 探针再次 PASS 0 failures：
fast/global 512/128/K2 CPU 225.3ms → GPU 157.9ms（`gpuFastEvalPositions=9556`，
`gpuFastEvalUs=42869`）；profile 配置 CPU 12,491.8ms → GPU **1,717.8ms**
（`fast_eval_us=1,400,484`，`merge=268ms`，cand/masks/score=0），plan 逐位一致。
同配置两次 GPU 运行 1.56s / 1.72s（`gpuFastEvalUs` 1.17s / 1.40s），CPU 基线 12.5–18.8s。

结论：candidate 抽样/排序、mask 权重网格、2 轮局域交换、并集评分从 CPU 移除；
GPU 墙钟 1.17s 占 1.56s 的 75%，总耗时较历史 profile 4.1s → 1.56s（约 2.6×），
较同配置 CPU 基线约 12×。剩余 CPU 主要在 `merge`（0.32s：新最优/同分方案的
`buildScoreMap`+`buildTools` 工具人覆盖）与调度/归并。

### 已知残余 / 下一步

1. 局部（全图）严格路径仍为 CPU `evaluateFastPosition`（profile 中该路径 `eval_wall=1ms`
   是在 300ms 预算/小样本下；全图大预算时仍会吃 CPU）。接线所需：`RasterStorage` 保留
   `weight` 网格（8B/chunk）、按位置拼 `FastEvalMeta`（`prefOff` 累积）、host 逐位置
   `buildFastEvalSubcellPrefix`；内核/API/selfCheck 已就绪（per-position 前缀模式自检通过）。
2. 前缀和构建在宿主（全局一次 ~几 ms；局部逐位置）；可加 `fast_weight_prefix` 内核。
3. `merge` 的 `buildScoreMap`/`buildTools`（仅新最优/同分）仍 CPU；`gpu_fast_eval` 的
   每批分数表/前缀上传可做会话级缓存（当前每批上传 2.1MB scores + 2.6MB prefix，
   已计入 1.17s GPU 墙钟）。
4. K>8 / poolN>32 批次仍沿用既有 CPU eval（在诊断中写明；未改变旧行为）。
