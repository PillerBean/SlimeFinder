# 3.15.2 工作日志

## 2026-12-05

- 建立 3.15.2 开发分支；版本元数据从 3.15.0 升至 3.15.2。
- 锁定本轮需求（见 requirements_locked.md）。
- 后续按 UI/单位、挂机点建模、快速档质量、暴力精确优化并行推进并记录。

## 2026-12-05 并行开发启动

- 4 个隔离 worktree 并行：
  - `ui-3152`：单位/命名/小时预算/绿框并集边界/过程-进度文字。
  - `afk-3152`：多假人 24 格球体独立禁刷、128 格激活球、Y=39、有效覆盖。
  - `fast-3152`：FastFullMap 小时级预算与质量细化。
  - `brute-3152`：精确档可证明剪枝与全图 1 年目标研究。
- 已确认机制：Java 史莱姆区块刷怪层 Y<40（默认 Y=39，允许空中平台）；玩家 24 格球形禁刷区独立并集。
- 基线性能（合并前 main，GPU，seed=0 center=(0,0), K=4）：
  - half=512/scatter=128：planner ~0.86s（串行）→ 并行 ~0.22s。
  - half=2048/scatter=512：~31.6s（串行）→ 并行 ~5.9s。
  - FastFullMap half=30,000,000/scatter=512：~78s，质量不保证。
- 开发约束：本轮只提交代码，不打包、不发布。

### UI / 单位 / 进度反馈（分支 ui-3152）

- 地图多人农场覆盖层：K 个 256×256 窗口改为只画**并集边界**。
  - 新增纯几何提取 `MapPreviewWidget::computeUnionBoundary()`：坐标压缩 + x 方向平面扫描 +
    两侧覆盖对称差；支持 L 形凹角、内部空洞内环、断开并集多连通分量；输出共线合并后的
    轴对齐线段与互不重叠的填充矩形。
  - 覆盖层保留大方形（蓝虚线）、小方形（黄虚线）、传送门红点、挂机点蓝点；
    窗口内部不再出现重叠轮廓，半透明填充也只叠一次。
  - 纯几何断言（相邻=4 边 / 错位 L 形=8 边 / 断开=2 分量 8 边 / 环形空洞=8 边）与
    实际计划窗口的独立网格 oracle 校验（面积守恒、边界两侧覆盖恰好一侧、所有覆盖交界
    都有线段）都在 GUI 自检里执行。
- 多人农场输入/名称单位：
  - 搜索中心 X/Z、搜索范围（大方形半边）→ 主世界区块（内部 ×16 方块）；
  - 收集范围（小方形半边）→ 地狱格（内部 ×8 主世界方块）；
  - K → 「收集所用地狱门数」；时间预算 → 小时小数（QDoubleSpinBox，内部 ×3600000 ms）；
  - 结果文本仍输出地狱传送门 X/Z 与映射后的主世界窗口中心，并标注「地狱格 / 主世界方块」。
  - config.json 盘点：多人农场输入从未持久化，单位变更不存在旧值误读；已加代码注释约束
    未来持久化必须先引入单位 schema。
- 右下角「过程 · 进度」：多人农场开始/进度（500ms 墙钟限速）/已知最优更新/取消/结束
  全部写入 `ProgressStreamPanel`；worker 线程只经 QMetaObject 队列回 GUI 线程写面板。
- 挂机点/刷怪层口径同步（AFK 组）：Java 史莱姆刷怪层 y<40，多人农场工具人输出 Y 与
  群系权重采样统一改为 **Y=39**（旧版 Java 同样适用；允许空中平台），不再写死 -63。
  结果文本标注「工具人刷怪/挂机层 Y=39」。
- 有效覆盖（可选依赖）：用 C++20 `requires` 探测核心是否已提供
  `effectiveScore/suppressedScoreScaled/unactivatedScoreScaled/coverageExact`；
  核心合并后无需改 GUI 即可在结果里显示「有效覆盖（扣除所有工具人 24 格禁刷球）」，
  当前字段不存在时该行自动省略（不产生硬编译依赖）。
- 自检证据增强：地图截图关闭群系/史莱姆底图后对绿色并集边界做像素统计；
  另出一张「L 形重叠 + 分离窗口」合成覆盖层截图，直观证明非外接矩形、断开分量各自成环。
- i18n：zh-CN / zh-TW / en-US 三语言包同步新增/改写多人农场键，键集合与占位符一致，
  `scripts/qa/check_ui_text.py` 通过。
