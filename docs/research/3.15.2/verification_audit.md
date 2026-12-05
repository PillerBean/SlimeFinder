# 3.15.2 集成验证审计（独立审计，verify-3152）

- 审计对象：集成后的 3.15.2 分支（联合需求：`requirements_locked.md`）
- 审计工作树：`D:\DeepSeek harness\MV\work\multi-farm\verify-3152`，分支 `verify-3152`
- 审计基线：`b4d6345`（`feat(3.15.2): budget-aware multi-farm estimates and integrated parallel search`）
- 审计日期：2026-12-05
- 构建：MSVC 14.51.36231（VS2022）+ Qt 6.11.2 + Ninja，Release
- 机器：AMD Ryzen 5 5600（6C/12T），16 GB；OpenCL GPU 可用（AMD gfx1031）
- 负载声明：审计期间机器被其他并行任务占用（其他 worktree 的构建 / 内核测试 / 同名回归探针，
  实测 CPU 负载 38%–100%，持续时间覆盖主要计时样例）。**所有墙钟计时均为“受抢占”条件下的数字**，
  用于判断预算上限/超调足够，但不应与 `fast_quality.md` 中独占机器的历史最优点数直接比较。

## 0. 结论速览

| # | 检查项 | 结果 |
| --- | --- | --- |
| 1 | 单位/换算（区块×16、地狱格×8、小时小数）、标签、结果措辞、旧配置不误读 | **PASS** |
| 2 | 并集绿框边界（只画并集外轮廓、断开分量各自成环、内部无重叠线） | **PASS** |
| 3 | 右下角「过程 · 进度」流水持续更新（阶段/已用时/最近最优），无 worker 线程 GUI 写入 | **PASS** |
| 4 | 挂机点：全工具 Y=39、每人独立 24 球禁刷并集、128 激活、有效覆盖字段、跨工具压制 | **PASS** |
| 5 | 精确档：剪枝保最优等价、窗口表/微格精确、串并行一致、预算/取消非空 | **PASS** |
| 6 | 快速档：预算遵守、无巨大超调、全图合法、估计预算感知、**质量随预算单调？** | **PASS / 单调性 FAIL（见 §6.4）** |
| 7 | 回归：全量构建、单元、multi_farm/tools/fast/prune、K3、ref91、GUI 关/开、audit_corruption、check_ui_text | **10/11 PASS；audit_corruption 1 项文档级 finding** |
| 8 | 隐藏 bug 审查（溢出/spinbox/ms/限速/球体/并集填充/过期最优/线程安全） | **1 个可复现整数溢出已修复**，其余检查通过或列为低风险 |

**修复提交**：本分支同时提交了 1 个安全修复（点阵数 `lattice²` 32 位有符号溢出 → 64 位）+
3 个回归/边界测试增强；`audit_corruption` 的 README 版本 finding 属发布元数据（本轮不打包、不发布），
未在代码提交中修改。修复后的构建与受影响测试全部重跑通过（见 §7）。

---

## 1. 单位与换算

### 1.1 实现（代码走查）

`src/gui/mainwindow/MainWindowMultiFarm.inc`：

```cpp
constexpr int kMultiBlocksPerOverworldChunk = 16;      // 中心/搜索范围：主世界区块 → 方块
constexpr int kMultiOverworldBlocksPerNetherBlock = 8; // 收集范围：地狱格 → 主世界方块
constexpr int64_t kMultiMsPerHour = 3600LL * 1000LL;   // 时间预算：小时 → 毫秒
```

- `runMultiFarmSearch()`：`centerX = centerChunkX*16`、`searchHalf = searchHalfChunks*16`、
  `scatterHalf = scatterHalfNether*8`、`budgetMs = llround(budgetHours*3600000)`；
  核心接口仍只吃「主世界方块 / 毫秒」，未改 `MultiFarmOptions`。
- 控件（`MainWindowBuildUi.inc`）：中心/搜索范围为 `QSpinBox`（上限 30,000,000/16 = 1,875,000 区块），
  收集范围为 `QSpinBox`（上限 30,000,000/8 = 3,750,000 地狱格），时间预算为
  `QDoubleSpinBox`（range 0.1–1,000,000 h、decimals=2、step=0.5 → 内部 ms 最大 3.6e12，int64 安全）。
- 标签（i18n zh-CN / zh-TW / en-US 键集合一致，`check_ui_text.py` 通过 1493 键×3 语言）：
  `搜索中心 X/Z` + 单位「主世界/区块」；`搜索范围` + 单位「主世界/区块」；`收集范围` + 单位「地狱/格」；
  `收集所用地狱门数` + 单位「个」；时间预算 + 单位「小时」。
- 结果措辞（`onMultiFarmFinished`）：保留「地狱传送门 X/Z → 映射主世界窗口中心 X/Z」并标注
  「地狱格 / 主世界方块」；新增「工具人刷怪/挂机层：Y=39」与「有效覆盖（扣除所有工具人 24 格禁刷球）」。

