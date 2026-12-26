# strict-fast-local-wire：局部（全图）严格快速档接入 GPU fast_eval_positions

分支 `feat/strict-fast-local-wire`，基于 integrated `9788ee7`（含 fast_eval 全局 + mf-local）。
范围：`FastFullMap` + `gpuRequired=true` 的**局部（全图）栅格模式**（`useGlobal=false`）批次。
前置：`docs/planning/strict_fast_eval_gpu_notes.md`（内核/契约/全局模式）。

## 1. 问题

`fast_eval_positions` 的 per-position 前缀模式此前只有内核/API/selfCheck，planner 的局部
分支仍逐位置调用 CPU `evaluateFastPosition`（`fast_eval_cpu_pos=171`），全图模式 CPU
候选/掩码/局域交换/并集评分未上 GPU。

## 2. 改动（仅 4 个文件）

- `src/core/MultiFarmFastPlanner.cpp`
  - `RasterStorage`：新增 `weight`（z 行主序 `w*h`，已按 slime 清零的 1e9 定点 chunk 权重）
    与 `keepWeight`。`build()` / `buildFromTile()` 在 `keepWeight=true` 时保留该网格；
    其余路径不额外占内存（仅严格局部 K<=8 批次开启）。
  - 新 `FastEvalLocalBatch` + `buildFastEvalLocalBatch(tasks, cnt, storages, scoreData,
    portalCount, candidateCap, out, hardErr)`：逐位置用 `fastEvalGeom`（与 CPU 同一公式）
    生成 `FastEvalMeta`；把 `localScoreData[i]`（该位置 GPU 窗口得分表）拼进 `scores`
    （`scoreOff/scoreNxMin/scoreNzMin/scoreNxCount`）；用 `RasterStorage.weight` 经
    `buildFastEvalSubcellPrefix` 构 8 方块子格前缀（`prefOff` 累积、`prefBase=2*栅格原点`、
    `prefW/H=2*栅格宽高`）；`weightOff=0`（前缀已构建，请求不再需要 chunkWeights）。
    超限（pick>8 或 poolN>32）→ `eligible=false`；本地数据缺失/尺寸不符 → `hardErr`（硬失败）。
  - 局部 `runPositions`：`gpuLocalEvalWanted = strict && gpu && portalCount<=8`；
    批前设置 `storages[i].keepWeight`；批后若 eligible → 一次 `GpuScan::fastEvalPositions`
    （per-position 前缀模式，`sharedPrefix=false`）→ `results/picks`（`pickCount` 取用
    `batch.pickCount`，`pickStride=pickAlloc`）；失败/尺寸不符 → `abortState.fail(
    "fast GPU evaluation failed: ...")` → `failStrict`（**不回退 CPU eval**）。
    K>8/poolN>32：`eligible=false` → 既有 CPU `evaluateFastPosition`，`fastEvalSkipReason`
    如实写入，`fastEvalCpuPositions += cnt`。
  - `fastGpuStrictLocalParity` 扩展：对同一批位置用实际 `RasterStorage.weight` 前缀 +
    per-position meta 调 `fastEvalPositions`，与 CPU `evaluateFastPosition`
    （同 cap=1024、同候选池/2 轮交换/并集）逐位比较 score/picks/valid。
  - 注释更新（`MultiFarmFastPlanner.h` 仅注释）。
- `tests/integration/multi_farm_fast_test.cpp`
  - strict full map / tight-budget medium：断言 `gpuFastEvalUsed && gpuFastEvalPositions>0`、
    mock 调用的位置数一致、`gpuFastEvalSkipReason` 为空。
  - 新增局部 `failFastEval` 注入：严格计划失败、error 点名 `fast GPU evaluation`、
    `gpuFastEvalUsed=false`、零 CPU 位图/权重回调、之前 GPU 阶段已用。
  - 新增 K=9 局部（4096/128/K9, 200ms）：`ok`、`!gpuFastEvalUsed`、skip reason 非空、
    零 CPU 位图/权重回调。
  - 既有 `fastGpuStrictLocalParity(o,4,256)` 现同时覆盖 per-position fast-eval parity。
- `tools/bench/multi_farm_biome_gpu_probe.cpp`
  - fast/local：断言 GPU fast-eval 使用、`gpuFastEvalPositions == scoreStats.sampleCount`
    （即所有有效评估位置均来自 GPU，CPU eval=0）、skip reason 为空；打印
    `gpuFastEvalPositions/gpuFastEvalUs/samples`。
  - 新增真实 GPU `fastGpuStrictLocalParity(po,4,0)` 对拍（per-position 前缀）。
  - 探针 include `core/MultiFarmFastPlanner.h`。

