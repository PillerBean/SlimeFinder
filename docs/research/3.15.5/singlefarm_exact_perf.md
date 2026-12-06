# 3.15.5 单人农场（环形/AFK）科研级精确性能研究：CPU 并行分桶 + GPU 预筛内核指令级优化

- 分支 / 工作区：`singlefarm-research-3155`（base `4f90baa`，v3.15.5 开发版）
- 工作目录：`D:\DeepSeek harness\MV\work\multi-farm\sfresearch3155`
- 日期：2026-12-06
- 结论先行（3 项**质量零损失**的实测优化，全部提交）：
  1. **CPU C1（主结果）**：`AfkPlanner::planChunkCoarse` 的「占用阶段串行合并 + 分列带桶」改为
     **在占用并行阶段按线程直接分桶**（删除整段串行 stripChunks 合并与每区块 2 次运行期 idiv）。
     CPU-only 交错 A/B（各 15 次，min / 中位数）：1000×1000 加权 `plan` **14.1→12.6 ms（-10.6%）/
     15.4→13.1 ms（-14.9%）**；2000×2000 加权 **23.5→18.8 ms（-20.0%）/ 24.3→20.1 ms（-17.3%）**；
     无权重 1000/2000 **-16.3%/-16.5%（min）**；R=192 大半径 **-16.4%/-12.9%（min/中位）**。
     12 个生产/无权重/候选密集/R=192 用例的**全部候选（topN=200，逐字段）SHA256 与优化前逐字节一致**。
  2. **CPU D1（次结果）**：`seedCandidates` 种子路径不再构建粗扫卷积核（代码下沉到真正用它的
     卷积分支）。候选密集档 `plan` min 6.3→6.3 / 中位 7.1→6.7 ms（-5.6%），400 档 -3.3%/-3.1%；
     档位内先构建 4 套 (2k+1)²×16×16 环带核（≈0.3~0.5 ms/次）被完全省掉，输出零变化。
  3. **GPU K1（主结果）**：`slime_kernel.cl` 的 `java_hit_incr`（每个区块的 Java 48 位 LCG 判定）
     做指令级精简：合并两个 XOR 常量、`lcgLo*5` 改「左移+加」、删除一次 64 位 `& mask48`、
     直接把乘积拼成 `>>17` 后的 31 位。H1 默认开启下：四分之一图预筛 **688.1→624.4 ms（-9.26%）**，
     半图（RING_HALF=500000）预筛 **9191.6→8243.3 ms（-10.32%）**；**4000 个预筛种子的
     (cx,cz,count) 序列 SHA256 与优化前完全相同**，最终候选（cx/cz/blocks/weight）逐字段一致；
     `slime_ocl_probe` 10 项 GPU↔CPU 一致性（含 Java 16.8M 区块全量、Bedrock 1.05M 全量）全部 PASS。
- 负结果（已实测/已论证，**未改产品代码**）：GPU 预筛宿主侧「合并 z 带到更大 bandRows」在
  四分之一图可省 ~8.9%，但按实测每次调用 ~1.0 ms 宿主开销外推到半图仅 ~2.6%、全图 ~0.6%，
  低于 5% 门槛且会改变 per-band topPerBand 语义（需额外拆分逻辑），**不采纳**；CPU 卷积核
  零支撑剪枝（R=128 内 24 时 14.9% 零项）理论收益 ~1~2%，**不采纳**；候选密集路径的分配/
  行批量微优化估计 <2%，**不采纳**。详细见 §6。

---

## 1. 问题与判定口径

单人农场（环形）规划 `AfkPlanner::plan` 的 CPU 成本为 **3~38 ms** 量级，而同一搜索的 GPU 预筛
（H1 默认开启，全图 ±1,875,000 区块）是 **~130~145 s** 量级；因此「用户可感知」的瓶颈是 GPU 预筛，
CPU 侧收益主要惠及：纯 CPU/无 GPU 回退、精确档（scanStride=1）、以及禁用 GPU 时的快速/精确搜索。

本轮判定口径（沿用 3.15.3/3.15.4 研究）：

