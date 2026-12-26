# 严格 GPU / CPU 单后端：实施进展记录（2026-12-26）

状态：**实现中**（分支 `feat/strict-backend`，基线 tag `checkpoint/strict-backend-base` = `4190d02`）。
方案与用户确认：[strict_gpu_cpu_backend_plan.md](../planning/strict_gpu_cpu_backend_plan.md)。
不发布 Release；本地构建/测试与本地包刷新另行执行。

## 1. 已落地（按提交）

| 提交/分支 | 内容 |
|---|---|
| `682baca` | 严格后端接口：`GpuScan::selfCheck/isGpuDevice`、`MultiFarmOptions/AfkPlanOptions::gpuRequired` |
| `35a27ce` | GUI 接入真实自检（启动/启用异步+同步）、GPU 模式严格标志、错误不再承诺回退 |
| `ab2700e` (`feat/strict-selftest`) | 拒绝 OpenCL CPU 设备；24 内核清单；真实 parity 自检（扫描/字/相位/window_scores/topK/sample ring/weighted sample/annulus/pattern/density/H1/phase/packed；biome_weights_grid 由 biome 分支追加）；分配探针；发现并修复 bedrock word 尾 word bug、H1 packed 内核名 bug |
| `c036e19` (`feat/strict-pattern`) | `SlimeEngine` 严格模式：预检不可绕过；图案不再受 AMD/≤32/缓存/构建/`SLIME_GPU_PATTERN` 限制（>32 拆片，40×40 验证）；命中上限 GPU dense/分片恢复；扫描/构建 word→byte 静默降级移除；无 CPU 回退 |
| `e409886` (`feat/strict-mf-exact`) | 多农场精确严格：顶层预检；位图/窗口表/候选池强制 GPU；移除 400k 位置/6M 条目门（跨 ring batch）；低显存位图行带/窗口表 2D tile；严格跳过 CPU frame/RMQ；失败 `strict GPU mode: <stage> failed: ...` 无 CPU 计算；禁用 `SLIME_MULTI_NO_GPU_TOPK`/`SLIME_MULTI_PRUNE` 对严格路径影响 |
| `842570d` (`feat/strict-fast`) | 快速全图严格：入口预检；位图失败/表失败/局部 tile 失败即失败；高分表按 nz/x 带 chunk + 低显存缩表；局部模式逐位置 GPU tile/权重/得分表；无 CPU 权重/bitmap/prefix 回退；初始解走 GPU tile；预算/取消仍返回当前最优（非回退） |
| `3a76d4a` (`feat/strict-ring`) | 环形严格：预检/严格标志；严格禁用 seed cache/CPU prescan/随机采样回退；加权小块/非加权 annulus；加权前缀 `annulusCoverage`；scatter/采样 `sampleRingScores`；指标/计时/遥测如实反映 GPU/CPU 阶段 |
| `3c927d5`, `005197f` (`feat/strict-ring-weighted`) | 新增 `sample_ring_scores_weighted` 内核（+0.5 block centre 几何、逐区块权重、越界默认 1000，Java/Bedrock）；严格加权 streaming/大范围可用；GPU refine/polish（256 子偏移）与 k3 upper-bound 过滤（36 偏移）；范围 200 实测与 CPU 逐位一致 |
| `6fc0863`, `b0bfc96` (`feat/strict-biome`) | 独立原型：Java 1.18+ 群系 GPU 采样（57/57、87,888 样本 0 mismatch，2.67M benchmark 0 mismatch）；可行性报告 + 原始证据 + tools |
| `55d6cf2` (`feat/strict-biome-prod`) | 生产化 GPU 群系权重：`GpuBiomeWeight.h`、`GpuBiome.cpp`、`biome_kernel.cl`（独立 program，cubiomes 噪声/spline/btree 打包 + 1e9 定点 LUT）；`GpuScan::chunkWeights`；自检强制 `cl_khr_fp64` + 7×535 样本 parity；exact/fast GPU 权重网格/分块；GUI 传 worldGen/weightY；`gpuWeightUsed/gpuWeightCells` |
| `a94d9db`, `a86f442`, `3bd0956` | 失败路径如实镜像 GPU 诊断 + 严格失败结果文案；测试/生物群系文件审计清理；报告 GPU 权重行 + probe `weight/weight_cells` |
| `a3bca38`, `2a639df`, `6f74e96`, `9fc8f4a` (`feat/strict-fast-local`) | 新增 `fast_eval_positions` 内核（每位置 32 workgroup：抽样候选 top-poolN + 2 轮局域交换 + 子格前缀容斥并集评分；全整数确定性）；`FastEvalRequest/fastEvalPositions` API + selfCheck + 严格 global fast 路径接入；fast 全局模式 CPU 候选/掩码/局域搜索/并集评分全部移除 |

