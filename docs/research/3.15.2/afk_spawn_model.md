# 3.15.2 多人农场挂机点刷怪模型（AFK / 工具人）

> **已被 3.15.5 取代**：3.15.5 起多人农场只支持 Java 1.18+，平台层锁定 Y0=-63、假人固定
> Y=-38，并以「最少玩家数 + 完整覆盖」为目标重写后处理。本文保留为 3.15.2 历史记录，
> 新模型见 [`docs/research/3.15.5/afk_min_player_coverage.md`](../3.15.5/afk_min_player_coverage.md)。

> 代码：`src/core/MultiFarmTools.h/.cpp`（新模块）；接线：`src/core/MultiFarmPlanner.*`、
> `src/core/MultiFarmFastPlanner.cpp`；测试：`tests/integration/multi_farm_tools_test.cpp`、
> `tests/integration/multi_farm_test.cpp`；验证日期 2026-12-05。

## 1. 需求与结论摘要

本轮要求（`requirements_locked.md` 第 4 条）：

1. 多个工具人（假人）默认同时存在且不移动；
2. 每个假人拥有**独立的 24 格球体禁刷区**，任意假人的禁刷区都从有效覆盖中扣除
   （即全部假人禁刷区取并集、全局生效，与"哪个假人负责哪块"无关）；
3. Y 自动选择可刷新史莱姆的安全高度，允许空中平台。

本轮实现结论：

- 挂机点 Y 自动取 Java 史莱姆刷怪带上沿 **Y=39**（Java 版史莱姆区块只在刷怪位置 y<40 生成；
  1.18+ 世界下限 -64、旧版 0，Y=39 在两个版本都合法），可用 `autoToolY=false` 手动覆盖；
- 挂机点层默认即刷怪平台层（同层农场，允许在空中搭平台）；分层农场可用 `spawnPlaneY`
  单独指定，模型按 3D 球体重算（见 §3.4）；
- 有效覆盖 = 窗口并集 ∩ 史莱姆区块 ∩ 权重>0 的 1×1 目标格中，
  「被至少一个假人 128 格球形激活」且「不在任何假人 24 格球形禁刷区」的部分；
- 该有效覆盖在**窗口选择完成之后**由后处理优化器放置挂机点得到；窗口得分本身仍保持旧的
  2D 加权面积口径（原搜索/同分/剪枝语义不变），有效覆盖作为独立字段输出（见 §6 局限）。

## 2. 游戏机制（本模型依据）

### 2.1 史莱姆区块与刷怪高度

Minecraft Wiki《Slime》Spawning/Slime chunks：

- Slimes spawn in the Overworld in slime chunks **below the layer of Y=40** in groups of four
  (Java Edition)，regardless of the lighting or weather conditions（与光照/天气无关）；
- 约 1/10 区块是史莱姆区块；Java 版由世界种子决定（本工具的 `SlimeEngine::isSlimeChunkJava`）；
- 刷怪空间需求约 2.08×2.08×2.08 格（必须无固体/液体阻挡）；
- 沼泽/红树林沼泽地表刷怪是**另一条独立途径**（Y=51..69、光照 ≤7、月相影响）。
  多人农场按"史莱姆区块"口径，**不模拟**沼泽地表刷怪。

因此对 1.18+：可刷怪位置 Y ∈ [-64, 39]；旧版（1.17-）：Y ∈ [0, 39]。
两种版本 Y=39 都在刷怪带内，且是带内最高层，离地表最近、最容易搭空中平台。

### 2.2 玩家与自然刷怪范围 / 禁刷区

Minecraft Wiki《Mob spawning》Spawn cycle（Java Edition）：

> Mobs spawn naturally within chunks that have a player horizontally within 128 blocks of the
> chunk center, and can only spawn within a 128 block radius sphere centered on the player.
> When there are multiple players, mobs can spawn within the given distance of _any_ of them.

Minecraft Wiki《World spawn》/ `WorldEntitySpawner` 判定（旧版反编译片段，语义沿用）：

```java
if (!worldServer.isAnyPlayerWithinRangeAt(x, y, z, 24.0D) && ... distanceSq >= 576.0D) { ... }
```

