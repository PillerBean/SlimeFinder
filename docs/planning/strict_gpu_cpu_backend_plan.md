# 严格 GPU / CPU 单后端模式：调研与实施方案

日期：2026-12-26
状态：**已按用户确认实施，并随 v3.19.0.0 正式版发布（2026-12-26）**。本文件保留为当初的调研/方案基线；基线 `b7f25ae`。实施结果、真实 GPU 数据与仍未 GPU 化的残余项见 [strict_backend_progress_2026-12-26.md](../research/strict_backend_progress_2026-12-26.md)。

> **2026-12-26 用户已确认并开始实施**（见文末「实施记录」）：分支 `feat/strict-backend`，基线 tag
> `checkpoint/strict-backend-base`。本文件保留为调研/方案基线；下方 §5 的决策已按用户回复定稿。

## 0. 需求原文与解读

> 除非 GPU 无法完成/损坏/不可用（应该在 GPU 自检时完成），否则严格真实使用 GPU，不允许任何形式的回退（比如不能因为范围大就回退），即使速度更慢。CPU 同理。

本方案把这条要求拆成五条可验收的规则：

1. **后端互斥**：一次搜索/规划只能属于 `GPU` 或 `CPU` 一个后端；由用户在硬件面板选择，不能在运行中切换。
2. **GPU 模式 = 真 GPU**：自检通过后，所有属于该任务的搜索/规划计算必须真实在物理 GPU 上执行；不得因为范围、候选数、K、显存估算、预算、性能、GPU 型号、缓存、是否流式、某个可选内核缺失等理由改用 CPU。
3. **CPU 模式 = 纯 CPU**：所有搜索/规划计算只用 CPU，不初始化 OpenCL、不跑 GPU 内核、不复用“GPU 结果”作为本次计算。
4. **唯一例外在自检**：只有 GPU 自检判定“无法完成/不可用/损坏”（无真实 GPU、驱动/内核/必要能力缺失、自检 parity 失败、显存分配契约不满足、上次 GPU 崩溃标记）时，才允许本次用 CPU；这是**整次任务的 CPU 模式**，不是混合模式，并向用户明确说明原因。
5. **通过自检后运行期 GPU 失败**：立即中止并报错、撤销自检通过状态；不自动改用 CPU 继续、不返回“半 GPU 半 CPU”的成功结果。

“真实使用 GPU”的判定不能只看有没有把 `GpuScan*` 传进 planning：

- 必须排除把 OpenCL **CPU 设备**当成 GPU 的情况（当前会，见 §2.1）；
- 必须有执行后证据（实际使用的内核/阶段、已完成的 GPU 调用），不是“请求了 GPU”；
- CPU 仍可做纯宿主工作：读配置/文件、线程调度、进度与取消、把 GPU 输出拼成最终文案。**是否允许 CPU 做群系权重、局部搜索、工具人集合覆盖等真正的搜索计算，需要先定边界**（见 §5 决策 1）。

## 1. 结论先行

1. 当前“GPU 模式”是 **GPU 尽力而为 + CPU 兜底**，不是严格模式。除了明显的范围/容量回退，还有大量“GPU 做了一部分、其余照旧 CPU”的阶段，以及 OpenCL CPU 设备被当作 GPU、可选内核缺失仍显示可用、UI 仍显示“GPU 计算中”等问题。
2. **多人农场全量精确档**已经具备较好的 GPU 基础（位图、窗口得分表、topK 内核都在），主要缺口是：topK/位图/得分表的**策略上限**、K>8、scatter 大、>400k 位置、大表显存、以及 topK 之后仍全在 CPU 的局部交换/并集评分/工具人；这些可以靠 GPU 分块/扩内核逐项消除，不需要 CPU 兜底。
3. **多人农场快速全图档**的最大热点是 `chunkWeight` 群系权重（粗采样阶段约 85% 预算、其中 85–90% 是串行群系回调），当前没有任何 GPU 群系内核。若不接受“群系权重属于输入准备、可留 CPU”的宽松定义，则快速档在严格 GPU 模式下要么实现 GPU 群系采样（大工程），要么**该模式不提供 GPU 执行**（只允许切 CPU 模式），不能继续把 CPU 权重算作 GPU 模式。
4. **单人环形**默认加权路径、**图案搜索**的许多分支（非 AMD、>32×32、开启缓存、关流式开关、命中上限）当前仍是 CPU；扫描/建缓存的大范围已经会 GPU 分块，不因范围回退。
5. **CPU 模式基本干净**：计算路径不注入 `GpuScan`；仍会触碰 OpenCL/GPU 的只有显式“检测一次”和系统 GPU 利用率监控（非计算）。主要是状态/指标错误（关闭后仍显示可用、CPU prescan 成功却标 GPU 等），需要一并修正。
6. 建议先做**共享的严格后端框架 + 真 GPU 自检**（所有模式受益），再按“多人精确 → 图案/扫描 → 环形 → 多人快速”的顺序消除各模式回退；自检不通过/未支持的阶段必须在模式层面明确不可用，而不是运行期偷偷换 CPU。