1. **质量必须零损失**：CPU 侧要求同一 `plan` 返回的全部候选（位置/覆盖格数/区块数/覆盖率/重心/
   中心距/排序）逐字段一致；GPU 侧要求同一 seed/参数下预筛 (cx,cz,count) 集合逐位一致、
   最终候选与严格统计逐字段一致。拒绝「质量换速度」。
2. **测量**：同机双二进制交错 A/B（偶数轮 base→new，奇数轮 new→base），CPU 取 15 次
   min 与中位数；GPU 取 5 次（四分之一图）/2 次（半图）min 与中位数。GPU 预筛耗时由
   `slime_ring_fullmap_bench.exe` 的 `RESULT prescan_ms` 统计（复刻 GUI 预筛调用）。
3. **稳定性门槛**：CPU 稳定 >5%（min 与中位数同向）才采纳；GPU 同类。
4. 机器为共享多任务环境（同时段其他 DSH 工作流会跑构建/基准），所有 A/B 均交错执行、
   记录 min/中位数并保留原始值；关键结论只取负载正常窗口（详见 §7、§9）。

## 2. CPU 优化 C1：占用阶段「按线程直接分桶」

### 2.1 现状与热点

`planChunkCoarse` 的粗扫（span ≥ ~633 区块时占 `plan` 的 70~90%）分三段：

1. **占用+权重**（并行，按 32 行 strip）：用 `isSlime/rowSlime` 铺出本带史莱姆区块，收进
   `stripChunks[strip]`；
2. **合并+分桶**（**串行**）：把所有 strip 的区块合并，对每个史莱姆区块算
   `b0/b1 = clamp((cx∓k-ax0)/(stride*colW))`（**运行期除数 ⇒ 硬件 idiv**）再 push 进全局列带桶；
3. **散射**（按列带并行）：每个史莱姆区块把 (2k+1)² 的核权重累加到本列带的锚点分数表。

2000×2000 档史莱姆区块约 **40.7 万个**（斜杠见 §7 计数探针），第 2 段是纯串行、且每区块
2 次运行期整数除法；实测该段占 `plan` 的 10%+（见 §7.1 探针：串行分桶阶段 4.2~5.5 ms@2000）。
其它档位：1000² 约 10.4 万区块、400² 约 1.7 万区块。

### 2.2 优化

把「分桶」搬进第 1 段的并行循环：每个 OpenMP 线程在占用阶段就把自己 strip 的史莱姆区块
直接 push 进**本线程 × 本列带**的独立桶 `threadBuckets[tid*colCount+b]`；删除第 2 段串行合并。
第 3 段散射按 `(线程, 列带)` 桶列表遍历，内部边界过滤与累加公式与旧实现逐字相同。

### 2.3 精确性证明（逐位一致）

1. **参与累加的项一一对应**：归桶公式 `b0/b1` 与旧实现逐字相同；散射内部仍执行旧实现同样的
   边界过滤（`scx±k` 与列带锚点范围、`scz±k` 与 z 带范围），因此每个（区块, 列带）在散射里
   累加的核项与旧实现相同；只是同一列带内**分段顺序**（按线程分块 vs 全局 x 序）不同。
2. **逐位相同**：`sc` 为 `int32` 累加，单项 ≤ 1024（kernSum）×4000（权重千分比）= 4.1e6，
   每格最多 289 项 → 上界 < 2³¹，无溢出；整数加法可交换结合 ⇒ 累加结果逐位相同。
3. **无并发写**：每个（线程, 列带）桶只由该线程写；占用并行区结束的 OpenMP 隐式屏障保证
   散射阶段可见全部桶。`doParallel=false`（oh<64 的小带）时只有线程 0，行为等价。
4. **下游只依赖 `sc` 值**：命中表按 jz/jx 升序收集，`partial_sort`（score 降序、cx/cz 升序的
   全序比较器）→ 精修 → 抛光 → `pickSpread` 的输入完全一致 ⇒ 最终候选与排序逐位相同。

第 1 条由 §5 的 12 个全输出 SHA256 差分（逐字节一致）与新增单元测试 44 用例（stride=1 稠密
分支、3000×3000 两 z 带）验证；第 3 条由「同参数连跑两次逐字段一致」的确定性断言覆盖。

### 2.4 实测（CPU-only，`--bench-ring`，双二进制交错，各 15 次）

