# 第三方优化思路来源与实装状态

> 原则：本项目只借鉴公开的**优化思路**，由本项目独立实现；**不复制源代码**。
> 本文逐项列出仓库、commit、文件/章节、用途和状态，不使用“等等”概括。

## 来源 A：li_zi_O_o / SlimeFinder

- 仓库：<https://github.com/OvOliziOvO/slime>
- 引用 commit：`5dda64d09127fbf0f7d091f185d8345ad0d267a8`
- 协议状态：该 commit 没有顶层 LICENSE；README 的 “Attribution & Citation” 要求
  转载/移植代码或基于算法二次开发时署名 **li_zi_O_o** 并附原仓库链接。
  本项目不复制其代码；若未来复制代码，需先取得作者明确许可。
- README：<https://github.com/OvOliziOvO/slime/blob/5dda64d09127fbf0f7d091f185d8345ad0d267a8/README.md>
- 优化说明：<https://github.com/OvOliziOvO/slime/blob/5dda64d09127fbf0f7d091f185d8345ad0d267a8/benchmarks/algorithm-optimizations.en.md>

### A1. Java 稀有拒绝采样分离（rare rejection）

- 来源位置：
  - `benchmarks/algorithm-optimizations.en.md` §1
  - `SlimeCpuBitmap.h` 的 `RejectedDraws` / `redraw_centers`
  - `SlimeCoreGPU.cu` 中 `is_slime_fast_math*` 的 rare 冷路径
- 采用内容：将 `nextInt(10)` 的极稀有 `bits >= 2147483640` 状态移出常规
  magic-division 路径，单独执行精确重抽；常规路径保持无分支。
- 本项目状态：**已实装**。
  - OpenCL 热点：独立实现 `java_mod10_from_lcg`，覆盖 `scan_java_words` / `java_hit_incr` / H1 bitmap fill；
  - host 侧：独立实现 `src/core/JavaRare.{h,cpp}` 的 rare-hit 坐标求解，供后续相位/流式内核注入修正；
  - 新增 rare chunk 对拍与 rare-hit 求解对拍。
- 未复制其代码、表格或枚举数据。

### A2. H1 持久化 workgroup / grid-stride tile

- 来源位置：`SlimeCoreGPU.cu` 中 `search_slime_*_kernel` 的
  `for (tile = blockIdx.x; tile < total_tiles; tile += gridDim.x)` 持久化 tile 循环。
- 采用内容：让固定数量 workgroup 顺序处理多个 tile，减少 per-tile workgroup 调度开销。
- 本项目状态：**已评估，暂不采用**。实测 half=131072：普通 H1 Java 525 ms / Bedrock 9433 ms；持久化 workgroup（72 groups）Java 673 ms / Bedrock 10627 ms，均变慢；结果哈希一致。已撤回实验代码。

### A3. X/Z 相位复用

- 来源位置：
  - `benchmarks/algorithm-optimizations.en.md` §3
  - `SlimeCpuBitmap.h` 的 `phase_step = 1 << 17`
  - `cuda_x2_z15/java_phase.py`、`folded_tuning.py`
- 采用内容：利用 Java 坐标多项式在 `2^17` / `2^18` 步进下的低位保持与奇偶翻转，
  让一次低位计算服务多个 X 相位/Z 带。
- 本项目状态：**打包字扫描原语与 H1 相位生产分派均已实装（AMD 默认自动）**。
  - 字扫描：`GpuSession::scanJavaWordsPhase`、`scan_java_words_phase4/8/15`、`slime_phase_words_probe`；逐字节一致，e2e 3.0–6.9×；
  - H1：`dens_h1_phase_fill/stage`、`GpuSession::h1PhaseGroups/h1PhaseScanCounts`、生产 `scanWindowCounts`/`prescanSeeds` 分派、`slime_h1_phase_probe`；30 平面 bitmap / rare / hist / keepTop / earlyStop / maxHits 语义逐项一致，**4000 seeds 全图 hash 不变（6ae1aa59d4b05309），e2e 101.2 s → 57.5 s（约 1.74–1.76×）**；
  - 默认策略：**AMD 自动启用**（覆盖效率门禁），NVIDIA/Intel 需 `SLIME_RING_H1_PHASE=1`；单内核 ring 融合无额外收益、未合并；NVIDIA/Intel 硬件门禁未做。详见 `gpu_phase_words_prototype.md`、`h1_phase_streaming_prototype.md`。