## 2. 现状调研

### 2.1 GPU 自检：现在只是“OpenCL 能初始化”

| 项 | 现状 | 证据 |
|---|---|---|
| 设备准入 | 枚举 `GPU` 后枚举 `CPU`，会给 OpenCL CPU 设备打分并在无独显时接受；`available()` 不保证是物理 GPU | `src/gpu/GpuSession.cpp:146-151,315-380` |
| 内核校验 | 只强制 `scan_java_slime`、`scan_bedrock_slime`；words/annulus/density/H1/phase/pattern/sample/windowScores/multiFarmTopK 创建失败都被当“可选”，`available()` 仍为 true | `GpuSession.cpp:468-533` |
| 执行/正确性 | 自检不执行任何内核；不验证窗口得分/topK/pattern/H1/sample/annulus 的 CPU-GPU parity；不测试输出/缓冲分配；不检查 `CL_DEVICE_MAX_MEM_ALLOC_SIZE`（除 H1-phase 特例） | `GpuSession.cpp:245-443`；`MultiFarmFastPlanner.cpp:2597-2752` 的 parity 只被测试/bench 调用 |
| 失败时 | 每个调用方各自决定回退或报错；`m_ready` 一旦成功不再失效；没有运行期 device-loss 处理；崩溃标记只包 probe，不包搜索 | `ClApi.h`；`MainWindowConfig.inc:429-487` |
| UI 自检 | “检测一次”= 重新初始化；benchmark 只测吞吐、不验 parity、失败不影响可用性；GPU 叠加层提示“可用”；文案仍写“GPU 不一定比 CPU 快…内存不足自动回退 CPU” | `QmlUiBridge.cpp:2159-2171,2301-2320`；`GpuOverlay.qml:69-135`；`MainWindow.cpp:1168-1256` |
| 已有“严格”雏形 | `SearchOptions::gpuRequired` 只在 SlimeEngine 部分分支生效：GPU 扫描/图案某分支失败会报错；但跳过 GPU 的门禁不会触发它，ring/multi-farm 完全没有该标志 | `SlimeEngine.h:300-302`；`SlimeEngine.cpp:1547-1560,1817-1819,1833-1842` |

结论：**自检把“初始化成功”误当成“GPU 可以严格完成全部任务”**；且设备身份、内核清单、内存契约、运行期失效均未覆盖。

### 2.2 多人农场全量精确档

现状：`gpuRequested → gpuUsed/gpuScoreUsed/gpuTopKUsed` 全部是“尽力而为后记录实际”，任何失败都继续 CPU。

