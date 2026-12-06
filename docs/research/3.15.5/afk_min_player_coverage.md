# 3.15.5 多人农场假人最小玩家数完整覆盖（AFK min-player coverage）

> 分支：`afk-minplayers-3155`（基于 `cd5aae7`，3.15.5 开发基线）；玩家数再优化分支：
> `afk-cover-3155`（基于 `b2b1be3`，3.15.5 合并基线，目标 = 在不改变完整覆盖/raw 得分/
> 确定性/取消/规模上限的前提下继续减少玩家数）。
> 核心：`src/core/MultiFarmTools.h/.cpp`；接线：`src/core/MultiFarmPlanner.*`、
> `src/core/MultiFarmFastPlanner.cpp`；门槛：`src/core/BiomeMap.*`（`isJavaVersion118OrLater`）；
> GUI：`src/gui/mainwindow/MainWindowMultiFarm.inc`、`MainWindowRingMap.inc`、
> `MainWindowSelfTest315.inc`；测试：`tests/integration/multi_farm_tools_test.cpp`、
> `multi_farm_test.cpp`、`multi_farm_fast_test.cpp`、`multi_farm_prune_equiv_test.cpp`、
> `tests/unit/test_slime.cpp`。验证日期 2026-12-06。

## 0. 结论速览（`afk-cover-3155`）

- `buildMultiFarmTools` 改为**多策略确定性贪心组合 + 更强的 2→1 合并**，新增独立集下界 API；
  硬约束仍为完整覆盖（未覆盖目标格 0、24 禁刷违规 0）、raw 窗口得分口径不变（build 流程
  完全不触碰 `scoreScaled`）。
- 玩家数实测下降（旧 → 新）：
  - 合成：稠密 256×256 方形 **5 → 4**（下界 4 ⇒ 已证最优）；稀疏 40×40 **14 → 12**；
    稀疏 24×24 5 → 5；稠密 128×128 1 → 1（已证最优）。
  - 端到端（全史莱姆、seed 12345、K=4）：**7 → 6**；真实群系权重（seed 0、K=4）：4 → 4
    （下界 4 ⇒ 该实例上已证最优）。
  - 真实配置矩阵 10 例中 5 例下降（人工构造下 10/10 均 ≤ 旧值），其中 6 例达到独立集下界
    （已证最优）。
- 代价：后处理（`buildMultiFarmTools`）约 2~2.5× 旧实现（GUI 探针 A：3.3→4.4 ms/方案；
  探针 B：4.05→10.0 ms/方案；方案总耗时 A 66→75 ms、B 156→331 ms）。仍由既有
  `maxTools/maxCandidates/maxEntries/maxTargetChunks` 与轮数上限约束，可取消、确定性不变。
- 局限：启发式，除已证最优实例外不保证全局最少；稠密方形/真实矩阵的最优性由「独立集下界 =
  构造值」证明，其余实例只报告下界与差距（见 §3.7/§6）。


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

### 3.1 候选中心（`afk-cover-3155` 修正）

1. 目标区块按 (cz,cx) 排序（输入容器顺序无关 ⇒ 确定性）；
2. 每个目标区块按 16 格网格 + 区块中心生成候选；**外扩只取 `ceil(R)`**（旧实现额外
   +16 格会把大量只覆盖空白的网格点算进候选池，稀疏分散目标下候选数虚增、触发等距抽样）；
   候选位置数超过 `maxCandidates×8` 时自适应加粗间距（×2，最多 4096）；
3. 候选总数上限 `maxCandidates`；**软上限**：位置数 ≤ `maxCandidates×5/4` 时全部保留，
   超过才按排序后等距抽样（旧实现 3095 个位置会被直接砍半到 1548，明显降低覆盖质量；
   多出的规模由 `maxEntries` 兜底）；
4. 每个候选只保留与目标区块的交集掩码条目（`ActEntry`），条目总数上限 `maxEntries`
   （超限直接减半候选数重试）；去掉不覆盖任何目标格的候选。

### 3.2 多策略确定性贪心组合（玩家数主目标）

单一贪心会因形状不同各有优劣，因此用**同一候选池**跑 3 种确定性构造策略（每种策略都在
自己的状态上跑完 §3.3 修复 + §3.4 删除/2→1），最后取玩家数最少者：