## 3. 验证（真 GPU AMD RX6750GRE，build -j 4）

- 构建：`cmake --build build -j 4` 全绿（468 目标；见 §4 clean 说明）。
- `slime_multi_farm_fast_tests`：**OK**（含全部新增局部断言；strict full map/local 计划与
  既有行为一致，K=2 局部 300ms 计划合法）。
- `slime_gpu_selftest --require-gpu`：**84 项检查 0 失败**（28 必需内核；fast_eval parity 含
  共享/逐位置前缀）。
- `slime_multi_farm_tests` / `_prune_equiv_tests` / `_stream_tests`（103 checks）/
  `_tools_tests`：全 OK。
- 真 GPU 探针 `slime_multi_farm_biome_gpu_probe`：**PASS 0 failures**。
  - `fast/global` 512/128/K2：CPU 195.8ms → GPU 137.4ms；`gpuFastEvalPositions=9556`，
    `gpuFastEvalUs=26049`；plan 逐位一致。
  - `fast/local` 4096/128/K2 budget 300ms：`gpuFastEvalPositions=232`（== samples），
    `gpuFastEvalUs=5113`（5.1ms），`fast_eval_cpu_pos=0`，skip=-；plan 合法，零 CPU
    权重/slime 回调；`fastGpuStrictLocalParity` **PASS**（真实 GPU 内核逐位一致）。
  - `profile` 2048/512/K4 全局仍逐位一致：CPU 11034.5ms → GPU 1255.3ms
    （`fast_eval_us=1006687`，`fast_eval_cpu_pos=0`）。

### 局部模式 profile 对比（4096/128/K2, budget 300ms, 1.21.3 seed42, threads=12）

| 指标 | 接线前（`9788ee7`） | 接线后 |
|---|---:|---:|
| total（预算受限） | 300 ms | 300 ms |
| samples（同预算完成位置数） | 171 | **232（+36%）** |
| `fast_eval_cpu_pos` | 171 | **0** |
| `fast_eval_pos` / `fast_eval_us` | 0 / 0 | **232 / 5,113 µs** |
| cand / masks / score（线程累计） | 2 / 1 / 9 ms | **0 / 0 / 0** |
| eval_wall | 1 ms | 14 ms |
| merge | 74 ms | 47 ms |
| build（GPU 瓦片/窗口表） | 143 ms | 184 ms |
| gpu_tile_batches / gpu_score_calls | 171 / 252 | 211 / 311 |

（`cand/masks/score = 0` 为 GPU fast-eval 接管后的线程累计；局部模式 CPU 不再执行
候选扫描/掩码/局域交换/并集。总墙钟受 300ms 预算封顶，收益体现为同预算下更多位置
被评估（171→232）且 CPU eval 位置归零。`build`/`gpu_table` 是 GPU 瓦片与窗口表时间，
占该配置主体；`merge`（新最优/同分方案的 buildScoreMap+buildTools）仍 CPU。）

## 4. 残余 / 注意

- `merge`（`offerSample` 的 `buildScoreMap` + `buildTools`，仅新最优/同分）与初始解、
  采样调度/归并仍 CPU；`build`/`gpu_table`（GPU 瓦片位图/权重/逐位置 window_scores）
  是局部模式的主要 GPU 时间。
- 局部 fast-eval 的前缀由宿主逐位置构建（`RasterStorage.weight` → O(cells) 子格前缀）；
  未做会话级前缀/表缓存。全图 scatter=512 时前缀 ~0.2MB/位置、候选表 16,641 条/位置，
  上传量按批线性；可后续缓存/搬 GPU 构建。
- `K>8` / `poolN>32` 批次仍走既有 CPU `evaluateFastPosition`（`fastEvalSkipReason` 写明）；
  不做 CPU→GPU 回退（K<=8 时任一 fast-eval 失败即严格失败）。
- 本机 ninja `/showIncludes` 为中文前缀、`ninja -t deps` 记录不到头文件依赖，且
  `slime_kernel_embed.h` 的 CMake 逐字节嵌入脚本很慢（>6min）：本次本地构建用等价格式
  Node 脚本先生成 `build/generated/slime_kernel_embed.h` 并临时改 `build.ninja` 的该
  CUSTOM_COMMAND 为 `node .../gen_embed.js`（仅本地构建产物，不改仓库脚本）；若重新
  configure 或 clean，需要恢复/等待原嵌入步骤或重新生成（嵌入内容由 kernel_selftest
  逐字节+校验和验证）。源码/功能不受影响。
- 未改版本号、未发布 Release。