> 注：分支上的提交顺序/哈希以 `git log --oneline` 为准；worktrees 保留在 `C:\Temp\sf_wt_*`，
> 每个工作流均可单独回滚。

## 2. 当前真实 GPU 证据（本机 AMD RX 6750 GRE 10GB, OpenCL 2.0）

- `build\slime_gpu_selftest.exe --require-gpu`：ALL PASS（24 必需内核 + fp64 + parity + 分配；自检约 0.5 s 量级）。
- `build\slime_kernel_tests.exe --correct-only --require-gpu`：PASS。
- `build\slime_tests.exe --unit`：ALL PASS（含 group 50 严格后端 fake/真实 GPU 用例）。
- `SlimeFinder.exe` `SLIME_UI315_GPU=1`（真实 GPU）：`UI315 ALL PASS`、`UI315 FAIL=0`；self-check PASS；
  多农场精确 GPU-on 实际 `gpuUsed/gpuScoreUsed/gpuTopKUsed` 全 1。
- QML state matrix：ALL PASS（multi_cancel / multi_complete）。
- `multi_farm_biome_gpu_probe`：PASS 0 failures（exact/fast 权重 parity、CPU 权重/slime 回调 0）。
- **多人精确默认**（half128/scatter64/K4，seed114514）：
  - GPU 位图 + GPU 群系权重 74529 格 + GPU 窗口表 263169 + GPU topK 148225/2371600；
  - `RESULT score=37984.925186` 与 CPU/旧路径一致；日志 `biome weight grid used (..., on GPU)`；
  - probe `total≈593–852ms`（波动）、`cand=19ms`、`gpu_topk≈438–453ms`、`score`(CPU局部/并集)≈381–386ms 线程累计、`tools≈37ms`；`frame=0`（严格不建 CPU RMQ）。
- **多人精确大位置**（half256/scatter32/K4，923521 位置）：GPU topK 分块 923521 位置/14776336 候选，`total≈2.59s`，结果 `38151.964969` 与旧 CPU 一致。
- **多人快速**（half128/scatter64/K4，strict）：真实 GPU 成功（`gpu=1,gpu_score=1,strict=1`），GPU 权重/位图/窗口表/局部 tile；`total≈4.1s`，剩余 CPU `cand/score` 仍占主导（局部/并集/工具人）。
- **多人快速 + GPU fast_eval**（fast-local 之后，half128/scatter64/K4，1.21.3 seed42）：profile `total` 由 4.13s → **1.56s / 1.72s**（两跑）；`cand/masks/score` 线程累计由 22.1s/4.9s/17.6s → **0**；`fast_eval≈1.17–1.40s`、`merge≈0.27–0.32s`；结果与 CPU baseline **逐位一致**；相对 CPU 12.5–18.8s 约 7–12×。剩余：local(full-map) 模式仍用旧 CPU `evaluateFastPosition`（内核支持但未接线）、host 一次前缀、merge/`buildTools`、K>8/poolN>32 legacy。
- **环形**：范围20 strict weighted GPU（annulus 513 次）结果与 CPU 逐位一致；范围200 现在 GPU weighted streaming + GPU refine 成功（`(-1610,-831) 9965/9251.455231`，513 次 weighted sample），不再因缺 weighted 内核失败；范围1000 prescan seed + GPU k3/refine 结果一致。
- **图案/扫描**：真实 GPU 40×40 拆片/命中上限 dense/分片、GPU build parity 在 `slime_tests --unit` group50 中通过。

## 3. 目前仍非 GPU 的环节 / 已知边界（诚实披露）

> 用户要求“全部 GPU 化”；以下为当前仍由 CPU 执行或尚不支持的点（后续工作流正在继续尝试，
> 最终交付以最新提交与总结为准）。

### 3.1 多人精确档

- 已 GPU：位图、群系权重、窗口得分、候选 topK、剪枝所需上界的数据来自 GPU 表。
- 仍 CPU：`fullCoverPrefix`/`microPrefix` 构建、逐位置局部交换 + 容斥/mask 并集评分、初始解/最终 plan `ScoreMap`、AFK 工具人覆盖、部分 host 校验/拷贝。
- 正在集成（`feat/strict-mf-local`，基于 fast2 合并）：GPU microcell 前缀（`multi_farm_micro_prefix_rows/_cols`）、GPU `multi_farm_local_search`（2 趟贪心 + x-sweep 精确并集）与 poolN≤64/K≤16；实测 local 阶段线程累计 2092ms → 130ms（K=8）/41ms → 5.3ms（K=4）。合并完成后以最终结果为准。
- 尚未支持（严格模式明确失败，无 CPU 回退）：
  - K>8 → `poolN>32`（`multi_farm_top_candidates` local-memory 上限）；
  - scatter 候选 >20000（CPU distance-prefilter 的圆盘最近点语义，现有 GPU topK 只有矩形；尚未实现 GPU distance prefilter）。
