# GPU 群系权重可行性：1.18+ multi-noise 移植原型与结论

日期：2026-12-26
分支/worktree：`feat/strict-biome`（基于 `682baca`，隔离 worktree `C:\Temp\sf_wt_biome`）
性质：**独立可行性/原型研究**，未改任何生产 planner / GUI / GpuSession；原型只在 `tools/biome_gpu/`。
状态：**1.18+ 路径已验证可行（逐位一致）**；1.0–1.17 图层链未移植（仅加权环形需要）。
后续：`feat/strict-biome-prod` 已把 1.18+ 路径生产化接入 multi-farm exact/fast，见
`docs/planning/strict_biome_prod_notes.md`（API、selfCheck、planner 接线与剩余边界）。

---

## 0. 结论（TL;DR）

1. **可以 GPU 化，且原型已经跑通**：把 cubiomes 的 Java 1.18+ multi-noise 群系采样、大陆度 spline、气候→群系树和 1:1 三维 voronoi 完整移植到 OpenCL 后，在本机 AMD RX 6750 GRE (gfx1031, `cl_khr_fp64`) 上与 `BiomeMap` / `spawnWeight` **逐位一致**：
   - 57/57 个 parity 用例、87,888 个网格样本：biome id 0 mismatch，`double` 权重 0 mismatch；
   - benchmark 另比对 2,674,064 个样本（含 1,048,576 chunk 的 multi-farm 网格）：0 mismatch。
   - 覆盖 **全部 14 个 Java 1.18+ 版本**、default / large biomes、scale 4 (`Y=39` 与 `-63…-39`)、scale 1 voronoi (`Y=-63`, chunk 中心与稠密)、远坐标 ±30M、大 seed、ring 粗网格。
2. **性能不是问题，反而大幅快于 CPU**（本机）：multi-farm 1M chunk 权重 CPU 3.2–5.0 s → GPU **44.3 ms**（+读回 ~3 ms，73–114×）；ring 916×916 权重网格 CPU 0.43–0.72 s → GPU **27.5 ms**（16–26×）；scale 4 262k 格 CPU 0.18–0.32 s → 9.2 ms。
3. **multi-farm 的群系权重 blocker 可以彻底移除**：GUI 已强制 Java 1.18+（`MainWindowMultiFarm.inc:426`），所有 multi-farm 权重路径都在本原型覆盖内（14 版本、`Y=-63`、`scale 1`、default/large；single-biome 是常量、无需采样）。
4. **加权环形没有全部覆盖**：Java 1.0–1.17.1（21 个选项，含 Beta）走 `layers.c` 图层链，**未移植**，是独立的数周级工程；Bedrock 1.18+ 用 Java 群系图（`MainWindowRingMap.inc:850-854`），1.18+ 部分已覆盖；Bedrock <1.18 本来就不加权。
5. **顺带发现现有 CPU 环形粗权重网格的 bug**（§4）：`rankingGridScale` 返回 64…4096 (`AfkPlanner.cpp:972-983`)，但 `BiomeMap::genAreaAtY` 把 `{1,4,16,64}` 之外的 scale 静默改成 4 (`BiomeMap.cpp:397`)；而 `weightAt` 仍按请求的 gs 索引 (`MainWindowRingMap.inc:1377-1383`)。gs>64（典型/全图 span）时数据只是区域原点附近的一小块 1:4 网格。GPU 要么逐位复刻这个口径，要么先修 CPU/权重口径。**建议接线前先修**。
6. **建议**：先把已证明的 1.18+ kernel 生产化并接到 **multi-farm exact + fast**（这是最大 blocker，覆盖完整）；环形先在 1.18+ 加权路径复用，旧版加权环形要么后续单独移植 layer stack、要么在 strict GPU 模式明确不支持（不得静默 CPU）。跨厂商必须做自检 parity；缺 `cl_khr_fp64` 的 GPU 无法跑该路径，应让自检失败。

---

## 1. `chunkWeight` / 群系权重到底需要什么