- 禁刷区：刷怪位置与**任意**玩家的 3D 欧氏距离 ≤24（代码用 `distanceSq <= 576`）时不刷怪；
- 激活区：目标区块中心与玩家水平距离 ≤128，且刷怪位置在玩家 128 格球形范围内；
- 多个玩家同时在线时：激活范围按"任意玩家"取并集；禁刷范围按"任意玩家"取并集
  → 一个 24 球禁刷区会**全局**压制该位置，即使另一个玩家的 128 球覆盖到它。

本模型实现的就是上面三条（含区块中心水平 128 规则），并忽略 mob cap、光照、地形、
刷怪尝试概率等与"覆盖面积"无关的因素。

## 3. 形式化模型

### 3.1 坐标与目标格

- 主世界窗口仍是 `[cx-128, cx+127] × [cz-128, cz+127]`（256×256，窗口中心 `cx=8*netherX`）；
- 目标格 = 窗口并集 ∩ 史莱姆区块 ∩ 群系权重>0 的 1×1 方块（与 `plan.scoreScaled` 完全同口径，
  只是多出来自挂机点的扣减）；权重按区块常量，量化到 1e9 定点（与旧实现一致）。

### 3.2 判定（逐 1×1 目标格，3D 欧氏距离）

设刷怪平台层（目标格所在平面）为 `Yp`，假人 `i` 位于 `(Xi, Yi, Zi)`，
目标格位于 `(x, Yp, z)`：

```
dX = x - Xi, dY = Yp - Yi, dZ = z - Zi
suppression   : ∃i, dX² + dY² + dZ² ≤ 24²          // 任一小球命中即禁刷
activated     : ∃i, (dX² + dY² + dZ² ≤ 128²)
                    且 ((chunkCenterX - Xi)² + (chunkCenterZ - Zi)² ≤ 128²)
effective     : activated 且 ¬suppression
```

- 禁刷与激活**都包含 Y**（3D 球体），这正是需求里"用 3D 距离 ≤24"的含义；
- 目标区块中心取 `(chunkX*16+8, chunkZ*16+8)`（原版 `ChunkPos` 中心）。

### 3.3 有效覆盖与恒等式

对每个目标格记原始权重 `w`（1e9 定点）：

```
raw          = Σ 1 * w
activated    = Σ [activated] * w
suppressed   = Σ [activated ∧ suppressed] * w      // 本模型下唯一的实际损失
effective    = Σ [activated ∧ ¬suppressed] * w = activated - suppressed
unactivated  = raw - activated
恒等式：raw = effective + suppressed + unactivated
```

`MultiFarmPlan` 输出 `scoreScaled`（=raw，旧口径不变）、`effectiveScoreScaled`、
`suppressedScoreScaled`、`unactivatedScoreScaled`、`effectiveScore`、`toolY`、`spawnPlaneY`、
`coverageExact`。

### 3.4 垂直差 ΔY 与水平半径（分层农场）

同层（默认）`Yi = Yp` 时球体与平台层的交是圆，判定退化为 2D 圆（含 24 与 128）。

若把刷怪平台建在别的 Y（`spawnPlaneY` 显式配置，`autoSpawnPlaneY=false`）：

```
ΔY = Yp - Yi
水平激活半径 hAct = sqrt(128² - ΔY²)   (|ΔY| ≤ 128，否则该假人无法激活该层)
水平禁刷半径 hSup = sqrt(24²  - ΔY²)   (|ΔY| ≤ 24，否则该假人对该层不产生禁刷)
```

重要性质：**|ΔY| > 24 时禁刷球够不到平台层 → 假人不再压制该层刷怪**，代价是激活水平半径
从 128 略降到 `sqrt(128²-ΔY²)`（例如 ΔY=25 → 125.56，面积损失约 1.9%）。因此分层农场
可以把挂机平台放在刷怪平台上方/下方 25 格以上，从设计上消除 24 格禁刷损失；默认（同层）
模型则如实扣除不可避免的 24 球损失。

## 4. 后处理优化器（挂机点放置）

窗口选择沿用原搜索（4 个候选点局域交换 + 并集得分），**挂机点在方案被接受后**由
`buildMultiFarmTools()` 统一计算（精确档与快速全图档共用同一实现）。

### 4.1 算法