| 策略 | 每步行为 | 收益词序 |
|---|---|---|
| 0 FullChunk（旧实现） | 全局选收益最大候选 | 整块完成数 > 新增有效目标格 > 新增激活格 |
| 1 AnchorMinZ | 先取未覆盖格中 (z,x) 全局字典序最小者，只在该格可被覆盖的候选里选 | 新增有效目标格 > 新增激活格 |
| 2 AnchorCenterDist | 先取未覆盖格中离目标质心最远者，同策略 1 | 新增有效目标格 > 新增激活格 |

- 策略 0 保留旧语义：**策略 0 的贪心/修复/删除/2→1/微调流程与旧实现同解时输出逐位一致**；
- 平局保留靠前策略（策略 0）⇒ 不改变旧输出；
- 归因：稠密 256×256 方形旧策略 5 个、策略 1/2 4 个；稀疏 40×40 旧 14、策略 1 13、
  策略 2 12；集成目标（全史莱姆 K=4）旧 7、策略 1 6；真实矩阵部分实例策略 0 已最优
  （此时其余策略同数，靠平局保留旧输出）。
- 3 条策略全部顺序固定、只依赖输入 ⇒ 同输入同输出；每轮检查取消。

### 3.3 未覆盖修复

若某策略贪心后仍有未覆盖格：取第一个未覆盖格（**按 (z,x) 全局字典序**，旧实现按
「区块序 (cz,cx) + 格内序」会先选到 x 更小但 z 更大的格），在其周围 16 格步长、激活半径内
搜索「使剩余未覆盖最少」的中心（整块奖励），加入并刷新覆盖；若找不到正收益中心（例如禁刷
几何导致目标格永久不可刷），显式 `feasible=false` 并保留真实未覆盖数。固定 Δ=25 几何下该
修复总能补齐离散化留下的碎边，也是「完整覆盖硬约束」的最终兜底。

### 3.4 删除 / 2→1 合并 / 次目标微调

1. **删除冗余**：倒序逐点尝试删除，删后全量重算仍完整覆盖才接受（最多 3 轮）；
2. **2→1 合并**：
   - 枚举两名假人，移除后取其专属未覆盖目标格（残差）；轮数上限 16（旧实现只跑 2 轮，
     某些排列下会停在次优）；
   - 必要条件改为 **bbox 任一方向跨度 ≤ 2R**。旧实现用「bbox 对角线 ≤ 2R」是**无效剪枝**：
     包围盒对角线可以大于点集最大两两距离，会误杀可行合并（例如残差 bbox 151×215 但点集
     实际被单盘覆盖）；
   - 替换圆盘**优先从候选池里找**（覆盖全部残差格、候选顺序最前），找不到再用最小包围圆
     （Welzl，固定种子 0x5EED3155）+ 整数中心；两条路径都必须通过完整覆盖验证；
   - 归因：候选池圆心与构造阶段同源，接续合并成功率更高（纯 MEC 圆心会选到候选池外的整点，
     同样覆盖残差但会改变后续专属格分布，导致本来可以继续合并的解停在 1 个差距）；
   - 每成功合并一次玩家数 -1，成功后重跑删除。
3. **次目标微调**：在保持完整覆盖前提下，逐假人在 ±8/±16 偏移中找「逐盘覆盖目标格数之和」
   更大的位置（减少圆盘内非目标格/重叠），最多 2 轮；
4. **最终统计**：用全量目标独立评估（`evaluateMultiFarmToolCoverage`），`coverage.exact`
   只表示放置阶段是否因规模抽样/加粗；`complete = 未覆盖=0 且未取消`。

### 3.5 确定性 / 取消 / 规模上限

- 所有顺序（目标、候选、三种策略、修复、删除、2→1 配对/候选顺序、微调、MEC 洗牌种子）
  固定且不依赖计时/线程 ⇒ 同输入同输出（测试逐位断言）；
- `opts.cancel` 原子位在候选生成、贪心、修复、删除、2→1、微调的长循环检查；取消时返回
  已放置部分并显式 `cancelled=true`，不谎报 `complete/feasible`；
- 规模上限：`maxTools=4096`、`maxCandidates=3000`（软上限 1.25× 后仍受 `maxEntries`
  约束）、`maxEntries=400000`、`maxTargetChunks=20000`；超限时 `exact=false`（抽样/加粗），
  仍显式给出未覆盖数与违规数，不静默降级；
