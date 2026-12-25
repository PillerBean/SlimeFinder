# 多人农场精确档 GPU 化：候选池 top-K 内核与 CPU 热点修复（2026-12-25）

状态：**已实现并验证**；未改版本号、未发布 Release。基线 `f2e6a51`。

## 1. 用户报告

> 多人农场的搜索主要依赖于 CPU，没有严格按照 GPU 模式实现。

复现环境：AMD Radeon RX 6750 GRE 10GB（OpenCL 2.0 AMD-APP 3652.0），Java 26.3 / seed 114514，
多人全量精确档，默认范围（搜索中心 0,0；搜索半径 128 区块；收集半径 64 地狱格；K=4）。

## 2. 根因（两层，且第一层是回退级 bug）

### 2.1 GPU 窗口得分表反而让候选扫描退化为「无行剪枝」

`multi-farm` 说明文档称「GPU 一次算出窗口得分表，搜索期候选评分查表」；但精确档的候选池扫描
还依赖 `WindowScoreFrame + scoreRowSeg`（每行 RMQ）。原代码：

```cpp
if (scoreFrameEnabled && !gpuScoreUsed && ...) {
    buildWindowScoreFrame(...);   // 只有 CPU 窗口表才建 frame
    cpuScoreFrameUsed = true;
}
```

GPU `windowScores` 成功时 `gpuScoreUsed=true` → 不建 `cpuScoreFrame` → `scoreRowMax` 为空 →
`rowPrune=false`，候选阶段只能逐格扫描全部小方形候选（默认 129×129=16641 个/位置）。
而 CPU 回退路径有 frame + 行 RMQ（按行最大分剪枝），所以出现反直觉结果：

| 精确档默认范围（同一 seed/参数） | GPU 旧路径 | 纯 CPU 路径 |
|---|---:|---:|
| 搜索总耗时 `[multi-profile] total` | **3140 ms** | **548 ms** |
| 候选阶段 CPU 线程累计 `cand` | **33,366 ms** | 2,178 ms |
| `eval` 墙钟 | 2880 ms | 229 ms |
| `frame`（RMQ 可用） | **0** | 1 |
| 最优分 | 37984.925186 | 37984.925186 |

即：**开 GPU 比纯 CPU 慢约 5.7×，且候选枚举几乎全在 CPU**；GPU 只做了位图预取与窗口得分表。
用户看到的就是 CPU 打满、GPU 几乎闲置。

### 2.2 即使补回 RMQ，候选池 top-K 仍是 CPU 主循环

修复 2.1（复用 GPU 表构建 frame/RMQ）后，GPU 路径 total 约 566 ms、cand 线程累计约 2,108 ms，
但仍由 CPU 逐位置挑选 top-poolN；GPU 仍只做预处理，不符合「严格 GPU 模式」。

## 3. 修复

### 3.1 补回 GPU 表上的行 RMQ / frame（回退路径也受益）

`MultiFarmPlanner.cpp`：GPU 窗口得分表与 CPU 表逐位一致，直接把它装入 `WindowScoreFrame`
（`cpuScoreFrame.scores = windowScoreCache`，相同 `min/max/nxCount/nzCount`），随后照常构建
`scoreRowSeg` RMQ。`cpuScoreFrameUsed=true` 后：

- 候选池选择恢复行剪枝（`rowPrune`）；
- 任何 GPU top-K 门禁/失败回退 CPU 时，也走快速 frame/RMQ 路径，不再退化为全表逐格扫描。

### 3.2 新 OpenCL 内核：`multi_farm_top_candidates`

`src/gpu/slime_kernel.cl` 追加（不动现有内核）：对每个小方形位置，在 8 格点阵候选矩形内取
top-`poolN` 候选，严格比较序 **score DESC → nz ASC → nx ASC**（等价 flat index ASC）。

- 每位置 1 个 32-work-item 工作组；线程合并访问 score table，私有插入式 top list；
- local memory `[32][32]` 存 32 个有序列表，5 轮两两归并（stride 16→1）得到全组 top-pool；
- 输出 `outScores`（int64）与 `outIndices`（score table flat int32）；无原子操作、确定性；
- `poolN ∈ [1,32]`；支持负坐标原点、任意表尺寸、越界 clamp、padding(-1,-1)。

`GpuSession::multiFarmTopK`（`GpuSession.h/.cpp`）+ `GpuScanAdapter::multiFarmTopK` 完成缓冲、
加锁、启动、回读与清理；`SlimeEngine.h` 新增 `MultiFarmTopKRequest` 与 `GpuScan::multiFarmTopK`
可选接口（默认 `false` ⇒ 旧 mock/旧适配器无损回退）。内核在 `GpuSession` 构建/析构中创建/释放。

### 3.3 Planner 集成：一次批量（不是逐圈调用）

`MultiFarmPlanner.cpp`：

- 精确档启动时一次性生成全部小方形位置（原海螺顺序/边界筛选不变），仅当 GPU 批量门槛满足
  时才物化；大范围仍用原来的逐圈流式生成（内存有界）。