1. **目标整理**：从窗口并集得分图（区块 → 16×16 掩码）构造目标区块列表，按 (cz,cx) 排序
   （与哈希表遍历顺序解耦，保证确定性）。
2. **候选网格**：目标包围盒外扩 128 格，16 格间距取候选点（玩家可悬空，因此候选是 3D
   坐标中的 (x, Y_auto, z)）。规模超限时自适应加粗间距（候选数受 `maxCandidates`、
   条目数受 `maxEntries` 限制）。
3. **精确块级收益**：对每个候选点预计算它与每个目标区块交集的
   - `A = 128 球 ∩ 区块 ∩ 目标掩码`（激活，含区块中心水平 128 规则）；
   - `P = 24 球 ∩ 区块 ∩ 目标掩码`（禁刷；同层时半径 24，分层时 `hSup`）。
   
   加入候选 `i` 的**精确**有效覆盖增量（E 为当前有效掩码，S 为当前禁刷并集）：
   ```
   Δ = Σ_区块 [ popcount(A_i & ~S & ~P_i & ~E) - popcount(E & P_i) ] * w
   ```
   即"新增激活且未被任何球禁刷的格"减去"本次禁刷会损失掉的原有效格"。
4. **贪心**：每步选 Δ 最大（>0）的候选，直到全部目标被激活、无正收益候选或达到
   `maxTools`；并列时取网格顺序最前者（确定性）。
5. **收尾**：倒序逐点尝试删除，删除后全量重算有效覆盖不降低则接受（减少挂机点数量、
   顺带去掉只压制不激活的坏点）。
6. **最终统计**：用全量目标做块级精确 `evaluateMultiFarmToolCoverage()`，与独立评估/测试
   完全同口径；目标规模超限抽样放置时 `coverageExact=false`。

复杂度：预计算 O(目标区块数 × 每个区块附近的候选数) 的位掩码；贪心每轮 O(候选数 ×
候选覆盖的目标区块条目) 的 popcount，挂机点数 ~ 目标面积/(128 球有效面积)；收尾
O(挂机点数 × 全量条目)。实测规模见 §7。

### 4.2 确定性 / 取消 / 兜底

- 候选网格、目标顺序、贪心与收尾顺序全部固定 → 同输入同输出；串行/并行搜索结果一致
  （挂机点只在主线程按同一 picks 构造）。
- `cancel` 原子位：构造/贪心/收尾都会检查；取消时返回当前已选挂机点（可能为空），
  方案本身仍非空（中心初始解兜底）。
- `maxTools/maxCandidates/maxEntries/maxTargetChunks` 为规模保护；超限时抽样/加粗，
  `coverageExact=false` 明确标记近似。

## 5. Y 选择

`MultiFarmOptions`：

| 字段 | 默认 | 含义 |
|---|---|---|
| `autoToolY` | `true` | true = 按刷怪带自动选安全 Y（带上沿，默认 39）；false = 用 `toolY` |
| `toolY` | `39` | 手动挂机 Y（仅 `autoToolY=false` 时生效；仍钳制进刷怪带） |
| `autoSpawnPlaneY` | `true` | true = 刷怪平台层跟随挂机 Y（同层农场）；false = 用 `spawnPlaneY` |
| `spawnPlaneY` | `39` | 刷怪平台层 Y（有效覆盖评估平面） |

`resolveMultiFarmToolY()`：自动 → `band.maxY`（=39）；手动 → 钳制到 `[band.minY, band.maxY]`。

Y=39 的理由：Java 史莱姆区块刷怪位置必须 y<40；39 是带内最高层，允许纯空中平台；
同时 1.18+ 与旧版都合法。旧实现固定输出 -63（世界最低层 +1）只适用于"平台就在最底层"，
对现代 Java 常见的高层平台会让 128 球在平台层的水平半径只剩
`sqrt(128² - (39-(-63))²) ≈ 77` 格，**窗口两侧约 40% 区域无法被激活**——这是本轮修正的
核心动机。

## 6. 与旧实现的差异 / 语义兼容

