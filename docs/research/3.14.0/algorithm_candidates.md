# 3.14.0 环形密度搜索：算法候选与保留原则

本文保留本轮（2026-12-03 23:21 — 2026-12-04 03:21 网络时间）研究与可行性评估中
产生的算法原则。正式集成只采用能在 k3 基准上做到 **耗时或质量任一不劣/更优** 的方案；
未实现的方案保留设计，供后续采用。

## 1. 问题/成本结论

- Java 全图：3,750,001² = 14,062,507,500,001 chunks；
- 当前 k3 生产路径：GPU 方形密度预筛 g=15 + threshold 0.18 + maxSeeds4000，之后
  `plan()` + `k3UpperBoundSeeds` + strict stats；
- 基线实测（本机 Ryzen5 5600 6C/12T + RX6750GRE10GB）：
  total 190,604.1 ms，prescan 188,386.0 ms；
- 结论：k3 过滤层只有约 0.2 s，**必须优化 GPU 预筛**，不是调 k3 参数。

## 2. 本轮已实现并保留

### A. 行窗口环形缓存（row window ring，H3 的可实现版本）

原实现每个 anchor 对每行做两次 popcount（进入行 + 离开行）。新实现：

```text
对每一行 r、每个 anchor 列 x：hc(r,x) = popcount(bitmap 行 r 的 [x,x+14])
densRowWin[r mod g][x] = hc
colSum(x) += hc(r,x) - hc(r-g,x)
当 r>=g-1 时，colSum(x) 即 anchor (x, r-g+1) 的 15x15 计数
```

- 精确性：逐窗口与基线相同；`densRowWin` 用 uchar 存 0..15；
- 收益：每行每列只做一次 popcount（原为两次），窗口阶段减少约一半 popcount；
- 集成：`src/gpu/slime_kernel.cl` 的 `DENS_ROW_WIN=1` 分支，旧实现保留为 fallback。

### B. 边界/提取 hoist

- 把 `if (lid < strideX)` 移出行循环；
- `cx` 范围只判断一次（`xOk`），不再每个 anchor 重复判；
- 预计算 `word/shift`，直接读 `bits[r*DENS_WORDS+word]`；
- 15-bit 窗口跨 32-bit 字时显式合并相邻字（见 §4 的 bug）；
- 收益：half-map prescan 从 12.93 s 降到 11.88 s 量级（叠加 A）。

### C. 快速 mod10 判定

Java slime 判定尾部是 `bits % 10 == 0`，bits ∈ [0,2^31)：

```text
%10==0 ⇔ 偶数且 %5==0
x%5==0 ⇔ x * 0xCCCCCCCD (mod 2^32) <= 0x33333333
（0xCCCCCCCD = 5^{-1} mod 2^32；(2^32-1)/5 = 0x33333333）
```

替换原来的 64 位乘 + q*10；GPU/CPU parity 与 full/half 种子集全部通过。
额外收益：half prescan 11.88 → 11.13 s；full prescan 163.99 → 153.47 s。

### D. 预筛阈值 0.18 → 0.20（质量风险项，已三 seed 验证）

- 机制：15×15 窗口的 count 阈值 41→45；减少命中/回写/宿主排序量；
- 精确性：这不是结果缓存或提前停止；候选生成阈值变化，必须做质量回归；
- 实测（同一 current build，阈值18与20都跑全图；不是拿历史数字硬填）：
  | seed | threshold 0.18 quality | threshold 0.20 quality | 结论 |
  |---|---|---|---|
  | -8180004378910677489 | 14739 / 14598.356 | 14739 / 14598.356 | 完全一致 |
  | 0 | 14387 / 14324.561 | 14387 / 14324.561 | 完全一致 |
  | 12345 | 14742 / 14189.074 | 14742 / 14189.074 | 完全一致 |
- 全图 seed=-818：threshold18 total 154,774.9 ms → threshold20 total 143,839.5 ms（**-7.1%**）；
  相对 3.13.18 baseline 190,604.1 ms 为 **-24.5%**；