| 阶段 | GPU 模式当前行为 | 回退/CPU 触发 |
|---|---|---|
| 范围校验 | 大于 `32M` 区块格直接拒绝（精确档输入上限，不是回退） | `MultiFarmPlanner.cpp:409-418`、`MultiFarmGpuLimits.h:27` |
| 史莱姆位图 | GPU `scanRectWords` 预取，CPU 展开为 grid | 显存估算上限（未知显存 16M 格、否则 `(VRAM/8)/9`）；失败/短输出 → 整表 CPU 回调填格。**权重 `chunkWeight` 永远 CPU** | `Planner.cpp:425-471,548-560`、`GpuLimits.h:83-90` |
| 窗口得分表 | GPU `windowScores` | 位图未成功、候选为 0、候选数超 VRAM 估算上限（未知显存 8M、否则剩余 VRAM/8）；失败/尺寸不符 → CPU 前缀和 frame（512MB 预算），再不行逐窗口 CPU | `Planner.cpp:485-636,744-782`、`GpuLimits.h:92-104` |
| RMQ/前缀/掩码 | 即使在 GPU 成功路径也由 CPU 构建：行 RMQ、满覆盖上界、microcell 前缀、mask 模板（micro≤256MB，超限/K>8 退 CPU mask 路径） | `Planner.cpp:620-682,820-857` |
| 候选池 topK | GPU 批量 topK | 门槛：候选点阵≤20,000、poolN≤32（K≤8）、位置≤400,000、位置×poolN≤6,000,000、bounds 均匀/表内、env 开关；调用失败/输出不合法 → 全部位置改 CPU 扫描。校验只查大小/范围，不验排序/内容 | `Planner.cpp:1125-1129,1882-2038` |
| 候选之后 | 局部交换/并集评分（容斥或 mask）、剪枝、合并、初始解、最终 plan、AFK 工具人集合覆盖全在 CPU | `Planner.cpp:1159-1180,1604-1728,877-924`；`MultiFarmTools.cpp` 无 GPU 调用 |
| 实测 | 默认 half128/scatter64/K4：总 822ms，GPU topK 434ms，eval 墙钟 41ms，候选 CPU 线程累计 18ms；topK 之后 CPU 仍有局部搜索 + 工具人等 | `docs/research/multi_farm_gpu_topk_2026-12-25.md` |

补充：`SLIME_MULTI_NO_GPU_TOPK`（调试开关）只要存在即关闭 GPU topK；`SLIME_MULTI_PRUNE` 还能把路径切回旧 CPU mask 路径；这些不应在严格模式的生产路径里生效。

### 2.3 多人农场快速全图档

- 全局/局部的**路径选择先按 CPU 估算**：全局栅格要求 ≤5,000,000 格/64MB 且“预估 CPU 回调建表时间 ≤ max(30% 预算, 60ms)”（无限预算 30s）；不满足直接走局部模式。局部模式 GPU 只做“稠密位图瓦片”，还要求 ≥2 个连续任务、bbox≤2,097,152 格、bbox≤75% 面积和；否则 CPU 栅格。
- 即使用 GPU 表/瓦片成功：**群系权重 `chunkWeight` 全部 CPU**；候选抽样、排序、局部交换、并集评分、初始解、合并、AFK 工具人都 CPU；瓦片只替 GPU 位图/去重权重调用。
- GPU 表限制 `min(8,388,608, fastGpuScoreTableCandidateLimit)`；瓦片首次失败本轮 `tileDisabled`，已成功瓦片留下 `gpuUsed=true` 但 `tileSkipReason` 不进报告（部分回退静默）；位图失败原因在 GPU 分数成功时被隐藏。
- 既有研究：快速全图粗采样阶段约 85% 预算，85–90% 又是串行群系权重回调；局部瓦片只省 ~1–2%；全局模式下 GPU 表把候选 CPU 时间 2588→647ms（线程累计），但 CPU 并集评分仍 ~2501ms，墙钟 740→372ms（half1024/scatter128/K2）。

结论：快速全图档目前**不是“GPU 模式”**，GPU 只加速其中一小段；其主成本是 CPU 群系回调。这是严格化最大的决策点/工程量。

### 2.4 其它模式（单人环形、图案/扫描、建缓存）