| 项 | 旧（3.15.0/3.15.x） | 新（3.15.2） |
|---|---|---|
| 挂机 Y | 固定 -63（GUI 传 `multiFarmLowestY`） | 自动 39（可手动覆盖） |
| 挂机点建模 | 24..128 水平环带、整块覆盖、忽略互相压制 | 逐 1×1 块、3D 球体、全局禁刷并集 |
| 有效覆盖 | 不计挂机点影响（score = 窗口面积） | score 保持旧口径；有效覆盖独立字段 |
| 挂机点数量 | 贪心集合覆盖，近似最少 | 贪心（新增覆盖−损失）+ 删除兜底，近似最少 |
| 确定性 | 候选排序 + 贪心确定 | 目标排序 + 网格 + 贪心/收尾确定 |
| 快速全图档 | 同款旧贪心 | 同一新模块（与精确档一致） |

`MultiFarmPlan::scoreScaled/score` 语义未变（旧测试/对拍/同分规则不受影响）；新增字段
均有默认值，旧调用方（GUI）不读取时行为兼容。GUI 侧需要显示有效覆盖时读取新字段即可。

## 7. 实验与验证

### 7.1 前后对比（无界面探针，`SLIME_MULTI_PROBE=1 SLIME_MULTI_GPU=1`）

配置 A：`seed=0 center=(0,0) searchHalf=256 scatterHalf=64 K=2 minutes=1 GPU=1`。

| 版本 | 窗口得分（不变） | 挂机点 | 挂机 Y | 说明 |
|---|---|---|---|---|
| 旧（基线 3a72517） | 13963.166974 | 5 | 全部 -63 | 2D 环带模型，点间不检查互相压制 |
| 新（afk-3152） | 13963.166974 | 6 | 全部 39 | 3D 球体模型 + 补齐暴露 + 删除冗余 |

新挂机点坐标（全部 Y=39）：

```
(208,39,272) (32,39,256) (288,39,144) (208,39,336) (-16,39,256) (16,39,16)
```

配置 B：`seed=0 searchHalf=512 scatterHalf=128 K=4 minutes=5 GPU=1`

| 版本 | 窗口得分（不变） | 挂机点 | 挂机 Y |
|---|---|---|---|
| 旧 | 25176.265166 | 10 | 全部 -63 |
| 新 | 25176.265166 | 11 | 全部 39 |

新挂机点坐标（全部 Y=39）：

```
(-464,39,-16) (-224,39,-96) (-496,39,176) (-608,39,-32) (-256,39,-224) (-224,39,48)
(-496,39,-208) (-208,39,192) (-368,39,80) (-672,39,144)
```

说明：窗口得分两版本逐位一致（搜索/同分语义未变）；挂机点数量新实现比旧多 1 个，
原因是新优化器在"有效覆盖不下降"的前提下还会补齐尚未暴露的目标块（旧算法只保证每个
16×16 区块整块曾落入某个 24..128 环带，不检查其他假人的 24 球是否压制它），
同时删除冗余点。挂机点坐标是近似解，不追求与旧版一致。

### 7.2 有效覆盖（合成参考，`slime_multi_farm_tools_tests`）

- **稀疏史莱姆**（40×40 区块网格、约 10% 史莱姆、全权重 1）：

  ```
  sparse grid 40x40 (~10% slime): tools=17 raw_blocks=40960 eff_blocks=37355 suppressed_blocks=3605 unactivated_blocks=0
  ```

  即全部目标块都被至少一个挂机点激活（unactivated=0），24 格禁刷球实际损失 3605/40960 ≈ 8.8%
  （17 个挂机点各带一个 24 球，其中与目标格交集约 10% 面积；稀疏区无法完全避开时如实扣除）。
- **稠密全史莱姆**（13×13 区块全目标）：任何挂机点必然压制自己的 24 球，
  有效覆盖 < 原始窗口面积，且 `suppressedScoreScaled > 0`（测试断言）。
- **两个挂机点相距 6 格（< 2×24）**：禁刷区取并集，扣除量 238 而非两倍 476（只扣一次），
  且测试逐格与朴素参考实现（直接按 3D 距离逐格计算）完全一致（`union:` 输出）。
- **跨挂机点压制**：目标格在假人 B 的 128 激活范围内、但在假人 A 的 24 球内 → 有效覆盖为 0
  （禁刷全局生效，不按"负责区域"分配）。
- **3D/ΔY**：ΔY=25 时 24 球不扣平台层、128 激活水平半径 125.56；ΔY=24 时只有同列被禁刷。

