# 定位、来源与优化思路收口记录（v3.16.x）

## 产品定位

**兼容最广前提下的最强跨厂商查找器。**

- Windows 10/11 x64 单安装包；
- 同一套 OpenCL 路径覆盖 AMD / Intel / NVIDIA，CPU 自动回退；
- 无 CUDA 依赖，GPU/CPU 逐位一致；
- NVIDIA 专用 CUDA 工具在部分原始扫描基准上仍可能更快；本项目优先跨厂商可用性并持续缩小差距。

公开位置：

- README 中文 / English / 繁體中文；
- 程序「帮助 → 鸣谢」；
- GitHub Wiki：`Optimization-Sources`。

## 逐项状态

| 优化思路 | 来源 | 状态 | 证据 |
|---|---|---|---|
| Java rare rejection 分离 | li_zi_O_o / SlimeFinder, commit 5dda64d, 算法说明 §1 | **已实装** | GPU `java_mod10_from_lcg` + host `JavaRare` 求解器；rare chunk/rare-hit 对拍；单测组47 |
| X/Z 相位复用 | 同上, §3, `SlimeCpuBitmap.h`, `cuda_x2_z15/` | **打包字原语 + H1 fill/stage 原型已实装（默认关闭）** | 字扫描逐字节对拍/e2e 3.0–6.9×；H1 30 平面/ rare/命中多重集逐位一致，H1 同锚点 e2e 1.49–1.98×；生产分派待接入 |
| H1 持久化 workgroup | 同上 | 已评估，不采用 | medium 实测变慢；已撤回 |
| 4×4/20×20 上界与角落差分 | 同上, §2 | 已评估，不采用 | 现有 H1 已是 4×4 + 18×18 精确上界 + 阶段 B；20×20 更松 |
| CPU SAT + 20-run | CITYWIDESIGN / SlimeRadar, commit 4fbd8aa, `cpu_search.c`/`slime.h` | 已评估，不采用 | 与现有 annulusRows 同构；不支持加权/3D H 壳 |
| CPU bitmap 相位复用 | slime | 已评估，当前产品不采用 | CPU 主路径不是全图精确 bitmap 扫描 |
| NVIDIA 专属 Tensor Core/f16x2/cp.async | slime | 不采用 | 仅性能对照，不进入跨厂商 OpenCL |

没有复制任何第三方源代码。li_zi_O_o / SlimeFinder 无顶层 LICENSE，README 要求算法二次开发署名；SlimeRadar 无 LICENSE；本项目只借鉴公开思路、独立实现。

## 关键正确性修复

相位原型在独立验证时发现旧 `java_hit_incr()` 的 rare 重抽状态缺少 `cross << 32`：

```text
next48 = a + (cross << 32)  (mod 2^48)
```

已在主分支修复（commit `f29920f`），覆盖 `scan_java_words` / `density_stream` / H1 fill，并新增 GPU rare-hit 门禁：

- seed=42 (45652,33255)：CPU=1，修复后 GPU=1；
- seed=42 (28863,35516)：同样；
- (188386,19454) rare 非命中仍为0。

## 验证矩阵

```text
slime_tests --unit：全部通过
k3_prescan_parity_probe：全部一致
reference：91/91
slime_ocl_probe：PASS（含 rare/rare-hit）
slime_phase_words_probe：默认/启用 PASS
GUI offscreen（GPU 关/开）：[UI315] ALL PASS
run_all_tests -SkipGui：通过
全图 H1 4000 种子哈希：6ae1aa59d4b05309（未变）
```

## 未纳入本阶段的后续项

H1 streaming 相位内核已交付两内核原型（`dens_h1_phase_fill/stage`，默认关闭，见 `h1_phase_streaming_prototype.md`）；生产分派、单内核 ring 融合、4000 种子全图门禁仍未完成。
