# 模拟上界卡片 / 资源占用率 / GPU 动画卡顿 / 快速档 CPU 占用：根因与修复（2026-12-26）

对应分支：`feat/strict-backend`（在 9788ee7 之后）。不发布 Release。

## 1. 进度条没有绿色

**根因**：QML `SearchPage.qml` 的 `simPercent()` 用 `parseFloat(backend.multiSimRatio)` 计算宽度，
但 bridge 的 `multiSimRatio` 返回的是经典 QLabel 的**整句文案**（`当前最优/模拟上界：21.09%`）：
`parseFloat("当前最优/模拟上界：21.09%")` = `NaN` → `simPercent()` 返回 0 → 内层绿色条宽度 0。
经典 widget 的 QProgressBar 正常，所以只有 QML 卡片丢绿色。

**修复**：bridge 新增数值属性 `multiSimPercent`（0..100，来自 `MainWindow::m_multiSim` 的同口径
best/upper 计算）；QML 进度条改用 `Number(backend.multiSimPercent)` 并 clamp 0..100。
`multiSimUpper`/`multiSimRatio` 改为 QML 友好的原始值（纯数字 / 纯百分比），不再返回带标签整句。

## 2. 文字重叠

**根因**：QML 为卡片自己写了标签，又把经典 QLabel 整句直接拼上去：
`"当前 / 上界 " + "当前最优/模拟上界：21.09%"`、`"上界"` + `"模拟上界：48134.45"`；
其中一行还是 `RowLayout`（左 Text fillWidth + 右多字 Text），宽度不足时被挤压/叠行，卡片高度按
implicitHeight 收缩，截图里「剩余差距」被压到上一行。

**修复**：
- `multiSimUpper` 返回纯数值（如 `7895.91`）；`multiSimRatio` 返回纯百分比（如 `91.45%`）；
  `multiSimPercent` 提供数值给进度条；`multiSimGap`/`multiSimPrevious` 保留经典整句（各自独占整行）。
- 卡片改为：标签+数值行 → 进度条 → 「当前 / 上界」独占整行（可换行）→ 「剩余差距」独占整行
  （可换行）→ 「较上次最优」独占整行 → 警告；不再用左右两个长 Text 抢同一行。
- 验证：修复前/后截图：
  - 缺绿色+重叠：[sim_card_before_2026-12-26.png](multi_farm_formalization/sim_card_before_2026-12-26.png)
  - 修复后：[sim_card_after_2026-12-26.png](multi_farm_formalization/sim_card_after_2026-12-26.png)

## 3. GPU/CPU 利用率失真（AMD:Software 被算进 SlimeFinder）

**根因**（`src/platform/windows/SystemMetrics.cpp` 旧实现）：
- GPU：`\GPU Engine(*)\Utilization Percentage` 求和了**所有实例** = 所有进程 × 所有引擎。
  AMD Software、视频编解码、桌面合成、其它应用的 GPU 占用都算进了「SlimeFinder 的 GPU」。
  任务管理器进程列/AMD Software 自己显示的占用被一起加进来，所以 SlimeFinder 偏高约 10%。
- CPU：用 `GetSystemTimes` 统计的是**全系统** CPU 占用（包含其它程序），不是 SlimeFinder 进程；
  与任务管理器里 SlimeFinder 进程的 CPU 列（或 AMD Software 行）对比自然偏高/不一致。

**修复**：
- CPU：`GetProcessTimes`（本进程 kernel+user 增量）/ `GetSystemTimes`（整机容量增量）×100，
  即任务管理器「进程」列的 `% CPU` 口径（单核跑满在 12 核上显示约 8%，全核约 100%）。
- GPU：只汇总实例名以 `pid_<GetCurrentProcessId()>_` 开头的 GPU Engine；其它进程（含 AMD Software）、
  其它引擎都不再计入。本进程没有 GPU 引擎实例时为 0%，不再是系统/他人占用。
- RAM 仍为系统物理内存占用；补充说明与工具提示；顶栏改为「本程序 CPU … · GPU … · RAM …」。
- 资源采样实测约 0.7ms/次（UI315 `sample_us≈728`），不是动画卡顿主因。
- 验证截图：[process_metrics_2026-12-26.png](multi_farm_formalization/process_metrics_2026-12-26.png)
  （空闲时本程序 CPU 1% / GPU 2%，不再把全系统/AMD Software 的占用算进来）。
- 口径提示：改后请与**任务管理器 → 进程 → SlimeFinder 行**比较；任务管理器「性能」页的整机 GPU/CPU
  是全体进程合计，不能直接对照。任务管理器按引擎时间片聚合，和 1s 采样的个位数/小数会有 ±1~2% 的采样误差。

## 4. GPU 动画卡顿

**原因**（多个叠加）：
1. **长 GPU 内核**：精确档 topK 默认按 1<<20 池条目一批（默认 148225 位置 ≈ 3 批，每批内核 ≈250–270ms）。
   WDDM 下长时间独占 GPU 会推迟桌面合成/QML 渲染线程，表现为动画卡顿。
2. **CPU 工作线程优先级**：多农场 12 个 worker 线程按普通优先级跑，CPU 满载时和 GUI/渲染线程抢核。
3. **模拟卡片布局抖动**：旧卡片每次 500ms 更新都以错误文案重新排版（见 §1/§2），换行/高度变化造成视觉卡顿。