### 7.3 端到端（`planMultiFarm`，真实史莱姆判定）

配置：`seed=12345 K=4 searchHalf=512 scatterHalf=128 weight=1.0 无限时间`（测试输出）：

```
integration: K=4 tools=9 Y=39 raw=23936.000 effective=23174.000 suppressed=762.000 unactivated=0.000 exact=1
```

即：窗口内全部目标格都被至少一个挂机点激活（unactivated=0），24 格禁刷球造成的实际损失
762/23936 ≈ 3.18%；该结果同时被"窗口并集 + 史莱姆回调"独立重建目标块后的朴素逐格参考
交叉验证（`integration naive cross-check`）。

### 7.4 性能（baseline vs 新实现，`planMultiFarm` 核心耗时）

同机同负载顺序交替测量（`SLIME_MULTI_PROFILE=1`，核心 `total=` 为 `planMultiFarm` 墙钟
耗时；整机同时还有其他开发任务，取 3 次中较稳定值/最小值）：

| 配置 | baseline total | 新 total | 变化 | 挂机点后处理（新） | 工具数（旧→新） |
|---|---|---|---|---|---|
| A：K=2 half=256 scatter=64（精确档） | 58–61 ms | 64–68 ms | **+6~8 ms（+10~13%）** | 36–38 ms / 10 个接受方案 ≈ 3.7 ms/方案 | 5 → 6 |
| B：K=4 half=512 scatter=128（精确档） | 251–274 ms | 260–267 ms | **+6~9 ms（+2.5~3.5%）** | 113–118 ms / 19 个接受方案 ≈ 6 ms/方案 | 10 → 11 |
| C：K=2 half=1024 scatter=128（快速全图档） | 整机负载下 28–46 s | 6.3–22.5 s（另一次 6.7 s 时 `tools=99 ms`/13 个接受方案） | 不可比（同机多任务负载波动 ±4×） | ≈99 ms（占总耗时约 1.5%） | 6 → 8 |

结论：旧实现的挂机点后处理极轻（A/B 配置 `plan=` 只有 4/17–20 ms），新实现的块级 3D 建模
更重（小配置 +10~13%，中等配置 +2.5~3.5%，快速档后处理约占 1.5%）；对 GUI 搜索（通常
数百 ms 到分钟级）影响有限，但小搜索下增加约 6–8 ms。快速档 A/B 因整机多任务负载
（同时有 4 个开发分支在跑测试/构建）不可靠，不作为加速或回退依据。

### 7.5 旧 Y=-63 与现代刷怪平台层的对照（`slime_multi_farm_tools_tests`）

同一组稀疏目标（40×40 区块约 10% 史莱姆）上：

```
sparse grid 40x40 (~10% slime): tools=17 raw_blocks=40960 eff_blocks=37355 suppressed_blocks=3605 unactivated_blocks=0
legacy Y=-63 tools=14: @plane -63 eff_blocks=40421 unact_blocks=0 | @plane 39 eff_blocks=22544 unact_blocks=18416
```

- 旧算法（固定 Y=-63、2D 环带贪心，14 个挂机点）如果按它自己假定的 -63 平台层评估，
  有效覆盖 40421/40960（98.7%）：旧模型在"平台就在最底层"时自洽；
- 但现代 Java 实际刷怪平台通常在上沿 Y=39，此时 -63 的挂机点与平台层垂直差 102，
  128 球在平台层的水平半径只剩 `sqrt(128²-102²)≈77`：有效覆盖跌到 22544/40960（55.0%），
  18416 个目标块（45.0%）完全无法被激活 —— 这正是本轮把 Y 自动改为 39 的动机；
- 新实现自动 Y=39：有效覆盖 37355/40960（91.2%），unactivated=0；因 17 个挂机点各带一个
  24 球，如实扣除 3605 个目标块（8.8%）。
- 反过来说：如果坚持把刷怪平台建在 -63，旧 Y 也可以工作；本轮默认值面向现代 Java 的
  常用高层平台/空中平台，同时保留 `autoToolY=false + toolY` 手动配置。

### 7.6 测试/验证清单