- 单次 GPU 调用为全部位置产出 top poolN，存 `gpuAllPools`；搜索仍按 ring 顺序派发。
- 每个位置的 CPU `evaluatePosition` 若拿到 GPU pool：直接 `ws.candidates.assign(...)`，
  跳过 score-table 候选扫描；之后的单窗口上界剪枝、容斥并集评分、局部交换、工具人后处理
  等语义完全不变。
- **有无 GPU pool 的结果逐位一致**：GPU pool 与 CPU 行剪枝扫描集合顺序完全相同；
  门禁不通过/失败/异常时自动回退 CPU（frame/RMQ 已在 3.1 恢复）。

#### 批量门槛（不满足则回退，并在结果里写明原因）

默认范围（搜索半径 128 区块、收集 64 地狱格、K=4）通过：

- `gpuRequested` 且窗口得分表成功且非空；
- 候选点阵 `candidateCount ≤ kMaxCandidates (20000)`（默认 129²=16641；更大 scatter 会走
  CPU distance-prefilter 路径，不强行套用 GPU top-K 的语义）；
- `poolN ≤ 32`（K≤8；默认 K=4 → poolN=16）；
- 位置数 `≤ 400000`（默认 148225）、`位置数×poolN ≤ 6,000,000`（默认 2,371,600）；
- 所有位置候选 bounds 均匀且位于 GPU 表内。

不满足时保持原逐圈流式搜索（不会因预生成全部位置吃内存），报告写
`候选池预筛未用 GPU：<原因>`。`SLIME_MULTI_NO_GPU_TOPK=1` 可 A/B 强制关闭（调试）。

### 3.4 诊断与结果文本

`MultiFarmResult` 新增 `gpuTopKUsed / gpuTopKPositions / gpuTopKTotalPositions /
gpuTopKPoolEntries / gpuTopKUs / gpuTopKSkipReason`；`MainWindow` 镜像到成员并写日志；
无界面探针打印 `topk/topk_pos/topk_pool`；`m_activeSearchUsesGpu` 包含 `gpuTopKUsed`。

结果「完整报告」新增（默认精确档）：

```text
GPU：已用于史莱姆位图预取与窗口加权评分。
GPU：已用于多人候选池预筛（148225 个位置 / 2371600 个候选；候选扫描不再由 CPU 执行）。
```

若被门槛拒绝（例如 scatter 更大或 K=16）：

```text
候选池预筛未用 GPU：candidate lattice 66049 exceeds kMaxCandidates 20000 ...
```

GUI 截图（GPU 开启、默认范围、结果页；硬件面板为 GPU 模式）：

![GPU mode multi-farm result](multi_farm_formalization/gpu_result.png)

## 4. 验证

### 4.1 同一配置 A/B（seed 114514，half=128 chunks，scatter=64 nether，K=4，线程=12，GPU=RX6750GRE）

| 路径 | total | search_ms(probe) | cand 线程累计 | eval 墙钟 | GPU topK | 结果 |
|---|---:|---:|---:|---:|---:|---|
| 纯 CPU（GPU 关） | 548 ms | 664 ms | 2178 ms | 229 ms | — | 37984.925186 |
| GPU 旧路径（修复前） | 3140 ms | — | 33366 ms | 2880 ms | — | 37984.925186 |
| GPU + frame/RMQ，topK 关（`SLIME_MULTI_NO_GPU_TOPK=1`） | 566 ms | 665 ms | 2108 ms | 245 ms | — | 37984.925186 |
| **GPU + frame/RMQ + topK（默认 GPU 模式）** | **822 ms** | **962 ms** | **18 ms** | **41 ms** | **434 ms** | **37984.925186** |

结果（最优分、4 个 portal、12 个 tool、small rect）与 CPU/旧 GPU 完全一致。

- 候选阶段 CPU 线程累计：**33,366 ms → 18 ms**（约 1850×）；GPU topK 为 434 ms，成为搜索主体。
- GPU 模式不再比修复前慢：3.14 s → 0.82 s；也不再出现「GPU 开着、CPU 跑满候选」。
- 严格 GPU 优先策略：本机 CPU frame/RMQ 候选路径仍比 GPU topK 快一些（0.55 s vs 0.82 s）；
  按用户「严格按 GPU 模式」要求，GPU 开启时优先真实使用 GPU，而不是按耗时偷偷切回 CPU。
  `SLIME_MULTI_NO_GPU_TOPK=1` 保留 A/B；大 K/大 scatter/超大位置数自动回退并在报告披露。

### 4.2 结果等价性（CPU vs GPU topK）

| 配置 | 结果 |
|---|---|
| 默认 half128/scatter64/K4（上述） | RESULT / portals / tools 相同 |
| small half16/scatter8/K2（2 个同分方案） | 完整结果 + 同分方案数相同 |
| mid32 half32/scatter16/K4 | RESULT / portals / tools 相同 |
| mid64 half64/scatter32/K4 | RESULT / portals / tools 相同 |
| 负中心 center=(-5000, 7000)、half32/scatter16/K4 | RESULT / portals / tools 相同 |

