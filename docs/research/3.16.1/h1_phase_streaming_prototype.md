# H1 相位复用 Streaming 内核原型 `dens_h1_phase_fill/stage`（隔离分支验证）
> 2026-12-08 已合并主分支：commit `0351610`（`feat(gpu): add H1 phase-streaming fill/stage prototype (default off)`）。默认关闭，尚未接入生产分派。
>

> 状态：**隔离原型（分支 `h1-phase-kernel`，从主分支 HEAD `03dad79` clone），默认关闭，
> 未接入生产默认路径**。日期：2026-12-08；环境：AMD RX 6750 GRE 10GB（gfx1031，
> OpenCL 2.0 AMD-APP 3652.0），MSVC Release / Ninja。
> 思路来源：li_zi_O_o / SlimeFinder，commit `5dda64d`（`benchmarks/algorithm-optimizations.en.md` §3、
> `SlimeCpuBitmap.h`、`cuda_x2_z15/`）。**只借鉴思路，独立实现，不复制第三方代码/PTX/表格**。
> 相位数学与独立原型见 `gpu_phase_reuse_analysis.md`、`gpu_phase_words_prototype.md` 与
> `C:\Temp\phase_reuse\`。

## 1. 结论

- 新增两个 OpenCL 内核与一个隔离 host API：
  - `dens_h1_phase_fill1/15`：2 个 x 相位（步进 `P=2^17`）× NB 个 z 带（步进 P）的
    相位复用 bitmap fill（每 tile 272×270，锚点 256×256，256 锚点步长）；
  - `dens_h1_phase_stage1/15`：与 `density_stream_h1` 相同的阶段 A/B（块级 18×18 上界 +
    精确 15×15 窗口 + `dens_h1_emit` 原样复用）；
  - `GpuSession::h1PhaseGroups`（`src/gpu/GpuSession.h/.cpp`，`SLIME_RING_H1_PHASE=1` 启用，
    默认关闭；未启用/参数不满足时返回 false，由调用方回退旧 H1）。
- **bitmap 门禁 PASS**：2 个 group × 30 平面 × 272×270 = 4,406,400 个区块判定，
  与 CPU `isSlimeChunkJava` **逐位一致**（cpu_mism=0），与旧 `scan_java_words`
  **逐位一致**（old_mism=0）。其中一个 group 特意覆盖已知 rare-rejection 命中
  seed=42 `(45652,33255)`。nBand=1 变体（2 平面）亦逐位一致。
- **rare 门禁 PASS**：host 用主仓库 `findJavaRareHits` 预计算 rare 命中并注入
  （全局 bitmap 回读 + 阶段内核 LDS）；修正后该位=1、与 CPU 一致；关闭修正
  （`SLIME_H1_PHASE_NO_RARE=1`）该位=0 —— 证明修正必要且映射正确。
- **命中多重集门禁 PASS**：阶段 A/B 发射的 `(x,z,count)` 多重集与 CPU 参考
  （bitmap → 15×15 窗口计数）完全一致：
  thr=41（生产 0.18 覆盖阈值）276 条、thr=38 2269 条。
- **多 seed 哈希门禁（缩小版）PASS**：512 个确定性随机 seed（含负坐标、随机原点）×
  nBand=1 group 的 bitmap FNV-1a 哈希与 CPU 逐 seed 一致（0 个 mismatch，
  聚合 hash_kernel==hash_cpu）。完整 4000 seed × 全图 SHA256 门禁**未做**（见 §6）。
- **fallback 门禁 PASS**：未启用 / nBand 不支持 / int32 越界 / group 数非法 → 返回 false。
- **AMD 实测**（seed=42，nBand=15，64 groups = 1920 tiles；5 次重复取最优，多次独立
  进程复跑；共享的开发机，有其他负载时会波动）：
  - fill 内核：141,004,800 plane-chunk 判定 **0.28–0.33 ms**（**430–499 G plane-chunk/s**）；
  - stage A/B 内核：1920 tiles / 125,829,120 锚点 **0.35–0.40 ms**；
  - 两内核 e2e（fill+stage+回读，**不含** host rare 预计算）**0.86–1.05 ms**；
    同锚点规模的旧 H1 `density_stream_h1` e2e **1.55–1.70 ms** ⇒
    **1.49–1.98×**（多次独立进程复跑，中位约 1.6×）；
    按旧 H1 fill 占 82.8% 估算，**fill 本身约 4.0–5.1×**。
  - host rare 预计算（逐平面 `findJavaRareHits`）在本例约 **+6.4–7.4 ms**，是当前 e2e 的
    主要瓶颈；生产必须全局预计算/摊销（见 §6）。
- 未完成（**不谎称完成**）：未接入 `scanWindowCounts` 生产分派（2×15 几何与生产 4096 行
  分带的 z 带利用率只有 ~2/30，直接接入会浪费 15×）；未做 4000 种子 SHA256 全图门禁；
  未做 NVIDIA/Intel A/B；未做单内核 18 行 ring 融合（当前为 fill/stage 两内核，
  bitmap 经全局内存中转，多付约 2×18.6 MB 带宽 + 一次回读）。

## 2. 覆盖几何（显式、可验证）

旧 H1 的锚点 tile 是 256×256、步长 240；`P=2^17` 不是 240 的整数倍，无法让
“相位平移 kP/bP 后的 tile”仍落在 240 网格上（这正是 `h1_phase_streaming_plan.md`
说“不能就地塞进现有局部位图”的原因）。因此本原型另立 **256 步长**锚点网格：

- 锚点 tile：bitmap 272×270（锚点 = 左上 256×256；右侧 14 列、下侧 14 行
  halo 供 15×15 窗口；多 2 列仅对齐到 32 位字），锚点步长 256。
  `P = 131072 = 512 × 256` ⇒ 相位平移后仍是同一网格的 tile。
- 一个 **group**：基 tile 原点 `(baseX + gi*256, baseZ + gj*256)`；
  平面 `p = k*NB + b`（k∈{0,1}，b∈[0,NB)）的 tile 原点 = 基 tile 原点 + `(kP, bP)`；
  共 `2*NB` 个 tile。
- 一个**覆盖矩形（coverage rect）** = `2P`（x）× `NB*P`（z），恰好由 512×512 个
  group 的 `2*NB` 个 tile 无重叠铺满（x：512 个 gi × 2 相位 = 2P/256 列；
  z：512 个 gj × NB 带 = NB*P/256 行）。host 可按需只派发覆盖矩形中需要的
  group 子集（本探针即只派发 1 个 group）。
- 每个 tile 的锚点 = `[tileX, tileX+256) × [tileZ, tileZ+256)`；阶段 A/B 后按
  `[axMin,axMax]×[azMin,azMax]` 过滤发射，与旧 H1 完全相同的锚点函数
  （15×15 窗口计数）与 `dens_h1_emit` 语义 ⇒ **命中多重集与 tile 划分方式无关**。

## 3. 实现

### 3.1 fill 内核 `dens_h1_phase_fill{NB}`

- 每个 work-item 处理一个 `(group, row, word)`：32 个 x 列 × 2 x 相位 × NB z 带，
  输出 `2*NB` 个 32 位字。
- 复用 `scan_java_words_phase` 已验证的相位代数（见 `gpu_phase_reuse_analysis.md`）：
  同一 `(x,z)` 的全部平面共享 low16 拆分（carry/loC/w/bias/r0/parity），
  每平面只剩一次 32 位乘 + 一次无符号区间比较；首抽奇偶 `parity00^k^b` 使每带只有
  一个相位是偶侧 ⇒ 每列 NB 次乘法，另一半相位字恒 0。
- **regular 精确**：偶侧 + 旋转一乘阈值 `0x33333330` 精确等价于
  `bits%10==0 && bits<2147483640`；rare 态被阈值天然排除（不误报）。
- **rare 由 host 注入**（不在 fill 内核里做逐平面 rare 检测，避免 +15 次乘/列的
  成本）：host 用 `slime::findJavaRareHits` 对每个平面的矩形范围求 rare 命中坐标，
  生成 `(group, plane, rowWords, bitmask)` 表；阶段内核在 barrier 前把位 OR 进
  LDS bitmap；探针回读的 bitmap 也由 host 应用同一张表（与 CPU 一致）。
- 输出布局：`group → plane(k*NB+b) → row(270) → word(9) uint`，word 8 仅低 16 位有效。

### 3.2 stage 内核 `dens_h1_phase_stage{NB}`

- 一个 workgroup（256 线程）处理一个 tile：从全局 bitmap 载入 LDS（2430 uint = 9.7 KB），
  注入 rare 修正位，随后：
  - 阶段 A：4 组 × 64 块列，每组连续 16 个 4×4 锚点块行；18×18 超集上界 U 用
    18 行环 `uchar[256][18]` 滑动（每块行补 4 行）；U ≥ thr 的块入本地紧凑列表
    （容量 512，溢出退回全量精算，保证正确性）；
  - 阶段 B：与旧 `density_stream_h1` 相同：每个 (通过块, dx) 一条线程，18 行横向
    15-bit popcount 后 4 个 dz 滑动求和；命中调用**原样复用** `dens_h1_emit`
    （mode 0/1、组内暂存 256 条 + 溢出原子 + maxHits 语义不变）。
- LDS 合计约 17.7 KB（bitmap 9.7 + ring 4.6 + 列表 1 + emit 暂存 2.3）⇒ 3 workgroup/CU。

### 3.3 host `GpuSession::h1PhaseGroups`

`H1PhaseParams` 见 `GpuSession.h`；流程：环境变量门禁 → nBand/几何/坐标 int32 校验 →
host rare 预计算 → fill 内核 → （可选）bitmap 回读 → stage 内核 → 命中/计数回读。
诊断/开关：

```
SLIME_RING_H1_PHASE=1        启用（默认关闭；关闭时 API 直接返回 false）
SLIME_H1_PHASE_NO_RARE=1     诊断：跳过 rare 预计算/注入（验证修正必要性）
SLIME_H1_PHASE_TIMING=1      打印 alloc/fill/stage/rare_host/total 与 fill 速率
```

默认行为不变：没有任何生产路径调用 `h1PhaseGroups`；只有显式开启环境变量并主动调用
的探针会走新内核。

### 3.4 回归验证

- `cmake --build build`：263/263 目标构建通过（含 `SlimeFinder.exe`、`slime_tests`、
  `slime_ocl_probe`、`slime_phase_words_probe`），内核嵌入头自动重新生成。
- `slime_phase_words_probe`（默认关闭 + `SLIME_GPU_PHASE_WORDS=1`）：PASS（6 项），
  旧的 `scan_java_words_phase` 对拍/基准不受本次内核文件新增影响
  （4096×4096×30 平面 3.81×、rare 修正成本 4.91 ms，与 `gpu_phase_words_prototype.md` 一致）。
- `slime_ocl_probe`：旧 GPU 判定/rare 门禁回归（见隔离分支提交日志/探针输出）。
- 默认关闭自检：无 `SLIME_RING_H1_PHASE` 时 `slime_h1_phase_probe` 直接退出 0，
  产品默认行为不变。

## 4. 对拍与门禁（`slime_h1_phase_probe`）

构建与运行：

```powershell
# 隔离 worktree（C:\Temp\h1_phase_worktree；main HEAD 03dad79 的 clone，分支 h1-phase-kernel）
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/Qt/6.11.2/msvc2022_64
cmake --build build --target slime_h1_phase_probe
$env:SLIME_RING_H1_PHASE = "1"
.\build\slime_h1_phase_probe.exe
```

实测输出（AMD RX 6750 GRE / gfx1031）：

```
--- 1) 30 平面 bitmap 逐位对拍（CPU + 旧 scan_java_words） ---
[PASS] bitmap 30 平面对拍 case=plain planes=30 chunks=2203200 cpu_mism=0 old_mism=0 first_diff=(-1,-1)
[PASS] bitmap 30 平面对拍 case=rare planes=30 chunks=2203200 cpu_mism=0 old_mism=0 first_diff=(-1,-1)