| 测试 | 内容 | 结果 |
|---|---|---|
| 全量构建（CMakePresets windows-release, MSVC 14.51 + Ninja + Qt 6.11.2） | `scripts\build\build.cmd`（`cmake --build build`，301 个目标） | 通过（exit 0） |
| `slime_multi_farm_tools_tests` | Y 解析/刷怪带、2D 圆几何、24 球边界(24/25/128/129)、多工具并集、跨压制、ΔY=24/25、优化器确定性/恒等式/取消/空目标、旧 Y=-63 对照、端到端朴素对照 | OK（见 §7.2/7.3/7.5 输出） |
| `slime_multi_farm_tests` | 原 16 组冒烟/并行一致/GPU/快速档 + 新增 [17]快速档 Y/有效覆盖、[18]手动 Y、[19]稠密扣减、[20]多工具非空/唯一 | OK |
| `slime_tests.exe --unit` | 全单元组 | 全部通过 |
| K3 对拍（`k3_prescan_parity_probe.exe`） | GPU vs 缓存预筛逐种子一致 | 全部一致 ✓ |
| reference 对照（`tests\reference\verify_against_reference.py`） | Java/基岩扫描、严格/密度窗口、GUI 最近 N 排序 | 通过 91 项，失败 0 项 |
| GUI 无界面自检（`SLIME_SELFTEST=1` + `QT_QPA_PLATFORM=offscreen`） | 本分支未改 GUI，作为整体回归 | `[UI315] ALL PASS`，exit 0 |
| 多人农场探针（`SLIME_MULTI_PROBE=1 SLIME_MULTI_GPU=1`） | 观察挂机点 Y/坐标/报告 | 全部 Y=39（见 §7.1） |

## 8. 局限（诚实声明）

1. **窗口选择仍未包含有效覆盖**：主搜索分数仍是旧的 2D 窗口加权面积，挂机点抑制是后处理；
   因此两个窗口得分相同但挂机点可行性不同的方案不会重新排序。"有效覆盖"只对已接受方案
   做后处理优化与统计，不做全局重排。
2. **优化器是启发式**：候选 16 格网格 + 贪心 + 单点删除，非全局最优；工具数只近似最少；
   规模超限时抽样/加粗并置 `coverageExact=false`。
3. **单刷怪平面假设**：默认假设刷怪平台与挂机点同层（Yp=39）。多层平台农场需按主导层或
   分别评估；`spawnPlaneY` 只支持一个平面。
4. **未建模**：地形/遮挡/光照、刷怪空间 2.08³ 与碰撞、mob cap 与 pack spawning、月相
   （沼泽）、方块高度图（刷怪 y 在 [minY, heightmap] 均匀选取）、流体/岩浆等实际可建性。
   本模型只回答"该 1×1 格是否处于激活且未被任何假人禁刷"。
5. **原版规则近似**：坐标用整数方块而原版玩家位置是精确浮点（±0.5 格误差）；128 球
   "chunk center horizontal ≤128" 与 128 球同时要求已实现，但未建模模拟距离/LOD 对
   刷怪区块 tick 的额外限制。
6. **取消路径**：取消时核心仍返回非空方案，但挂机点列表可能为空/不完整（与旧实现一致）。
7. **GUI 显示**：本分支不改 GUI；有效覆盖字段已就绪，结果文本可在 GUI 侧补充显示。
   GUI 群系权重采样 Y 目前仍为 -63（`biomeAtY(..., lowestY, ...)`），若要与刷怪平台层
   对齐应由 GUI 改为按 Y=39 采样（已通知 UI 线）。

## 9. 复现

```powershell
# 构建（本 worktree）
cmd /c scripts\build\build.cmd

# 单元/集成测试
build\slime_multi_farm_tools_tests.exe
build\slime_multi_farm_tests.exe

# 无界面探针（观察挂机点 Y / 坐标）
$env:QT_QPA_PLATFORM='offscreen'; $env:SLIME_MULTI_PROBE='1'
$env:SLIME_MULTI_SEED='0'; $env:SLIME_MULTI_SEARCH_HALF='256'
$env:SLIME_MULTI_SCATTER_HALF='64'; $env:SLIME_MULTI_K='2'
$env:SLIME_MULTI_MINUTES='1'; $env:SLIME_MULTI_GPU='1'
build\SlimeFinder.exe

# 核心 profile（total/tools/accepted）
$env:SLIME_MULTI_PROFILE='1'
```