统一形式：`weight = spawnWeight(biomeAtY(blockX, weightY, blockZ, scale), platform)`；`spawnWeight` 是 256 项以内的常量表（`SpawnWeights.cpp:182-187`）。真正昂贵的是 `biomeAtY` → cubiomes。

| 使用点 | 版本/世界类型 | Y | scale / 坐标 | 平台权重 | 调用规模 / 证据 |
|---|---|---|---|---|---|
| **multi-farm**（exact/fast/stream） | **仅 Java 1.18+**；default/amplified、large、single | **-63**（`kMultiFarmWeightY`，`MainWindowMultiFarm.inc:44`） | **scale 1**；`biomeAtY(cx*16+8, -63, cz*16+8, 1)`（`MainWindowMultiFarm.inc:610-616`） | Java | exact 启动时**全网格**预计算（`MultiFarmPlanner.cpp:462-471`）；fast 对史莱姆区块调用（`MultiFarmFastPlanner.cpp:848,1019,1161`，瓦片/前缀）；stream 批量（`MultiFarmStream.h:48-52`, `.cpp:234-252`） |
| **ring 种子排序 / 严格统计** | Java 全部 35 版本 + Bedrock ≥1.18 | **39**（`AfkPlanner.h:77`），严格统计 `BiomeWeightGrid` scale 4（`AfkPlanner.cpp:2038-2047`, `BiomeMap.cpp:526-541`）；`HeightRefiner` 用 `baseY + bestHeight`（1.18+ 为 **-63…-39**）（`MainWindowRingMap.inc:1490-1494,1521-1525`，`HeightRefiner.cpp:124-157`） | scale 4；seed 排序 `biomeAtY(bx,39,bz,4)`（`MainWindowRingMap.inc:1225-1231`） | Java；Bedrock 用 Bedrock 表（`MainWindowRingMap.inc:850-861`） | 候选窗口按需 1:4 采样；候选×窗口可达数十万格 |
| **ring 粗权重网格** | 同上（`useBiomeWeight`） | 调 `genAreaAtY(gs, x0*gs, **39**, z0*gs, w, h)`（`MainWindowRingMap.inc:353`）；实际有效 scale 受 `BiomeMap.cpp:397` 限制 | 请求 `gs = rankingGridScale(span)`（64…4096，`AfkPlanner.cpp:972-983`）；`gs=64` 时走 cubiomes 粗采样 `SAMPLE_NO_SHIFT`，`gs>64` 被 clamp 成 4 | 同上 | 全图日志 916×916 格（`docs/research/gpu_fullmap_speed_2026-12-25.md:17`）；**已有内存+磁盘缓存**（`weightgrid_cache`，key 含 seed/version/worldgen/gs/box/platform，`MainWindowRingMap.inc:287-345,374-405`） |
| 其它 | `AfkDialog` 用 `biomeAtY(...,39,16)`（显示）；`BedrockFarm.cpp:173`；地图预览 | — | — | — | **不是**加权搜索/规划输入 |

**现有预计算/缓存情况**：
- **只有 ring 粗权重网格有缓存**：`g_ringWeightGridMem` + `<cacheRoot>/weightgrid_cache/*.bin`（`MainWindowRingMap.inc:270-409`）；缓存值是 `float` 权重数组，不是 biome id，但足以直接上传 GPU 或作为 GPU 结果缓存。首次生成仍是 CPU（约 2.3 s @916×916，`docs/research/gpu_fullmap_speed_2026-12-25.md:79`）。
- **multi-farm 没有任何权重缓存**：exact 每次搜索先算全网格（`MultiFarmPlanner.cpp:463-471`），fast 现算；这是最大 CPU-only 来源。
- 地图预览没有可直接用于权重的 tile 缓存；single-biome 是常量。
- 结论：**把 CPU 预计算 biome-id/权重表作为"输入"上传**只能算折中（ring 已有类似物）；multi-farm 仍需在 GPU 上新算，否则不满足 strict。

---

## 2. cubiomes 群系生成结构、版本/世界类型、GPU 化评估

两套完全不同的生成器（`generator.c:71-97`）：