| 模式/阶段 | GPU 模式现状 | 关键回退/缺口 |
|---|---|---|
| 扫描/建缓存大范围 | 分块 `runChunked` 继续用 GPU；不完全用 CPU | 已完成缓存覆盖时直接 CPU 短路（可视为语义跳过，但当前报告不区分）；`gpuRequired` 只在 `gpuScanAttempted` 时生效，provider 不可用/失效会绕过报错走 CPU；`scanRectWords` 失败静默退到 `scanRect`（仍 GPU，但不是 word 路径）；输出无 `MAX_MEM_ALLOC` 检查 |
| 图案匹配 | GPU `pattern_stream` 只在高门槛下启用 | 需 `SLIME_GPU_PATTERN=1`（默认设置可能开）、**仅 AMD**、非缓存/非构建、pattern≤32×32；否则 CPU 匹配。命中上限 4M（或 host 预算/32，最小256）；超限通常失败/CPU。NVIDIA/Intel/大图案/缓存叠加时默认就是 CPU |
| 环形 K3 预筛 | GPU `prescanSeeds` | 失败→seed 缓存/CPU 位图预筛/CPU 方块预筛/随机采样；band 命中上限 8M，超限逐级提阈值甚至跳过 band（质量变化），结果可能部分 |
| 环形规划/评分 | 默认 Java/Bedrock≥1.18 **加权路径全 CPU**；仅非加权 `annulusCoverage`；`sampleRingScores` 在 scatter/>20M 等条件且无缓存才用 | 无 `gpuRequired`；失败静默 CPU；加权路径使用 CPU 群系权重；H1 phase 仅 AMD/特定条件，失败退旧 H1（仍 GPU，不是 CPU）；H1 前置 rare-hit 预处理在 CPU |
| 其它 | AFK 旧对话框/缓存页/地图无 GPU、几何投影/高度/严格统计/细化均 CPU | 这些是纯 CPU 功能，不是 GPU 回退，但需在后端矩阵中明确 |
| CPU 模式 | 计算路径无 GPU 泄漏；H1 只在已有 `GpuSession` 内；配置/启动不自动探测 | 仍会碰 OpenCL/GPU 的：显式“检测一次”（即使开关关闭）；PDH GPU 利用率监控（非计算）。关闭 GPU 后 `m_gpuAvailable/m_gpuScan` 未清，叠加层仍可能显示“可用” |

### 2.5 指标/文案与“实际后端”不一致

- `m_activeSearchUsesGpu` 在开始时按“已注入 GPU”置 true，结束才按实际改；`patternGpuActive` 只看注入；环形 `ringSearchUsesGpuNow()` 只看预筛的 `gpuRuntimeUsed`，之后长时间 CPU 后处理也显示 GPU，GPU `sampleRingScores/annulusCoverage` 反而显示 CPU；CPU 预筛成功时进度/计时仍标 GPU。
- 报告里有 `候选池预筛未用 GPU`、`GPU：已用于…` 这类“部分使用”文本，严格模式下应删除“部分”，改成“GPU（自检通过，全阶段）”或直接报错。
- 文档与 UI 仍承诺“自动回退 CPU”（`gpuSummary` 等），必须随严格模式改写，否则用户预期自相矛盾。

## 3. 严格模式的目标架构

### 3.1 后端是一次性的、不可降级的

```text
用户选择 BackendMode:
  CPU  ──► CpuBackend（不加载 OpenCL；无 GpuScan；无 self-check/benchmark）
  GPU  ──► GpuSelfCheck（真实 GPU + 清单 + parity + 分配契约）
             ├─ FAIL → 明确原因；允许本次 CPU（唯一例外；用户可见）或阻止启动
             └─ PASS → GpuBackendLease（只暴露 GPU 调用；失败即任务失败）
```

- `GpuBackendLease` 取代到处传 `GpuScan*`、到处判 `if (opts.gpu && ...)` 的结构；planner/engine 拿到的不是一个可空指针，而是已通过自检的后端租约。
- GPU 模式下的每个阶段只有两条路：**GPU 成功** 或 **任务失败（带内核名/错误码）**。不存在“CPU 重跑这个阶段”。
- 运行期错误（device lost / `CL_OUT_OF_RESOURCES` / kernel launch 失败 / 输出长度不符）→ 任务失败、撤销租约/自检通过状态、写诊断；不返回成功、不自动重跑 CPU。用户可重跑自检或显式切 CPU 重来。
- CPU 模式使用 `CpuBackend`：不构造 `GpuSession`，不解析 `SLIME_GPU*` 环境变量，不运行 benchmark/self-check。显式“检测 GPU”改为走“启用 GPU”流程（或明确标为仅检测的显式动作，不算计算）；PDH 监控不算计算，可保留。

### 3.2 真 GPU 自检（先于任何搜索）

一次性自检应返回结构化报告（不是单个 bool）：

