# 单人农场环形规划：H1 预筛提速对 CPU 计算是否有收益？

- 分支 / 工作区：`audit-cpu-i18n3153`（base `20683f7`，v3.15.3 开发版）
- 工作目录：`D:\DeepSeek harness\MV\work\multi-farm\audit-cpu-i18n3153`
- 日期：2026-12-05
- 结论先行：**没有 CPU 收益。H1 只优化 GPU 预筛内核；CPU 环形规划路径（`AfkPlanner` / `HeightRefiner` / `BiomeMap`）
  未改动、也不需要改动。** 同机 CPU-only 基准显示 H1 开/关对 CPU 规划耗时无统计差异；半图端到端 A/B 中
  全部收益都落在 `prescan_ms`，`plan_ms` / `strict_ms` 不变。未提交任何 CPU 优化改写。
- 相关发布说明：`docs/release_notes/v3.14.0.md`「H1 仅优化 GPU 预筛，CPU/early-stop/图案路径不变」。

---

## 1. 问题与判定口径

上一轮单人农场（环形搜索）的提速是 **H1 认证式两级预筛**（v3.14.0，默认启用）。用户追问：
「这次提速对 CPU 计算有好处吗？」本审计要回答两件事：

1. H1 的代码是否触达 CPU 计算路径？
2. 若把 GPU 完全排除，只跑 CPU 环形规划，当前耗时如何、与历史文档记录相比是否变化；
   H1 开关是否影响 CPU 数字。

判定标准：CPU-only 同机基准 + 端到端分阶段耗时（`prep/prescan/plan/strict`）的 A/B 分解。
不把「GPU 预筛变快导致整体搜索变快」误算成 CPU 收益。

## 2. 代码审计：H1 只在 GPU 侧

`grep SLIME_RING_H1 / density_stream_h1 / ringH1` 在 `src/` 下只命中两个文件：

| 文件 | 作用 |
|---|---|
| `src/gpu/slime_kernel.cl` | `density_stream_h1` 内核（4×4 分块 + 18×18 超集上界，OpenCL local memory / 原子列表） |
| `src/gpu/GpuSession.cpp` | 宿主选择：`ringH1Requested()` 读 `SLIME_RING_H1`；仅在 `matchDensityStream` 通用密度路径、`g == 15`、非 early-stop 时切换内核与 250→240 锚点步长 |

引入 H1 的提交同样是 GPU-only：

| 提交 | 改动文件（源码部分） |
|---|---|
| `22bd247` H1 内核研究变体 | `src/gpu/GpuSession.cpp`、`src/gpu/slime_kernel.cl` |
| `2d51951` H1 默认启用 | `src/gpu/GpuSession.cpp` |
| `8a5035a` 3.14.0 GPU 预筛内部优化（rowWin/hoist/mod10） | `src/gpu/slime_kernel.cl`（另有 `TimingModel` 常数与 bench 探针参数） |

CPU 环形规划的实现文件（`src/core/AfkPlanner.cpp`、`HeightRefiner`、`BiomeMap`）
在 H1 相关提交里**零改动**，代码中也没有任何 `SLIME_RING_H1` / H1 内核引用。
单人农场 GUI 的 CPU 阶段（`MainWindowRingMap.inc` 中 `AfkPlanner::plan` 调用链）与 GPU 预筛是
前后相邻的两个独立阶段：H1 只影响前一阶段的 GPU `prescanSeeds` 内核。

> 说明：H1 的算法思想（「认证式两级预筛」）在 CPU 侧已有一个对应实现——
> `AfkPlanner::k3UpperBoundSeeds`（k=3 环带上界复核），但那是独立的既有功能，
> 不是从 H1 内核代码可移植的优化；H1 内核本身（OpenCL local memory 环缓存、
> 240 线程/4 组 warp 调度、18-bit popcount）无法直接复用到 CPU 规划。

## 3. 方法与环境

### 3.1 环境

- CPU：AMD Ryzen 5 5600 6C/12T，17 GB RAM；GPU：AMD RX 6750 GRE 10 GB（仅用于端到端 A/B）
- 工具链：MSVC 14.51 + Ninja + Qt 6.11.2；`cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release`
- 构建：`scripts\build\configure.cmd` + `scripts\build\build_repo.cmd`
- 基准程序：`build\slime_tests.exe --bench-ring <span>`、`build\slime_ring_fullmap_bench.exe`