**修复/缓解**：
- 精确档 topK 默认批条目 **1<<20 → 1<<18 = 262144**（约 16k 位置/批；默认约 9 批，单次内核约几十 ms）；
  语义/总计算量不变，仅分批更细，取消/GUI 响应更及时。`SLIME_MULTI_GPU_TOPK_BATCH` 仍可调。
  实测默认精确档总耗时约 0.94s（topK≈0.81s、local≈0.03s，与调批前 0.92s 相当，结果一致）。
- 多农场 worker 线程使用 Windows `THREAD_PRIORITY_BELOW_NORMAL`（只影响调度优先级，不改变线程数/结果/后端）。
- 模拟卡片改成稳定独占行布局（见 §2），不再每 500ms 挤压重排。
- 取消验证：QML 矩阵 multi_cancel（half512）现通过；大范围取消不再等一个 ~270ms+ 的长内核。
- 若仍偶发卡顿：多数是 GPU 长时间满载（如超大范围、环形 refine 序列）；可把
  `SLIME_MULTI_GPU_TOPK_BATCH` 再调小（如 131072）换取更细时间片；环形/预览的 GPU 内核目前未做分批。

## 5. 为什么 GPU 模式 + 快速档仍可能吃满 CPU、GPU 只有一半？

先区分快速档的两条路线（`MultiFarmFastPlanner.cpp`）：

| 路线 | 条件 | 本次修复前 | 现在 |
|---|---|---|---|
| 全局栅格（中等范围） | 全局网格 ≤5M 格 + 预算估算允许 | 候选/掩码/局部/并集已在 `fast_eval_positions` 上 GPU | 保持；GPU 表 + GPU 权重 + GPU eval |
| 局部/全图（大范围、全图预算） | 走密集局部瓦片 | **GPU 只做 bitmap/权重/窗口表/tile；候选池、局部交换、并集评分仍 `evaluateFastPosition` CPU** | 已接入 `fast_eval_positions` **逐位置前缀**模式（strict，K≤8、poolN≤32）→ CPU eval 位置 0；real-GPU local probe：232 样本全部 GPU eval（5–7ms），同预算样本数 +36% |

所以**你看到“快速档 GPU 模式 CPU 仍满”的最主要原因**是（修复前）快速档 local/full-map 路线仍在 CPU 做
候选池/局部交换/并集评分；GPU 只做了 bitmap/权重/窗口表，CPU 12 线程跑满、GPU 大量时间空闲。
本次已把 local 路线也接到 GPU fast_eval，并验证 `fast_eval_cpu_pos=0`。

仍可能看到 CPU 较忙/GPU 未满的剩余原因：
1. **K>8 或 poolN>32**：`fast_eval_positions` 的 32×32 子格/局部池限制不覆盖，该批仍走 legacy CPU eval
   （报告/日志 `gpuFastEvalSkipReason` / `fast_eval_skip` 会写明；不是静默回退，GPU 其它阶段仍用 GPU）。
2. **合并/初始解/前缀**：`merge`（每次新最优/同分时 host 端 `buildScoreMap`+`buildTools`）、host 端 8-block
   前缀构建（O(cells)，从 GPU 权重派生）、采样/细化调度仍 CPU；快速档 profile 中约 `merge≈0.16–0.32s`。
   这些是剩余 CPU 事务，不是 GPU 候选评估回退。
3. **GPU 利用率的含义**：任务管理器的 GPU% 是**时间活跃率**（跨引擎/进程聚合），不是“算力/CU 占用率”。
   OpenCL 计算通常落在单一 Compute/3D 引擎上；候选扫描是内存访问受限（局部 score/tile 读取），
   单个 workgroup/引擎繁忙时整卡聚合值可能只显示约一半。GPU 在 host 合并/前缀/采样阶段空闲也会拉低平均值。
   之前的 SlimeFinder GPU 数字还把 AMD Software 等其它进程加进来（见 §3），所以与任务管理器不一致；
   现在请对照任务管理器里 **SlimeFinder 进程**的 GPU 列与新的「本程序 GPU」读数。
4. **旧版/旧构建**：如果仍在用 9788ee7 之前的本地包，快速档 local 还是 CPU；当前已刷新本地包（9ead936 之后）。

一句话：`GPU 模式` != “每个阶段 100% 在 GPU”。目前权重、位图、窗口表/tile、候选池/局部交换/并集评分
已在 GPU；剩下的 host 合并/前缀/K>8 旧路径还会用 CPU，这也是严格化尚未 100% 的残余项。

## 6. 验证

- clean build & 增量构建：PASS；`slime_tests --unit`、`slime_gpu_selftest --require-gpu`（84/0）、
  `slime_kernel_tests`（21/21）、全部多人/环形测试、`slime_multi_farm_biome_gpu_probe`（PASS 0）通过；
  fast/local real-GPU probe：`fast_eval_pos=232`、`fast_eval_cpu_pos=0`、`fastGpuStrictLocalParity PASS`。
- `SLIME_UI315_GPU=1`：`UI315 ALL PASS`、`UI315 FAIL=0`；resource-monitor 文本含「本程序」且
  CPU/GPU/RAM 在 0..100；`sample_us≈0.7ms`。
- QML state matrix：ALL PASS（multi_cancel 用 half512，取消在 7s 内完成）。
- `audit_corruption` CLEAN（650 files）；reference 91/91；UI text 1413 keys ×3。
- 截图：见 §1、§3。