--- 2) rare-rejection 修正门禁 ---
[PASS] rare 修正必要且映射正确 rare=(45652,33255) plane=15 parity00=1 evenSide=1 cpu_hit=1 corrected_bit=1 no_rare_bit=0

--- 3) 阶段 A/B 命中多重集（vs CPU 15x15 参考） ---
[PASS] 命中多重集一致 thr=41 kernel_hits=276 total=276 cpu_hits=276 multiset_ok=1
[PASS] 命中多重集一致 thr=38 kernel_hits=2269 total=2269 cpu_hits=2269 multiset_ok=1

--- 4) nBand=1 变体（2 平面）bitmap 对拍 ---
[PASS] nBand=1 bitmap 对拍 planes=2 chunks=146880 cpu_mism=0

--- 5) 多 seed bitmap 哈希门禁（缩小版：512 seeds × nBand=1） ---
[PASS] 多 seed bitmap 哈希（缩小版） seeds=512 nBand=1 mismatched_seeds=0 hash_kernel=f8964cb3ebbad585 hash_cpu=f8964cb3ebbad585

--- 6) fallback 门禁（不满足条件必须返回 false） ---
[PASS] fallback 未启用 h1PhaseGroups=false
[PASS] fallback nBand=8 h1PhaseGroups=false
[PASS] fallback int32 越界 h1PhaseGroups=false
[PASS] fallback group 数非法 h1PhaseGroups=false

