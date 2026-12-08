# v3.16.x H1 全图预筛阶段 B 优化

> 日期：2026-12-08  
> 环境：Ryzen 5 5600 / RX 6750 GRE 10GB，Release 构建

## 1. 结论

全图 Java 环形成绩搜索（K3/预筛档）约 **90% 以上时间**在 GPU 全图预筛
`prescanSeeds()`，不在普通扫描/采样路径。本优化针对 H1 预筛内核的阶段 B：

- 全图 Java 预筛：**96.96 s → 90.31 s**（约 **6.9%**）
- 中等范围 Java 预筛（half=131072）：约 **750 ms → 507 ms**（约 **32%**）
- 种子哈希完全一致：`6ae1aa59d4b05309`（全图 Java）
- Bedrock 种子集合同样一致

全图提升小于中等范围，是因为全图持续 90 s 更受 GPU 时钟/位图填充和阶段 A 限制；
阶段 B 的算术缩减在小范围占比更高。

## 2. H1 阶段 B 原实现

H1 先做阶段 A：对每个 18x18 块算上界，筛出可通过块。阶段 B 对每个通过块展开
4x4=16 个锚点，每个锚点重新做 15x15 窗口计数：

```text
16 锚点 × 15 行 popcount = 240 次 popcount/块
```

相邻锚点的窗口高度重叠，重复计算严重。

## 3. 新实现

对每个通过块、每个 `dx`（0..3）分配一条线程：

1. 一次读取 18 行横向 18-bit 窗口，计算 18 个行 popcount；
2. 前 15 行相加得到 `dz=0` 的窗口计数；
3. 按 `+h[15+dz]-h[dz]` 滑动得到 `dz=1..3`。

```text
16 锚点 × 15 行 = 240 popcount/块
→ 4 dx × 18 行 = 72 popcount/块 + 滑动加法
```

命中语义、坐标、计数均不变。

## 4. 基准

命令：

```powershell
$env:SLIME_PRESCAN_BENCH=1
.uild\slime_ocl_probe.exe
```

结果：

```text
[PRESCAN] Java half=131072 area=68720001025 ok=1 seeds=4000 hash=4fa6f4d964112ec7 507.6 ms
[PRESCAN] Bedrock half=65536 area=17180131329 ok=1 seeds=4000 hash=eb2442d35b6ff445 9373 ms
```

全图：

```text
$env:SLIME_PRESCAN_HALF=1875000
[PRESCAN] Java half=1875000 area=14062507500001 ok=1 seeds=4000 hash=6ae1aa59d4b05309 90309.8 ms
```

旧实现同一全图：约 `96.96 s`，同样哈希。

## 5. 正确性

```text
k3_prescan_parity_probe：GPU 预筛 vs 缓存预筛，逐种子一致 ✔
slime_ocl_probe：PASS
slime_tests --unit：全部通过
GUI offscreen（GPU 关/开）：[UI315] ALL PASS
reference：91/91
run_all_tests -SkipGui：全部通过
```

## 6. 后续方向

全图剩余主要耗时：

- H1 阶段 A：每个 18x18 块上界计算；
- H1 位图填充；
- 全图预筛的持续 GPU 时钟/带宽限制。

阶段 B 已从 240 popcount/块降到 72；下一步若继续压全图，需要优化阶段 A 的
18x18 滑窗上界，而不是采样或普通扫描。
