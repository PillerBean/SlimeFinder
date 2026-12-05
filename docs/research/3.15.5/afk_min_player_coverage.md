# 3.15.5 多人农场假人最小玩家数完整覆盖（AFK min-player coverage）

> 分支：`afk-minplayers-3155`（基于 `cd5aae7`，3.15.5 开发基线）。
> 核心：`src/core/MultiFarmTools.h/.cpp`；接线：`src/core/MultiFarmPlanner.*`、
> `src/core/MultiFarmFastPlanner.cpp`；门槛：`src/core/BiomeMap.*`（`isJavaVersion118OrLater`）；
> GUI：`src/gui/mainwindow/MainWindowMultiFarm.inc`、`MainWindowRingMap.inc`、
> `MainWindowSelfTest315.inc`；测试：`tests/integration/multi_farm_tools_test.cpp`、
> `multi_farm_test.cpp`、`multi_farm_fast_test.cpp`、`multi_farm_prune_equiv_test.cpp`、
> `tests/unit/test_slime.cpp`。验证日期 2026-12-06。

## 1. 需求与锁定规格

本轮（3.15.5 A2 工作流）用户已确认的锁定规格：

1. **仅 Java 1.18+**：世界最低层 Y=-64，农场平台（目标格所在层）Y0 = -63；更低 Java 版本
   在搜索入口（GUI）直接拒绝，不启动后台线程、不消耗时间预算；基岩版仍不支持。
2. **假人只放在平台上方、同一固定高度**：Y = Y0 + 25 = **-38**；不做逐假人任意 Y 搜索、
   不使用地形高度。
   Δ = 25 > 24 ⇒ 24 格禁刷球够不到平台层（平台层没有禁刷区/内孔）；128 格球与平台层
   （2D）的交是半径 **R = sqrt(128²-25²) ≈ 125.536** 的实心圆盘。
3. **目标集合** = K 个窗口并集内全部有效史莱姆 1×1 格（窗口并集 ∩ 史莱姆区块 ∩ 权重>0），
   不是窗口面积本身。
4. **硬约束 = 完整覆盖**：全部目标格都被 ≥1 个激活圆盘覆盖，且不在任何 24 禁刷圆盘内
   （未覆盖目标格 = 0、禁刷违规 = 0）。
5. **主目标 = 最少玩家数；次目标 = 减少圆盘内非目标格 / 圆盘重叠**（局部改进，非全局最优）。
6. **窗口得分 scoreScaled 仍是旧口径**（搜索/同分/剪枝语义不变），本模块只做后处理。
7. 平台层上就是 **2D 等半径圆盘集合覆盖**：确定性贪心 + 未覆盖修复 + 冗余删除 +
   2→1 交换 + 次目标微调；有界、可取消；`coverage.exact` 标记近似；未覆盖/禁刷违规显式输出。
8. 精确档与快速全图档共用同一套后处理（`buildMultiFarmTools`）。

## 2. 模型

### 2.1 锁定几何

设平台层 Y0=-63，假人 i 位于 (Xi, Yi, Zi)，Yi 固定 -38；目标格位于 (x, -63, z)：

```
R²  = 128² - (Y0-Yi)² = 128² - 25² = 15759     ← 平台层激活圆盘半径平方（R≈125.536）
r²  = 24²  - 25² < 0                            ← 24 禁刷球与平台层无交 ⇒ 无禁刷区
覆盖：∃i, (x-Xi)² + (z-Zi)² ≤ R²
可刷：覆盖 ∧ ¬∃i, (x-Xi)²+(z-Zi)² ≤ r²        ← 固定几何下后一项恒真
```

实现上半径仍按通用 ΔY 公式计算（`multiFarmActivationRadiusSquared` /
`multiFarmSuppressionRadiusSquared`）：评估函数仍是 3D 球体在平台层的精确交集，因此
`evaluateMultiFarmToolCoverage`/`auditMultiFarmToolCoverage` 也可用于其它 Y（测试/对照），
但**优化器只输出 Y=-38 的假人**。

### 2.2 目标集合与统计

- 目标按 16×16 区块位掩码存储（`MultiFarmToolChunk`：`blocks` 4×uint64）；
- `rawBlocks / rawScoreScaled`：全部目标格/加权得分（与旧 `plan.scoreScaled` 同口径）；
- `coveredBlocks`：被 ≥1 个激活圆盘覆盖；
- `suppressedBlocks`：落在任一 24 禁刷圆盘内（固定几何应为 0，作为违规显式输出）；
- `effectiveBlocks = covered ∧ ¬suppressed`；`uncoveredBlocks = raw - effective`；
- 恒等式：`effective + uncovered = raw`；
- 次目标指标：`diskAreaBlocks`（各圆盘整数格面积和）、`nonTargetDiskBlocks`
  （圆盘内非目标格，含重叠）、`overlapBlocks`（目标格被 >1 盘覆盖的重复计数）。