### 1.2 运行时验证（GUI 无头探针，已知值）

命令（`$env:QT_QPA_PLATFORM='offscreen'`，`SLIME_MULTI_PROBE=1`）：
中心 = `(1, -1)` 主世界区块；搜索范围半边 = `16` 区块；收集范围半边 = `8` 地狱格；K=2；预算 1.25 h。
日志：`build/audit3152/probe_units.err.log`（stdout 空，stderr 含全部结构化输出）。

关键证据（原样摘录）：

```
[MULTIPROBE] estimate=当前搜索范围全扫描预计耗时：约 0.2 秒（≈ 0.00 小时；2401 个小方形...）
[MULTIPROBE] start seed=0 center=(1,-1) chunks half=16 chunks scatter=8 nether K=2 hours=1.25 ...
[MULTIPROBE] done finished=1 plans=1 search_ms=148
...
搜索中心（主世界方块）：(16, -16)，大方形搜索范围半边 256 方块
工具人刷怪/挂机层：Y=39（Java 史莱姆刷怪层 y<40；允许空中平台）
收集范围（小方形半边）：8 地狱格（= 64 主世界方块）
小方形收集范围（主世界方块）：X[96..224] Z[96..224]
收集传送门（地狱格 X/Z）→ 主世界窗口中心（方块）：
  #1  地狱 (14, 28) 格  →  主世界 (112, 224) 方块      // 14*8=112, 28*8=224
  #2  地狱 (28, 23) 格  →  主世界 (224, 184) 方块      // 28*8=224, 23*8=184
有效覆盖（扣除所有工具人 24 格禁刷球）：13533.071837（覆盖统计精确：是）
```

判定：
- 中心 (1,-1) 区块 → (16,-16) 方块：**×16 正确**；
- 搜索半边 16 区块 → 256 方块：**×16 正确**；
- 收集半边 8 地狱格 → 64 方块，且小方形落在中心 ±(256−64) 范围内：**×8 正确**；
- 传送门地狱坐标 ×8 = 主世界窗口中心：**映射正确**；
- 时间预算 1.25 h（`SLIME_MULTI_HOURS_MILLI=1250`）在结果/开始流水里显示为「1.25 小时」
  （GUI 自检断言 `过程·进度：时间预算按小数小时显示（1.25 小时）` 通过）。

### 1.3 旧配置不会误读

- `MainWindowConfig.inc` 的 `writeConfigFile()` 写入键 = version / search(seed,targetCount) / cache /
  gpu / log / terminal / settings / gpuBench / window，**不含任何 multiFarm 键**；
  读取侧也没有 multiFarm 键。多人农场输入从未持久化 → 每次启动都是新单位的安全默认值。
  `git grep` 与代码走查一致（`docs/research/3.15.2/work_log.md` UI 记录了这一盘点）。
- 实测 `build/config.json`（GUI 运行后生成）中无 `multiFarm`/`scatter`/`collect` 键；
  自检通过 `多人：搜索中心/搜索范围控件存在` + 新单位换算断言。
- 结论：**不存在把旧「方块/分钟」持久值当新「区块/地狱格/小时」误读**；未来若持久化，
  代码注释已要求先加单位 schema。

---

## 2. 并集绿框边界

### 2.1 实现（代码走查）

`src/gui/widgets/MapPreviewWidget.cpp::computeUnionBoundary()`：坐标压缩 + x 方向平面扫描，
只在「一侧被并集覆盖、另一侧没有」的位置输出边界线段（对称差），共线合并；连通分量用并查集；
`fill` 为每板每个 z-run 的互不重叠矩形。绘制处（`paintEvent`）只画 `m_multiFarmUnion.boundary`
与 `m_multiFarmUnion.fill`，**不再逐窗口画绿框**（窗口原始矩形仅在覆盖层结构里传入）。

### 2.2 纯几何断言（GUI 自检，`SLIME_SELFTEST=1`）

`build/audit3152/gui_after/gui_selftest_gpu_off_stderr.log`（修复后运行）：
`gui_selftest_gpu_off.log` = `[UI315] ALL PASS`。自检覆盖：

| 用例 | 断言 | 结果 |
| --- | --- | --- |
| 相邻两窗口 | 1 个分量、4 条边、面积 512×256 | PASS |
| 错位重叠 → L 形 | 8 条边（外包框只有 4 条）、面积扣重叠 | PASS |
| 不连续 | 2 个分量、8 条边（4+4）、面积 | PASS |
| 3×3 少中心 → 环/洞 | 1 个分量、外 4 + 内 4 = 8 条边、中心不填充 | PASS |
| 空输入 | 0 分量、无边界/填充 | PASS |
| 新增：角接触 | 1 个分量、6 条共线合并边、面积正确 | PASS |
| 新增：重复窗口 | 边界条数/填充面积与去重后一致（不叠加） | PASS |
| 新增：60 组随机矩形 vs 独立逐格 oracle | 填充面积一致、fill 两两不重叠、每条边界两侧恰好一侧覆盖、所有覆盖变化处都有线段 | PASS（`union-fuzz: cases=60 segments=506 ok=1`） |