1. **Java 1.0–1.17.1（含 Beta）→ 图层链**：`layers.c` 62 KB / **2,183 行**、约 30 个 map 函数、`setupLayerStack` 多种版本分支；Beta 还走 `BiomeNoiseBeta`（simplex）。`genBiomes` 入口 `generator.c:246-264`。**没有**移植；`layers.c:2057-2183` 的 SHA-256/2D voronoi 也属于这套。
2. **Java 1.18+ → multi-noise**（`generator.c:266-269`；`biomenoise.c`）：
   - 6 个 `DoublePerlinNoise`：temperature/humidity/continentalness/erosion/**shift**/weirdness；每个由 A/B 两组 OctaveNoise 组成，1.18+ 共 **46 个 Perlin octave**（`biomenoise.c:853-916,1122-1147`；`noise.c:580-590`）。每 1:4 样本约 52 次 Perlin 采样（含 shift 两次）。
   - 大陆度 **spline 树**（42 stack + 151 fix 节点，`biomenoise.c:952-1147`）。
   - **气候 → 群系树**：`climateToBiome`（`biomenoise.c:1459-1532`），依赖 9 个 `tables/btree*.h`（合计 ~1.66 MB；1.18+ 实际用到 8 个版本：18/192/19/20/21wd/215/262/263；btree264 仅 26.4，不在当前选项）。
   - `sampleBiomeNoise`（`biomenoise.c:1151-1201`）：double perlin → float climate → `(int64_t)(10000.0F * x)` 量化到 1e-4 → tree；`d` 含 `y` 深度项 `1 - (y*4)/128 - 83/160 + off`。
   - **scale 1** 额外做 1:1 **3D voronoi**（`biomenoise.c:1644-1679`，`layers.c:2057-2183`：SHA-256 seed hash + `mcStepSeed` 8 邻域抖动，9 倍精度）；**scale 4** 直接按 1:4 采样；**scale >4** 走 `genBiomeNoise3D(..., opt=1)`：`SAMPLE_NO_SHIFT` + 坐标 `(r.x+i)*s/4 + s/8`，并带顺序 `dat`（上一格 biome）提示（`biomenoise.c:1611-1689`）。
   - **关键细节（易踩坑，我们实测踩过）**：shift 的第二次调用是 `sampleDoublePerlin(..., z, x, 0)`（`biomenoise.c:1166-1167`），**y = x**，不是 0；必须实现通用 3D Perlin，不能把所有气候噪声特化成 2D。修正前该处导致 scale 4 大量 mismatch；修正后全部 0。
   - `BiomeMap::genAreaAtY` 对 1.18+ 用 OpenMP 行带并行（`BiomeMap.cpp:422-465`）；1.17- 不能并行（图层堆内存）。

**版本/世界类型**（`BiomeMap.cpp:57-95,259-269`）：35 个 Java 选项 = **14 个 1.18+**（1.18.2…26.3）+ **21 个 ≤1.17.1**；`WorldGenType`：DefaultOrAmplified（同一 flags=0；Amplified 仅地形高度，不影响群系）/ LargeBiomes（`LARGE_BIOMES` 改噪声 seed/amplitude，已测试）/ SingleBiome（常量，1.13+；无需 GPU 采样）。Bedrock：无独立群系算法，1.18+ 直接复用 Java 群系图（`MainWindowRingMap.inc:850-854`），<1.18 不加权。