- 精确档 `>32M` 区块格仍为输入校验上限（非回退）；用户希望尝试取消，尚未实现。
- 局部搜索/并集/micro 前缀的 GPU 化工作流（`feat/strict-mf-local`）合并完成后，精确档剩余 CPU 将缩小为 fullCoverPrefix/剪枝/初始解/最终 ScoreMap+tools 等；以合并后结果为准。

### 3.2 多人快速全图档

- 已 GPU：位图（全局/局部 tile）、群系权重（全局栅格 + 局部/初始/稠密 tile）、窗口得分表（分块/低显存分片）、候选窗口评分（GPU 表）、初始解 GPU tile、无 CPU 权重/slime 回退。
- 仍 CPU：候选 stride 抽样/排序、局部交换 + 并集评分、`buildScoreMap`、工具人/AFK 覆盖、细化/合并/进度；全局/局部路径选择仍按 CPU 成本模型（两条路径均已 GPU 可跑，选择不再造成 CPU 回退）。
- 预期下一步：GPU 局部搜索/并集内核（若时间允许）；否则以上为剩余 CPU 阶段。

### 3.3 单人环形

- 已 GPU：预筛（`prescanSeeds`）、加权/非加权 exact coverage（annulus）、weighted streaming/sampling、scatter sampling、refine/polish、k3 upper-bound、biome 权重（Java 1.18+ 通过 `chunkWeights` 可复用，环形接线仍在后续）。
- 仍 CPU：高度细化/高度种子、严格 1 格统计 `measureStrictForCandidates`、投影/AFK 联合精修/Bedrock 分层、环形权重网格构造/占用前缀（annulus 的 CPU prefix）、k3 `w` 表、GPU-refine 元数据、seed cache 读写。
- 尝试分支 `feat/strict-ring-height`（未合并）：实现并自检了 `ring_biome_weight_windows` / `ring_strict_stats` / `ring_slime_chunks_batch` / `ring_blocks_batch` / `ring_height_eval_batch` / `ring_height_profile_batch`，range200 的 strict stats/height 与 CPU 基本一致、height 约 7×；但 **range20 的最终 x 出现 -136 vs CPU -135 的 tie 排序偏差**（1e9 定点权重→浮点量化造成近并列候选顺序变化），未达到逐位 parity，故未合并到主线；需要双精度权重或 tolerant ordering 后再评估。因此当前主线环形的高度/严格统计仍为 CPU。
- **旧版加权环形（Java 1.0–1.17.1）**：群系图层（cubiomes layers）未 GPU 化；当前仅 Java 1.18+ 权重内核；旧版加权仍未解决。
- 环形粗权重网格 `gs>64` 的既有 CPU 口径 bug（`BiomeMap::genAreaAtY` 把非 {1,4,16,64} 的 scale 静默改成 4，而 `MainWindowRingMap.inc` 按 gs 索引）仍存在；GPU kernel 复刻该 clamp。接入 ring GPU 权重前需先修 CPU 口径/平台约定。
- 预筛 band 8M 命中上限仍可能触发 adapter 提阈值/跳 band（非后端回退，但会影响质量/完整性；待加 truncated 标志/分块）。

### 3.4 图案 / 扫描 / 构建

- 严格模式已无 CPU 计算回退：图案 GPU（含 >32 拆片、命中上限 GPU 分片/dense 恢复）、扫描/构建 GPU（word→byte 降级在严格模式移除）。
- 仍 CPU：host 的 variant/piece 准备、命中 merge/TopN、cache 写入、进度；完整缓存覆盖的语义跳过；`estimateSearch` 严格模式返回 unavailable（不采样 CPU）。
- H1/H1-phase 的 CPU rare-hit 预处理、host top-K/排序仍在（扫描大范围 H1 路径）。

### 3.5 其它

- 精确档局部/快速档局部与环形残余仍在后续工作流尝试中；若无法在本次完成，将在最终总结列出所需内核/原因。
- 非严格（旧探针/旧测试默认 `gpuRequired=false`）仍保留历史 CPU 回退行为；GUI 生产入口在 GPU 自检通过后一律 `gpuRequired=true`。
- CPU 模式无自动 GPU 计算；显式「检测一次」/启用流程才会触碰 OpenCL；PDH GPU 利用率监控非计算。
