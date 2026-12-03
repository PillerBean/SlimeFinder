# 3.14.0 研究留痕日志

网络时间起点：2026-12-03T23:21:04+08:00
网络时间截止：2026-12-04T03:21:04+08:00
分支：`flow-314-ring-density`（base `flow-integration` 613e8cc）
工作区：`D:\DeepSeek harness\史莱姆区块查找器\SlimeFinder\.agents\worktrees\flow-314-ring-density`

## 2026-12-03 23:2x 环境与基线准备

- 创建独立 worktree，避免污染 3.13.18 发布分支。
- 确认基准机：Ryzen 5 5600 6C/12T + RX 6750 GRE 10GB（历史文档与现场 `slime_ocl_probe` 一致）。
- 构建命令（MSVC 14.51 + Ninja + Qt6.11.2）：
  ```text
  cmake -G Ninja -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/Qt/6.11.2/msvc2022_64
  cmake --build build --target slime_ring_fullmap_bench slime_ocl_probe
  ```
- 基线启动（后台）：
  ```text
  RING_SEED=-8180004378910677489
  RING_TOP_N=1
  RING_MAX_SEEDS=4000
  RING_GRID=15
  RING_MIN_DENSITY=18
  RING_MIN_SEP=16
  RING_PLAN_SEEDS=4000
  build\slime_ring_fullmap_bench.exe
  ```
  输出：`D:\DeepSeek harness\MV\work\3.14.0\baseline_fullmap_k3.log`
- 目的：获得本轮真实 k3 基准（时间 + 最终 quality），不依赖历史文档数字。

## 状态

- 可行性评估：`docs/research/3.14.0/feasibility.md`（已写）
- 当前阶段：等待基线；同时审计 kernel/host 与候选优化。

## 2026-12-03 23:30–23:50 tile / row-window / hoisting A/B

环境固定：
- seed=-8180004378910677489, topN=1, grid=15, minDensity=18(%), minSep=16, planSeeds=4000
- half map ±500,000（bench `RING_HALF` 本地钩子）；quality 基准运行 13890 / 13686.609 / 27.968904

结果（prescan_ms）：
| 变体 | half prescan | 结论 |
|---|---:|---|
| tileH=256 原始 | 13366.4 | 基线 |
| tileH=512 原始 | 13803.6 | 慢 3.3%，否证 |
| tileH=256 + rowWin（每行一次 popcount） | 12928.3 / 12930.6 / 12949.0 | -3.3%，保留候选 |
| tileH=512 + rowWin | 13539.1 | 慢，否证 |
| tileH=384 + rowWin | 13272.0 | 慢于 H256，否证 |
| H256 + rowWin + 边界/提取 hoist（第一版） | 11044–11074 | 速度 -17%，但 full-map 质量变了（14739→14389），判定为 bug |
| 修复跨 32-bit 字提取后 | 11882.2 | 种子集合与基线 4000/4000 逐项相同，保留 |

关键 bug 与修复：
- 第一版错误假设 `strideX=242` 时 `shift+g≤32` 恒成立；实际 lid=210..241 有 shift≥18，15 宽窗口跨两个 32-bit word，导致这些列的窗口计数缺失/错误。
- 结果：half-map 最终候选碰巧仍相同，但 4000 个 prescan 种子中 1590 个不同；full-map 最终质量降到 14389，证明局部质量一致不能代替种子集一致性检查。
- 修复：恢复相邻两字合并分支；修复后 half-map seed 集合与基线完全相同（4000/4000，计数逐项一致）。
- 结论：后续所有 kernel 变体必须用 **seed 集合逐项对拍**，不能只看 final RESULT。

## 2026-12-03 23:50 fixed full-map run

启动 fixed 全图运行，输出 `fixed_full.log`；验收标准：
- `blocks=14739`, `weight=14598.356`, center=(17415252,28556491)
- prescan 时间应显著低于 188386.0 ms

## 2026-12-03 23:52–00:02 保留优化 1：行窗口环形缓存 + 边界/提取 hoist + 快速 mod10

最终固定版本（当前源码）：
1. `DENS_ROW_WIN`：每行每列只做一次 15-bit 横向 popcount，g=15 行环形缓存 `uchar densRowWin[15][256]`，滑动时 +新行-旧行。
2. hoist：`if (lid<strideX)` 移出逐行循环；`cx` 范围只判一次；去掉逐行 `cx/cz` 双范围比较；`word/shift` 预计算。
3. `mod10_is_zero` 快速判定：`bits` 为偶数且 `bits*0xCCCCCCCD (mod 2^32) <= 0x33333333` ⇔ 被10整除；替换原 64 位乘 + q*10。
4. 保留跨 32-bit 字合并分支（不 branchless；branchless 实测慢 1.4%）。