**GPU 化工作量/风险评估**：
- 原型 kernel `tools/biome_gpu/biome_gpu_kernel.cl` **660 行**（含注释），host 侧 flatten/upload/parity/bench 约 1,300 行（其中真正生产所需的 noise 表打包/上传/API 约 300–400 行）。**1.18+ 生产化（含 self-check、API、接入 planner）估计 1–2 工程师周**；跨厂商验证另计。技术风险已从"未知"降到"可管理"：树表/ spline 是静态数据、perlin 表由 cubiomes setup 生成（0.03–0.05 ms/seed），每样本只是 double 运算。
- **数值 parity 风险**：需要 `cl_khr_fp64` 与 IEEE double；保留 `#pragma OPENCL FP_CONTRACT OFF`（本机 AMD 去掉也全过，但其他厂商编译器可能 contract，必须逐位自检）。1.18+ 的量化/比较对 1e-4 边界敏感，float32 不可行（未尝试；从 double→int 量化与重复采样看会大量翻转）。远端坐标 ±30M 通过；更大坐标受 int32 与 cubiomes 自身限制。
- **旧版 layer stack**：`layers.c` 2,183 行 + `generator.c` 838 行 + Beta simplex（`biomenoise.c` 的 Beta 部分）；涉及 ~30 个 map 函数、多种版本分支、Java RNG/坐标边缘；**估计 2–4+ 工程师周**、parity 风险显著更高，且只影响旧版加权环形，不影响 multi-farm。**不建议本轮做**。
- **fp64 可移植性**：RX 6750 GRE (RDNA2) 支持 `cl_khr_fp64`（`DOUBLE_FP_CONFIG=0x3f`；FP64 1/16 速率）；无 fp64 的设备（许多 Intel iGPU/部分旧卡）kernel 无法编译；GeForce 有 fp64 但慢。严格 GPU 自检应把 `cl_khr_fp64` + 小 fixture parity 作为必需能力；不满足时该 GPU 不能运行加权 multi-farm/加权环形（只能切 CPU 模式或明确不支持）。

---

## 3. 原型、parity 与性能

### 3.1 原型

- `tools/biome_gpu/biome_gpu_kernel.cl`：`sampleBiomeNoise` / `getSpline`（固定栈迭代，OpenCL 禁止递归）/ `climateToBiome`（`get_resulting_node` 展开为 grn0..grn5 固定深度）/ `voronoiAccess3D` / `genBiomeNoise3D` 粗采样 / 网格 kernel。输出 `int32 biomeId` 与 `double weight`（`weightLut[256]`，Java 权重；LUT 可按平台替换）。kernel 只需 15 个 buffer + 13 个标量，无需把 btree 写进源码。
- `tools/biome_gpu/biome_gpu_probe.cpp`：host 用 cubiomes `setupGenerator`/`applySeed` 初始化 noise 表，展开 spline、选 btree，上传后与真实 `BiomeMap`（CPU）逐点比对；含 benchmark 和 `--debug` 中间值诊断。
- `tools/biome_gpu/biome_ocl_info.cpp`：设备能力枚举（fp64/OpenCL C/内存/扩展）。
- `tools/biome_gpu/build_biome_gpu.cmd`：独立 MSVC 构建（不接入 app CMake，避免冲突），产物在 `build_biome_gpu/`。
- 复现：
  ```bat
  tools\biome_gpu\build_biome_gpu.cmd
  build_biome_gpu\biome_gpu_probe.exe            :: 全部 parity + bench
  build_biome_gpu\biome_gpu_probe.exe --quick --no-bench
  build_biome_gpu\biome_gpu_probe.exe --debug    :: dump 不一致点的中间气候值
  ```
  可选 `BIOME_GPU_BUILD_OPTS=-cl-std=CL1.2`（本机同样编译通过并全部 parity；默认 `-cl-std=CL2.0`）。

### 3.2 环境

- CPU：AMD Ryzen 5 5600，6C/12T；`BiomeMap::genAreaAtY` 用其 OpenMP 行带（12 线程）；multi-farm 的 CPU 基准是生产 callback 的单线程逐点 `biomeAtY`。
- GPU：AMD Radeon RX 6750 GRE 10GB (`gfx1031`)，OpenCL 2.0 AMD-APP 3652.0，OpenCL C 2.0，18 CU @ 2189 MHz，maxWG 256，global 10 GiB，maxAlloc 8.3 GiB，`cl_khr_fp64`，`DOUBLE_FP_CONFIG=0x3f`。
- 编译：MSVC 19.51（VS 2026），`/O2 /openmp`；kernel 由驱动 JIT。
- **仅本机 AMD 验证**；NVIDIA/Intel 未测。

### 3.3 Parity（0 mismatch）