单位 ms，`plan` 阶段（min / 中位数，Δ 取 min，括号为中位数 Δ）：

| 档位 | base min | new min | Δ min | base 中位 | new 中位 | Δ 中位 |
|---|---:|---:|---:|---:|---:|---:|
| 64×64 加权 | 2.90 | 2.60 | -10.3%* | 3.10 | 3.30 | +6.5%* |
| 400×400 加权 | 7.60 | 7.90 | +3.9%* | 8.60 | 8.50 | -1.2%* |
| 1000×1000 加权 | 14.10 | 12.60 | **-10.6%** | 15.40 | 13.10 | **-14.9%** |
| 2000×2000 加权 | 23.50 | 18.80 | **-20.0%** | 24.30 | 20.10 | **-17.3%** |
| 400×400 无权重 | 7.60 | 7.80 | +2.6%* | 8.50 | 8.50 | 0%* |
| 1000×1000 无权重 | 13.50 | 11.30 | **-16.3%** | 14.30 | 12.40 | **-13.3%** |
| 2000×2000 无权重 | 20.60 | 17.20 | **-16.5%** | 21.80 | 17.80 | **-18.3%** |
| 候选密集 400（4000 种子） | 6.00 | 5.80 | -3.3% | 6.40 | 6.20 | -3.1% |
| 候选密集 1000（4000 种子） | 5.90 | 5.90 | 0% | 6.50 | 6.50 | 0% |
| 候选密集 2000（4000 种子） | 6.30 | 6.30 | 0% | 7.10 | 6.70 | -5.6% |
| 2000×2000 R=192 加权 | 27.40 | 22.90 | **-16.4%** | 27.90 | 24.30 | **-12.9%** |
| 2000×2000 R=192 候选密集 | 10.70 | 10.50 | -1.9% | 11.30 | 10.80 | -4.4% |

\* 64/400 档分桶阶段本来就只占 **0.3~1.0 ms**，收益在运行噪声内（min 与中位数符号不一致），
按「无显著变化」处理；无任何可测回归。1000/2000（含 R=192）为稳定的 -10%~-20%。

## 3. CPU 优化 D1：种子路径不再构建粗扫卷积核

`planChunkCoarse` 旧实现无论走哪条路由，都在函数入口构建 4 套 (2k+1)²×16×16 的环带卷积核
（每套约 7.4 万次双精度距离判定，4 套合计 ~29.6 万次）+ kernSum/kernRev。但 `seedCandidates`
非空（= GPU 预筛命中 / 缓存预筛命中的**生产主路径**）时，粗扫卷积分支完全不执行，这些核从未被读取。
把核构建下沉到 `else`（无种子、真正需要卷积）分支即可，零输出变化（纯代码移动）。
候选密集档实测：400 档 min 6.00→5.80（-3.3%）、中位 6.40→6.20（-3.1%）；2000 档中位
7.10→6.70（-5.6%）、d2000r192 中位 11.30→10.80（-4.4%）；1000 档在噪声内。
该收益绝对量 ~0.2~0.4 ms/次，符合「删除 4 套卷积核构建」的预期；因候选密集档本身只有
6~7 ms，在共享机噪声下 min/中位符号偶有不一致，但无回归方向。

## 4. GPU 优化 K1：`java_hit_incr` 指令级精简（质量零变化）

### 4.1 热点与现状

环形预筛（`density_stream_h1`，H1 默认）每个 workgroup 处理 256×256 区块位图，其中
**位图判定（每区块一次 Java 48 位 LCG + `%10`）占 GPU 内核指令量的 ~94%**（H1 的第二级窗口只
对 1%~2% 的块精算）。每区块 `java_hit_incr` 约 35~38 条指令，是预筛耗时的主要来源。

### 4.2 改动（纯整数恒等变换）

`x0 = s ^ 987234911 ^ 0x5DEECE66D`，`x1 = (x0*0x5DEECE66D + 0xB) mod 2^48`，
`bits = x1 >> 17`，`bits % 10 == 0`。原实现：

