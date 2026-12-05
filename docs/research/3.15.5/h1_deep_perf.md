# 3.15.5 H1 全图预筛深度精确优化（K2/K2b）：tail 表 + 两行批量填充 + LDS bank padding

- 分支 / 工作区：`h1-deep-3155`（`../h1deep3155`，base `b2b1be3`，v3.15.5 开发版，含 K1）
- 日期：2026-12-06
- 变更文件：`src/gpu/slime_kernel.cl`（仅 `density_stream_h1` 内核内部；宿主 `GpuSession`/
  `GpuScanAdapter` 未改）；文档 `docs/research/3.15.5/h1_deep_perf.md`、`work_log.md`
- 结论先行（**质量零损失**，多轮交错 A/B 实测，全部 ≥5% 门槛）：
  1. **K2（主结果）**：H1 位图填充阶段（占内核 ~86%）的逐区块 Java LCG 判定改为
     「按 x 列预计算 tail 表 T(x)」+「两行一组、每列 8 个区块的寄存器批量 + 反向位累积」，
     消除每区块约 11 条 tail 有符号重建/状态推进指令（约 38 → 24 条 ISA），**输出位图逐位相同**；
     **K2b** 再给 tail 表做 32 列块间的 LDS 地址 padding（消除同 warp 8 路 bank 冲突，**再 -2.0%**）。
     - 内核级（同一进程交错 A/B，四分之一图，5 次）：**551.56 → 455.23 ms（-17.45%）**；
     - 生产路径预筛（双二进制交错 A/B）：四分之一图（5 次轮）**619.6 → 527.9 ms（-14.8%）**；
       半图（3 次轮）**8216.7 → 6809.4 ms（-17.1%）**；全图（3 个交错对）
       **113065.1 → 93411.0 ms（-17.4%，中位 -17.6%）**。
  2. **精确性**：优化前后 4000 个预筛种子 `(cx,cz,count)` 排序后**SHA256 完全相同**（四分之一/
     半/全三个范围，3/3）；四分之一图 **411,943** 条、半图 **6,004,851** 条命中多重集逐条一致；
     最终候选 `cx/cz/blocks/weight/pct` 逐字段一致（三个范围全部）；`slime_kernel_tests` 16/16、
     `slime_ocl_probe` PASS（含 Java 16.8M 区块全量）、K3 模式输出一致、H1 开/关种子集一致；
     参考实现 91/91、单元测试全通过、8 个集成测试、GUI offscreen 自检（GPU 关/开）ALL PASS。
  3. **负结果（已实测/已论证，不改产品）**：宿主侧流水线化上限 **1.43%**（全图 stage 拆分实测）；
     LDS 占用 4→3 workgroup 无变化（⇒ 非占用受限）；branchless `%10` +3.1%（更慢）、
     4 行批量 +2.4%、逐区块 LDS tail 表 +60%、寄存器 tail 无表 -6.4%（弱于 K2）；
     tile 重叠 12.1% 哈希冗余无法用 z 方向滚动回收（256 线程/轮次粒度 + 屏障使节省归零）；
     同一 tile 内不存在可认证的 chunk 级预筛（窗口并集覆盖全部 chunk）。详见 §5。
- 复现：`build/research/{h1_harness.cpp, ab_k2.ps1, final_ab.ps1, full3.ps1, qh_ab.ps1}`（研究用，
  不提交；命令见 §8）。

---

## 1. 背景与判定口径

单人农场的全图 GPU 预筛（环形 ±1,875,000 区块、g=15、阈值 0.20）是用户可感知的瓶颈：
基线二进制本机实测 `prescan_ms = 113065~117846`（≈113~118 s）。该路径已含 H1（v3.14.0 认证式
两级预筛，默认启用）与 K1（v3.15.5，`java_hit_incr` 指令级精简）。本轮在 base `b2b1be3`
（含 K1）上继续做**质量零损失**的深度优化：若没有稳定 >5% 收益，则保持产品不变并记录负结果。