- 57/57 用例、87,888 个样本（`--no-bench` 全量）：
  - 14 个 1.18+ 版本 × scale4 Y=39（各 48×48=2,304 格）；
  - 14 个版本 × multi-farm chunkWeight（Y=-63，scale1，16 步长，chunk 中心）；另加 negative/zero/large seed、chunks ±250k、稠密 1:1 voronoi；
  - 1.21.3 large_biomes（scale4 48×48、multi-farm 20×20）；
  - 1.21.3/1.18.2 × Y ∈ {39,-63,-55,-47,-39} × scale4 64×64；
  - 1.21.3 远坐标 (-30M,+29.999M) 未对齐原点；1.21.5 大世界；
  - ring 请求 gs=16/64（真实粗采样，`SAMPLE_NO_SHIFT`）、gs=256/4096（被 clamp 成 4），及 1.18.2/26.3 × {16,64,4096} × seed 12345。
- Benchmark 内再比对 2,674,064 个样本：scale4 262,144；multi-farm 262,144；coarse 262,144；multi-farm 1,048,576；ring-916 839,056 — 全部 `parity mismatches=0`。
- 同时比较 `double weight` 的比特（`memcmp`），全部相等（Java LUT；Bedrock 只是换 LUT，未单独跑）。
- 无 `FP_CONTRACT OFF` 版本在本机 AMD 也全过（未发现 contraction 差异）；仍建议保留 pragma 并把逐位 parity 放进自检。
- 粗采样 `dat` 提示：GPU 每格用 `alt=0`（等价 `dat=NULL`），与 cubiomes 顺序 `dat` 提示在全部粗采样用例一致（包括 gs=64 1024 格及 1.18.2/26.3 × 16/64/4096 × 24×24）；未证明所有坐标，但 cubiomes 语义上 dat 只是加速提示。

### 3.4 性能（4 次完整运行范围；CPU 时间随机器负载波动，GPU kernel 稳定）

| 形状 | 样本数 | CPU | GPU kernel | +readback | 加速比 (kernel) |
|---|---:|---:|---:|---:|---:|
| ring/strict scale4 Y=39（`genAreaAtY(4)`，12 线程） | 262,144 | 175–317 ms | **9.20–9.29 ms** | +1.03–1.17 ms | 19–34× |
| multi-farm chunkWeight（点采 `biomeAtY`，单线程） | 262,144 chunk | 999–1,217 ms | **11.20–11.33 ms** | +0.93–1.23 ms | 89–107× |
| multi-farm 网格（1M chunk） | 1,048,576 | 3.23–5.03 s（一次 6.31 s） | **44.3–44.5 ms** | +2.73–3.39 ms | 73–142× |
| ring 916×916 权重网格（全图日志规模） | 839,056 | 426–723 ms | **27.45–27.68 ms** | +2.59–2.95 ms | 16–26× |
| ring 粗网格 gs=256（实际被 clamp 成 4） | 262,144 | 123–214 ms | **7.32–7.38 ms** | +1.02–1.24 ms | 17–29× |

- 吞吐：约 **23–36M 样本/s**（scale4 ≈28.5M/s；multi-farm ≈23.5M/s；coarse effective4 ≈35M/s；ring-916 ≈30.5M/s）。
- 初始化：`buildGpuData`（cubiomes setup+applySeed+展开 noise/spline/btree 数据）**0.03–0.05 ms/seed**；上传（原型每次都新建 15 个 buffer）典型 **0.8–4.4 ms**，两次在驱动分配抖动时出现 63–97 ms 尖峰（生产应复用 buffer，不能把原型 upload 当设计值）；**OpenCL kernel 首次编译 3.0–5.0 s/进程**（可做 program binary 缓存/预热）。
- 结论：即便在 1/16 FP64 的消费卡上，GPU 仍比 12 线程 CPU 快 16–34×，比生产单线程逐点回调快 70–140×。严格模式按用户要求不以速度为门槛，但这里速度与正确性同时成立。

---

## 4. 重要发现：现有 ring 粗权重网格的 scale clamp / 索引不一致