1. **真实设备准入**：`CL_DEVICE_TYPE_GPU`，`CL_DEVICE_AVAILABLE`；拒绝 CPU/加速器设备；记录厂商/名称/驱动/OpenCL 版本/`maxMemAlloc`/`globalMem`/max work-item/work-group/local mem。
2. **能力清单（按模式）**：每个模式声明它需要的内核/路径；缺任何一个 → 该模式自检失败（不再有“可选内核”静默）。例如：
   - 扫描/构建：`scan_java_slime`/`scan_java_words` + Bedrock 对应；
   - 图案：扫描 + `pattern_stream`（先去掉 AMD/≤32/缓存/开关门槛，或明确该模式不支持）；
   - 多人精确：扫描 + `window_scores` + `multi_farm_top_candidates` + 局部/工具人/权重新内核；
   - 环形：`prescan`/`annulus_cov`/`sample_ring_scores`（按加权/非加权）+ 需要的新内核。
3. **功能 parity（不是性能门槛）**：每个必需内核用小型确定性 fixture 对比 CPU 参考实现，包含负坐标、非 64 对齐尾块、边界、tie 顺序、padding、越界 clamp；至少 `scanRect/scanRectWords`、`windowScores`、`multiFarmTopK`（含 ties/poolN 边界）、fast 现有两个 parity（`fastGpuScoreTableParity` / `fastGpuTileRasterParity`）、`sampleRingScores`、`annulusCoverage`、`pattern_stream`、H1/phase。失败则自检失败并列出内核/用例。
4. **分配与调度契约**：定义最大单次缓冲区（由 `CL_DEVICE_MAX_MEM_ALLOC_SIZE` 与自检分配压力测试决定），自检实际分配/写入/回读该上限大小的缓冲；运行时所有工作按此上限**分块**，不再按“这次范围/VRAM 估算”决定走不走 GPU。
5. **运行期失效**：记录自检时间/设备/驱动/内核源哈希；任何运行期 GPU 错误使能力失效。崩溃标记扩大到整个 GPU 搜索周期（现在只包 probe），下次启动能区分“驱动崩”并撤销 GPU 可用状态。
6. **不通过的门槛**：`window_top`/显存估算/范围大小/候选数/位置数/耗时估计不再作为自检或回退条件；只保留真正的输入合法性（坐标范围、精确档 32M 格上限等）与内存分块。

### 3.3 用分块/分片消灭“范围/容量”回退

原则：**范围改变处理次数，不改变后端**。现有可复用模式：`runChunked`、`pattern_stream` z-band、density/H1 tiling、fast dense tiles、prescan bands。

- **多人精确 topK**：去掉 `positionCount≤400k`、`entries≤6M`、`candidateCount≤20k`、`poolN≤32`：
  - 按 chunk（位置数×poolN 预算）多次调用同一 GPU 内核；每 chunk 前检查 cancel/时间预算（时间预算到 = 搜索提前结束/返回当前最优，不是回退）。
  - `poolN` 扩展：通用 top-K（多轮选择/阈值/radix/分片归并，或按 K 选不同 kernel 模板），不再以 32 为硬门槛；`K>8` 的并集评分也必须在 GPU 上完成（见 §3.4）。
  - 大 scatter 的 `distance prefilter`：GPU 实现与 CPU 相同的“距搜索中心最近 kMax 个候选（边界按 nz,nx）”语义，再对选中集合做 top-pool；或用 GPU 距离阈值二分 + 边界排序。不得改成“全量 top score”而改变结果。
  - 输出按 chunk 回读，内存有界。
- **多人精确位图/窗口表**：
  - 当前 10GB 卡已能覆盖 32M 格精确档；低显存时改为 GPU 分片/流式：位图按 z-strip 分块（沿用扫描 tiling）、窗口得分按 nz 带分块，或使用 host-visible/零拷贝 buffer（慢但仍是 GPU 计算）；不再因 `(VRAM/8)/9` 上限切 CPU。
  - 大表无法一次性常驻时，按 tile 重算/流式读取；严格模式下宁可慢，不 CPU 重建。
  - 权重仍需要输入（见 §3.4）；如果不能 GPU 生成，就不能把它算作“已 GPU 完成”。