### 2.3 真实计划覆盖层的独立网格 oracle

同一自检对真实多人农场计划的 `overlay.windows` 做独立网格统计：

```
[UI315] union-boundary: windows=2 components=1 segments=8 fillRects=3 unionArea=99968
```

断言通过：`fillArea == oracleArea`；**每条边界线段两侧覆盖恰好一侧**（无内部多余线）；
**所有覆盖变化处都有边界线段**（并集边界完整、不是外接矩形）。

### 2.4 探针与截图证据

- 无头探针（真实 SlimeEngine+BiomeMap）：
  - 4 个重叠窗口：`unionComponents=1 unionSegments=10 unionFill=4`（不是 4×4=16 条窗口内线）；
  - 2 个分离窗口：`unionComponents=2 unionSegments=8 unionFill=2`（各 4 边成环）。
- 截图（`SLIME_UI315_SHOT_DIR=build/audit3152/shots`）：
  - `ui315_06_multi_union_boundary.png`：真实 2 窗口覆盖层 —— 只见单圈绿色并集外轮廓，重叠区
    无内部线条；黄色虚线与蓝色虚线分别是小/大方形，不是窗口轮廓；填充只叠一次（无变深）。
  - `ui315_07_multi_union_synthetic.png`：L 形重叠 + 分离窗口 —— L 形 8 边、凹角无多余线、
    分离矩形各自成环（2 分量）。
  两张截图均经人工查看确认（绿色像素统计另由自检断言 >300）。
- 结论：**PASS**（并集不连续时分别成环；无重叠内部线；填充不叠加）。

---

## 3. 右下角「过程 · 进度」流水

### 3.1 实现与线程安全（代码走查）

- `MainWindow::appendMultiFarmStreamLine()`（`MainWindowMultiFarm.inc:153`）：
  - 非 force 行按墙钟 500 ms 限速；`force=true` 用于开始/最优更新/取消/结束等关键节点，
    且 force 行不占用/不推进进度节流窗口；
  - 只持有 `m_progressStream`（QWidget），**调用点全部在 GUI 线程**。
- worker 线程（`runMultiFarmSearch` 的 `std::thread`）**不直接写任何控件**：
  - `opt.progress` 回调 → `QMetaObject::invokeMethod(this, [..], Qt::QueuedConnection)` 后才
    `setValue`/`setText`/写流水；
  - `opt.onBest` 回调同样 queued（GUI 线程更新结果文本、结果计数、地图覆盖层、并集边界）；
  - 结束事件 `onMultiFarmFinished` 也是 queued；
  - worker 侧只构造 `MultiFarmOptions`、BiomeMap 与回调 lambdas，调 `planMultiFarm`。
- 进度行文本（i18n）：`搜索中 %1%：已用时 %2 秒，距上次最优 %3 秒，当前最优 %4`（阶段+已用时+
  距上次最优+当前最优）；开始行含「搜索中心（主世界区块）/搜索范围/收集范围/时间预算/档位」。
- GUI 自检断言（通过）：
  `过程·进度：多人农场运行后追加了流水行`、`包含开始行`、`包含运行中的进度行`、
  `包含已知最优更新行`、`包含结束汇总行`、`时间预算按小数小时显示（1.25 小时）`、
  `搜索运行期间流水持续更新（限速后仍多次增长）`、`取消动作有流水记录`。

### 3.2 运行中持续更新的实测

长搜索探针（中心 0,0；搜索半边 128 区块；收集 64 地狱格；K=2；预算 500 h 实际必完成，
真实数据 seed=0；日志 `build/audit3152/probe_progress.err.log`）：

```
[MULTIPROBE] start seed=0 center=(0,0) chunks half=128 chunks scatter=64 nether K=2 hours=500.00 ...
[MULTIPROBE] progress_info=多人农场：30.6%，已用时 1.2 秒，当前最优 22528.220
[MULTIPROBE] interim_list_chars=552          // 结果列表已用实时文本更新（含“搜索中”）
[MULTIPROBE] done finished=1 plans=1 search_ms=3192
[MULTIPROBE] PROGRESS_STREAM ok=1 lines=15   // 3.2 秒搜索内 15 行流水（500ms 限速下合理）
```

GUI 自检（修复后）流水行数 `linesBefore=24 linesAfter=28`。
结论：**PASS**（运行期间持续更新，含阶段/已用时/最近最优；无 worker→GUI 直接写面板）。

---

## 4. 挂机点（AFK）模型

### 4.1 实现（代码走查）

`src/core/MultiFarmTools.{h,cpp}`：
- 刷怪带 `MultiFarmSpawnBand{minY=-64, maxY=39}`；`resolveMultiFarmToolY()` 自动取 band 上沿
  （默认 **39**），手动值钳制进 band；`autoSpawnPlaneY` 默认跟随工具 Y（同层农场）；