判定口径：
1. **质量零损失**：同一 seed/参数/范围下，预筛发射的 `(cx,cz,count)` 多重集逐位一致；
   下游 `topPerBand=512` 截断后的种子集逐项一致；最终候选（位置/覆盖格数/覆盖率/加权覆盖）
   逐字段一致。拒绝任何近似/近似上界替代精确判定。
2. **测量**：内核级用研究用单进程交错 harness（同一 program 编译产物、同一队列，多 kernel
   轮流跑；排除二进制/驱动/时钟差异）；生产路径用双二进制交错 A/B（偶数轮 base→new、
   奇数轮 new→base）。取 min 与中位数。四分之一图 5 次、半图 3 次、全图 3 个交错对。
3. **门禁**：min 与中位数同向且 ≥5% 才采纳；全图单次 ~95-118 s，2-3 个交错对。
4. 共享机环境：其它 DSH 工作流会并发占用 CPU/GPU。全部 A/B 交错执行；明显的负载污染轮次
   （如单次 new 178.6 s vs 正常 93.4 s）先复测，复测后 3 个交错对的本轮极差仅 17 ms（new）/
   316 ms（base），见 §4.2/§6。

本机环境：AMD Ryzen 5 5600（6C/12T）+ AMD RX 6750 GRE 10GB（gfx1031，OpenCL 2.0，
AMD-APP 3652.0，驱动报告 18 compute units、64 KB LDS、max workgroup 256、max clock 2189 MHz）；
MSVC 14.51 + Ninja，Release；Qt 6.11.2。

## 2. 热点定位（先测量，后优化）

### 2.1 内核内部拆分（四分之一图，同一进程交错，3 次）

研究 harness 复刻宿主 `scanWindowCounts` 的 H1 派发几何（`bandRows=4096`、tile 256、
stride 240、每带 5 次派发、mode=0、无 early-stop），把 H1 拆成「仅位图填充」与完整内核：

| 变体 | min ms | 占比 |
|---|---:|---:|
| 完整 H1（K1 后、K2 前） | 552.9 | 100% |
| 仅位图填充（hashonly，防 DCE 写） | 474.5 | 85.8% |
| 阶段 A（18×18 上界）+ 阶段 B（精算）+ 收尾 | 78.4 | 14.2% |

⇒ 位图填充（每区块一次 Java 48 位 LCG + `%10` 判定）是绝对热点；阶段 A/B 合计 14.2%，
且其 popcount/环缓存次数已接近该几何下界（§5.4），不作为主攻方向。

### 2.2 生产路径宿主侧拆分（全图 916 带，`SLIME_DEBUG` 逐带计时求和）

| 项 | 全图合计 | 占 prescan |
|---|---:|---:|
| 内核派发（非阻塞 enqueue，5 次/带） | 314.5 ms | 0.27% |
| 内核完成（blocking counter 回读，含内核执行） | 113949.4 ms | 98.6% |
| 命中回读 + d2 直方图/选择 | 911.4 ms | 0.79% |
| 缓冲区分配/释放等（`matchDensity total` 余项） | 400.1 ms | 0.35% |
| 适配器（每带 `partial_sort` 512 + 最终排序/分离） | 339 ms | 0.29% |
| **宿主侧合计（prescan − 内核执行）** | **1651 ms** | **1.43%** |

⇒ 宿主侧（派发/回读/流水线）即使完全异步重叠，收益上限 1.43%，远低于 5% 门槛 → 不采纳（§5.1）。

## 3. K2 实现（`density_stream_h1` 位图填充阶段）

### 3.1 原实现的每区块开销

`java_hit_incr(baseLo, baseHi, t1, d, t2)` 对每个区块：tail 状态推进
（`t1+=d; d+=2A; t2+=B`，3 条）+ **tail 有符号重建**（`lo=t1+t2`、进位、
`hiTail = carry − sign(t1) − sign(t2)`、`sLo/sHi` 拼装，约 10 条）+ K1 精简后的 LCG/取模
（约 19 条）+ 位累积（约 5 条）≈ 38 条 ISA。关键观察：
`T(x) = sext32(t1(x)) + sext32(t2(x))` **只依赖 x（tile 列），与 z 行无关**；
一个 tile 内每列被 8 行（8 个 32-bit 字）复用 ⇒ 重建被重复计算 8 次。