### 2.3 与 3.15.2 旧模型的差异

| 项 | 3.15.2（旧） | 3.15.5（本轮） |
|---|---|---|
| 版本前提 | Java（1.18+ 与旧版都接受） | **仅 Java 1.18+**，GUI+核心双门槛 |
| 平台层 | 可配置（默认 39，可 `spawnPlaneY`） | **锁定 Y0=-63**（世界最低层 -64 + 1） |
| 假人 Y | 自动 39 / 可手动 / 可分层 | **全部固定 -38**（平台上方 25 格） |
| 禁刷区 | 24 格球并集扣除（真实损失） | Δ=25 ⇒ **平台层无禁刷区**（保留 3D 通用评估） |
| 主目标 | 有效覆盖最大化（近似） | **最少玩家数 + 完整覆盖硬约束** |
| 有效覆盖字段 | `effective/suppressed/unactivated*` | `coverage`：`complete/uncovered/suppressed/...` |
| 窗口得分 | 旧口径 | **旧口径不变**（独立重建逐位相等） |

## 3. 算法（`MultiFarmTools.cpp`）

### 3.1 候选中心

1. 目标区块按 (cz,cx) 排序（输入容器顺序无关 ⇒ 确定性）；
2. 目标包围盒外扩 `ceil(R)+16` 格，按 16 格网格 + 区块中心生成候选；候选位置数超过
   `maxCandidates×8` 时自适应加粗间距（×2，最多 4096）；仍超限则按排序后的等距抽样减半；
3. 候选总数上限 `maxCandidates`；每个候选只保留与目标区块的交集掩码条目
   （`ActEntry`），条目总数上限 `maxEntries`（超限直接减半候选数重试）；
4. 去掉不覆盖任何目标格的候选。

### 3.2 确定性贪心（整块优先 + 新增目标格次之）

每步选一个候选，收益按**词序**比较：

```
primary   = 由「未完整」变为「完整覆盖」的目标区块数（kFullChunkBonus=64 也用于修复阶段）
secondary = 新增有效目标格数
tie-break = 新增激活格数；再并列取候选顺序最前者
```

原因：纯按新增格贪心会把假人浪费在「很多区块只差几格」的碎边上（稀疏史莱姆目标下实测
多 1~3 个假人）；「整块优先」把目标形状信息纳入贪心，同时不改变硬约束语义。

### 3.3 未覆盖修复

若贪心后仍有未覆盖格：取第一个未覆盖格（区块 (cz,cx)+格内行优先，确定性），在其周围
16 格步长、激活半径内搜索「使剩余未覆盖最少」的中心（同样整块奖励），加入并刷新覆盖；
若找不到正收益中心（例如禁刷几何导致目标格永久不可刷），显式 `feasible=false` 并保留
真实未覆盖数。固定 Δ=25 几何下该修复总能补齐离散化留下的碎边。

### 3.4 删除 / 2→1 交换 / 次目标微调

1. **删除冗余**：倒序逐点尝试删除，删后全量重算仍完整覆盖才接受（最多 3 轮）；
2. **2→1 交换**：枚举两名假人，移除后取其专属未覆盖目标格点集，用最小包围圆（Welzl，
   固定种子 0x5EED3155 ⇒ 确定性）判断能否被单个圆盘覆盖；能则用一名替代；每轮成功后重跑删除；
3. **次目标微调**：在保持完整覆盖前提下，逐假人在 ±8/±16 偏移中找「逐盘覆盖目标格数之和」
   更大的位置（减少圆盘内非目标格/重叠），最多 2 轮；
4. **最终统计**：用全量目标独立评估（`evaluateMultiFarmToolCoverage`），`coverage.exact`
   只表示放置阶段是否因规模抽样/加粗；`complete = 未覆盖=0 且未取消`。

### 3.5 确定性 / 取消 / 规模上限

- 所有顺序（目标、候选、贪心、修复、删除、交换、微调、MEC 洗牌种子）固定 ⇒ 同输入同输出；
- `opts.cancel` 原子位在所有长循环检查；取消时返回已放置部分并显式 `cancelled=true`，
  不谎报 `complete/feasible`；
