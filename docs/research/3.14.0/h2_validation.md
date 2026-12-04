# H2 β_max 认证式种子丢弃：实现与交叉验证（初版）

实验分支：`flow-314-h1h2`（从 `a7d7065` 切出，未发布）
实现位置：
- `src/core/SlimeEngine.h`：新增 `GpuScan::prescanDensityHits` 研究接口（返回全部阈值命中）
- `src/gpu/GpuScanAdapter.cpp`：H2 全命中实现（无 per-band topK/seed cap）
- `src/core/AfkPlanner.h/.cpp`：`refineAllSeedCandidates`
- `tools/bench/ring_fullmap_bench.cpp`：`RING_H2=1` 认证探针

## 算法

对中心 c 所在 chunk v，覆盖率
`C(c) ≤ 256·S(v) + β_max`，β_max=2546（inner24/outer128，block-level）。

1. GPU 预筛发射所有 `S(v) ≥ T` 的窗口；
2. 用 top4000 窗口得到初始下界 `C_best`；
3. 只精修 `256·S(v)+β_max > C_best` 的候选；
4. 若最终 `C_best > 256·(T−1)+β_max`，则 `C_best` 是**全图 block-count 全局最优**。

本轮取 `T=48`（225 格窗口，48/225≈0.2133），bound=`256·47+2546=14,578`。

## 全图实测

`seed=-8180004378910677489`，全图 ±1,875,000，无缓存、无提前停止：

```text
H2 start ... T=48 beta=2546
H2 scan hits=6705893 scan_ms=146710.4
H2 base best_blocks=14739 cx=17415252 cz=28556491 ms=9.5
H2 selected=6705893
H2 RESULT cert=1 strict_blocks=14739 strict_weight=14598.356105
             cert_bound=14578 scan_ms=146710.4 plan_ms=11195.3 total_ms=159702.6
```

- **cert=1**：14739 > 14578；
- 最终中心与 k3 完全一致：`(17415252,28556491)`，blocks14739，weight14598.356105；
- 总耗时 **159.7 s**，比当前 3.14 生产化 143.6 s 慢约16 s；比 3.13.18 k3 190.6 s 快约31 s；
- H2 的价值是**质量认证**，不是本轮最快方案。

## 半图实测

`RING_HALF=500000`：

```text
H2 scan hits=479576 scan_ms=10330.7
H2 base best_blocks=13890
H2 selected=479576
H2 RESULT cert=0 final_blocks=13890 cx=1904526 cz=-5297191 total_ms=12313.7
```

- 半图 `C_best=13890 ≤ cert_bound14578`，**不能认证**（符合预期；认证阈值只对全图有效）；
- 半图最终中心/quality 与 baseline 一致。

## 结论与限制

- H2 在本 seed 上证明：k3 的14739 blocks 是**全图 block-count 最优**，不是只在 top4000 候选宇宙里最优；
- H2 的 `S≥48` 候选共6.7M，仍需全部精修；因此耗时比当前阈值0.20 prescan 慢；
- H2 认证的是 block-count 指标；weighted quality 用同一中心 `measureStrictForCandidates` 验证为14598.356105；严格 weighted 认证需要把 β filter 改成 weighted C（后续可做）；
- H2 代码是研究探针，尚未作为 GUI 生产路径；`RING_H2=1` 只在 bench 中启用。
