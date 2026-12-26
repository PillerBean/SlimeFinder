# 性能定位与优化思路来源

## 定位

**兼容最广前提下的最强跨厂商查找器。**

- Windows 10/11 x64，单安装包；
- 同一套 OpenCL 路径覆盖 AMD / Intel / NVIDIA；严格 GPU 自检通过后使用 GPU，自检失败才整次使用 CPU（不再按范围/性能自动回退）；
- 不依赖 CUDA；GPU/CPU 结果逐位一致；
- NVIDIA 专用 CUDA 工具在部分全图原始扫描基准上仍可能更快；本项目优先保证跨厂商可用性，并持续缩小差距。

## 已实装

### Java rare rejection 分离

- 优化思路来自于 **li_zi_O_o / SlimeFinder**：
  <https://github.com/OvOliziOvO/slime>
  commit `5dda64d`，`benchmarks/algorithm-optimizations.en.md` §1、`SlimeCpuBitmap.h`、`SlimeCoreGPU.cu`。
- 该仓库无顶层 LICENSE；README 要求基于其算法二次开发时署名作者 **li_zi_O_o** 并附原仓库链接。
- 本项目**没有复制源代码**；独立实现了 GPU rare 精确回退和 host rare-hit 坐标求解器。
- 状态：**已实装**。

## 已验证、待实装

### X/Z 相位复用（打包字原语）

- 优化思路同样来自于 **li_zi_O_o / SlimeFinder**，commit `5dda64d`，算法说明 §3、`SlimeCpuBitmap.h`、`cuda_x2_z15/`。
- **打包字扫描原语已实装（默认关闭）**：2 X 相位 × 4/8/15 Z 带，与旧 `scan_java_words` 逐字节对拍一致；e2e 3.0–6.9×；rare 修正已验证。
- **H1 相位生产分派已实装（默认关闭）**：`scanWindowCounts` / `prescanSeeds` 可走 2P×15P 小批派发；4000 seeds 全图 hash 不变，AMD 全图 101.2 s → 57.5 s（约 1.74–1.76×）。
- 默认策略：AMD 自动启用（覆盖效率不足回退），NVIDIA/Intel 需 `SLIME_RING_H1_PHASE=1`。
- 单内核 18 行 ring 融合实测无额外收益、未合并；NVIDIA/Intel 硬件门禁仍未做。
- 状态：**字扫描原语 + H1 相位生产分派已实装（AMD 默认自动）**。

## 已评估、不采用

- **H1 持久化 workgroup**：来源同上；实测 medium 变慢，不采用。
- **4×4/20×20 上界与角落差分**：来源同上；现有 H1 已是 4×4 + 18×18 精确上界 + 阶段 B，20×20 更松，不采用。
- **CPU SAT + 20-run**：优化思路来自于 **CITYWIDESIGN / SlimeRadar**：
  <https://github.com/CITYWIDESIGN/SlimeRadar>
  commit `4fbd8aa`，`src/cpu_search.c`、`src/slime.h`。该仓库无 LICENSE；本项目未复制代码。
  与我方现有 annulusRows 同构，且不支持加权/3D H 壳，不采用。
- **CPU bitmap 相位复用**：来源 slime；当前 CPU 主路径不是全图精确 bitmap 扫描，不采用。

## NVIDIA 专属

- CUDA Tensor Core MMA、f16x2、cp.async、竖排 PTX/cubin：仅性能对照，不进入跨厂商 OpenCL 路径。

## 说明

本页逐项列出来源；未使用“等等”概括。若未来复制任何第三方代码，需先取得对应作者许可并保留完整许可证文本。

## 社区鸣谢

- **B 站：离殇之枫** —— 补充 / 指导基岩版机制以及优化农场架构。