- 每个工具独立的 24 格 3D 球体禁刷区：逐 1×1 目标格判定 `∃i: dx²+dy²+dz² ≤ 24²`，所有工具
  取**并集**后从有效覆盖扣除；128 激活 = 逐工具 3D 球 `≤128²` 且目标**区块中心**与玩家水平
  `≤128`（原版规则），激活也取并集；
- 有效覆盖恒等式：`raw = effective + suppressed + unactivated`（`MultiFarmToolCoverage::consistent()`）；
- 挂机点后处理：16 格候选网格（规模超限自适应加粗）+ 贪心（新增激活−新增 24 球损失）+
  两轮删除冗余；确定性、可取消；精确档/快速档共用同一实现；
- `MultiFarmPlan` 输出 `effectiveScoreScaled/suppressedScoreScaled/unactivatedScoreScaled/toolY/
  spawnPlaneY/coverageExact`（GUI 用 C++20 `requires` 探测并显示「有效覆盖」行）。

### 4.2 测试证据（`slime_multi_farm_tools_tests`，exit 0）

原样输出（`build/audit3152/slime_multi_farm_tools_tests.log`）：

```
union: tools=1 suppressed=238, tools=2 (6 apart) suppressed=238 (single sum=476)
sparse grid 40x40 (~10% slime): tools=17 raw_blocks=40960 eff_blocks=37355 suppressed_blocks=3605 unactivated_blocks=0
legacy Y=-63 tools=14: @plane -63 eff_blocks=40421 unact_blocks=0 | @plane 39 eff_blocks=22544 unact_blocks=18416
integration: K=4 tools=9 Y=39 raw=23936.000 effective=23174.000 suppressed=762.000 unactivated=0.000 exact=1
multi_farm_tools_tests: OK
```

覆盖且全部通过（含独立朴素逐格参考 `naiveCoverage` 对拍）：
- 自动 Y=39、刷怪带含 39 不含 40、手动 Y 钳制、显式 spawnPlaneY；
- 24 边界（dist²=576 禁刷；25 的禁刷带；区块中心规则 129 处不激活）、128 边界；
- **多个工具 24 球取并集不重复扣**（6 格间距两工具：并集 238 vs 单个之和 476）；
- 跨工具压制（被 A 的 24 球压住、被 B 的 128 激活 → 有效 0）；
- 3D ΔY：ΔY=25 时 24 球够不到平台层（suppressed=0，激活水平 125.56），ΔY=24 只压同列；
- 空目标/取消/确定性（同输入同输出）/恒等式；
- 端到端 `planMultiFarm` 与「窗口并集 + 史莱姆回调独立重建目标块」的朴素参考交叉验证。

GUI 探针同样验证：所有工具 `Y=39`；结果文本含 `Y=39` 行；
`有效覆盖（……）：13533.071837（覆盖统计精确：是）`（raw/score = 13633.100684）；
快速档探针同样全部 Y=39（`multi_farm_test` 第 [17] 组断言 fast mode every tool Y=39）。

结论：**PASS**（所有工具 Y=39、独立 24 球禁刷并集、128 激活、有效覆盖字段与恒等式成立、
跨工具压制/并集不重复扣有真实数据与朴素参考双重证据）。

---

## 5. 精确档（Exhaustive）

### 5.1 剪枝保最优等价

- 单元测试 `slime_multi_farm_prune_tests`（exit 0）：窗口得分表 vs 朴素逐窗口（正负坐标/奇偶相位）、
  8 格微格前缀、容斥并集评分 vs 微格暴力并集、top-K / 满覆盖上界 ≤ 真实并集（暴力对拍）、
  空/退化输入 —— 全部通过（37 条 check）。
- 集成等价测试 `slime_multi_farm_prune_equiv_tests`（exit 0）：
  `SLIME_MULTI_PRUNE=0/1/2` × 串行/并行 × CPU/MockGpu × 真实/合成数据 18+ 组配置，
  **最优分、同分方案集合与顺序、小方形/传送门/窗口/挂机点逐位一致**；
  `multi_farm_prune_equiv_tests: OK (pruned positions=3999)`（证明剪枝确实触发）。
- 独立真实数据 A/B（GUI 无头探针，seed=0，中心 0，搜索半边 32 区块，收集 16 地狱格，K=4，
  12 线程；日志 `probe_prune0.err.log` / `probe_prune1.err.log`）：

  | 配置 | search_ms | score | scaled | portals | tools(Y) | small |
  | --- | --- | --- | --- | --- | --- | --- |
  | PRUNE=0（旧路径） | 1636 | 25176.265166 | 25176265165696 | 4（完全相同） | 11（全 39） | [-488,-112..-232,144] |
  | PRUNE=1（默认剪枝） | 172 | 25176.265166 | 25176265165696 | 4（完全相同） | 11（全 39） | [-488,-112..-232,144] |

  → 剪枝/加速不改变最优分与同分方案（且该分与 `docs/research/3.15.2/brute_pruning.md` 记录的
  3.15.0 历史得分逐位一致）；速度约 9.5×（受抢占，仅作量级参考）。