### 3.2 K2 结构

1. **tail 表预计算（每 tile 一次）**：256 个线程各算 1 列（约 12 条/列）：
   ```c
   lo   = tt1 + tt2;                    // tt1=(x^2)*4987142, tt2=x*5947611（uint32 回绕）
   carry= (lo < tt1);
   hi   = carry - (tt1>>31) - (tt2>>31);      // ∈ [-2,1]
   T[c] = (ulong)lo + (((ulong)hi & 0xFFFFu) << 32);
   ```
2. **两行一组批量填充**：线程 `lid` 负责 word 列 `wordCol=lid&7`（32 个连续 x 列）与 8 行
   `lz=(lid>>3)+32k（k=0..7）`。按「行对 p=0..3（2 行）」×「j=3..0（每对 8 个区块）」展开，
   每对行的 8 个 `T` 值先装入寄存器 `T[8]`，逐区块只做（K1 后 LCG 语义逐字保留）：
   ```c
   s     = rowBase + T[i];                    // 64 位加（AMD: add + addc，2 条）
   lcgLo = (uint)s ^ (987234911u ^ 0xDEECE66Du);
   lcgHi = ((uint)(s>>32)) ^ 5u;
   prod  = (ulong)lcgLo * 0xDEECE66Du;
   cross = ((lcgLo<<2) + lcgLo + lcgHi*0xE66Du) & 0xFFFFu;
   a     = prod + 0xB;
   bits  = ((uint)a>>17) + ((((uint)(a>>32)+cross)&0xFFFF)<<15);
   acc   = (acc<<1) | mod10_is_zero(bits);    // 反向遍历（j 3→0、i 7→0）使位序正确
   ```
   约 24 条/区块。
3. **LDS 复用**：tail 表放在与阶段 A「18 行 × 240 列环缓存」**同一块 4320 B LDS**
   （`h1Scratch`，`ulong[540]`）：填充阶段当 tail 表，填充结束的 barrier 之后才写环缓存 ⇒
   生命周期不重叠，**总 LDS 仍 ≈15.5 KB**（4 workgroup/CU 占用不变；占用实验见 §5.2）。
4. **K2b（LDS bank padding）**：tail 表项在 32 列块之间插入 1 个 `ulong` 空洞，
   存取下标 `c + (c>>5)`（`wordCol = wxCol>>5` 在填充循环中已是常量）。无 padding 时
   同 warp 内 8 个列块（`lid&7`）的 64 位 LDS 读**全部落在同一组 bank**（8 路冲突）；
   padding 后分布到 8 组不同 bank。仅地址变换，语义不变。表最大下标 255+7=262 < 540。
5. **Bedrock 路径不变**：`bedrock=1` 仍走原逐区块 `bedrock_is_slime_fast` 填充（tail 表仅
   Java 路径使用；H1 认证几何与版本无关）。两条分支共享同一 barrier 结构（分支条件工作组内
   一致，合法）。
6. **边界语义逐字保留**（与基线 `density_stream` 相同）：整字越界 `ox+wx≥w` → 0；
   行越界 `cz≥h` → 0；右缘不足 32 列 → `(1u<<colOff)-1` 掩码。

### 3.3 精确性证明

1. **tail 恒等**：`sext32(t1)+sext32(t2) = (t1+t2 mod 2^32) + 2^32·(carry−sign(t1)−sign(t2))
   （mod 2^64）`；原实现用 `hiTail=carry−sign1−sign2` 拼 `sHi`，K2 的 `T[c]` 低 48 位与之
   逐位相同，故 `s = rowBase + T` 的 64 位加得到相同的 `sLo` 与 `s[32..47]`；
   `cross` 与 `bits` 的 `&0xFFFF` 保证 mod 2^16 语义不变（`s[48..63]` 为无关位）。
2. **位序**：反向遍历中第 k 个被处理的区块最终落在 bit k（`acc=(acc<<1)|hit` 累计 32 次，
   首个处理者到达 bit31）⇒ `acc` bit i = 第 i 列区块判定。