- 自检：`[UI315] ALL PASS`；新增并集边界几何、单位换算、布局换行、进度流水断言与截图证据。

- 挂机点（afk-3152）：新增 `core/MultiFarmTools`（24 格 3D 禁刷球全局并集、128 格激活球、
  区块中心水平 128 规则、自动 Y=39、后处理优化器）；精确档/快速档接线；`MultiFarmPlan`
  追加 effectiveScore/suppressedScore/unactivatedScore/toolY/spawnPlaneY/coverageExact；
  新增/扩充测试（`slime_multi_farm_tools_tests`、`slime_multi_farm_tests`）；研究记录见
  `afk_spawn_model.md`。旧 Y=-63 在"刷怪平台层 39"假设下有效覆盖仅约 55% 的证据见该文 §7.5。

### 暴力精确档（brute）：保最优性加速与可证明上界剪枝

- 新增 `src/core/MultiFarmPrune.h/.cpp`：精确窗口得分表（分离前缀和，无 GPU 时单窗口得分
  O(1)）、全局排名/收集、top-K 上界、满覆盖区域上界、8 格微格前缀 + 容斥并集评分（K≤8）。
- `MultiFarmPlanner.cpp` 受控集成（`SLIME_MULTI_PRUNE` 0/1/2/3 分档，默认 1 全开）：
  CPU 精确窗口表回退、微格容斥局部评分、候选扫描前/后的可证明上界剪枝（严格不等式，
  不改变最优分与同分方案集合）、剪枝统计字段与 profile 输出。
- 测试：`tests/unit/multi_farm_prune_test.cpp`（窗口表/排名/上界/容斥 vs 暴力对拍）、
  `tests/integration/multi_farm_prune_equiv_test.cpp`（剪枝开/关 × 串行/并行 × CPU/MockGpu
  最优分与同分方案逐位一致）。
- 实测（真实数据 seed=0，Ryzen 5 5600，无 GPU）：H=512/s=128/K=4 串行 8.8s → 0.117s（约 75×）；
  H=1024/s=128/K=4 串行 67.9s → 0.5–1.1s；H=2048/s=512/K=4 12 线程约 2.7–3.1s。
  得分与 3.15.0 历史记录逐位一致。
- 上界剪枝命中率随搜索范围上升（H=512 0.5%、H=1024 27.8%、H=2048/512 26.1%）；
  纯 top-K 单窗口和上界在真实数据上偏松（负结果，保留用于组合上界）。
- 全图 1 年可行性：当前架构全图内存不可行（TB 级）；研究文档给出「条带流式 + 条带局部排名 +
  微格容斥」路径与 1.0–1.5 年量级投影（未实现，列后续里程碑）。
- 详见 `docs/research/3.15.2/brute_pruning.md`。

## 2026-12-05 集成阶段（flow-315-2）

- 合并四条分支：UI/单位/绿框并集边界/进度流水；AFK 3D 球体模型与 Y=39；精确档可证明剪枝 + 精确窗口表/微格容斥；FastFullMap 预算驱动质量阶梯。
- clean build 全部成功；单元、multi_farm、tools、fast、prune、prune_equiv、kernel、K3、reference 91、GUI 自检全部通过。
- 精确档（GPU 开，seed=0 center=(0,0)，K=4，12 线程，Y=39 权重口径）：
  - half=512/scatter=128：GUI search ~230ms（PRUNE=1；pruned=49/9409）。
  - half=2048/scatter=512：GUI search ~3306ms（PRUNE=1，pruned=41609/148225）；PRUNE=0 ~5209ms，score 均为 39398.464030（同分/方案一致；score 较 3.15.0 历史值提高是因为群系权重采样从 Y=-63 改为实际刷怪层 Y=39）。
- FastFullMap 核心探针（真实 Baseline/BiomeMap，12 线程）：
  - full map half=30,000,000/scatter=128/K=4，budget 60s：elapsed 60002ms，score 28938.6307，complete=0；预算感知估计 samples=33741/17.2s。
  - 当前 GUI 时间预算单位为小时（QDoubleSpinBox 最小 0.1h），核心对 budget 检查在核心探针中有效；GUI 全图小时级长跑待验证。
- 已知：精确档全图仍无法启动（O(range²) 表/内存）；当前架构投影约34年，需要流式/局部排名才能逼近1年目标，已另开研究线。
- 本轮不打包、不发布；版本元数据已升至 3.15.2。