- GPU 端到端等价：同一配置开 `SLIME_MULTI_GPU=1`（GPU 可用，gfx1031）得到
  `score=25176.265166 scaled=25176265165696 portals=4 tools=11 small=[-488,-112..-232,144]`，
  与 CPU 路径逐位一致（日志 `probe_gpu.err.log`）。

### 5.2 窗口表/微格精确、串并行一致、预算/取消非空

- 窗口表/微格精确性：见 §5.1 单元测试（纯整数 O(1) 查询与朴素实现逐位对拍）。
- 串行/并行：剪枝等价测试断言 `parallel threads=N equals serial with pruning`（同方案集）；
  `slime_multi_farm_tests` 保留 mock GPU/串并行一致性断言，全部通过。
- 时间预算/取消非空：`multi_farm_test` 覆盖 50/60/120/150 ms 预算与非空断言、
  「immediate cancel still ok / plan / cancelled flag」、「parallel budget both non-empty」；
  另 `slime_afk_cancel_tests` exit 0。
- 需求第 6 条「逐步逼近全图 1 年目标」：本轮只承诺可证明剪枝与持续优化；
  `brute_pruning.md` 给出当前架构全图约 34 年、流式改造后 1.0–1.5 年的投影（未实现，不属本轮验收）。

结论：**PASS**。

---

## 6. 快速全图档（FastFullMap）

### 6.1 预算遵守 / 无巨大超调（真实数据探针）

`build\slime_multi_farm_fast_probe.exe`（真实 SlimeEngine+BiomeMap，12 线程；日志
`build/audit3152/fast_medium.log`、`fast_fullmap.log`、`fast_fullmap_profile.log`）：

中等范围 half=1024 / scatter=128 / K=2：

| 预算 ms | 实测 elapsed ms | score | complete |
| --- | --- | --- | --- |
| 200 | 200 | 19016.265165 | 0 |
| 2000 | 768 | 19016.265165 | 1 |
| 5000 | 682 | 19016.265165 | 1 |
| 0（不限时） | 645 | 19016.265165 | 1 |

全图 half=30,000,000 / scatter=128 / K=4：

| 预算 ms | 实测 elapsed ms | 超调 | score | complete |
| --- | --- | --- | --- | --- |
| 200 | 202 | +2 ms | 19522.901809 | 0 |
| 2000 | 2002 / 2141 / 2039 | ≤ +7% | 26139.957471 / 23129.475921（两次） | 0 |
| 5000 | 5052 / 5081 / 5171 | ≤ +3.4% | 23542.373975 / 21612.968104（两次） | 0 |
| 20000 | 20077 | +0.4% | 25730.641516 | 0 |

→ 预算被遵守（硬截止在批边界，抢占时最坏 +7%，无 7s/24s 级别老实现式超调；中等范围收敛后提前结束）。

### 6.2 全图合法 / 取消 / 极端预算

- `slime_multi_farm_fast_tests`（exit 0，33 s）断言：全图 300 ms 预算返回合法计划
  （portals 在 ±30M、K 窗口落于小方形、score 一致），不 complete，elapsed ≤ 1.5×+250ms；
  1 ms 极小预算快速返回非空合法计划；预取消/运行中取消（含全图范围）返回非空且 `cancelled=true`、
  5 s 内响应；不限时中等范围收敛 complete 且 <30 s。
- 探针全图 200/2000/5000 ms 均 `ok=1`、portals=4、tools 非空（8–11 个，全 Y=39）。

### 6.3 估计模型预算感知

`fast_probe` 输出（与 `fast_quality.md` §4.4 逐值一致）：

```
quality : samples=8307461  seconds=4228.407  low=2114.203 high=10571.017   // 全图 ~1.17h（3h 质量档）
budget 200ms  : samples=2181  seconds=0.200  low=0.100 high=0.500
budget 2000ms : samples=3125  seconds=1.594  low=0.797 high=3.984
medium 1024/128/K2 quality: samples=50925 seconds=0.866
medium 200ms: samples=3549 seconds=0.069
```

→ 预算感知重载按预算规划工作量、秒数 ≤ 预算且随预算增大而增大（质量档为小时级）；**PASS**。

### 6.4 质量随预算单调 —— **FAIL（可复现）**

同一进程内按 `2000,5000,20000,2000,5000` ms 顺序运行真实数据全图配置（seed=0，K=4）：

```
budget=2000  elapsed=2141  score=23129.475921
budget=5000  elapsed=5081  score=21612.968104   <-- 比 2s 低 6.6%
budget=20000 elapsed=20077 score=25730.641651
budget=2000  elapsed=2039  score=23129.475921   // 重复，完全一致
budget=5000  elapsed=5171  score=21612.968104   // 重复，完全一致
```

另一次同配置（未开 profile）也复现 2000 ms→26139.96 > 5000 ms→23542.37。
即 **5 s 预算的得分低于 2 s 预算**，且重复两次结果完全一致，说明不是随机抖动。