3. **映射**：填充的（行,列）→绝对（cx,cz）与基线逐字相同；tail 表列 c 对应绝对
   `x = minX+ox+c`（与 `java_tail_init` 的绝对 x 一致）。
4. 由 §6/§7 的全量比对覆盖：四分之一图 411,943 条、半图 6,004,851 条命中多重集逐条相同；
   三个范围 4000 种子 SHA256 相同；内核自检/参考实现/GUI 回归。

## 4. 实测

### 4.1 内核级（研究 harness，同一进程交错，四分之一图）

| 变体 | min ms | 中位 ms | 相对 K1 |
|---|---:|---:|---:|
| K1 H1（优化前） | 551.56 | 552.17 | — |
| K2（两行批量 + 反向累积） | 465.38 | 465.55 | -15.8% |
| **K2b（+ LDS bank padding，最终）** | **455.23** | **455.58** | **-17.45% / -17.49%** |

### 4.2 生产路径（`slime_ring_fullmap_bench`，双二进制交错 A/B，最终 K2b 二进制）

参数：seed=-8180004378910677489，g=15，minCoverage=0.20（阈值 45），bandRows=4096，
topPerBand=512，minSeparation=16，maxSeeds=4000，`SLIME_RING_H1=1`（两二进制同一开关）。
四分之一图 5 次轮、半图 3 次轮、全图 3 个交错对（各 3 次有效轮）：

| 范围 | 轮次 | base min / 中位 | new min / 中位 | Δmin | Δ中位 |
|---|---:|---:|---:|---:|---:|
| 四分之一图（131072） | 5 | 619.6 / 621.7 ms | 527.9 / 529.6 ms | **-14.80%** | **-14.81%** |
| 半图（500000） | 3 | 8216.7 / 8235.4 ms | 6809.4 / 6818.8 ms | **-17.13%** | **-17.20%** |
| 全图（1875000） | 3 对 | 113065.1 / 113353.2 ms | 93411.0 / 93424.8 ms | **-17.38%** | **-17.58%** |

- 全图 3 个交错对的原始 prescan：base 113065.1 / 113353.2 / 113381.4；new 93424.8 / 93411.0 /
  93428.1（new 极差 17 ms、base 极差 316 ms，无负载污染）。四分之一图宿主开销占比更高
  （≈11%），故内核级收益在生产路径被摊薄到 -14.8%；全图/半图宿主占比 <1.5%，接近内核级收益。
- 质量字段（三个范围全部逐字段相同）：
  - 131072：`cx=-1658805 cz=333605 blocks=13154 weight=12690.398 pct=26.486894`
  - 500000：`cx=1904526 cz=-5297191 blocks=13890 weight=13686.609 pct=27.968904`
  - 1875000：`cx=17415252 cz=28556491 blocks=14739 weight=14598.356 pct=29.678450`

## 5. 负结果（实测/论证，不改产品代码）

### 5.1 宿主侧流水线化：上限 1.43%，不采纳
§2.2 全图拆分：内核执行 113.95 s，宿主侧总计 1.651 s（派发 0.27%、回读+选择 0.79%、
缓冲 0.35%、适配器 0.29%）。异步重叠下一带派发与上一带回读/选择的最乐观收益 <1.5%，
低于门槛；还需重构逐带同步的 `prescanSeeds` 接口，风险/收益不达标。持久缓冲区同理
（分配/释放合计 0.4 s = 0.35%）。

### 5.2 LDS 占用 4→3 workgroup：无变化（内核非占用受限）
在 K1 内核上追加 4 KB 哑 LDS（总 ≈19.5 KB ⇒ 3 workgroup/CU），四分之一图内核时间
552.50 vs 552.04 ms（同进程交错 2 次）⇒ 占用不是限制因素。因此没有为「5 workgroup/CU」
压缩 LDS（阶段 A 环缓存 4320 B + 位图 8192 B + 命中暂存 2304 B + 列表 1024 B 已是
≈15.5 KB；要 ≤13.1 KB 需改阶段 A 几何/命中容量，收益已被本实验否定）。