另：`tests/integration/multi_farm_test.cpp` 的 `MockGpu` 新增 `multiFarmTopK` 实现（CPU 参考
top-K），使 mock GPU 测试覆盖 planner 的 GPU 候选池分支；新增断言 `gpuTopKUsed` 与
`gpuTopKPositions/PoolEntries`。`slime_multi_farm_tests`、`slime_multi_farm_prune_equiv_tests`
均通过（后者 GPU/CPU 剪枝等价）。

GPU 内核侧由子代理独立验证：22/22 随机/边界/确定性 parity（AMD RX6750GRE 真实运行），
`slime_kernel_tests` 16/16 PASS（嵌入内核与磁盘一致）。

### 4.3 门禁回退（结果正确、不静默）

| 配置 | 行为 |
|---|---|
| half128/scatter128/K4（candidateCount=66049>20000） | 流式 CPU 候选 + GPU frame/RMQ；total 705 ms；报告写 `candidate lattice 66049 exceeds kMaxCandidates 20000...`；UI_OK |
| half16/scatter8/K16（poolN=64>32） | CPU 候选；total 343 ms；报告写 `poolN 64 exceeds GPU top-K limit 32`；UI_OK |
| half256/scatter32/K4（923,521 位置 >400,000） | 流式（不预生成全部位置）；total 1630 ms；报告写 `position count 923521 exceeds GPU top-K batch limit 400000`；UI_OK |
| 旧 mock / 无 multiFarmTopK 的 GpuScan | `multiFarmTopK=false` → CPU 路径；结果与 CPU 等价 |

### 4.4 回归

```text
构建（全部目标）                     PASS
slime_tests --unit                   PASS
slime_kernel_tests                   16/16 ALL PASS
slime_multi_farm_tests               OK（含 mock GPU topK 新断言）
slime_multi_farm_prune_equiv_tests   OK
slime_multi_farm_fast/prune/stream/tools  OK
verify_against_reference.py          91/91 PASS
verify_projection_geometry.py        PASS
check_ui_text.py                     PASS（1404 keys × 3 languages）
audit_corruption.py                  CLEAN
QML state matrix                     ALL PASS（含 multi_cancel / multi_complete）
GUI GPU 默认范围多人搜索              PASS（结果 37984.925186，硬件面板 GPU 模式）
```

QML matrix 的 `multi_cancel` 场景因 GPU 路径显著变快（原本 256 区块范围在取消前就完成），
已把该场景范围从 256 调到 512 区块以保留取消验证；不是产品行为回退。

## 5. 范围与已知限制

- 本次只改**精确档（全量精确）**的候选池提取与 GPU 表上的 CPU 回退加速；快速全图档继续使用其
  已有 GPU 路径（全局窗口表 / 局部稠密瓦片），粗采样群系权重仍在 CPU（见 3.15.5 fast_gpu 文档）。
- GPU topK 扫描所有位置的候选矩形（未利用 CPU 行剪枝的稀疏性），因此本机默认配置下
  0.82 s 仍慢于纯 CPU 0.55 s；这是「GPU 模式优先用 GPU」的取舍。若未来要把 GPU 路径做到
  比 CPU 更快，可再做按行 top-K 分离/瓦片共享的 GPU 算法（不在本次范围）。
- 大规模（>400k 位置）/大 scatter（>64 地狱格）/K>8 暂不启用 GPU topK，报告会明确说明原因。
- 结果卡结构化区域不重复展示 GPU 诊断，完整报告（“完整报告”按钮）内如实列出。
- 未改搜索/评分/剪枝/工具人的数学语义；未改版本号；未发布 Release；仅刷新本地包。

## 6. 文件

- `src/core/SlimeEngine.h`（`MultiFarmTopKRequest`、`GpuScan::multiFarmTopK`）
- `src/gpu/slime_kernel.cl`（`multi_farm_top_candidates`）
- `src/gpu/GpuSession.h/.cpp`（内核生命周期 + `multiFarmTopK`）
- `src/gpu/GpuScanAdapter.cpp`（适配器 override）
- `src/core/MultiFarmPlanner.h/.cpp`（GPU 表→frame/RMQ、批量 topK、门禁、回退、诊断/profile）
- `src/gui/mainwindow/MainWindow.h`、`MainWindowMultiFarm.inc`、`MainWindowSelfTest315.inc`（报告/探针）
- `tests/integration/multi_farm_test.cpp`（MockGpu topK + 新断言）
- `assets/i18n/{zh-CN,en-US,zh-TW}.json`（GPU topK 报告文案）
- `scripts/qa/qml_state_matrix.ps1`（multi_cancel 范围适配）
- `docs/research/multi_farm_formalization/gpu_result.png`