- 后处理工作量 = O(策略数 × 候选数 × 条目数 × 贪心步数 + 2→1 配对数 × 覆盖重算)，
  全部由上述上限与玩家数约束，不随搜索规模无界增长。

### 3.6 独立审计

`auditMultiFarmToolCoverage(chunks, tools, geometry)`：逐 1×1 格按几何公式直接重算
（不复用评估器/优化器的区块掩码路径），用于测试与交叉验证；测试中与
`evaluateMultiFarmToolCoverage`、朴素参考实现三方逐项一致。

### 3.7 最少玩家数下界（`multiFarmToolPlayerCountLowerBound`，研究/测试用）

独立集论证：若目标格集合中存在两两水平距离 **> 2R** 的子集 W，则任一激活圆盘至多覆盖 W
中的一个格 ⇒ 至少需要 |W| 个假人。实现：

- 收集目标格（权重>0 且含目标格的区块，按 (cz,cx) 排序）；
- 防御性上限：目标格 > 65536 时按固定步长抽样（子集的独立集仍是全集的合法下界）；
- 多种确定性顺序做贪心独立集：收集序、逆序、离质心最远、曼哈顿距离最远、极角升/降序；
- 外加「最近点最远采样」（Farthest-Point Sampling）从 4 个极端方向起点各跑一次；
- 集合规模上限 128（已足够给出强下界）；返回最大 |W|。确定性、规模有界，不参与生产放置。

当 `下界 == 优化器玩家数` 时即证明该实例上的解已全局最优（下界 + 构造）。

### 3.8 最优性证据与差距（本机 Release，2026-12-06）

| 实例 | 旧玩家数 | 新玩家数 | 独立集下界 | 结论 |
|---|---|---|---|---|
| 稠密 256×256 方形（16×16 区块全目标） | 5 | **4** | 4 | **已证最优** |
| 稠密 128×128 方形（8×8 区块） | 1 | 1 | 1 | 已证最优 |
| 单区块 / 两个远隔区块 / 四角远隔区块 | 1/2/4 | 1/2/4 | 1/2/4 | 已证最优（合成精确最优用例） |
| 稀疏 40×40（~10% 史莱姆，160 区块） | 14 | **12** | 9 | 未证最优，差距 ≥3 |
| 稀疏 24×24（~10% 史莱姆，60 区块） | 5 | 5 | 4 | 未证最优，差距 ≥1 |
| 集成（全史莱姆、seed 12345、half 512、K=4） | 7 | **6** | 5 | 未证最优，差距 ≥1 |
| 真实群系 seed 0 / half 512 / K=4 | 4 | 4 | 4 | 已证最优 |
| 真实矩阵 10 配置（见 §5.1b） | 4,4,5,4,5,4,5,7,10,8 | **4,4,4,4,4,4,5,6,8,6** | 4,4,4,4,4,4,3,5,6,5 | 6/10 已证最优；其余只报告差距 |

结论：本轮把「形状简单的稠密/分散实例」从中等差距压到已证最优；剩余差距集中在
「稀疏随机史莱姆区块」类实例（独立集下界本身较弱，且最小覆盖是 NP-hard 的精确覆盖问题）。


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

`slime_multi_farm_tools_tests`（本机，Release，2026-12-06，`afk-cover-3155` 最终代码）：

```
dense 16x16: tools=4 raw_blocks=65536 uncovered=0 suppressed=0 R=125.535 lowerBound=4 time=36.3ms
sparse 40x40 (~10% slime): tools=12 targets=40960 covered=40960 uncovered=0 lowerBound=9 time=38.6ms
  sparse 40x40 (~10%): new=12 old=14 legacy=14 lowerBound=9 targets=40960
  sparse 24x24 (~10%): new=5  old=5  legacy=6  lowerBound=4 targets=15360
  dense 8x8:           new=1  old=1  legacy=2  lowerBound=1 [已证最优] targets=16384
```