- 规模上限：`maxTools=4096`、`maxCandidates=3000`、`maxEntries=400000`、
  `maxTargetChunks=20000`；超限时 `exact=false`（抽样/加粗），仍显式给出未覆盖数与违规数，
  不静默降级。

### 3.6 独立审计

`auditMultiFarmToolCoverage(chunks, tools, geometry)`：逐 1×1 格按几何公式直接重算
（不复用评估器/优化器的区块掩码路径），用于测试与交叉验证；测试中与
`evaluateMultiFarmToolCoverage`、朴素参考实现三方逐项一致。

## 4. 接线

### 4.1 核心 API

- `MultiFarmOptions`：删除 `autoToolY/toolY/autoSpawnPlaneY/spawnPlaneY`；新增
  `int javaVersionId = -1`（GUI 必须传当前地图版本；-1 = 旧测试/探针「未指定」，按锁定
  1.18+ 几何处理；核心对 ≥0 的版本再做一次 `<1.18` 拒绝兜底）。
- `MultiFarmPlan`：新增 `MultiFarmToolCoverage coverage`（含 `platformY/toolY/diskRadius/
  toolCount/raw|covered|effective|suppressed|uncovered(Blocks|ScoreScaled)/diskAreaBlocks/
  nonTargetDiskBlocks/overlapBlocks/complete/exact + consistent()`）；删除旧的
  `effectiveScore/suppressedScoreScaled/unactivatedScoreScaled/toolY/spawnPlaneY/coverageExact`。
- 精确档 `buildTools` 与快速全图档 `buildTools` 都只构造目标区块、调用同一
  `buildMultiFarmTools`，把 `built.coverage` 原样写入 plan。

### 4.2 Java 1.18+ 门槛

- `BiomeMap::isJavaVersion118OrLater(int versionId)`：按版本标签主/次版本判定
  （1.18+ 通过；1.17-、Beta、未知 id 拒绝），与 `HeightRefiner::afkBaseYForVersion` 口径一致。
- GUI：`runMultiFarmSearch` 在 Java-only 检查之后立即校验；不通过时 `addFeedback` 本地化
  提示（`ui.multiFarm.onlyJava118`）并直接返回（**不置 running、不启线程、不推进度、
  不写过程流水**）；`updateStartEnabled` 同步禁用开始按钮并用 tooltip 说明原因。
- 核心：`planMultiFarm` / `planMultiFarmFast` 在入口对 `javaVersionId >= 0` 再做一次
  拒绝（错误信息 `multi farm requires Java 1.18+ ...`）；GUI 结果文本把该错误映射为
  本地化门槛提示。

### 4.3 GUI 报告 / 自检 / i18n

- 结果文本新增/更新：`覆盖：是/否（有效覆盖 N / 目标 M 格；未覆盖 U；禁刷违规 V）`、
  `假人（工具人）：K 个（近似最少；平台层激活圆盘半径 125.535 格；覆盖统计精确：…）`、
  未完整覆盖时追加警告行、`刷怪平台层（目标格所在层）：Y=-63`、`假人固定高度：Y=-38`；
  工具列表标题改为「假人挂机点」。
- 窗口得分 raw 口径不变：GUI 群系权重仍在旧刷怪层 **Y=39** 采样（保证与 3.15.2 的
  `scoreScaled` 逐位一致）；AFK 覆盖的平台层是 -63，两者刻意分离，见 §6 局限。
- 自检新增断言：版本门槛（1.17.1 时开始禁用 + 直接调用不启动线程/不耗预算 + 核心兜底
  拒绝）、锁定几何（-63/-38）、完整覆盖/未覆盖=0/禁刷违规=0、全部假人 Y=-38。
- i18n：新增 `ui.multiFarm.onlyJava118`、`ui.multiFarm.result.coverage/coverageTools/
  coverageIncomplete`；更新 `result.toolY/spawnY/toolsHeader/note/hint`；三语 key/占位符
  一致（`check_ui_text.py` OK）。

## 5. 实验与验证

### 5.1 合成目标的完整覆盖与最少玩家数

`slime_multi_farm_tools_tests`（本机，Release，2026-12-06）：

```
dense 16x16: tools=5 raw_blocks=65536 uncovered=0 suppressed=0 R=125.535 time=32.0ms
sparse 40x40 (~10% slime): tools=14 targets=40960 covered=40960 uncovered=0 time=15.8ms
sparse 40x40 (~10%): new=14 legacy=14 targets=40960
sparse 24x24 (~10%): new=5  legacy=6  targets=15360
dense 8x8:           new=1  legacy=2  targets=16384
```