根因（代码走查）：`planFastWork()` 的**首代步长 `step0` 依赖预算**（`affordable = f(budget)` →
`targetFirst = 35%×affordable` → `stepForTarget`）。预算越大 → 首代网格越密；不同预算的采样序列
**不是前缀嵌套**。机器被抢占时，较大预算的「更密首代」在 85% 主段内可能来不及走完，
得到的有效样本反而比小预算的「粗首代 + 细化 + 尾段铺开」少。
- 需求原文只承诺「几分钟~几小时内尽可能提高质量，不保证全局最优」，未硬性要求单调；
- `fast_quality.md` §4.2/§4.3 在独占机器上测得 5s/20s/60s 单调提升（25730→26277→28938），
  本审计在**并发抢占环境**下复现了反例：**审计项“更多时间不变差”应判 FAIL（环境相关）**。
  若要把单调性作为产品保证，需要把首代步长改为与预算解耦的固定阶梯，或让大预算路径
  先完成粗首代再加密（当前是直接更密首代）；至少应在文档中明确“预算越大不保证中间预算更好”。

---

## 7. 回归验证（全部实际运行）

环境：`scripts\build\configure.cmd` + `scripts\build\build_repo.cmd`（Release/Ninja）；Qt bin 加 PATH。
日志目录：`build/audit3152/`（未入库）。修复后受影响项已重跑（见“修复后”列）。

| 项目 | 命令 | 结果 | 证据 |
| --- | --- | --- | --- |
| 全量构建 | `cmd /c scripts\build\build_repo.cmd` | **PASS** exit 0 | `[323/323] Linking CXX executable SlimeFinder.exe`，`build_all.log` |
| 增量重建（修复后） | 同上 | **PASS** exit 0 | `[123/123]` |
| 单元测试 | `build\slime_tests.exe --unit` | **PASS** 27.4 s | `单元测试全部通过 ✔`（119 行输出） |
| SIMD 内核 | `build\slime_kernel_tests.exe` | **PASS** 173.2 s（满载） | `汇总：16 项检查，0 项失败 / RESULT: ALL PASS` |
| K3 预筛对拍 | `build\k3_prescan_parity_probe.exe` | **PASS** 5.2 s | 2 区域 × A/B 用例 `逐种子一致：是`；`对拍结果：全部一致 ✔`；GPU=gfx1031 |
| multi_farm | `build\slime_multi_farm_tests.exe` | **PASS** 16.8 s；修复后 8.1 s | `multi_farm_tests: OK` |
| multi_farm tools | `build\slime_multi_farm_tools_tests.exe` | **PASS** 0.9 s | 见 §4.2，`multi_farm_tools_tests: OK` |
| multi_farm fast | `build\slime_multi_farm_fast_tests.exe` | **PASS** 33 s；修复后 8.6 s | `multi_farm_fast_tests: OK` |
| prune 单元 | `build\slime_multi_farm_prune_tests.exe` | **PASS** 0.5 s | `multi_farm_prune_tests: OK` |
| prune 等价 | `build\slime_multi_farm_prune_equiv_tests.exe` | **PASS** 56.1 s；修复后 11.4 s | `multi_farm_prune_equiv_tests: OK (pruned positions=3999)` |
| 参考对拍 | `py -3 tests\reference\verify_against_reference.py <SlimeChecker.exe> <build\slime_tests.exe>` | **PASS** 29.7 s，91/91 | `===== 汇总：通过 91 项，失败 0 项 =====` |
| GUI 自检（GPU 关） | `powershell -File scripts\qa\gui_selftest.ps1 -LogDir ...` | **PASS** exit 0（6.1 s；修复后 15.4 s） | stdout `[UI315] ALL PASS`；`union-fuzz ok=1` |
| GUI 自检（GPU 开） | 同上 `-GpuOn` | **PASS** exit 0 8.1 s | stdout `[UI315] ALL PASS` |
| UI 文本 | `py -3 scripts\qa\check_ui_text.py` | **PASS** | `UI text check OK: 1493 keys x 3 languages` |
| 损坏审计 | `py -3 scripts\qa\audit_corruption.py` | **FAIL（1 finding，文档级）** | `[const] README.md:0 missing version (readme) (v3.15.2)`；457 文件编码/词表均 clean |

补充说明：
- **ref91 的默认调用在本 worktree 会失败**：`verify_against_reference.py` 默认期望
  `tests/reference/SlimeChecker.exe`（该二进制未入库，`.gitignore` 不含它但仓库只跟踪了 .py）。
  审计用外部参考程序显式路径运行（与脚本设计一致，参数 1 = 参考 exe、参数 2 = 被测 exe），91/91 全过。
- `audit_corruption` 的 README finding 在基线 `b4d6345` 即存在（README 仍写 v3.15.0；本轮需求
  只提交代码、不打包/不发布，发布状态未更新），**不是 3.15.2 代码回归**。
