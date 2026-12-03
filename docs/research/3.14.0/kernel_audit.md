# 3.14.0 GPU 预筛 kernel 审计摘要

本文件保留本轮对 `density_stream` 的静态审计结论与候选原则，供后续继续优化。

## 成本模型（审计时）

- 全图 3,750,001² = 1.40625e13 chunks；
- tile 256×256、g=15、stride 242：哈希 halo 1.119×；
- 阶段估计：哈希约 60%，15×15 窗口约 32%，host/band/回读约 5–8%；
- 历史“纯判定下限约103s”只说明哈希本身有上限；不能靠调 k3 参数降低墙钟。

## 审计出的候选

### R1a 边界/循环 hoist（已实现）

- `lid<strideX` 移出逐行循环；
- `x` 范围只判一次；
- `word/shift` 预计算；
- 去掉 hot loop 内重复的范围比较。

### R1b 行窗口环形缓存（已实现）

- 每行/列一次 popcount，缓存 15 行 uchar；
- LDS 约 +3.84 KB，仍保持可接受占用；
- 实测 half prescan 13.37→12.93 s。

### R1c 分支/提取优化（部分实现）

- 跨 32-bit 字合并是必须的（不是可选优化）；错误实现会让 1590/4000 个 seed 变化；
- branchless 两字提取实测更慢（12.05 vs 11.88 s），已否证；
- 原 `dens_row_win_popcount` 保留为 fallback / 其他 g。

### R2 host/band 开销（未实现，后续）

- 916 个 band 调用；每 band 分配/回读 8M-hit 缓冲，阻塞同步；
- 可做持久 scratch buffer、异步双缓冲、合并 band；
- 审计估计 5–8%，但实测 half 的 `hits read` 差值约 0.6 s，收益应低于估计；
- 若后续把 threshold 降低/命中量大，R2 才更值得。

### R3 anchor 位并行重构（未实现，高风险）

- 4-bit bit-sliced 列计数器 + 打包字节横向滑动，理论可把窗口阶段再降 2–3×；
- 需要重写 LDS 布局/进位逻辑，>3h，且本轮已有更低风险收益。

### R4 tile 几何（已否证）

- 256×256 在 LDS/占用上接近最优；
- tileH 384/512、tileW 512 都变慢；tileH 64→256 是历史真实收益；
- 不再尝试简单改 tile。

### R5 hash 重写（已否证/本轮复核）

- 显式 mul_hi / 32-bit 拼接版本本轮实测慢（12.24 vs 11.13 s half）；
- 4-way unroll、uint4 向量化在历史/内核注释中已否证；
- 保留 ulong LCG 原写法。

## 关键指标

- LDS 原 ~11.5 KB；rowWin +3.84 KB；
- 设备 max workgroup 256（当前机器），local=256；
- 修改 kernel 后必须跑：
  - `slime_kernel_tests.exe`（嵌入源码/校验和/入口签名）
  - `slime_ocl_probe.exe`（GPU/CPU parity）
  - half-map seed 集合逐项对拍
  - full-map quality（center/blocks/weight）