```c
lcgLo = sLo ^ 987234911u; lcgLo ^= 0xDEECE66Du;                    // 两次 XOR
cross = (lcgLo*5u + lcgHi*0xE66Du) & 0xFFFFu;                      // 32 位乘法
r = (prod + ((ulong)cross<<32) + 0xBUL) & 0xFFFFFFFFFFFFUL;        // 64 位 &mask
bits = (uint)(r >> 17u);
```

改为：

```c
lcgLo = sLo ^ (987234911u ^ 0xDEECE66Du);                          // 常量先合并（1 次 XOR）
cross = ((lcgLo << 2) + lcgLo + lcgHi*0xE66Du) & 0xFFFFu;          // *5 → 移位+加
ulong a = prod + 0xBUL;                                            // 不再做 64 位 &mask48
bits = ((uint)a >> 17) + ((((uint)(a>>32) + cross) & 0xFFFFu) << 15);
```

**恒等性证明**：设 `A = prod + 0xB`，`aLo = A mod 2³²`，`aHi = ⌊A/2³²⌋`，`Q = lcgHi*0xE66D`。
则 `x1 = (A + Q·2³²) mod 2⁴⁸ = aLo + ((aHi+Q) mod 2¹⁶)·2³²`（高 overflow 位被 mod 2⁴⁸ 丢弃），
故 `bits = x1>>17 = (aLo>>17) + ((aHi+Q) mod 2¹⁶)·2¹⁵`（两项分别 <2¹⁵ 与 <2³¹，和 <2³¹，无溢出）。
`lcgLo*5 mod 2¹⁶ = ((lcgLo<<2)+lcgLo) mod 2¹⁶` 逐位相等；两次 XOR 常量可先合并；
`(uint)a >> 17` 只取 A 的低 32 位（`(uint)a = aLo`）。因此 bits 与旧实现逐位相同，模 10 判定不变。

### 4.3 实测（GPU 预筛 `prescan_ms`，双二进制交错；H1 默认）

| 范围 | base 预筛（中位 / min） | new 预筛（中位 / min） | Δ |
|---|---:|---:|---:|
| 四分之一图（RING_HALF=131072，5 次交错） | 688.1 / 686.8 ms | **624.4 / 621.4 ms** | **-9.26% / -9.52%** |
| 半图（RING_HALF=500000，2 次交错） | 9191.6 / 9185.6 ms | **8243.3 / 8236.8 ms** | **-10.32% / -10.33%** |

同轮次 `plan`/`strict` 与最终候选 `cx=1904526 cz=-5297191 blocks=13890 weight=13686.609`
（半图）逐字段一致；四分之一图 10 次 A/B 全部 `cx=-1658805 cz=333605 blocks=13154`。

### 4.4 精确性证据

1. **GPU↔CPU 逐位一致**：`slime_ocl_probe` 10 项全部 PASS，含
   Java `4096×1024×4 = 16,777,216` 区块全量比对（mismatch=0）、Bedrock `1024×1024` 全量、
   超大坐标/大种子/非整幂宽等边界场景；Bedrock 路径未改动。
2. **预筛种子集逐位一致**：同一 seed/参数（RING_HALF=131072）下，优化前后各导出 4000 个
   `(cx,cz,count)` 种子，**SHA256 完全相同**（`2CD80344…39E0`）；`SLIME_RING_H1=0`（基线
   density_stream 路径）同样逐位一致（两条内核共用该函数）。
3. **H1 认证性回归**：H1 开/关的 4000 种子 SHA256 也相同（H1 是认证式跳过，不应改变种子集），
   与 3.14.0/3.15.3 记录一致。
4. `slime_kernel_tests.exe`：16 项检查 0 失败 ALL PASS（含嵌入内核与磁盘 `.cl` 逐字节一致）。

## 5. 全输出差分（CPU）与回归测试

### 5.1 CPU 全输出 SHA256 差分（baseline 二进制 vs 优化后）

12 个用例覆盖：span 64/400/1000/2000 加权、400/1000/2000 无权重、候选密集 400/1000/2000
（`SLIME_RING_SEEDS=4000`）、2000 R=192 加权、2000 R=192 候选密集；每例导出 `topN=200` 的
**全部规划候选（位置/覆盖格数/区块数/覆盖率/双精度重心/中心距/角点/排序）+ 严格统计后的覆盖字段**，
按 `%.17g` 逐字节比较。