### 5.3 其它填充变体（同进程交错，四分之一图）

| 变体 | min ms | 相对 K1 | 正确性 | 结论 |
|---|---:|---:|---|---|
| K1 原版 | 553.0 | — | ✓ | 基线 |
| 仅删除 `lcgHi` 冗余 `&0xFFFF` | 552.2 | ~0% | ✓ | 编译器已折叠 |
| branchless `%10`（去分支） | 570.4 | **+3.1%** | ✓ | 分支版本更快 |
| 逐区块 LDS tail 表（每区块 1 次 64 位 LDS） | 885.1 | +60% | ✓ | LDS 吞吐不可接受 |
| 寄存器 tail（无表，每对行重算 T） | 517.5 | -6.4% | ✓ | 重算成本高 |
| 2 行批量 + LDS 表（K2 前身） | 469.4 | -15.1% | ✓ | 采纳基础 |
| 2 行批量 + 反向累积（K2） | 466.2 | -15.7% | ✓ | 采纳 |
| 4 行批量（T 加载减半） | 483.9 | -12.5% | ✓ | 代码体积/寄存器压力更慢 |
| 阶段 A 环缓存改行主序布局 | 472.5 | -14.6% | ✓ | 相对 K2 +1.6%（更慢），保留列主序 |
| **K2 + tail 表 bank padding（K2b）** | **455.2** | **-17.5%** | ✓ | 采纳 |

### 5.4 算法级：tile 内不存在可认证的 chunk 级预筛
tile 覆盖 240×240 个锚点，其 15×15 窗口的并集恰为 256×256 位图的 254×254 区域 ⇒ **每个 chunk
都属于至少一个窗口**。窗口计数的精确性要求每个 chunk 的判定位；任何「跳过部分 chunk 判定」
的方案都会改变某些窗口计数，无法给出认证上界（对某区域史莱姆数量给出上界等价于逐 chunk
判定）。H1 的认证只作用于**锚点阶段**（18×18 超集 ⇒ 4×4 个锚点整块跳过），chunk 判定阶段
无同类空间。

### 5.5 z 方向滚动复用 tile 重叠：实测/论证为 0
tile 256 宽、锚点步长 240 ⇒ 位图哈希冗余 `1-(240/256)² = 12.1%`；同一 workgroup 连续处理
相邻 tile 行可复用 16 行（每 tile 省 6.25% 哈希）。但每个 tile 的填充工作量 240 行 × 8 字 =
1920 字，workgroup 256 线程 ⇒ 必须 8 次迭代（最后一轮一半线程空闲），墙钟与 2048 字相同；
跨 tile 合并余数需跨 barrier 的持续计数器，且 tile 间必须插入阶段 A/B 屏障。⇒ 节省被
线程/轮次粒度完全吃掉，不采纳。

### 5.6 更大 tile / 更小重叠：LDS 预算与收益来源双重否定
位图 512×256 需 16 KB LDS（已超总预算）；tile 宽度 >256 使水平重叠增大、哈希冗余上升；
且 §5.2 表明占用不是瓶颈，增大 tile 无收益来源。

## 6. 精确性证据（最终 K2b 二进制）

### 6.1 预筛种子多重集（4000 个 `(cx,cz,count)` 排序后 SHA256）

| 范围 | base SHA256 | K2b SHA256 | 一致 |
|---|---|---|---|
| 131072 | `2CD8034493C1648F…6A3B39E0` | 同左 | ✓ |
| 500000 | `459791F3046BA8AD…DF9AC9F39E` | 同左 | ✓ |
| 1875000 | `D104348D18EC311D…D2FC611904` | 同左 | ✓ |

（完整哈希见 `build/research/final_seedhash.txt`；与 §4.2 的 4000 种子配置下的
`topPerBand=512` 截断/排序/分离逻辑逐位一致。）

### 6.2 全量命中多重集（研究 harness，逐条比较）

| 范围 | 命中条数 | 优化前后多重集 | 备注 |
|---|---:|---|---|
| 131072 | 411,943 | 逐条一致 | 四分之一图全区间（含末带/右缘/末 tile 行） |
| 500000 | 6,004,851 | 逐条一致 | 半图全区间 |