- **图案/环形**：命中上限改为分块输出/流式回收，不降级 CPU；移除 vendor/32×32/缓存/流式开关等“跳 GPU”门禁（要么自检要求，要么该模式不支持）。
- **快速全图**：去掉按 CPU 耗时选全局/局部（两者都必须在 GPU 完整执行）；局部瓦片门槛、表上限、tile 失败回退都不能再触发 CPU。

### 3.4 GPU 模式下仍会留在 CPU 的“真正计算” —— 必须先决定

下面这些不是性能小项；在“严格模式”下必须明确是 **GPU 化**、**白名单宿主阶段** 还是 **GPU 模式不支持该功能**：

| 计算 | 当前规模/备注 | 可行方向 |
|---|---|---|
| 群系权重 `chunkWeight`（cubiomes Java/Bedrock） | 快速档粗采样 85% 预算、其中 85–90%；多人精确/环形加权也依赖；无任何 GPU 内核 | ① 写 GPU 群系采样内核（跨版本/噪声/旋转，大工程、parity 风险高）；② 明确列为“输入准备”白名单（则快速档仍是 CPU 主导，可能不符合用户诉求）；③ 严格 GPU 模式禁用快速/加权环形 |
| 多人精确：局部交换 + 并集评分（容斥/mask） | topK 成功后仍 CPU；默认 eval 墙钟 41ms、局部搜索线程累计约 347ms、micro/mask 构建更多 | 可做 GPU per-position 局部搜索/并集评分内核（数据依赖顺序、候选池小，需设计；慢但允许） |
| 多人精确：AFK 工具人集合覆盖、最终 ScoreMap、初始解 | 工具人 29ms；其余小但仍是搜索决策 | GPU 覆盖评分 + 主机小规模选择；若要求零 CPU 则需整套 GPU/主机边界重写 |
| 多人精确/快速：RMQ、前缀和、掩码模板、microcell 前缀 | 为剪枝服务的 CPU 数据结构 | GPU 前缀/归约内核，或在 GPU 内核内部直接计算（不再主机建表） |
| 环形：加权覆盖/前缀和、高度细化、严格统计、投影 | 默认加权路径全是 CPU；GPU 仅可选 lookup | GPU 前缀/覆盖内核；高度/投影/细化可 GPU 化或明确为白名单 |
| 图案：CPU 匹配 fallback | 多分支当前 CPU | 扩 GPU `pattern_stream` 到所有设备/尺寸/缓存组合；否则模式不支持 |
| H1/H1-phase：CPU rare-hit 预处理、主机 top-K/排序 | 现有 GPU 路径也混 CPU | 将预处理搬 GPU；top-K 分块 GPU；否则不算全 GPU |

**建议的“严格”定义（推荐）**：只允许用户可见的宿主工作（I/O、配置、调度、取消/进度、结果格式化、极小的最终 tie 排序）；**所有决定搜索结果的计算阶段（含权重、候选、评分、剪枝、局部搜索、工具人覆盖、模式匹配）必须由所选后端完成**。按此定义，快速全图/加权环形在 GPU 群系内核完成前**不能提供 GPU 模式**，而不是悄悄跑 CPU。

## 4. 建议实施顺序（待确认后动工）

### Phase 0：严格模式契约与自检基础（所有模式共用）

- 定义 `BackendMode`、`BackendLease`、`CapabilityManifest`、`SelfCheckReport`；统一注入点替换 `gpuScanForNewRun()`/原始 `GpuScan*` 的可空语义。
- 自检：真实 GPU 设备、全部必需内核清单、每内核 parity、分配契约、设备/驱动/源哈希、运行期失效、崩溃标记扩到搜索期；UI 自检显示逐项结果与失败原因。
- 运行期 GPU 错误 fail-loud；只有自检失败才允许 CPU；CPU 模式不触碰 OpenCL。
- 清理“请求/实际”双轨指标；改为“后端=GPU/CPU + 自检通过 + 阶段证据”。
- 先落测试：fake GPU 缺内核/parity 失败/分配失败→自检失败；通过自检后中途失败→任务失败且 CPU 候选函数 0 次调用；CPU 模式 GPU 调用计数 0。
- 更新 UI 文案（删除“自动回退 CPU”等），把现有回归测试中“期待回退”的断言改为“期待错误/自检失败”。