### 3.2 基准 1：CPU-only 单人农场环形规划

`slime_tests --bench-ring` 复刻 GUI 环形搜索的调用顺序（词汇全部由 CPU 执行：
`BiomeMap` 权重网格 → `AfkPlanner::plan` → `measureStrictForCandidates`），
全程**不创建 GPU/OpenCL 会话**（无 `GpuScan` 传入）；因此它就是「禁用 GPU」的 CPU 规划基准。

- 范围：64 / 100 / 400 / 1000 / 2000 区块见方（R=128，内=24，Java 种子 12345，目标 8 个）
- 每个范围 1 次热身后连跑 5 次取中位数；顺序执行，记录 `plan_ms`、粗扫、内核精修、候选严格统计、合计
- 同时做 H1 开关 A/B：同一 CPU-only 基准下 `SLIME_RING_H1=0/1` 交错各 5 次（64/400/2000）

### 3.3 基准 2：半图端到端（GPU 预筛 + CPU 规划）分阶段 A/B

用 `slime_ring_fullmap_bench.exe`，参数完全复刻 `docs/research/3.14.0/h1_impl.md` §3：

```text
RING_SEED=-8180004378910677489 RING_TOP_N=1 RING_MAX_SEEDS=4000 RING_GRID=15
RING_MIN_DENSITY=20 RING_MIN_SEP=16 RING_PLAN_SEEDS=4000 RING_TOP_PER_BAND=512 RING_HALF=500000
SLIME_RING_H1=0 / 1
```

同一二进制、仅切环境变量，交错跑 3 轮 weighted（生产口径：Java 群系权重）与 1 轮
`RING_UNWEIGHTED_PLAN=1`（无权重口径，近似基岩版规划）。`RESULT` 行给出
`total/prep/prescan/plan/strict` 与质量字段，可直接把 H1 收益拆到各阶段。

## 4. 结果

### 4.1 CPU-only 环形规划矩阵（5 次中位数，ms）

| 范围（区块） | 粗扫 | 内核精修 | `plan` | 候选严格统计 | 合计 |
|---:|---:|---:|---:|---:|---:|
| 64×64 | 1.1 | 2.4 | 3.0 | 2.7 | **7.1** |
| 100×100 | 1.5 | 2.8 | 3.4 | 3.6 | **9.4** |
| 400×400 | 6.1 | 7.7 | 8.4 | 4.0 | **13.8** |
| 1000×1000 | 15.5 | 17.4 | 18.3 | 4.1 | **23.2** |
| 2000×2000 | 29.2 | 31.2 | 32.1 | 4.1 | **38.3** |

与历史文档（同机 `--bench-ring`，R=128/内 24，种子 12345）对比：

| 范围 | 历史记录 | 来源 | 本次 v3.15.3 | 判断 |
|---:|---|---|---:|---|
| 400×400 | 合计 18.2 / 粗扫 11.1 | `docs/history/verification_report_v3524.md` | 合计 13.8 / 粗扫 6.1 | 不慢于历史；无回归 |
| 1000×1000 | 合计 25.9 / 粗扫 19.5 | 同上 | 合计 23.2 / 粗扫 15.5 | 不慢于历史 |
| 2000×2000 | 合计 38.5 / 粗扫 31.9（v3.5.20 记录 46.0） | 同上 / v3520 | 合计 38.3 / 粗扫 29.2 | 与历史同量级 |
| 2000×2000 | `plan` 36.0 / 粗扫 33.3 | `docs/history/optimization_registry.md` §9.4 | `plan` 32.1 / 粗扫 29.2 | 不慢于历史 |

> 口径说明：v3.5.x 的 bench 与当前 bench 阶段定义/加权排名路径已有演进，绝对值只用于
> 「没有变慢」的方向性对照；严谨结论靠下面的同版本 A/B。

### 4.2 CPU-only 基准：H1 开/关 A/B（交错 5 次）