**结果：12/12 SHA256 与优化前逐字节一致**（清单见 §11）。

### 5.2 单元/集成测试

| 项 | 命令 | 结果 |
|---|---|---|
| 全量单元测试（44 组，含新增 44 用例） | `build\slime_tests.exe --unit` | exit 0，`单元测试全部通过 ✔`（18.5 s） |
| 粗扫一致性回归（44 组） | `build\slime_tests.exe --unit 44` | 通过（7 用例：stride 1/2/3/4/5/8，含 3000×3000 双 z 带） |
| SIMD/GPU 内核自检 | `build\slime_kernel_tests.exe` | 16 项 ALL PASS |
| GPU↔CPU 一致性探测 | `build\slime_ocl_probe.exe` | PASS（失败 0 项） |
| 环形合成测试 | `build\slime_ring_synthetic_tests.exe` | `SYNTHETIC-RING OK failures=0 known_gaps=3 traps=12` |
| 环形反例搜索 | `build\slime_ring_counterexample.exe` | `failures=0` |
| AFK 取消响应 | `build\slime_afk_cancel_tests.exe` | `AFK-CANCEL OK` |
| 参考实现 91 项对照 | `py -3 tests\reference\verify_against_reference.py SlimeChecker.exe build\slime_tests.exe` | `通过 91 项，失败 0 项`（v3.15.0 起密度用例已删，故为 91） |
| GUI 无界面自检（GPU 关） | `QT_QPA_PLATFORM=offscreen SLIME_SELFTEST=1 build\SlimeFinder.exe` | exit 0，`[UI315] ALL PASS` |
| GUI 无界面自检（GPU 开） | 同上 + `SLIME_UI315_GPU=1` | exit 0，`[UI315] ALL PASS` |
| 其余集成回归（未改语义，整体回归） | `slime_cache_store/cache_band/..._tests`、`slime_memory_budget_tests`、`slime_search_job_tests` 等 | exit 0（`slime_cache_stream/zip_tests` 为需输入参数的独立工具，不在自动套件内） |
| 多人农场回归（本轮不改其语义，防回归） | `slime_multi_farm_*_tests`（7 个目标） | 7/7 exit 0 |

## 6. 负结果 / 已论证但不采纳的方向

### 6.1 GPU：宿主侧「大 bandRows 合并 z 带」——生产尺度收益 <5%，不采纳

`prescanSeeds` 每个 z 带（4096 行）调用一次 `scanWindowCounts`（含 5 次内核派发、4 次阻塞回读、
4 次缓冲分配）；把多个 z 带合并成一次调用能摊薄宿主开销。四分之一图（64 次调用）实测：

| bandRows | 4096 | 8192 | 16384 | 65536 |
|---|---:|---:|---:|---:|
| prescan 中位 ms | 687.2 | 654.7 (-4.7%) | 642.8 (-6.5%) | 626.2 (-8.9%) |

由最小二乘/端点差算得**每次调用宿主开销 ≈ 1.0 ms**。外推到生产尺度：
半图 244 次调用 → 约 -0.24 s / 9.2 s（**-2.6%**）；全图 916 次调用 → 约 -0.9 s / 143 s（**-0.6%**），
均低于 5% 门槛；且直接增大 bandRows 会改变 per-band `topPerBand=512` 的语义（种子集可能变化），
要做「按原 4096 行逻辑分带拆分」的额外逻辑才能保持逐位一致，风险收益比不达标 ⇒ **不改产品代码**。

### 6.2 GPU：H1 内核几何/更多指令优化——已论证空间 <5%

H1 workgroup 的 LDS 用量 ≈ 15.5 KB（`bits` 8 KB + H1 环 4.3 KB + 命中暂存 2.25 KB + 列表/杂项 ~1 KB），
已顶到 16 KB 粒度上限（4 workgroup/CU = 1024 线程/CU 满占用）；再增大 tile（如 480 宽）会因 LDS
超限把占用降到 2~3 workgroup/CU，且 tile 重叠率 `(1+14/240)² ≈ 11.8%` 只能靠更大 tile 摊薄，
净收益为负。按 `java_hit_incr` 仍有 ~3 条指令/区块的理论空间（hi 半部乘数 LUT 需要私有内存
动态索引 ⇒ 退化为 scratch，反而更慢），预计 <5%，**不采纳**。K1 已把该函数每区块省掉 1 次
32 位乘法与一次 64 位掩码，实测 -9~-10%，为当前几何下最高置信的收益。