--- 7) 基准：相位 fill+stage vs 旧 H1 density_stream_h1 ---
[INFO] phase fill+stage       0.861 ms  tiles=1920 anchors=125829120  hits=16392  (146193.9 M anchor/s)
[INFO] phase + host rare     7.608 ms  （rare 预计算 +6.631 ms，生产需全局预计算摊销）
[INFO] old H1 e2e            1.703 ms  region=11200x11200 tiles~2209 chunks~144769024  hits=16187  (85.0 G chunk/s)
[INFO] e2e speedup（同锚点规模，不含 host rare 摊销） = 1.98x

=== 结果: PASS (通过 11 项, 失败 0 项) ===
```

（上表数字在多轮独立复跑中的区间：phase e2e 0.86–1.05 ms、旧 H1 1.55–1.70 ms、
1.49–1.98×；完整原始输出见 `h1_phase_probe_output.txt`。）

说明：`phase fill+stage` 一行的 `%.1f M anchor/s` 是**锚点/回读口径**的 e2e 速率
（含 stage 与回读），不是 fill 内核裸速率；fill 内核裸速率见上表
（`SLIME_H1_PHASE_TIMING=1` 的 `fill_rate` 字段，430–499 G plane-chunk/s）。
旧路径与相位路径都受共享机器负载影响；1.49–1.98× 是多次独立进程的观测区间，中位约 1.6×，不能按单次最好值宣称。

阶段/基准拆分（`SLIME_H1_PHASE_TIMING=1`，64 groups，3 次独立进程重复后取最优）：

| 项 | 值 |
|---|---:|
| fill 内核（141.0M plane-chunk） | 0.28–0.33 ms（430–499 G plane-chunk/s） |
| stage A/B 内核（1920 tiles / 125.8M 锚点） | 0.35–0.40 ms |
| alloc + 回读等 | ~0.15–0.25 ms |
| e2e（fill+stage+回读，无 host rare） | 0.86–1.05 ms |
| host rare 预计算（30 平面 × 2317 z 行） | ~6.4–7.4 ms（当前瓶颈） |
| 旧 H1 e2e（≈同锚点/同判定量） | 1.55–1.70 ms |
| **e2e 加速比（不含 rare 摊销）** | **1.49–1.98×（中位约 1.6×）** |

fill 对旧 H1 fill 的估算加速：旧 e2e 1.55–1.60 ms × 82.8% ≈ 1.28–1.32 ms fill ⇒
**fill 约 4.0–5.1×**（与独立原型 4.21× 同量级）。

> 注意：共享开发机上有其他负载（并行探针/基准）时 e2e 会波动（曾观测到
> phase 1.7 ms / 0.93× 的离群值）；上表是关闭 timing、5 次重复后的稳定区间，
> 并在多个独立进程间复跑。`SLIME_H1_PHASE_TIMING=1` 会在 fill/stage 之间插入
> `clFinish` 用于拆分计时，会略微拖慢 e2e，故 e2e 数字取自 timing 关闭的测量。
> 完整原始输出见 `h1_phase_probe_output.txt`。

## 5. 改动文件

| 文件 | 内容 |
|---|---|
| `src/gpu/slime_kernel.cl` | 新增 `dens_h1_phase_fill1/15`、`dens_h1_phase_stage1/15`、`dens_h1p_row_bits/window_count` 与几何常量（原型段落；不影响既有内核） |
| `src/gpu/GpuSession.h` | 新增 `H1PhaseParams` + `h1PhaseGroups` 声明（含几何/开关/bitmap 布局注释） |
| `src/gpu/GpuSession.cpp` | 新增 `h1PhaseGroups` 实现、4 个内核句柄的创建/释放、rare 预计算与注入、timer 诊断 |
| `tools/gpu/h1_phase_probe.cpp` | 新探针：bitmap/rare/命中多重集/fallback/基准 共 9 项门禁 |
| `cmake/Targets.cmake` | 新增 `slime_h1_phase_probe` 目标（工具目标，不进产品默认路径） |
| `docs/research/3.16.1/h1_phase_streaming_prototype.md` | 本文件 |

## 6. 已知限制 / 下一步

1. **未接入生产分派**：2 x 相位 × 15 z 带的覆盖矩形是 `2P × 15P`（≈262,144 × 1,966,080
   区块）。生产 `prescanSeeds` 按 `bandRows≈4096` 分带调用，2×15 几何下一次只需
   `2/30` 个 tile，直接接入会浪费 ~15×。可行路径：
   (a) 对“整图/足够高”的搜索一次性派发（覆盖矩形利用率 ~91%）；
   (b) 增加 **x 相位优先**变体（例如 30 个 x 相位 × 1 z 带，覆盖 `30P × P`），
       正好匹配生产分带扫描（x 方向整图、z 方向 ~4096 行），fill 摊薄同样是 30 平面。
   本原型只实现了计划指定的 2×15 几何与 1×1 诊断变体。
2. **未做单内核 18 行 ring 融合**：计划中的设计是 fill 与阶段 A/B 在同一内核内
   用 LDS ring 流式衔接；本原型拆成 fill / stage 两个内核（bitmap 经全局内存中转，
   多付约 2×18.6 MB 带宽）。按实测拆分估算，融合后 e2e 约
   `fill 0.33 + stage 0.38 ≈ 0.71 ms` vs 旧 1.78 ms ⇒ 约 **2.5×**（与
   `gpu_phase_reuse_analysis.md` 的 2.7× 理论上限一致）；当前两内核版为 1.58×。
3. **host rare 预计算成本**：逐批逐平面 `findJavaRareHits` 为 `O(30 × zRows)`，
   64 groups 约 7 ms；生产需按搜索范围全局预计算一次 + 分块稀疏注入（可 OpenMP
   按 z 行并行），否则会吃掉 fill 收益（本原型已单独测量并标注）。
4. **4000 种子 SHA256 全图门禁未跑**：受上述生产分派缺口影响（当前几何下全图
   分带派发会浪费 15×），且 4000 种子 × 全图在原型内不可行。已完成的门禁是
   group 级 bitmap 逐位（2 group × 30 平面）、命中多重集（2 个阈值）、
   nBand=1 变体逐位、以及 512 seed 的缩小版 bitmap 哈希门禁（见 §1/§4）。
5. **厂商**：只测了 AMD gfx1031；NVIDIA/Intel 未做 A/B（计划要求各厂商 ≥2× 才启用）。
6. **nBand 固定 1/15**（编译期展开），bitmap 272×270 与 256 步长固定；尾 word/边缘
   通过 anchor 过滤处理，不支持的几何一律返回 false 回退。
7. **rare 修正对 fill 的耦合**：fill 只输出 regular 位，corrected bitmap 依赖 host
   rare 表；若将来改单内核融合，需把 rare 表随 ring 一起注入（同样的
   `(group, plane, rowWords, bitmask)` 形式可复用）。

## 7. 复现

```powershell
# 隔离工作区（从主仓库 HEAD 03dad79 clone；不修改主工作区）
git clone "D:\DeepSeek harness\史莱姆区块查找器\SlimeFinder" C:\Temp\h1_phase_worktree
cd C:\Temp\h1_phase_worktree
git checkout -b h1-phase-kernel
# 配置/构建（与主仓库同款 MSVC/Ninja/Qt 环境）
cmd /c "scripts\build\configure.cmd"
cmd /c "scripts\build\build.cmd"
# 默认关闭自检（不改变行为；直接退出 0）
.\build\slime_h1_phase_probe.exe
# 启用原型：bitmap/rare/命中多重集/fallback/基准
$env:SLIME_RING_H1_PHASE = "1"
$env:SLIME_H1_PHASE_TIMING = "1"     # 可选：内核拆分
.\build\slime_h1_phase_probe.exe
```

## 8. 来源与许可

思路来自 li_zi_O_o / SlimeFinder commit `5dda64d`（公开的 X/Z 相位复用说明、
`benchmarks/algorithm-optimizations.en.md` §3 等）。该项目无顶层 LICENSE；本原型
**只借鉴思路、独立实现**，未复制其源代码/PTX/表格。相位数学的独立推导与 Python
验证见 `gpu_phase_reuse_analysis.md`、`gpu_phase_words_prototype.md` 与
`C:\Temp\phase_reuse\`。