- GPU 自检/探针：本机 GPU（AMD gfx1031）可用；多农场 GPU 路径端到端等价已用精确档探针验证（§5.1）。

---

## 8. 隐藏 bug 审查

| 检查点 | 结论 | 证据 |
| --- | --- | --- |
| 区块/地狱格换算整数溢出 | **发现并修复 1 例**（点阵校验 `lattice²`） | 见 §8.1 |
| 其余坐标换算 | 无溢出 | 中心/搜索 ≤30,000,000 方块、scatter ≤30,000,000 方块、`2*scatter`=60M、`center±search`≤60M 均 < 2^31；chunk 倍率在 int64/守卫范围内 |
| `QDoubleSpinBox` min/max | 安全 | range 0.1–1,000,000 h、decimals=2；ms = llround(×3.6e6) ≤ 3.6e12（int64）；非无限时校验 budgetMs>0 |
| 时间预算 ms 换算 | 正确 | 2 位小数小时 ×3.6e6 为整数；探针 1.25 h→75 min，GUI/核心一致 |
| 进度限速 | 无丢失/乱序 | 500 ms 墙钟；开始/最优/取消/结束 force 不占用窗口；worker 只经 queued invoke 写面板；实测 3.2 s 搜索 15 行流水 |
| 24 格球体数学 | 正确 | 3D 距离平方整数判定；24/25、ΔY=24/25 边界单测；区块中心水平 128 规则单测 |
| 并集边界填充 | 正确 | fill 为坐标压缩板的互不重叠 run；随机 60 组 oracle 验证两两不重叠 + 面积守恒；截图中填充不叠加 |
| 剪枝用过期最优 | 安全（只增不减 β + 严格不等式） | 剪枝 A/B 逐位等价（PRUNE=0/1/2 × 串并行 × CPU/GPU，18+ 配置）；理论证明见 `brute_pruning.md` §5 |
| 快速档工具构建线程安全 | 安全 | `buildTools` 仅在归并线程（`FastMerger`）调用；目标块/raster 只读；worker 不写方案 |
| PRUNE 环境变量回退 | 有效 | `SLIME_MULTI_PRUNE=0` 走旧路径；`=2` 仅窗口表；`=3` 窗口表+容斥；默认 1 |
| 大范围精确档健壮性 | 低风险（未修） | GUI 允许 30M 方块级精确搜索：启动阶段物化 chunk 权重网格可能 `bad_alloc`（GUI worker 捕获 → 通用失败提示）；快速档有显式 `scatter too large` 守卫，精确档无预检。建议后续加预检提示（不影响本轮需求） |
| GUI 结果文本 Y | 低风险（未修） | 结果文本硬编码 `Y=39`（`kMultiFarmSpawnY`），未直接用 `plan.toolY/spawnPlaneY`；当前核心 band 恒 39 所以一致，未来改 band 会不一致 |
| 连通分量语义 | 信息 | 角/边接触的矩形并集算 1 个分量（边界绘制仍逐线段精确）；仅诊断字段，不影响显示 |
| 旧配置单位 | 安全 | §1.3；multi-farm 输入从未持久化 |

### 8.1 复现 bug：点阵校验 32 位有符号溢出（已修复）

**位置**（修复前）：
- `src/gui/mainwindow/MainWindowRingMap.inc::updateStartEnabled()`：
  `const int lattice = (2 * scatterHalfBlocks) / 8 + 1; ... k > lattice * lattice`
- `src/gui/mainwindow/MainWindowMultiFarm.inc::runMultiFarmSearch()` 同一处；
- `src/core/MultiFarmPlanner.cpp::planMultiFarm()` 开头校验；
- `src/core/MultiFarmFastPlanner.cpp::planMultiFarmFast()` 开头校验。

**触发条件**：收集范围（地狱格）n 使 `lattice = 2n+1`，且 `lattice² ≥ 2^31`，即
n ∈ [23170, 32767] 地狱格（对应 GUI 合法上限 3,750,000）。例如 n=25000：
lattice=50001，`50001² = 2,500,100,001` 超出 int 范围，有符号溢出（实测为负），
`K=4 > 负数` 恒真 → 合法输入被判「收集所用地狱门数过多」。

**修复前复现命令**（无头探针，中心 0/0，搜索半边 20000 区块，收集 25000 地狱格，K=4，快速档）：

```
$env:QT_QPA_PLATFORM='offscreen'; $env:SLIME_MULTI_PROBE='1'
$env:SLIME_MULTI_SEARCH_HALF='20000'; $env:SLIME_MULTI_SCATTER_HALF='25000'
$env:SLIME_MULTI_K='4'; $env:SLIME_MULTI_MODE='1'; $env:SLIME_MULTI_HOURS_MILLI='500'
build\SlimeFinder.exe
```