- `MainWindowRingMap.inc:1013` 用 `AfkPlanner::rankingGridScale(span)` 选 `gs`，该函数返回 64…4096（`AfkPlanner.cpp:972-983`）。全图实测日志打印的是 `1:65536 预取`（`docs/research/gpu_fullmap_speed_2026-12-25.md:17`，即请求 gs=65536；由 §4 的 clamp 可知实际仍是 1:4 密集采样）。
- `prepareRingWeightGrid` 调 `biome.genAreaAtY(gs, x0*gs, 39, z0*gs, w, h, ids)`（`MainWindowRingMap.inc:353`），但 `BiomeMap::genAreaAtY` 只接受 `{1,4,16,64}`，其余静默当 `4`（`BiomeMap.cpp:397`）。于是请求 gs=256/4096/65536 时，实际是对 `x0*gs` 起点做一小块 **1:4 dense** 采样（w×h 格，只覆盖 4w 个方块），**不是**跨区域的 gs 网格。
- 但 `o.weightAt` 回调按请求的 gs 反查：`cx = floorDiv(bx, gs)`（`MainWindowRingMap.inc:1377-1383`）。gs>64 时索引与数据采样位置对不上；只有 gs≤64（小 span）语义自洽。`gs=64` 是 cubiomes 粗采样（`SAMPLE_NO_SHIFT`，`biomenoise.c:1688`），`gs=16` 也走粗采样。
- 实测：`genAreaAtY(256, origin=(-32768,-32768), 16×16) == genAreaAtY(4, 同一 origin, 16×16)` → **YES**（probe 的 `[clamp]` 输出）；把粗网格按请求 gs 步进与 CPU 对比 mismatch 62,911/65,536；按有效 4 步进 → **0**。
- GPU 原型**已复刻该 clamp**（kernel `biome_grid` 先求 `s = scale ∈ {1,4,16,64} ? scale : 4`），因此与当前 CPU `genAreaAtY` 一致；但若目标是"修复加权环形质量/语义"，应先修 CPU 端（允许任意 scale，或修正 gs 与索引），再让 GPU 对齐新口径。否则 GPU 只是忠实复制一个 bug。这条对 strict-ring 工作流也重要。

（次要口径：`BiomeMap::biomeAtY(...,16/64)` 的 y 传 `blockY/4` 而非 `blockY/s`（`BiomeMap.cpp:362-370`），与 `genAreaAtY` 的 `r.y=blockY/s` 不同；权重路径只用 scale 1/4，未受影响；若做地图/AfkDialog 的 GPU 采样需注意。）

---

## 5. 建议（是否/何时进 strict GPU 模式）

**建议：进，而且先做 multi-farm 1.18+；ring 1.18+ 复用；旧版加权环形单列。**

1. **Phase A（优先，约 1 周）— multi-farm 严格 GPU 权重**：
   - 把 kernel/表打包/API 迁入 `src/gpu`（新文件，勿动现有 kernel）；`GpuSession` 增加类似 `biomeWeights(version, seed, worldgen, platform, scale, y, origin, w, h, step)` 的能力，直接输出 `double` 或 1e9 定点 `int64` 权重（与 `MultiFarmPlanner.cpp:468-469` 量化一致）。
   - exact：`chunkWeightGrid` 由 GPU 生成（32M 格上限按显存分块/流式）。fast：`build`/tile 的只对史莱姆区块的权重改由 GPU 批量生成（可先算整格再按位图筛，或按 tile bbox 生成）。multi-farm 已是 Java 1.18+，无版本缺口。
   - 自检：`cl_khr_fp64` 必需 + 小 fixture parity（建议直接复刻本原型 14 版本×2 Y×negative/far/large 的 1–2k 样本子集）；失败则 GPU 模式不可用（不 CPU 回退）。复用 buffer、缓存 program binary、每 seed 只上传一次 noise 表。
2. **Phase B — ring 1.18+ 加权**：
   - 先修 §4 的粗网格问题；然后把 ring 粗权重网格（有缓存可保留格式）、`HeightRefiner`（Y=-63…-39，可一次多 Y 批量）、seed 排序/严格统计的 scale4 窗口交给同一个 kernel。1.18+ Java 与 Bedrock≥1.18 都可覆盖。
   - 旧版 1.0–1.17.1 加权环形（21 个 Java 选项）**不要假装 GPU**：strict GPU 模式下暂时明确不支持/禁用加权（引导切 CPU），或单独立项移植 layer stack（2–4+ 周，含 Beta；不建议本轮）。
