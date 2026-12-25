# GPU 全图搜索“变慢 10 多秒”排查（2026-12-25）

状态：**已定位并修复，随 v3.18.4.0 Pre-release 测试版发布**。结论：GPU H1 预筛内核没有回归；全图总耗时增加来自 `cb0c5fb`（v3.18.3.0）新增的 CPU 后处理——50 个候选逐个做全量投影“可刷怪面积”实算。已将该后处理按候选 OpenMP 并行。

## 现场数据

`dist/SlimeFinderQML/timing_samples.tsv` 中用户两次全图环形样本（2026-12-25 12:39、12:43，v3.18.3.0，Java，GPU，k3，target=10，全图 3,750,001² 区块）：

| 时间 | 总耗时 | refineMs |
|---|---:|---:|
| 12:39:20 | 54.039 s | 344.7 ms |
| 12:43:00 | 59.713 s | 431.2 ms |

用相同设置（seed52、全图 ±30,000,000 方块、k3/平衡档、target10、GPU 开）重跑 GUI，完整日志：

```text
[环形] 权重网格 916x916 格（1:65536 预取）
[环形] AFK 联合精修 (x,z,H ±16)：12/12 个候选
[环形] 建议挂机高度：50/50 个候选，363.6 ms
[环形] 可刷怪面积（24 点距 + 2.08^3 碰撞，投影实算）：50/50 个候选，5897.3 ms
[环形] 严格 1 格重算完成：10 个候选（最优 14152 格 / 权重 13894）
[耗时拟合] 记录样本（环形）：54.1 s
[环形] 搜索完成：候选=10 最优=(-1713465,22521162) 覆盖=14152 格 用时=54.084s
```

## GPU H1 本身无回归

`slime_ring_fullmap_bench.exe`，Java 26.3、seed52、±1,875,000 区块、target50、生产阈值 0.20（GUI 的 `pp.minCoverage=0.20`）：

| 版本 | prep | H1 prescan | 总耗时 |
|---|---:|---:|---:|
| 基线 `gpu-h1-verified-47.5s`（4af9e54） | 3.94 s | 44.05 s | 48.01 s |
| 当前（ed4cd4e + 本地改动） | 4.10 s | 44.20 s | 48.31 s |

- 46–48 s 的 H1 相位路径仍是原速，世界生成类型（Default/Large/Single）也不影响预筛（`RING_WORLDGEN=large_biomes` 实测 prep 3.71 s / 总 47.70 s，权重网格不慢）。
- 参考：把基准工具默认阈值改成 18%（不是生产值）会让相位分片单批命中超过 8M，触发对旧 H1 的整段回退（~100 s）；基线的旧二进制在 18% 同样 ~131 s。生产 GUI 的 `minCoverage=20%` 不走该回退。
- 全图 GUI 比基准多出的部分：权重网格 ~4 s + 可用面积后处理 5.9 s + AFK 0.36 s + 严格重算/结果刷新 ~0.1 s。GPU 预筛 ~44 s 没变；后处理才是“+10 秒”的来源。

## 修复

`MainWindowRingMap.inc` 的“可刷怪面积（24 点距 + 2.08^3 碰撞，投影实算）”循环按候选用 OpenMP 并行（`schedule(dynamic,1) reduction(+:evaluated)`）。每个候选/架构/高度只写自己的 `AfkCandidate`，预览构建是纯局部数据；排序与结果口径不变。

修复后同设置重跑：

```text
[环形] 可刷怪面积（...）：50/50 个候选，1017.7 ms
[消耗拟合] 记录样本（环形）：49.2 s
[环形] 搜索完成：候选=10 最优=(-1713465,22521162) 覆盖=14152 格 用时=49.202s
```

- 可用面积后处理 5897 ms → **1018 ms**（约 5.8×，取决于核数）；总耗时 54.1 s → **49.2 s**，结果（最优、覆盖 14152）一致。
- 未改变 GPU H1 算法、阈值、候选集或排序；因此不影响质量与既有审计。

## 复现命令

```powershell
$env:RING_TOP_N='50'; $env:RING_SEED='52'; $env:RING_HALF='1875000'; $env:RING_MIN_DENSITY='20'
.\build\slime_ring_fullmap_bench.exe
```

基线：在 tag `gpu-h1-verified-47.5s` (4af9e54) 的工作树里构建 `slime_ring_fullmap_bench` 后同命令运行。

GUI 全图复现（先设置 26.3 + 默认世界类型，避免覆盖用户 config）：

```powershell
$env:SLIME_QML_AUTOSTART='1'; $env:SLIME_QML_MODE='1'; $env:SLIME_QML_RING_MODE='1'
$env:SLIME_QML_SEED='52'; $env:SLIME_QML_RADIUS='30000000'; $env:SLIME_QML_TARGET='10'
$env:SLIME_QML_GPU_ENABLED='1'
```

（QML `RING_MODE=1` 对应界面“平衡”=k3；`RING_MODE` 是 SegmentedControl 索引，不是旧 Combo 的 data。）