### Phase 1：多人农场全量精确档严格化（最先恢复用户直接关心的模式）

- 去掉 topK 的 20k/32/400k/6M/env 门槛：位置 chunk、通用 poolN/K、大 scatter 的 GPU distance prefilter、表内/非均匀 bounds 稳健处理、chunk 间取消/预算。
- 去掉位图/得分表的 VRAM 回退：分片/流式/零拷贝；大表 tile；运行期 OOM 明确失败。
- 移除 GPU 表上的 CPU frame/RMQ 作为“GPU 模式路径”：改为 GPU 剪枝/RMQ 内核（或直接在这些阶段做 GPU 计算）；CPU frame 仅留在 CPU 模式。
- 将局部交换/并集评分、工具人覆盖、最终 plan 计算迁 GPU（或经确认列为白名单）。
- 权重：若群系权重不能 GPU 化，则按 §3.4 决定“白名单/禁用精确档”的取舍（精确档权重规模较小，但严格定义下仍需决定）。
- 回归：与 CPU 同 seed/参数逐位对比；覆盖大 scatter、K>8、>400k 位置、负坐标、大表、低显存模拟；取消/预算；GPU 中途失败必须报错。

### Phase 2：图案/扫描与建缓存严格化

- 移除 `gpuRequired` 的绕过；未通过自检/缺少内核不得启动 GPU 任务。
- 图案：去掉 AMD/32×32/缓存/`SLIME_GPU_PATTERN` 门槛（对应扩内核），或明确该模式只能在 CPU 模式；命中上限分块；去掉词→字节静默降级或将其纳入自检/诊断。
- 建缓存的完整缓存命中属于语义跳过，可保留但需标明；扫描分块已是 GPU，不因范围回退。
- 环形：先补 `gpuRequired` 与不静默回退；预筛 band cap 分块/质量规则；非加权 annulus/sample 内核移 CPU 前缀；加权环形 GPU 化（依赖群系权重决策）或 GPU 模式禁用。

### Phase 3：多人农场快速全图档

- 若决定“GPU 模式支持快速档”：实现 GPU 群系权重内核/或整条快速档 GPU 路径（粗采样、候选、局部搜索、并集、工具人）；去掉 CPU 估算路径选择、瓦片门槛、表上限、部分回退。
- 若不实现：GPU 严格模式下该模式置灰并显示原因，用户需切 CPU 模式；不再出现“GPU 模式下快速档主要烧 CPU”。
- 预期：快速档严格 GPU 版本可能很慢；按用户要求不以速度为门槛，但需保留取消与时间预算语义（预算到→返回当前解，不算回退）。

### Phase 4：收尾

- 更新文档/截图/自检 UI/硬件面板/结果报告；删除全部“回退/部分 GPU”文案及环境开关（保留仅测试注入的旋钮，严格模式不接受）。
- 全量回归：parity、取消/预算、真假自检、多设备（无真实 GPU/OpenCL CPU 设备/驱动缺失/崩溃标记）、QML 状态矩阵、性能对比（只记录，不设门槛）。
- 版本发布另行确认；不随本方案自动 bump/发布。

## 5. 需要你确认的决策

1. **范围**：严格化是只做多人农场，还是全应用（扫描/图案/环形/快速档）？建议：**全应用**，但按上面顺序分阶段交付；先交付共享自检 + 多人精确档。
2. **“严格”的边界**：是否接受仅允许宿主 I/O/调度/格式化，把群系权重、局部搜索、并集评分、工具人覆盖都算搜索计算？建议按 §3.4 的严格定义。若你接受“群系权重属于输入准备、可留 CPU”，方案会大幅变小，但快速档仍会 CPU 主导，需要你明确接受。
3. **GPU 做不了的模式怎么处理**：推荐“该模式在 GPU 模式下不可用（置灰并说明，可切 CPU 模式）”；不建议让整个 GPU 模式不可用，也不建议静默保留混合。涉及快速全图档、加权环形、大图案等。
4. **自检触发与 CPU 例外**：推荐 GPU 启用时/启动时自动完整自检，通过才允许 GPU 搜索；**只有自检失败**才允许本次整体转 CPU（显式提示）；运行期 GPU 失败→中止并撤销自检，不自动转 CPU。CPU 模式不自动探测 OpenCL；显式“检测”只作为启用流程/手动工具，不算搜索。
5. **范围硬上限**：精确档现有 32M 格输入上限建议保留为“输入不合法”报错，不当作回退；是否要求进一步扩大/取消？若取消需同时解决 GPU 坐标/int32 与分块。
6. **调试开关**：`SLIME_MULTI_NO_GPU_TOPK`、`SLIME_MULTI_PRUNE`、`SLIME_GPU_PATTERN` 等会改变执行后端的开关，严格模式下建议全部忽略/移除（只保留测试专用注入）；你希望保留哪些？
7. **群系权重的路线**（若 `3` 选“做”）：A. 投入 GPU 群系采样内核（工程师期大、跨版本 parity 风险高）；B. 先禁用快速/加权环形的 GPU 模式，后续再评估；C. 把权重列为输入准备白名单（不符合“CPU 主导”的严格直觉，但保留功能）。