| 范围 | `SLIME_RING_H1=0` plan 中位数 | `SLIME_RING_H1=1` plan 中位数 | 结论 |
|---:|---:|---:|---|
| 64×64 | 3.2 ms（3.3/3.3/2.8/3.2/2.7） | 2.9 ms（3.1/2.9/2.8/3.5/2.9） | 差异在运行噪声内，符号不稳定 |
| 400×400 | 8.5 ms（8.9/8.1/8.4/8.8/8.5） | 8.3 ms（8.3/8.3/8.3/8.8/8.7） | 同左 |
| 2000×2000 | 39.2 ms（39.4/37.3/39.2/35.6/46.5） | 37.7 ms（36.5/37.3/37.7/**80.0**/47.4） | 同左（含一次系统噪声离群） |

说明：CPU-only bench 根本不初始化 OpenCL 会话，`SLIME_RING_H1` 只会被 `GpuSession` 读取，
因此两者本应完全相同；实测差异（≤0.3 ms，且 2000 一档出现 80.0 ms 的整机噪声离群）
不构成 CPU 收益或回归。

### 4.3 半图端到端分阶段 A/B（同二进制，仅切 `SLIME_RING_H1`）

weighted（生产口径，3 轮均值）：

| 阶段 | H1=0 | H1=1 | Δ |
|---|---:|---:|---:|
| `prescan_ms`（GPU） | 10313.6 | 9192.5 | **-1121.1 ms（-10.87%）** |
| `plan_ms`（CPU） | 9.23 | 9.30 | +0.07 ms |
| `strict_ms`（CPU） | 3.87 | 3.93 | +0.06 ms |
| `total_ms` | 11726.2 | 10559.5 | -1166.7 ms |

unweighted（1 轮）：`prescan` 10330.4 → 9216.8（-10.78%），`plan` 7.4 → 7.7，
`strict` 3.8 → 3.8。质量字段（`center=(1904526,-5297191)`、`blocks=13890`、
`weight=13686.609`）两口径均逐字段一致。

**收益分解**：`Δtotal` 与 `Δprescan` 几乎相等（-1166.7 vs -1121.1 ms，
余下是 prep/plan 的正常抖动）；CPU 的 `plan`、`strict` 两阶段没有因 H1 变快。

### 4.4 与文档中 H1 全图 A/B 的核对

`docs/research/3.14.0/h1_impl.md` §4.2 全图记录：baseline `total/prescan=143618.8/142297.1`，
H1 `total/prescan=128023.6/126612.2`。按同口径拆：

- 预筛差 `-15684.9 ms`，总差 `-15595.2 ms`；非预筛部分（prep+plan+strict）
  `1321.7 → 1411.4 ms`（+89.7 ms，约 0.06% 级噪声）——同样说明收益全部在 GPU 预筛。

本次半图实测（§4.3）与文档 half-map 记录（`prescan 10297.0 → 9154.8`，-11.1%）
量级一致，确认基准有效。

## 5. CPU 优化机会审计（是否值得顺手改）

针对提示中的三类 CPU 优化候选逐一核对：

1. **复用 2D 前缀和**：已存在。`planExactBlockLevel` 的 `Occupancy::sum` 同时用于 CPU 覆盖求和，
   并在 `gpuScan->annulusCoverage` 中以 `req.pref2d = occ.sum.data()` 直接复用（不再二次预处理）。
2. **避免重复 sqrt / 每行半宽表（DiskRows）**：粗扫路径已在 v3.6.21 预计算并复用；
   但 `planExactBlockLevel` 的 1 格精修仍对每个（候选 × 偏移）调用 `annulusBoth` 重建 `DiskRows`。
   本次做了**临时 A/B 实验**（把粗扫用的 `DiskRows` 直接复用到精修，结果逐行一致）：
   - 无权重 64×64：`plan` 中位数 147.4 → 143.2 ms（-2.8%，运行间抖动 ±10%）
   - 无权重 100×100：345.1 → 341.5 ms（-1.0%）
   - 320 次候选输出与最终候选逐行一致（非计时行完全相同）
   收益在噪声内，**不值得为它改动生产代码，已回退**；该结论与
   `docs/history/optimization_registry.md` §9.5 历史实验一致（sqrt 预算表 33.3 → 31.5~33.0 ms，在噪声内）。