- 全部用例 `complete=true`、未覆盖=0、禁刷违规=0，且被**逐 1×1 格朴素实现**独立复核；
- 「old」= `b2b1be3` 合并基线（单项整块优先贪心）实测玩家数，「legacy」= 3.15.2 旧环带贪心；
- 改进：稠密 256×256 **5 → 4**（独立集下界 4 ⇒ 已证最优）；稀疏 40×40 **14 → 12**；
  稀疏 24×24 保持 5（下界 4，未证最优）；稠密 128×128 保持 1（已证最优）。

### 5.1b 真实配置矩阵（旧 → 新，raw 逐位一致）

`slime_multi_farm_tools_tests` 内 `[真实配置矩阵]`（真实种子/史莱姆；biome = 真实群系权重、
allslime = 权重 1）：搜索参数 `timeBudget=0`（穷尽）、`threads=2`、`center=(0,0)`。

| 配置 | 旧玩家数 | 新玩家数 | 独立集下界 | 后处理耗时 |
|---|---|---|---|---|
| biome seed0 half512 K4 | 4 | 4 | 4（已证最优） | ~7–11ms |
| biome seed0 half512 K2 | 4 | 4 | 4（已证最优） | ~6–7ms |
| biome seed1 half512 K4 | 5 | **4** | 4（已证最优） | ~8–10ms |
| biome seed42 half512 K4 | 4 | 4 | 4（已证最优） | ~8ms |
| biome seed12345 half512 K4 | 5 | **4** | 4（已证最优） | ~7–8ms |
| biome seed0 half256 K4 | 4 | 4 | 4（已证最优） | ~5–7ms |
| biome seed7 half256 K2 | 5 | 5 | 3 | ~6–7ms |
| allslime seed12345 half512 K4 | 7 | **6** | 5 | ~14–16ms |
| allslime seed0 half512 K4 | 10 | **8** | 6 | ~14–16ms |
| allslime seed42 half512 K4 | 8 | **6** | 5 | ~12–16ms |

- 10 例全部 `complete=true`、未覆盖 0、禁刷违规 0；`scoreScaled` 与旧算法**逐位一致**；
- 5/10 例玩家数下降，6/10 例达到独立集下界（已证最优）；余下 4 例只报告下界与差距；
- 后处理耗时为目标区块几万格量级的单次 `buildMultiFarmTools`（测试内计时，含候选生成、
  3 策略、修复/删除/2→1/微调；旧实现同目标集约 4–6ms）。

### 5.2 端到端（全史莱姆 + 权重 1，K=4，half=512）

```
integration: K=4 tools=6 platformY=-63 toolY=-38 raw=23936.000 uncovered=0 complete=1
```

- `raw=23936` 与 3.15.2 研究文档 §7.3 的同配置结果**逐位一致**（窗口得分口径未变）；
- 3.15.2 旧模型同配置 9 个挂机点（Y=39）；3.15.5 合并基线 7 个（Y=-38）；本分支 **6 个**
  且完整覆盖（独立集下界 5，未证最优）。

### 5.3 GUI 探针 A/B（无界面 `SLIME_MULTI_PROBE`，真实种子/群系权重）

A：`seed=0 center=(0,0) searchHalf=16 区块 scatter=8 地狱格 K=2 budget=1min`；
B：`seed=0 center=(0,0) searchHalf=32 区块 scatter=8 地狱格 K=4 budget=1min`。

| 配置 | 版本 | 窗口得分（raw） | 假人 | 假人 Y | 完整覆盖 |
|---|---|---|---|---|---|
| A | baseline（`cd5aae7` 构建） | 14002.331452 | 6 | 39 | — |
| A | 3.15.5 合并基线（`b2b1be3`） | **14002.331452（逐位一致）** | 4 | -38 | 是（未覆盖 0/违规 0） |
| A | 本分支 | **14002.331452（逐位一致）** | 4 | -38 | 是（未覆盖 0/违规 0） |
| B | baseline | — | — | — | — |
| B | 3.15.5 合并基线 | 16985.676047 | 4 | -38 | 是（未覆盖 0/违规 0） |
| B | 本分支 | 16985.676047（逐位一致） | 4 | -38 | 是（未覆盖 0/违规 0） |

本分支结果文本（B，节选）：

```
覆盖：是（有效覆盖 17664 / 目标 17664 格；未覆盖 0；禁刷违规 0）
假人（工具人）：4 个（近似最少；平台层激活圆盘半径 125.535 格；覆盖统计精确：是）
刷怪平台层（目标格所在层）：Y=-63（Java 1.18+ 世界最低层 -64 + 1）
假人固定高度：Y=-38（平台上方 25 格；Δ=25 > 24 格禁刷半径 ⇒ 平台层无禁刷区）
```

