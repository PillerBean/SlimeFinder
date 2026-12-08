# GPU X/Z 相位复用可行性验证（不是最终实现）

> 状态：独立数学推导 + 原型验证完成；**打包字扫描原语已实装（默认关闭）；H1 streaming 仍待实装**。
> 来源思路：li_zi_O_o / SlimeFinder，commit `5dda64d`，
> `benchmarks/algorithm-optimizations.en.md` §3、`SlimeCpuBitmap.h`、`cuda_x2_z15/java_phase.py`。
> 该项目无顶层 LICENSE；本文件只记录独立推导与原型结果，不复制其代码。
>
> **2026-12-08 更新（门禁 1 已做隔离原型）**：`scan_java_words_phase` 已在隔离分支
> `phase-words` 实现并完成逐字节/CPU 对拍与 A/B，详见
> `gpu_phase_words_prototype.md`。结论：填充 e2e 3.2–6.7×（回读主导，内核约
> 350–560 G chunk/s）；rare 修正有效；同时发现旧内核 rare 重抽路径的状态 bug
> （见该文档 §7；已由主分支 `f29920f` 修复，并补 GPU rare-hit 门禁）。
>
> **2026-12-08 更新（门禁 2 已做隔离原型，仍未接入生产）**：H1 streaming 相位内核
> `dens_h1_phase_fill/stage`（2 x 相位 × 15 z 带、256 步长锚点网格、272×270 bitmap、
> 阶段 A/B + `dens_h1_emit` 语义）已在隔离分支 `h1-phase-kernel` 实现并完成
> 30 平面 bitmap 逐位对拍（vs CPU + 旧内核）、rare 修正门禁、命中多重集对拍与 AMD
> 基准：fill 约 400–463 G plane-chunk/s（fill 约 4.4×），两内核 e2e 约 1.58×；
> host rare 预计算与生产分带调度仍未接入，详见 `h1_phase_streaming_prototype.md`。
>
> **2026-12-08 更新（第二轮：生产分派 + 全图门禁，仍未合并/默认关闭）**：
> `SLIME_RING_H1_PHASE=1` 时 `scanWindowCounts` 可选择相位路径（`h1PhaseScanCounts`，
> hist/outTotal/maxHits/mode0-1/start2x-z/cutoffD2/keepTop/outTruncated 语义一致），
> `GpuScanAdapter::prescanSeeds` 按 2P×15P 小片扫描并复现逐带 topPerBand（避免 4096 行
> 分带的 15× 浪费）；4000 seeds hash 门禁通过：half=131072 `4fa6f4d964112ec7`、
> half=1875000 `6ae1aa59d4b05309`（旧/相位路径一致），全图 e2e **57.45 s vs 旧
> 101.21 s（1.76×）**；默认仍关闭，单内核 ring 融合/厂商 A/B 未做。



## 结论

- 数学成立：`2^17` 步进保持低 17 位并翻转第一抽奇偶；`2^18` 步进保持低 18 位与奇偶。
- 在 AMD RX 6750 GRE（gfx1031）上，独立 OpenCL 原型 fill：
  - 现有 K2 语义 fill：约 163 G chunk/s；
  - 相位复用 2×15=30 平面：约 690 G plane-chunk/s，**4.21×**（8–16 平面已接近饱和）；
  - 位图对拍 30 平面 × 256×256 = 1,966,080 chunk，逐位一致。
- 但现有 H1 tile 只有 256×256、stride 240；相位间距 2^17 是 tile 宽约 512 倍，
  **不能就地塞进现有局部位图**。要吃到收益需做全局 2 相位 × N 带的流式 H1 重构。
- H1 fill 约占内核 82.8%，阶段 A/B 约 17.2%；因此 H1 理论综合上限约 2.7×，
  现实预估 1.7–2.4×。纯 `scan_java_words` 路径（仅 fill 工作）原型 3–4×，风险更低。
- Bedrock 路径无此代数结构，不适用。
- rare rejection 必须单独修正；不能直接用无修正的 parity 捷径产出位图。

## 生产化决策（本阶段）

- **打包字扫描原语已实装**：`scanJavaWordsPhase` / `scan_java_words_phase4/8/15` /
  `slime_phase_words_probe`，默认关闭，逐字节对拍，e2e 3.0–6.9×。
- H1 生产接入仍需新 streaming 内核、host 2P×N 带覆盖、全局 rare 注入与分厂商门禁；
  现有 H1 tile/阶段 A/B 结构无法复用相位位图，估计需要 2–4 周专项开发。
- 因此本阶段**不把相位路径设为生产默认**；字扫描原语可独立用于诊断/后续接入，
  H1 streaming 继续作为专项门禁。

## 下一步门禁

1. ~~独立 `scan_java_words_phase` 内核~~ **已完成（默认关闭，逐字节对拍）**；
2. H1 streaming phase 内核（新内核 + host 覆盖 + rare 注入）；
3. 跨厂商 fill A/B 必须 ≥2× 才进入生产；NVIDIA 预期收益低于 AMD。