### 用户已确认（2026-12-26）

1. **范围：所有**（扫描/缓存、图案、单人环形、多人精确、多人快速全图档）。
2. **全部 GPU 化**（GPU 模式下）：权重、局部搜索、并集评分、工具人覆盖也按 GPU 目标处理。
3. **尝试编写使 GPU 可以做**；实在做不了的，在最终总结说明原因；**暂时不加置灰/禁用提示**。
4. 最终目标是全部 GPU 化。
5. 自检/CPU 例外按建议执行：GPU 启用或启动时自动完整自检，通过才允许 GPU 搜索；只有自检失败允许整次转 CPU；运行期 GPU 失败不自动转 CPU。CPU 模式下显式「检测一次」仍允许作为手动工具（不参与计算）。
6. **不同意“保留 32M 上限 / 禁用调试开关”**：当前不可行就尝试变成可行；实在不行在总结说明。实施时不得以这些理由预先限制/切回 CPU。

**实施方式**：`feat/strict-backend` 分支 + 每工作流独立 git worktree/branch（便于单独回滚与并行）：
`feat/strict-selftest`、`feat/strict-pattern`、`feat/strict-ring`、`feat/strict-fast`、`feat/strict-mf-exact`、
`feat/strict-biome`。所有改动只在本地分支/本地包；不发布 Release。

## 6. 风险与代价（提前说明）

- **性能**：严格 GPU 之后，范围大/K 大/scatter 大时 GPU topK 与全量搜索会明显更慢（这是需求接受的取舍）；不得再按耗时/预算/显存估算自动切 CPU。取消与时间预算仍应有效，但 GPU 大 batch 需要切 chunk 才能及时响应。
- **改写量**：不是删几个 `if`；需要 GPU 分块/tile、通用 topK、distance prefilter、GPU 剪枝/局部搜索/工具人、自检 parity、后端租约与 UI/测试整改。若按严格定义，快速全图与加权环形还存在“群系权重 GPU 化”的大工程/功能取舍。
- **正确性**：GPU 内核必须与 CPU 逐位/同序一致（尤其 topK tie、distance 边界、并集评分、工具人贪心），必须把 parity 纳入自检，而不是只在测试里。
- **稳定性**：取消/预算、chunk 边界、输出回读、显存不足、device-loss、崩溃标记、线程/内存峰值需专门测试；运行期失败必须明确可见，不能伪装“完成”。
- **用户体验**：GPU 模式可能更慢、部分模式不可用；需要 UI 明示、模式置灰原因与“切 CPU 模式重新开始”的引导，而不是静默切后端。
- **当前测试/文档反向约束**：许多现有测试/文案断言“自动回退 CPU/GPU 仅部分使用”，实现时必须同步改写；QML matrix、探针、GPU 自检断言、`gpuSummary`、`GpuOverlay` 都会受影响。

## 7. 本轮未做的事

- 未修改任何 `src/`、`tests/`、`assets/`、配置或构建产物；仅新增本调研/方案文档。
- 未提交新版本、未发布、未刷新本地包、未动 `dist/` 与用户配置。

> 以上为**调研阶段**的状态；后续已按用户确认实施并发布 v3.19.0.0，见文首与进度记录。