修复前输出（`build/audit3152/probe_overflow_25000.err.log`）：
```
[MULTIPROBE] done finished=1 plans=0 search_ms=253
[MULTIPROBE] PROGRESS_STREAM ok=0 lines=0      // 校验在写开始流水之前就返回了
[MULTIPROBE] UI_OK=0
// 且没有任何 “群系 初始化” 日志 → worker 未启动
```
对照：n=23000（lattice=46001，平方 2.116e9 < 2^31，不溢出）时校验通过、worker 启动
（有群系初始化日志、search_ms≈1.2 s、流水 2 行）。

**修复**：4 处 `lattice` 计算与比较改为 64 位（`int64_t` + `static_cast<int64_t>(k)`），
并新增 GUI 自检回归断言：
`多人：大收集范围不被点阵校验误判（lattice² 32 位溢出回归）`
（中心 0、搜索半边 20000 区块、收集 25000 地狱格、K=4 时开始按钮必须可用）。

**修复后验证**：
- 自检 `[UI315] ALL PASS`（新增断言通过；另有 60 组并集随机矩形 oracle 断言通过）；
- 同一探针：校验通过、worker 启动、快速档按设计返回显式错误「scatter too large for fast tier」
  （`build/audit3152/probe_overflow_fixed.err.log`：群系初始化日志出现，`PROGRESS_STREAM lines=2`），
  不再误报「K 过多」。

### 8.2 其它候选风险（未修复，供后续排期）

1. **快速档质量非单调**（§6.4，中）：大范围下更大预算不一定更好；建议固定首代阶梯或文档明确。
2. **audit_corruption README finding**（低）：README 三语版本号停留在 v3.15.0；发布时更新即可。
3. **精确档大范围无预检**（低）：GUI 允许选择 30M 方块级精确搜索，启动即大内存分配，失败提示不友好。
4. **ref91 参考二进制未入库**（环境）：干净 worktree 需外部提供 `SlimeChecker.exe` 路径。
5. **GUI Y=39 硬编码**（低）：见 §8 表。
6. **`progressCadence` 在 GUI/核心双限速**（信息）：核心 50 ms + GUI 500 ms；短搜索可能只有 1 行
   进度（第一行强制落盘），符合需求「持续更新」。

---

## 9. 复现命令汇总

```powershell
# 构建
cmd /c scripts\build\configure.cmd
cmd /c scripts\build\build_repo.cmd

# 回归
build\slime_tests.exe --unit
build\slime_kernel_tests.exe
build\k3_prescan_parity_probe.exe
build\slime_multi_farm_tests.exe
build\slime_multi_farm_tools_tests.exe
build\slime_multi_farm_fast_tests.exe
build\slime_multi_farm_prune_tests.exe
build\slime_multi_farm_prune_equiv_tests.exe
py -3 tests\reference\verify_against_reference.py "D:\...\tests\reference\SlimeChecker.exe" "build\slime_tests.exe"
powershell -ExecutionPolicy Bypass -File scripts\qa\gui_selftest.ps1 -LogDir build\audit3152\gui_after
powershell -ExecutionPolicy Bypass -File scripts\qa\gui_selftest.ps1 -LogDir build\audit3152\gui_on -GpuOn
py -3 scripts\qa\check_ui_text.py
py -3 scripts\qa\audit_corruption.py

# 单位/结果/进度/挂机点（GUI 无头探针）
$env:PATH="C:\Qt\6.11.2\msvc2022_64\bin;$env:PATH"; $env:QT_QPA_PLATFORM='offscreen'
$env:SLIME_MULTI_PROBE='1'; $env:SLIME_MULTI_SEED='0'
$env:SLIME_MULTI_CENTER_X='1'; $env:SLIME_MULTI_CENTER_Z='-1'
$env:SLIME_MULTI_SEARCH_HALF='16'; $env:SLIME_MULTI_SCATTER_HALF='8'
$env:SLIME_MULTI_K='2'; $env:SLIME_MULTI_HOURS_MILLI='1250'
build\SlimeFinder.exe

# 精确档 PRUNE 0/1 真实数据等价
$env:SLIME_MULTI_SEARCH_HALF='32'; $env:SLIME_MULTI_SCATTER_HALF='16'; $env:SLIME_MULTI_K='4'
$env:SLIME_MULTI_HOURS_MILLI='500'; $env:SLIME_MULTI_PRUNE='0'   # 再设 '1' 对照组
build\SlimeFinder.exe

# 快速档预算探针（真实数据）
$env:SLIME_MF_MODE='fast'; $env:SLIME_MF_SEARCH_HALF='1024'; $env:SLIME_MF_SCATTER_HALF='128'
$env:SLIME_MF_K='2'; $env:SLIME_MF_BUDGET_MS='200,2000,5000,0'
build\slime_multi_farm_fast_probe.exe
$env:SLIME_MF_SEARCH_HALF='30000000'; $env:SLIME_MF_K='4'; $env:SLIME_MF_BUDGET_MS='200,2000,5000,20000'
build\slime_multi_farm_fast_probe.exe
```

本地审计产物（未入库，均可用上述命令重建）：`build/audit3152/`（各测试日志、gui_off/gui_on/gui_after
自检日志与截图、probe_*.err.log、fast_*.log）。