3. **复用缓存数据**：CPU 路径的缓存/表格（`subOffsetKernels`、`kernelCache`、权重网格）已是复用形态；
   本次 A/B 也未见新的可缓存重复计算。

另外从数量级看：单人农场 CPU 环形规划本身是 **3~38 ms** 量级（§4.1），
而一次全图搜索的 GPU 预筛是 **~9~130 s** 量级；H1 的 10~11% 预筛收益折合十几秒，
CPU 规划即使再省 3% 也只有约 1 ms，不构成用户可感知收益。

## 6. 结论

- H1 是 **GPU-only** 优化：内核 + 宿主选择均在 `src/gpu/`，CPU 环形规划代码零改动；
- CPU-only 基准：单人农场环形规划 64→2000 区块见方为 7.1→38.3 ms（5 次中位数），
  与历史文档记录同量级或更好，没有 CPU 回归；
- H1 开/关对 CPU-only 基准无统计差异；半图端到端 A/B 中 `plan_ms`/`strict_ms` 不变，
  全部收益在 `prescan_ms`（-10.87%，与文档 half-map -11.1% 一致）；
- 顺手审计的 CPU 候选优化（精修阶段 DiskRows 复用）实测 -1%~-3%（噪声内），不值得改，已回退；
- 因此对用户问题的回答：**这次提速不惠及 CPU 计算；CPU 侧没有可安全兑现的增量收益，
  也没有做任何 risky rewrite。**

## 7. 复现命令

```powershell
# 构建
scripts\build\configure.cmd
scripts\build\build_repo.cmd

# CPU-only 单人农场环形规划（spans: 64/100/400/1000/2000，各 5 次取中位数）
build\slime_tests.exe --bench-ring 64
build\slime_tests.exe --bench-ring 400
build\slime_tests.exe --bench-ring 2000

# CPU-only 基准上的 H1 开关 A/B（应无差异）
$env:SLIME_RING_H1='0'; build\slime_tests.exe --bench-ring 400
$env:SLIME_RING_H1='1'; build\slime_tests.exe --bench-ring 400

# 半图端到端 H1 A/B（GPU 预筛 + CPU 规划；参数同 docs/research/3.14.0/h1_impl.md §3）
$env:RING_SEED='-8180004378910677489'; $env:RING_TOP_N='1'; $env:RING_MAX_SEEDS='4000'
$env:RING_GRID='15'; $env:RING_MIN_DENSITY='20'; $env:RING_MIN_SEP='16'
$env:RING_PLAN_SEEDS='4000'; $env:RING_TOP_PER_BAND='512'; $env:RING_HALF='500000'
$env:SLIME_RING_H1='0'; build\slime_ring_fullmap_bench.exe
$env:SLIME_RING_H1='1'; build\slime_ring_fullmap_bench.exe
```

## 8. 证据文件

| 文件 | 内容 |
|---|---|
| `build/bench_cpu_matrix.json` | CPU-only 矩阵 5×5 次原始值 + 中位数 |
| `build/bench_cpu_ab.json` | CPU-only H1 开/关交错 5 次原始值 |
| `build/bench_fullmap_h1ab_parsed.json` | 半图端到端 H1 A/B 分阶段原始值 |
| `build/bench_fullmap_logs2/` | 半图端到端每次运行完整日志（含 H1 stderr 启用行、RESULT） |
| `build/cpu_opt_baseline.json` / `build/cpu_opt_after.json` | 精修 DiskRows 复用实验前后原始值（已回退代码） |

## 9. 局限

- 基准 1 是 bench 级（非 GUI 端到端）；GUI 端到端含地图刷新/日志等，但 CPU 规划阶段同一函数。
- 本机同时有其他审计/构建负载，个别轮次出现整机噪声离群（已在原始值中保留，取中位数并交错 A/B）。
- 半图 A/B 只覆盖 half-map（±500,000 区块）；全图数字引用 `docs/research/3.14.0/h1_impl.md` §4.2 记录。
- 未改动任何产品代码（本任务只新增本笔记；i18n 修复见另一任务）。