`multi-profile`（同机，Release，三次测量取代表值）：

| 探针 | 旧实现（合并基线） | 本分支 | 后处理/方案 |
|---|---|---|---|
| A（2 门，half=16，accepted=10） | total≈66ms tools≈33ms | total≈77ms tools≈44ms | 3.3 → **4.4ms** |
| B（4 门，half=32，accepted=19） | total≈156ms tools≈77ms | total≈181ms tools≈102ms | 4.05 → **5.37ms** |

即后处理约 **1.3–1.5×**（3 策略组合的开销），搜索总耗时增加 ~15%（A +11ms / B +25ms；
搜索本身是分钟级预算量级），仍远轻于搜索主流程。GUI 挂机点数量/覆盖断言（含 `[UI315]`）
全部通过。


### 5.4 实施中发现并修复的缺陷

#### 3.15.5 合并基线（`afk-minplayers-3155`）已修复

1. **候选坐标高低 32 位解码转置**（partial 代码遗留）：`chunkKey` 存 (x<<32)^z，解码时
   把 x/z 弄反，导致候选中心被转置到错误位置；窗口目标不对称时**候选条目全部为空**
   （GUI 探针真实世界配置 tools=0、未完整覆盖）。修复后同一真实配置
   `tools=4 complete=1`；新增「真实群系权重（GUI 口径）」回归测试锁死该场景。
2. **cov/sup 缓冲区未初始化**：贪心首轮读取空 vector（访问违例崩溃）；改为贪心前用空玩家
   集合初始化并集缓冲。
3. **微调阶段 vector 引用失效**：持有 `players[...]` 引用后 `push_back` 触发重分配，
   悬垂引用崩溃；改为先拷贝坐标。

#### 玩家数再优化阶段（`afk-cover-3155`）新发现并修复

4. **2→1 交换的 bbox 对角线剪枝无效**：旧实现要求残差点集 bbox 对角线 ≤ 2R 才尝试合并，
   但「包围盒对角线 > 任意两点距离」是可能的（例如 bbox 151×215、对角 262.7 > 2R，
   点集实际被半径 125.5 的圆盘覆盖）；该剪枝把本来可行的合并全部误杀，导致 2→1 只能
   找到极少数合并。改为**任一方向跨度 ≤ 2R** 的合法必要条件和候选池/最小包围圆充分验证后，
   集成目标从 7→6 才可能达成。
5. **候选池外扩过大 + 等距抽样砍半**：旧实现外扩 `ceil(R)+16` 会产生大量只覆盖空白的网格
   候选（稀疏分散目标下 3095 个位置），随后被等距抽样直接砍半（→1548），覆盖质量下降；
   改为外扩 `ceil(R)` + 软上限（≤1.25× 时保留全部）后，稀疏 40×40 的 14→12 才可复现。
6. **2→1 轮数固定 2 轮**：不同配对扫描顺序会停在不同的局部最优（先合并的一对挡住后续
   可合并对）；轮数上限改为 16（玩家数）并「候选池圆心优先、MEC 兜底」后，接续合并成功率
   明显提高（集成目标 7→6）。
7. **锚点策略的「第一个未覆盖格」按区块序**：区块序 (cz,cx)+格内序并不等于 (z,x) 全局序
   （同一 cz 行不同 cx 区块的格 z 可能更小），导致锚点策略与离线原型结果不一致；
   改为全局 (z,x) 字典序后与原型一致（稀疏 40×40 12 个盘可复现）。

### 5.5 测试/验证清单