- 全部用例 `complete=true`、未覆盖=0、禁刷违规=0，且被**逐 1×1 格朴素实现**独立复核；
- 「legacy」为 3.15.2 旧环带贪心（目标区块中心 + 24..128 环带 + 整块覆盖）的对照：
  稀疏 40×40 与新优化器同为 14（旧算法在该合成上已接近下界），更小规模新算法更少；
- 稠密 256×256 方块的玩家数下界是 4（四角两两相距 255 > 圆盘直径 2R≈251，每个圆盘最多
  覆盖一个角），启发式实测 5（见 §6 局限）。

### 5.2 端到端（全史莱姆 + 权重 1，K=4，half=512）

```
integration: K=4 tools=7 platformY=-63 toolY=-38 raw=23936.000 uncovered=0 complete=1
```

- `raw=23936` 与 3.15.2 研究文档 §7.3 的同配置结果**逐位一致**（窗口得分口径未变）；
- 旧模型同配置 9 个挂机点（Y=39），新模型 7 个（Y=-38）且完整覆盖。

### 5.3 GUI 探针 A/B（无界面 `SLIME_MULTI_PROBE`，真实种子/群系权重）

A：`seed=0 center=(0,0) searchHalf=16 区块 scatter=8 地狱格 K=2 budget=1min`；
B：`seed=0 center=(0,0) searchHalf=32 区块 scatter=8 地狱格 K=4 budget=1min`。

| 配置 | 版本 | 窗口得分（raw） | 假人 | 假人 Y | 完整覆盖 |
|---|---|---|---|---|---|
| A | baseline（`cd5aae7` 构建） | 14002.331452 | 6 | 39 | — |
| A | 本分支 | **14002.331452（逐位一致）** | **4** | **-38** | 是（未覆盖 0/违规 0） |
| B | baseline | — | — | — | — |
| B | 本分支 | 16985.676047 | 4 | -38 | 是（未覆盖 0/违规 0） |

本分支结果文本（B，节选）：

```
覆盖：是（有效覆盖 17664 / 目标 17664 格；未覆盖 0；禁刷违规 0）
假人（工具人）：4 个（近似最少；平台层激活圆盘半径 125.535 格；覆盖统计精确：是）
刷怪平台层（目标格所在层）：Y=-63（Java 1.18+ 世界最低层 -64 + 1）
假人固定高度：Y=-38（平台上方 25 格；Δ=25 > 24 格禁刷半径 ⇒ 平台层无禁刷区）
```

`multi-profile`（同机，Release）：A `total=52ms plan=37ms tools=38ms accepted=10`
（≈3.8ms/方案后处理）；B `total=114ms plan=84ms tools=85ms accepted=19`（≈4.5ms/方案）。
即后处理相对搜索仍很轻（小范围总量 ~50–115ms），但比 3.15.2 旧优化器（~4–6ms/方案）略重。

### 5.4 实施中发现并修复的缺陷

1. **候选坐标高低 32 位解码转置**（partial 代码遗留）：`chunkKey` 存 (x<<32)^z，解码时
   把 x/z 弄反，导致候选中心被转置到错误位置；窗口目标不对称时**候选条目全部为空**
   （GUI 探针真实世界配置 tools=0、未完整覆盖）。修复后同一真实配置
   `tools=4 complete=1`；新增「真实群系权重（GUI 口径）」回归测试锁死该场景。
2. **cov/sup 缓冲区未初始化**：贪心首轮读取空 vector（访问违例崩溃）；改为贪心前用空玩家
   集合初始化并集缓冲。
3. **微调阶段 vector 引用失效**：持有 `players[...]` 引用后 `push_back` 触发重分配，
   悬垂引用崩溃；改为先拷贝坐标。

### 5.5 测试/验证清单