半图（±500,000）：
- baseline prescan 13,366.4 ms
- fixed prescan 11,882.2 ms（-11.1%）
- mod10 fast prescan 11,125.4 ms（-16.8%）
- seed set 4000/4000 与 baseline 逐项一致（坐标 + count）
- `slime_ocl_probe` GPU/CPU parity 全 PASS

全图（seed=-8180004378910677489，无缓存，无 early stop）：
- baseline: total 190,604.1 ms / prescan 188,386.0 ms / center (17415252,28556491) / blocks 14739 / weight 14598.356
- fixed full: total 165,322.0 ms / prescan 163,993.5 ms / quality 14739 / 14598.356
- mod10 full: total **154,774.9 ms** / prescan **153,474.6 ms** / quality **14739 / 14598.356** / center 一致
- 结论：**-18.8% 全图耗时，质量逐字段一致**；保留为 3.14.0 内部优化候选。

错误记录（已修复）：
- 第一版把 15-bit 全部按单字提取，忽略 `shift+g>32` 的 lid=210..241，half 最终候选偶然一致但 1590 个种子不同、full 质量降到14389；修复为双字合并后 seed set 完全一致。该教训强制所有 kernel 变体 seed 集对拍。

当前保留参数：tileH=256, rowWin, hoist, fast mod10；不改缓存/提前停止/阈值/种子数。

## 2026-12-04 00:00–00:05 预筛阈值 A/B（质量风险项）

固定当前 kernel 优化（rowWin+hoist+mod10），仅改变 `RING_MIN_DENSITY`（整数百分比；18=0.18）：

| 阈值 | half prescan | half seeds | half quality | full prescan | full quality |
|---:|---:|---:|---|---:|---|
| 18 | 11125.4 ms | 4000 | 13890/13686.609 | 153474.6 ms | 14739/14598.356 |
| 20 | 10280.3 ms | 4000 | 13890/13686.609 | **142398.6 ms** | **14739/14598.356** |
| 25 | 10160.4 ms | 43 | 13890/13686.609 | 未跑 | 未跑 |

- 阈值20：全图 total **143,839.5 ms**，相对 baseline190,604.1 ms **-24.5%**；最终 center/blocks/weight 与 baseline 完全一致；
- 阈值25：half 种子只剩43个，时间收益相对20很小，质量风险更大，不优先；
- 说明：阈值提高减少命中/回写/宿主排序量，但属于**候选生成语义变化**，必须用更多 seed 验证质量；不能仅凭 seed=-818 一个点保留。
- 待办：seed=0、seed=12345 全图阈值20 对照；GUI 生产路径同步（MainWindowRingMap 预筛参数）；文档记录质量风险。

## 2026-12-04 00:05–00:25 阈值质量三 seed 验证 + GUI 集成

同一 current build（rowWin+hoist+mod10）全图跑阈值18/20：

| seed | thr18 quality | thr20 quality | thr18 total | thr20 total |
|---|---|---|---|---|
| -8180004378910677489 | 14739 / 14598.356 | 14739 / 14598.356 | 154,774.9 ms | 143,839.5 ms |
| 0 | 14387 / 14324.561 | 14387 / 14324.561 | 154,998.6 ms | 144,159.5 ms |
| 12345 | 14742 / 14189.074 | 14742 / 14189.074 | 155,199.8 ms | 143,769.2 ms |

结论：三 seed 的 center/blocks/weight 逐字段一致；阈值20 纯时间收益约 -7%。
生产路径已改：`MainWindowRingMap.inc` 预筛 `minDensity 0.18 → 0.20`（2 处）。
GUI k3 全图探针（build/SlimeFinder.exe，offscreen，GPU）：
- `[环形] 搜索完成：候选=1 最优=(17415252,28556491) 覆盖=14739 用时=148.158s`
- `[PROBE] RESULT blocks=14739 weight=14598.356105`
- `[环形] 预筛来源：GPU（cachePrescanUsed=false seedCache=false）`
- 探针写出的 seed cache：`java_bdd1f5e19af50133.bin` (48,020 B)，证明只写不读、无缓存命中；已保留证据。

时间模型同步：v3.14 内置 k3 Java 预筛公式更新为 C=5.5s, a=1.014e-11（half/full 两点反推；full 预测约148s），单测期望同步。

## 2026-12-04 00:35 最终全图复测（最终 build）

```text
RESULT ok=1 total_ms=143562.1 prep_ms=1303.0 prescan_ms=142246.0 plan_ms=9.6 strict_ms=3.6
       center=(17415252,28556491) blocks=14739 weight=14598.356 pct=29.678450
```

相对 3.13.18 baseline 190604.1 ms：
- total **-24.7%**；
- prescan **-24.5%**；
- quality 逐字段一致。

最终构建状态：audit_corruption CLEAN；kernel self-test ALL PASS；unit 全绿；GUI probe 148.158s、seedCache=false；未 push/未打包/未发布。
