# H1 相位复用 Streaming 内核立项计划

> 状态：方案/门禁文档。
> **2026-12-08 更新（第一轮）**：已按本计划第 1–3 步做隔离原型（分支
> `h1-phase-kernel`）：`dens_h1_phase_fill/stage`（2 x 相位 × 15 z 带、256 步长锚点
> 网格、272×270 bitmap、阶段 A/B、rare 由 host `JavaRare` 注入），完成 30 平面
> bitmap 逐位/命中多重集/fallback 门禁与 AMD fill 基准（见
> `h1_phase_streaming_prototype.md` §1–§7）。
> **2026-12-08 更新（第二轮：生产分派接入）**：`SLIME_RING_H1_PHASE=1` 时
> `scanWindowCounts` 可选择相位路径（`h1PhaseScanCounts`：hist/outTotal/maxHits/
> mode0-1/start2x-z/cutoffD2/keepTop/outTruncated 语义一致，2P×15P group 小批派发），
> `GpuScanAdapter::prescanSeeds` 在覆盖几何高效时按 2P×15P 小片扫描并复现逐带
> topPerBand，避免 4096 行分带的 15× 浪费；hash 门禁：half=131072 旧/相位路径均
> `4fa6f4d964112ec7`，half=1875000 旧/相位路径均 `6ae1aa59d4b05309`，全图 e2e
> 57.45 s vs 旧 101.04 s（**1.76×**）。仍未完成：单内核 18 行 ring 融合（当前
> fill/stage 两内核经全局 bitmap 中转）、全图 rare 预计算缓存（当前每小片一次）、
> NVIDIA/Intel A/B、GUI/产品默认启用（仍默认关闭）。详见
> `h1_phase_streaming_prototype.md` §9。
> 思路来源：li_zi_O_o / SlimeFinder，commit `5dda64d`，
> `benchmarks/algorithm-optimizations.en.md` §3、`SlimeCpuBitmap.h`、`cuda_x2_z15/`。
> 无顶层 LICENSE；只借鉴思路，不复制代码。

## 目标

把 H1 全图预筛的 bitmap fill 从“逐 tile K2 fill”改为
“固定 x/z 相位覆盖 + 位图平面 streaming”，以复用 Java LCG 低位计算。

已验证：

- 2^17 步进奇偶互补、2^18 步进低 18 位保持；
- 30 平面 bitmap 逐位一致；
- AMD RX 6750 GRE fill 原型约 4.21×。

## 非目标

- 不改变 H1 输出种子集、阈值、阶段 A/B 语义；
- 不改变 Bedrock 路径；
- 不在 NVIDIA 无收益时强行启用；
- 不能复制 CUDA/Tensor Core 代码。

## 工作分解

1. **覆盖几何**
   - 2P X 相位 × N Z 带；
   - host 生成 base tile 清单，处理区域尾部/越界；
   - 与 `axMin/axMax/azMin/azMax`、`start2x/start2z`、`bucketShift` 对齐。

2. **streaming 内核**
   - 18 行 ring（30 平面）；
   - 每行写入后完成 U 上界所需的 block-column 统计；
   - 阶段 A 门控 + 阶段 B 精确窗口；
   - 保持现有 `dens_h1_emit` 语义。

3. **rare 注入**
   - 使用 `src/core/JavaRare` 的 rare-hit 坐标；
   - 在阶段 A 之前注入稀疏位修正；
   - 构造 rare 用例验证 bitmap/种子集。

4. **门禁**
   - 30 平面 bitmap 逐位一致；
   - H1 命中多重集一致；
   - 全图 4000 种子 SHA256 一致；
   - `slime_tests --unit`、`slime_ocl_probe`、reference、GUI 自检；
   - AMD/Intel/NVIDIA fill A/B：目标厂商 ≥2× 才启用。

## 风险

- LDS 27–35KB，可能从 4 WG/CU 降到 2；
- 寄存器压力；
- 尾部覆盖 bug；
- NVIDIA INT32 吞吐更高，收益可能仅 1.5–2.5×；
- 需要 2–4 周专项开发，不能在本轮安全落地。

## 决策

本阶段只完成方案与门禁；未编写生产内核。若正式立项，按本计划逐项实现。