| 测试 | 内容 | 结果 |
|---|---|---|
| 全量构建（CMakePresets windows-release，MSVC + Ninja + Qt 6.11.2） | `scripts\build\build.cmd` | 通过（exit 0） |
| `slime_multi_farm_tools_tests` | 版本门槛、锁定几何（-63/-38/Δ=25/R=125.536）、圆盘边界(125/126)、Δ=3/24 通用 3D、多假人并集/跨压制、独立 audit/朴素参考三方一致、完整覆盖合成（逐格复核）、**独立集下界 API（精确最优合成用例：单区块/两远隔/四角/稠密 128/稠密 256）**、最少玩家数 vs 旧环带贪心/改进前基线、**真实配置矩阵 10 例（raw 逐位一致 + 玩家数 ≤ 旧 + 下界 ≤ 玩家数 + 完整覆盖）**、raw 得分独立重建逐位一致、确定性/取消/上限显式、端到端（全史莱姆 + 真实群系权重） | OK（0 failures） |
| `slime_multi_farm_tests` | 原 21 组冒烟/并行一致/GPU/快速档 + [17] 固定 Y、[18] 固定几何、[19] 完整覆盖、[20] 多假人、[20b] 版本门槛 | OK |
| `slime_multi_farm_stream_tests` / `prune_equiv_tests` / `fast_tests` / `predictor_tests` / `prune_tests` | 流式、剪枝等价、快速档、预测器、剪枝 | 全 OK（exit 0） |
| `slime_tests.exe --unit` | 全单元组（含 Java 1.18+ 判定断言） | 全部通过 ✔ |
| GUI 无界面自检（`SLIME_SELFTEST=1` + `QT_QPA_PLATFORM=offscreen`） | 全 UI315 断言（含门槛/几何/覆盖/工具数/自检报告） | `[UI315] ALL PASS`（exit 0） |
| GUI 探针 A/B（`SLIME_MULTI_PROBE=1` + `SLIME_MULTI_PROFILE=1`） | 窗口得分逐位一致 + 假人数/完整覆盖 + 后处理耗时（见 §5.3） | A/B 均 `UI_OK=1` |

## 6. 局限（诚实声明）

1. **优化器是启发式**：3 策略贪心 + 修复 + 删除 + 2→1 合并 + 微调，不保证全局最少玩家数。
   §3.8 表中「下界 = 玩家数」的实例（稠密 256×256、dense8、多数真实配置）已证最优；其余
   （稀疏随机史莱姆区块：稀疏 40×40 下界 9/实测 12、稀疏 24×24 下界 4/实测 5、集成目标
   下界 5/实测 6）只报告差距，不宣称最优。规模超限时置 `coverage.exact=false`
   （抽样/加粗），`complete` 可能为 false 并显示警告。
2. **玩家数不是搜索主目标**：窗口选择仍只按 raw 加权面积评分，两个同分方案不会按「玩家数
   更少」重排（同轮语义保持不变）；本模块只在已接受方案上做后处理。
3. **后处理开销**：3 策略组合使单方案后处理约 1.3–1.5×（GUI 探针 A/B：3.3→4.4 /
   4.05→5.37 ms/方案），总耗时约 +15%；工作量由既有候选/条目/目标上限与玩家数约束，可取消、
   确定性不变。对时间预算极紧（<1s）的大范围搜索，后处理相对占比会上升（搜索结果仍正确）。
4. **权重采样层与平台层分离**：raw 得分要求口径不变 ⇒ GUI 群系权重仍在 Y=39 采样；
   AFK 平台层锁定 Y=-63。若实际在 -63 建平台，深层群系（例如 deep_dark 不刷怪）的真实
   影响**未建模**；本模型只回答「目标格在锁定 2D 几何下是否被覆盖且无禁刷违规」。
5. **单平面 / 平坦平台假设**：不建模地形、遮挡、光照、刷怪空间 2.08³、方块高度图、
   mob cap、pack spawning、模拟距离/LOD；假人坐标只有水平位置，不含碰撞/传送门实建校验。
6. **版本/平台**：只支持 Java 1.18+；Bedrock 不支持；低于 1.18 的 Java 在 GUI/核心双拒绝
   （不启动线程、不消耗预算）。
7. **取消路径**：取消时返回已完成部分并 `cancelled=true`，但可能 `complete=false`
   （GUI 状态文本区分取消/预算到期/完成）。
8. **GUI 平台可建性**：程序不校验 -63 附近是否可建平台/是否能阻止其他刷怪；用户需自行
   保证实际农场与模型一致（全假人同高、假人下方 25 格即平台层）。
9. **下界不是最优值**：独立集下界较弱（例如稀疏随机目标只能给出 ~下界 9 对 12 个盘），
   未证最优实例的真实差距可能小于表中「≥」值；本分支不宣称这些实例已最优。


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