### 6.3 CPU：卷积核零支撑剪枝 / 候选密集微优化——理论收益 <5%，不采纳

- R=128/inner=24 时粗扫核 `kernSum` 的 17×17=289 个偏移中仅 **43 个为 0（14.9%）**，且行内支撑
  连续；跳过零项可省 ~15% 的散射乘法，但散射只占 2000 档 `plan` 的 ~12%~25%，折算 **1%~2%**，
  还要引入每行起止/长度表与分支 ⇒ 不采纳。
- 候选密集路径（生产主路径，`plan` 6~7 ms）：`refineChunk` 每候选 2 次堆分配、289 次
  `std::function` 谓词可换 `rowSlime` 行批量；估算合起来 <2%（窗口构建 ~3 µs/候选，4072 次），
  且该路径 CPU 时间相对 GPU 预筛 ~143 s 可忽略 ⇒ 不采纳。

## 7. 基准协议与原始数据

### 7.1 CPU 分阶段计数/计时探针（仅研究期，提交前移除）

为定位串行分桶成本，本轮临时在 `planChunkCoarse` 内加过计数/计时（`SLIME_PROFILE` 输出，
提交前已删除）。关键计数（span/weighted）：

| 档位 | 史莱姆区块 | 入桶条目 | 散射项 | 命中 | 串行分桶实测 |
|---|---:|---:|---:|---:|---:|
| 400×400 加权 | 17,335 | 55,255 | 4.63M | 160,000 | ~1.0 ms |
| 1000×1000 加权 | 103,795 | 157,527 | 7.27M | 250,000 | ~2.2–3.1 ms |
| 2000×2000 加权 | 406,652 | 441,683 | 7.23M | 250,000 | ~4.2–5.5 ms |

这正是 C1 的收益来源：把 40.7 万区块的 2 次运行期整数除法与入桶从串行阶段移入并行占用阶段。

### 7.2 环境与协议

- CPU：AMD Ryzen 5 5600（6C/12T，12 逻辑核），17 GB RAM；MSVC 14.51 + Ninja，Release。
- GPU：AMD RX 6750 GRE 10 GB（gfx1031，OpenCL 2.0 AMD-APP 3652.0，18 CU，10 GB 显存）。
- 构建：`scripts\build\configure.cmd` + `scripts\build\build_repo.cmd`；GPU 基准二进制
  `build\slime_ring_fullmap_bench.exe`。
- A/B：双二进制交错（base = `4f90baa` 构建的 `build\baseline\slime_tests_base.exe` /
  `build\baseline\slime_ring_fullmap_bench_base.exe`；new = 优化后二进制），CPU 每档 15 次取
  min/中位；GPU 每范围 5 次（四分之一图）/2 次（半图）交错。GPU 预筛耗时取 `RESULT prescan_ms`；
  最终候选字段取 `RESULT cx/cz/blocks/weight`。
- 机器为共享环境：同机其他工作流负载从 4% 到 100% 波动；主结论窗口 CPU 负载 4~11%，
  原始值全部保留（`build/research/*.csv`），离群轮次只影响噪声不影响方向。

## 8. 决策

1. **提交** `src/core/AfkPlanner.cpp`（C1 + D1）与 `src/gpu/slime_kernel.cl`（K1）。
   不改变任何默认参数/阈值/排序规则，不引入新环境变量开关。
2. 新增/扩展单元测试 44：stride=1 稠密分支用例、3000×3000 双 z 带用例（期望值来自基线二进制
   逐字段导出）、以及「同参数连跑两次逐字段一致」的确定性断言。
3. 未改动 multi-farm / 窗口搜索 / 图案路径语义；GPU H1 默认开关保持开启。
4. 文档：本文件；工作日志 A5 条目追加。

## 9. 风险与限制