### 6.3 其它精确性/回归

| 项 | 结果 |
|---|---|
| `slime_kernel_tests.exe` | 16 项检查 0 失败，`RESULT: ALL PASS`（含嵌入内核与磁盘 `.cl` 逐字节一致） |
| `slime_ocl_probe.exe` | `PASS (失败 0 项)`（Java 4096×1024×4=16,777,216 区块全量、Bedrock 1024×1024 全量） |
| K3 候选上界模式（`RING_K3=1`，131072） | base/new 输出（seeds=4000、candidates=28、lower=13154、V=13154）完全一致 |
| H1 开/关种子集（同二进制，131072） | SHA256 相同（`2CD80344…39E0`） |
| 参考实现 `verify_against_reference.py` | 通过 91 项，失败 0 项 |
| `slime_tests.exe --unit` | 全部通过 ✔ |
| 环形合成/反例/AFK 取消 | `SYNTHETIC-RING OK failures=0`、`CE-SUMMARY … failures=0`、`AFK-CANCEL OK` |
| 集成测试（8 个） | `slime_search_job / memory_budget / multi_farm(+tools/fast/prune/stream/predictor)` 全部 exit 0 |
| GUI offscreen 自检（GPU 关） | exit 0，`[UI315] ALL PASS` |
| GUI offscreen 自检（GPU 开） | exit 0，`[UI315] ALL PASS` |
| 全量构建 | 283 个目标构建成功（含 16/16 内核自检、GUI、全部测试目标） |

## 7. 复现命令

```powershell
# 构建
scripts\build\configure.cmd
scripts\build\build_repo.cmd

# 生产路径交错 A/B（研究脚本，不提交；base = K1 基线二进制）
#   四分之一图 5 次 / 半图 3 次 / 全图 3 个交错对
build\research\qh_ab.ps1        # RING_HALF=131072/500000
build\research\full3.ps1        # RING_HALF=1875000
build\research\final_ab.ps1     # 种子 SHA / K3 / H1 开关对比

# 内核级 A/B（同进程交错）
py -3 build\research\make_ab.py
build\research\h1_harness.exe build\research\ab.cl 131072 density_stream_h1,h1x_old 5 --collect

# 精确性
build\slime_kernel_tests.exe
build\slime_ocl_probe.exe
build\slime_tests.exe --unit
py -3 tests\reference\verify_against_reference.py SlimeChecker.exe build\slime_tests.exe
```

环境变量（A/B 脚本内固定）：`RING_SEED=-8180004378910677489`、`RING_GRID=15`、
`RING_MIN_DENSITY=20`、`RING_TOP_PER_BAND=512`、`RING_MIN_SEP=16`、`RING_PLAN_SEEDS=4000`、
`RING_TOP_N=1`、`SLIME_RING_H1=1`。

## 8. 限制与风险

- **只改 H1 内核内部**：`SLIME_RING_H1=0`（基线 `density_stream`）、Bedrock 填充、
  宿主派发/回读/排序语义均未改；H1 的认证几何（4×4 块、18×18 超集、stride 240）未改。
- **与 git 树中其它路径的关系**：本树 GUI 目前不直接调用 GPU `prescanSeeds`（仅
  bench/probe/测试使用该路径）；K2 对任何调用方（含 Bedrock、其它阈值、其它范围）
  保持逐位语义，低阈值溢出回退路径（`h1Overflow` → 逐块精算）未改。
- **测量**：全图 A/B 每轮 ~95-113 s，3 个交错对；共享机偶发 GPU 占用（曾有单次 new 178.6 s
  的污染轮，已剔除并复测）。生产结论取 min 与中位数（原始值见 `build/research/`）。
- **未验证其它厂商 GPU 后端**：K2 仅使用 OpenCL C 无符号整数运算（无厂商相关语义），
  与 K1 相同的「无符号回绕」规范保证；未在 NVIDIA/Intel 后端实测。
- 研究用 harness/脚本不提交（`build/research/`）；产品只提交 `src/gpu/slime_kernel.cl` 与文档。