### A4. 4×4 中心组 / 20×20 上界 / 角落差分

- 来源位置：
  - `benchmarks/algorithm-optimizations.en.md` §2
  - `SlimeCoreGPU.cu` 的 `group4_row20`、`circle_from_shared_ring`
  - `fused_sparse_v1_*` 系列
- 采用内容：4×4 个候选中心共享滚动上界，先扣外圈/角落后再做精确窗口计数。
- 本项目状态：**已评估，暂不采用**。现有 H1 已经是「4×4 锚点组 + 18×18 精确上界 + 阶段 B 精确窗口」；其 20×20 上界比现有 18×18 更松，若直接替换会增加阶段 B 命中，净收益不确定；重新设计 tile 成本过高。

### A5. CPU 128-bit bitmap / 相位复用

- 来源位置：
  - `benchmarks/algorithm-optimizations.en.md` §6
  - `SlimeCpuBitmap.h`
  - `SlimeCore.cpp`
- 采用内容：AVX2 8-wide 位图生成、128-bit 行位图、`pshufb` 滚动边界、
  `popcnt64` 精确窗口。
- 本项目状态：**已评估，当前产品不采用**。当前 CPU 主路径是快速档采样/高度精修；CPU 全图精确 bitmap 扫描不是产品主路径。若未来新增 CPU 精确全图模式，再按此方向立项；本版不引入第二套 CPU 扫描引擎。

## 来源 B：CITYWIDESIGN / SlimeRadar

- 仓库：<https://github.com/CITYWIDESIGN/SlimeRadar>
- 引用 commit：`4fbd8aa7950e95cd8bb00c60394e1af720de671e`
- 协议状态：该 commit 没有 LICENSE/授权声明；本项目不复制其代码。
  若未来复制代码，需先取得作者明确许可。
- README：<https://github.com/CITYWIDESIGN/SlimeRadar/blob/4fbd8aa7950e95cd8bb00c60394e1af720de671e/README.md>

### B1. CPU SAT + 20 段 donut runs

- 来源位置：
  - `src/cpu_search.c`（512×512 block SAT、20 段 runs、精确差分）
  - `src/slime.h` 的 `sr_build_donut_runs` / `sr_in_donut`
- 采用内容：每个 block 只判定一次区块；候选中心用前缀和差分的 20 段 runs
  得到精确圆内计数；多线程 block 静态划分。
- 本项目状态：**已评估，不采用**。原因：同 mask 下我方 `annulusRows` 的查询次数与 SAT+20-runs 同级；20-runs 只支持 2D 未加权 count，无法表达我方加权/3D H 壳；我方精确档已有界/前缀体系。仅保留其「分段/并行/上界」作为设计参考，不进入产品路径。

### B2. CUDA 列前缀 + 融合判定

- 来源位置：`src/cuda_search.cu` 的
  `xterm_kernel` / `zbase_kernel` / `colprefix_kernel` / `search_kernel`。
- 采用内容：x/z 项预表、逐列前缀和、候选中心用差分取窗口计数。
- 本项目状态：**研究参考，不采用**；CUDA 列前缀只适合 2D 全中心 count，且依赖 CUDA 大缓冲模型，不进入跨厂商 OpenCL 路径。

## 明确不采用（NVIDIA 专属）

以下仅作为性能对照，不进入本项目跨厂商 OpenCL 路径：

- `cuda_x2_z15/vertical_scan.py`：Tensor Core `mma.b1.and.popc`
- `f16x2` 并行阈值过滤
- `cp.async` 双缓冲
- 预编译 PTX/cubin

原因：这些依赖 NVIDIA CUDA/Tensor Core 运行时；本项目的定位是 **OpenCL 跨厂商 + CPU 回退**。