- 风险：候选集缩小；目前只验证 3 个 k3 基准 seed，后续应在更多 seed / 小范围回归；
- 生产集成：`MainWindowRingMap.inc` 两处 `pp.minDensity = 0.20`；bench 仍可用环境变量覆盖。

## 3. 未实现但保留的算法（后续采用）

### H1 认证式两级预筛（certified hierarchical prescan）

- 思想：把 anchor 按 4×4 分成 block；对每个 block 用 18×18 chunk 的 superset sum U 做上界；
  U < threshold 则整个 block 的 16 个 anchor 都可安全跳过；否则再算 16 个 15×15 精确窗口。
- 精确性：U ≥ max 窗口计数，跳过全部是阈值以下的窗口，因此命中集不变；
- 预测：窗口阶段 popcount 可减少约2–5×，full map约145–155s；需要改 stride 242→240、bandRows3840；
- 风险：LDS/边界对齐、tie 顺序变化；需 seed 多重集对拍。
- 本轮未实现（时间留给了已可验证的 rowWin/hoist/mod10/threshold20）。

### H2 认证式自适应种子丢弃（β_max lemma）

- 效率引理：对中心在 chunk v 的任意 block 位置 c，`C(c) ≤ 256·S(v) + β_max`，β_max=2546；
- 提高发射阈值 T0（如45），只精修 `256·S(v)+βmax > C_best` 的种子；若最终
  `C_best > 256(T0-1)+βmax = 13810`，则结果可证明是**全图全局最优**（比 k3 的 top4000 候选宇宙更强）；
- 预测：190.96→179–183s，且质量 ≥ k3；可与 H1 叠加；
- 风险：认证失败需回退；候选集/高度精修阶段要改；
- 本轮未实现，保留为后续“质量认证 + 速度”方向。

### H4 band 编排/异步回读

- 当前 916 band 调用、每 band 阻塞回读；持久化 scratch buffer、异步双缓冲、合并 band 调用；
- 预测 177–184s；与 H2 共用 host 优化面；本轮未实现。

## 4. 已否证/不采用

| 方向 | 结果 |
|---|---|
| tileH=512 原始/行窗口 | half 慢 3–4%；LDS occupancy 下降 |
| tileH=384 行窗口 | half 13.27s，慢于256的12.93s |
| branchless 两字提取 | half12.05s，慢于分支版11.88s |
| 显式 mul_hi 重写 64 位 LCG | half12.24s，慢于 ulong 版11.13s |
| 粗锚点列 stride 2/4 | 历史否证：分支发散、哈希量未减少，慢3–20% |
| 缓存结果/跨次复用 | 用户明确禁止 |
| 提前停止 | 用户明确禁止 |
| 随机中心采样 | 历史质量约 -28%，不采用 |
| 环形/annulus 全图逐偏移卷积 | 36 offsets≈14h，4h 内不可行 |
| 全图 bitmap/FFT | 内存/带宽不可行 |

## 5. 关键 bug 教训（必须保留）

第一版把 15-bit 窗口错误地假设为永远不跨 32-bit 字：

- `strideX=242` 时 lid=210..241 的 `shift+g>32`，窗口跨相邻字；
- 结果 half 最终候选偶然一致，但 4000 个 prescan 种子中1590个不同；full 质量从14739降到14389；
- 修复为双字合并后 seed set 4000/4000 逐项一致；
- **原则：kernel 变体必须对拍完整 seed 集（坐标+count），不能只看 final RESULT；**
  对阈值变更则必须对拍最终 quality。

## 6. 验收证据索引

- baseline: `D:\DeepSeek harness\MV\work\3.14.0\baseline_fullmap_k3.log`
- fixed rowWin+hoist full: `...\fixed_full.log`（165.3s）
- fast mod10 full: `...\mod10_full.log`（154.8s）
- threshold20 full: `...\thr20_full.log`（143.8s；seed -818）
- threshold20 seed0/12345: `...\thr20_seed0_full.log`、`...\thr20_seed12345_full.log`
- GUI k3 full: `...\gui_full.err.log` / `...\gui_full.summary.log`
- half seed 对拍：`seeds_base_half.csv` vs `seeds_fixed_half.csv` / `seeds_mod10_half.csv`