- **共享机噪声**：CPU 档 min/中位偶尔符号不一致（64/400/候选密集 1000 档），已按「无显著变化」
  处理；1000/2000 主结论在两次独立窗口（负载 100% 与 4~11%）方向一致。
- C1 依赖 OpenMP 线程数（`plannerThreads()`）；若运行环境实际创建的线程数少于请求值，未使用的
  桶索引只是空置，逻辑安全；`oh<64` 的小带仍走单线程路径（语义等价）。
- K1 是纯整数恒等变换，OpenCL 整数回绕行为有规范保证；已在 AMD 后端全量对拍。其它厂商后端未经
  本机验证，但不存在依赖厂商行为的运算（无浮点、无未定义行为）。
- GPU 半图 A/B 仅 2 次交错；四分之一图 5 次+内核自检/种子哈希互证。全图（±1,875,000，~143 s）
  未跑优化前后完整 A/B（时间成本），按半图 -10.3% 外推。
- 基准是 `--bench-ring` / `slime_ring_fullmap_bench` 级（复刻 GUI 调用顺序），非 GUI 端到端。

## 10. 复现命令

```powershell
# 构建
scripts\build\configure.cmd
scripts\build\build_repo.cmd

# CPU 分阶段基准（各档 15 次交错 A/B 见 build/research/ab_cpu.ps1）
build\slime_tests.exe --bench-ring 1000
build\slime_tests.exe --bench-ring 2000
$env:SLIME_RING_SEEDS='4000'; build\slime_tests.exe --bench-ring 2000; Remove-Item Env:\SLIME_RING_SEEDS

# CPU 全输出差分（基线 vs 优化后，逐字节 SHA256）
build\research\dump_matrix.ps1 -Exe build\baseline\slime_tests_base.exe -OutDir build\research\dumps_base
build\research\dump_matrix.ps1 -Exe build\slime_tests.exe -OutDir build\research\dumps_clean

# GPU 预筛 H1 A/B 与内核 A/B（四分之一图/半图）
build\research\gpu_h1_ab.ps1 -Half 131072 -Reps 5
build\research\gpu_h1_ab.ps1 -Half 500000 -Reps 2
build\research\gpu_kernel_ab.ps1 -Half 131072 -Reps 5
build\research\gpu_kernel_ab.ps1 -Half 500000 -Reps 2

# 精确性
build\slime_ocl_probe.exe
build\slime_kernel_tests.exe
build\slime_tests.exe --unit
```

## 11. 证据文件（均在 `build/research/`，不提交）

| 文件 | 内容 |
|---|---|
| `ab_quiet_cpu.csv` / `ab_quiet_cpu_summary.csv` | CPU-only 12 档 × 15 次交错 A/B 原始值 + min/中位数（主结论窗口） |
| `ab_final_cpu.csv`、`ab_c1.csv` 等 | 早前窗口的 A/B 原始值（含负载污染轮次，仅作旁证） |
| `dumps_base/manifest.csv`、`dumps_clean/manifest.csv` | 12 个全输出用例的基线/优化后 SHA256 清单（12/12 一致） |
| `testcases/stride1w100*.txt`、`stride8u3000*.txt` | 新增测试 44 用例的基线导出（期望值来源） |
| `gpu_h1_ab_131072.csv`、`gpu_h1_ab_500000.csv` | H1 开/关交错 A/B 原始值 |
| `gpu_kernel_ab_131072.csv`、`gpu_kernel_ab_500000.csv` | K1 内核优化前后交错 A/B 原始值 |
| `gpu_kernel_ab_*.csv` + `seeds_kernel_*.txt` | 预筛种子 SHA256（优化前后一致） |
| `seeds_h1.txt` / `seeds_base.txt` | H1 开/关 4000 种子 SHA256（一致） |
| `unit_all.log`、`testlog_*.log`、`reference111.log` | 单元/集成/参考对照测试输出 |
| `gui_selftest_off/*`、`gui_selftest_on/*` | GUI 无界面自检（GPU 关/开）输出，exit 0 / `[UI315] ALL PASS` |
| `ab_cpu.ps1`、`dump_matrix.ps1`、`gpu_h1_ab.ps1`、`gpu_kernel_ab.ps1` | 复现脚本（研究用，未提交） |