3. **不建议的替代**：纯 CPU 预计算权重/biome-id 再上传（ring 已有缓存形态）——不满足"所有搜索计算在 GPU"；只能作为临时缓解或白名单例外，需要用户明确接受。
4. **不做的部分**：地图预览、`AfkDialog` 显示、`BedrockFarm` 等非加权搜索权重；不改 projection/几何。

**风险清单**：仅 AMD 验证；NVIDIA/Intel 的 OpenCL double/`FP_CONTRACT`/`fabs`/long 行为未验证（必须 `cl_khr_fp64` + parity 自检）；无 fp64 设备会被 strict 自检拒绝；kernel JIT 3–5 s；大网格需要分块/取消；需将 1.66 MB btree 表（按版本只要 ~180 KB）与 spline/noise 表纳入构建/初始化；`dat` 提示未做（实测一致）；ring 粗网格 bug 先修；single-biome 直接常量。

---

## 6. 证据索引（file:line）

- 版本/世界类型：`src/core/BiomeMap.cpp:57-95`（35 选项）、`259-269`（支持矩阵）、`345-349`（setup/applySeed）、`397`（scale clamp）、`422-465`（OpenMP 行带）。
- 权重调用：`src/gui/mainwindow/MainWindowMultiFarm.inc:44,426,482-484,597-616`；`src/core/MultiFarmPlanner.cpp:373,462-471`；`src/core/MultiFarmFastPlanner.cpp:848,1019,1161`；`src/core/MultiFarmStream.h:48-52`、`.cpp:234-252`。
- 环形：`src/gui/mainwindow/MainWindowRingMap.inc:280-409,353,850-861,1013-1035,1225-1231,1377-1383,1490-1494,1521-1525`；`src/core/AfkPlanner.cpp:972-983,2010-2053`；`src/core/AfkPlanner.h:77`；`src/core/BiomeMap.cpp:526-541`；`src/core/HeightRefiner.cpp:124-157`。
- cubiomes：`third_party/cubiomes/generator.c:71-97,246-314`；`biomenoise.c:853-916,952-1201,1459-1532,1611-1691`；`noise.c:477-493,580-590`；`layers.c:2057-2183`；`tables/btree*.h`（9 文件 1,662,952 B）。
- 现有缓存/成本：`docs/research/gpu_fullmap_speed_2026-12-25.md:17,37,79`；`docs/planning/strict_gpu_cpu_backend_plan.md:28,64-69,144,152`。
- 原型：`tools/biome_gpu/biome_gpu_kernel.cl`、`tools/biome_gpu/biome_gpu_probe.cpp`、`tools/biome_gpu/biome_ocl_info.cpp`、`tools/biome_gpu/build_biome_gpu.cmd`；原始运行摘录见 `docs/research/gpu_biome_weight_feasibility_2026-12-26_evidence.txt`（device、clamp、57 用例汇总、三次 bench、no-FP_CONTRACT、CL1.2、clamp 对照）。

## 7. 未做 / 局限

- 未改生产 `src/`/`tests/`/GUI/CMake；未提交构建产物；未发布。
- 未移植 1.0–1.17.1 layer stack（只影响旧版加权环形）；未在 NVIDIA/Intel 上验证；未测 `cl_khr_fp64` 缺失设备；未做 Bedrock LUT 单独 parity（kernel 仅读 double LUT）。
- 性能数据为单机、单 seed(42)/少数 seed、热态 kernel；CPU 数随机器负载波动；原型每轮重建 buffer 导致 upload 偶发尖峰，生产化需 buffer 复用与 program binary 缓存。
- `dat` 顺序提示未实现，已在覆盖范围内验证与 `dat=NULL` 等价；不排除极端树/坐标下的差异（cubiomes dat 是加速提示）。