| 测试 | 内容 | 结果 |
|---|---|---|
| 全量构建（CMakePresets windows-release，MSVC + Ninja + Qt 6.11.2） | `scripts\build\build.cmd` | 通过（exit 0） |
| `slime_multi_farm_tools_tests` | 版本门槛、锁定几何（-63/-38/Δ=25/R=125.536）、圆盘边界(125/126)、Δ=3/24 通用 3D、多假人并集/跨压制、独立 audit/朴素参考三方一致、完整覆盖合成（逐格复核）、最少玩家数 vs 旧环带贪心、raw 得分独立重建逐位一致、确定性/取消/上限显式、端到端（全史莱姆 + 真实群系权重） | OK |
| `slime_multi_farm_tests` | 原 21 组冒烟/并行一致/GPU/快速档 + 更新后的 [17] 固定 Y、[18] 固定几何、[19] 完整覆盖、[20] 多假人、[20b] 版本门槛（1.18.2 接受 / 1.17.1+Fast 拒绝 / Beta 拒绝） | OK |
| `slime_multi_farm_stream_tests` / `prune_equiv_tests` / `fast_tests` / `predictor_tests` / `prune_tests` | 流式、剪枝等价、快速档、预测器、剪枝 | 全 OK |
| `slime_tests.exe --unit` | 全单元组（含新增 Java 1.18+ 判定断言） | 全部通过 ✔ |
| `slime_i18n_tests` + `scripts\qa\check_ui_text.py` | 三语 key/占位符/无 CJK/引用存在 | OK（1548 keys × 3 语言，1253 引用齐全） |
| GUI 无界面自检（`SLIME_SELFTEST=1` + `QT_QPA_PLATFORM=offscreen`） | 全 UI315 断言（含新增门槛/几何/覆盖断言） | `[UI315] ALL PASS` |
| K3 对拍（`k3_prescan_parity_probe.exe`） | GPU vs 缓存预筛逐种子一致 | 全部一致 ✔ |
| reference 对照（`tests\reference\verify_against_reference.py`） | Java/基岩扫描、严格图案、GUI 最近 N 排序 | 通过 91 项，失败 0 项 |
| GUI 探针 A/B | 窗口得分逐位一致 + 假人数/完整覆盖（见 §5.3） | 通过 |

## 6. 局限（诚实声明）

1. **优化器是启发式**：整块优先贪心 + 修复 + 删除 + 2→1 交换 + 微调，不保证全局最少玩家
   数：稠密 256×256 方块下界 4、实测 5；稀疏 40×40 与旧环带贪心同为 14（无法证明最小）。
   规模超限时置 `coverage.exact=false`（抽样/加粗），`complete` 可能为 false 并显示警告。
2. **窗口选择仍不含覆盖可行性**：窗口得分（raw）是旧的 2D 加权面积，覆盖是后处理；
   两个同分方案不会按「玩家数更少」重排（同轮语义保持不变）。
3. **权重采样层与平台层分离**：raw 得分要求口径不变 ⇒ GUI 群系权重仍在 Y=39 采样；
   AFK 平台层锁定 Y=-63。若实际在 -63 建平台，深层群系（例如 deep_dark 不刷怪）的真实
   影响**未建模**；本模型只回答「目标格在锁定 2D 几何下是否被覆盖且无禁刷违规」。
4. **单平面 / 平坦平台假设**：不建模地形、遮挡、光照、刷怪空间 2.08³、方块高度图、
   mob cap、pack spawning、模拟距离/LOD；假人坐标只有水平位置，不含碰撞/传送门实建校验。
5. **版本/平台**：只支持 Java 1.18+；Bedrock 不支持；低于 1.18 的 Java 在 GUI/核心双拒绝
   （不启动线程、不消耗预算）。
6. **取消路径**：取消时返回已完成部分并 `cancelled=true`，但可能 `complete=false`
   （GUI 状态文本区分取消/预算到期/完成）。
7. **GUI 平台可建性**：程序不校验 -63 附近是否可建平台/是否能阻止其他刷怪；用户需自行
   保证实际农场与模型一致（全假人同高、假人下方 25 格即平台层）。

## 7. 复现

```powershell
# 构建（本 worktree）
cmd /c scripts\build\build.cmd

# 核心/端到端测试
build\slime_multi_farm_tools_tests.exe
build\slime_multi_farm_tests.exe
build\slime_tests.exe --unit

# GUI 无界面自检（offscreen）
$env:QT_QPA_PLATFORM='offscreen'; $env:SLIME_SELFTEST='1'; $env:PATH="C:\Qt\6.11.2\msvc2022_64\bin;$env:PATH"
build\SlimeFinder.exe        # 期望 stdout：[UI315] ALL PASS

# GUI 多人农场探针（真实种子/群系；A/B 对照）
$env:QT_QPA_PLATFORM='offscreen'; $env:SLIME_MULTI_PROBE='1'; $env:SLIME_MULTI_SEED='0'
$env:SLIME_MULTI_SEARCH_HALF='32'; $env:SLIME_MULTI_SCATTER_HALF='8'; $env:SLIME_MULTI_K='4'
$env:SLIME_MULTI_HOURS_MILLI='60000'; $env:SLIME_MULTI_GPU='0'; $env:SLIME_MULTI_PROFILE='1'
build\SlimeFinder.exe

# 假人后处理阶段诊断（内部诊断，中文）
$env:SLIME_MF_TRACE='1'
```
