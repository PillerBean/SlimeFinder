# H1：认证式两级预筛（certified hierarchical two-level prescan）实现说明

- 分支 / 工作区：`flow-314-h1`（base `a7d7065`），`.agents/worktrees/flow-314-h1`
- 日期：2026-12-04（网络时间）
- 状态：**2026-12-04 已接入应用默认路径（H1 默认启用，`SLIME_RING_H1=0` 可回退基线）；
  半图/全图与基线逐项对拍通过；GUI k3 E2E 134.153s 质量一致；未 push/未打包/未改版本元数据**
- 相关文件：`src/gpu/slime_kernel.cl`（新增 `density_stream_h1`）、`src/gpu/GpuSession.cpp`（宿主选择 + 内核创建 + 日志）
- 下游：不改变基线 `density_stream` 的任何一行语义；`SLIME_RING_H1=0` 时行为逐字节不变。

## 1. 目标与约束

在 GPU 全图方形密度预筛（`prescanDensitySeeds` → `GpuSession::matchDensityStream` 通用路径）上：

- **精确性**：同一 seed、同一 g=15、同一阈值（生产 0.20）、同一范围下，发射的 `(cx,cz,count)` 多重集
  必须与基线完全相同；不允许提前停止、不允许结果缓存、不允许质量近似；
- **只优化窗口阶段**：哈希阶段（每 32 区块一个 32-bit 字的判定）保持不变；
- 默认启用（`SLIME_RING_H1=0` 可回退基线；内核缺失/g≠15/early-stop 自动回退）。

## 2. 算法

### 2.1 分块与 18×18 认证上界

锚点 = 15×15 窗口左上角 chunk 坐标。把锚点按 4×4 分成 block：

```text
block (bx,bz) 覆盖锚点 x∈[4bx,4bx+3], z∈[4bz,4bz+3]
其 15×15 窗口的并集 = 超集 S = [4bx,4bx+17] × [4bz,4bz+17]（18×18 chunks）
U = S 内史莱姆区块数
```

因为每个窗口 ⊆ S，所以：

```text
max(window count in block) <= U
U < thr  ⇒  块内 16 个锚点计数都 < thr  ⇒  整块跳过不发射（认证安全，不丢任何命中）
U >= thr ⇒  只对块内 16 个锚点精算 15×15 计数，计数 >= thr 的按基线语义发射
```

### 2.2 与 tile 几何的对齐

- tile 仍是 256×256 chunks 哈希块（基线 DENS_TILE_W/H 不变），但 H1 的**锚点步长固定 240**
  （= 60 block × 4 锚点），因此每个 tile 恰好覆盖 60×60 个 block（3600 块 = 240×240 锚点）；
- 块超集最右/最下只到 tile 内局部列/行 253（4×59+17），仍在 256 内，无越界；
- 宿主把 `strideX/strideZ` 从 `256-g+1=242` 切换为 `240`，tile 数、`ozBase` 分带派发与基线同一公式；
- 末尾不完整 tile/band：kernel 内仍用 `[axMin,axMax]×[azMin,azMax]` 过滤锚点（与基线一致）；
  tile 边缘未哈希的位为 0，U 只会偏小，但「在域窗口 ⊆ 超集」的包含关系不变 ⇒ 不丢命中。
  所有锚点被且仅被一个 tile 的某个 block 覆盖（见 §5.1 覆盖性仿真）。

### 2.3 kernel 实现（`density_stream_h1`，参数列表与 `density_stream` 完全一致）

```text
① 哈希位图：与基线逐字相同的 fill 循环（32 区块/字 → __local uint bits[8*256]）
② 阶段 A（240 线程 = 4 组 × 60 块列；每组负责连续 15 个块行）：
   - 每行每块列做 1 次 18-bit 横向 popcount，18 行竖向滑动和 U 在寄存器中维护；
   - 相邻块行窗口重叠 14/18 行 ⇒ 每前进一个块行只滑入 4 行、滑出 4 行；
     每线程 18 + 14×4 = 74 次 popcount（基线 rowWin 版每 tile 约 61.9k 次，H1 约 17.8k 次）；
   - U >= thr 的块写入 __local 紧凑列表（q,bx 各一 uchar，容量 512），atomic_inc 分配槽位；
   - 列表溢出（只在阈值极低时发生）置 overflow 标志，阶段 B 退回「逐块全量精算」保证正确（变慢）。
③ 阶段 B（256 线程按 通过块×16 锚点 展开任务）：
   - 每任务 = 1 个锚点 15×15 精确计数（15 次 popcount；跨 32-bit 字时合并相邻字，与基线相同）；
   - 命中发射逻辑与基线逐字一致：mode0 组内暂存 256 条→块预留连续回写，溢出走全局 atomic 且受
     maxHits 上限；可选距离直方图；mode1 只回写 d2<=cutoffD2 的命中；
   - 锚点范围过滤与基线相同（在精算前判断），count 用 uchar 返回。
④ 收尾：与基线相同的 barrier + 块预留（atomic_add counter）+ 连续回写。
```

本地内存预算（LDS）：

| 项 | 大小 |
|---|---:|
| `bits[8*256]` | 8192 B |
| `lhitX/lhitZ/lhitC[256]` + counters | 2312 B |
| `h1Ring[18][240]`（阶段 A 横向窗口环缓存） | 4320 B |
| `h1PassQ/h1PassBX[512]` | 1024 B |
| `h1PassCount/h1Overflow` | 8 B |
| **合计** | **≈ 15.5 KiB**（基线 rowWin 版 ≈ 15.0 KiB；≤16 KiB，保持每 CU 4 workgroup 占用） |

### 2.4 宿主改动（`GpuSession.cpp`）

- `Impl` 新增可选内核 `kDensityStreamH1`（`clCreateKernel("density_stream_h1")`，失败则 H1 自动不可用）；
- `SLIME_RING_H1=1`（读取一次缓存）且 `gridSize==15` 且内核可用时，仅在**非 early-stop 的通用密度路径**：
  - `strideX = strideZ = 240`，`cl_kernel` 选 `density_stream_h1`；
  - 其余参数/分带/缓冲/回读/keepTop 选择逻辑完全复用；
- 关闭时（或 g≠15、或 early-stop 路径、或内核创建失败）：走原 `density_stream` + 原 242 步长，行为不变；
- 每进程向 stderr 打印一次选择结果，便于留痕：
  `[gpu] H1 认证式两级预筛已启用：kernel=density_stream_h1 g=15 tile=256 stride=240`
  （未生效时打印原因，如 early-stop 路径 / H1 仅支持 g=15 / 内核不可用）。

## 3. 复现命令（bench，无缓存、无提前停止）

半图（±500,000，seed=-8180004378910677489，g=15，阈值 0.20，topPerBand=512）：

```powershell
cd <worktree>
$env:RING_SEED='-8180004378910677489'; $env:RING_TOP_N='1'; $env:RING_MAX_SEEDS='4000'
$env:RING_GRID='15'; $env:RING_MIN_DENSITY='20'; $env:RING_MIN_SEP='16'
$env:RING_PLAN_SEEDS='4000'; $env:RING_TOP_PER_BAND='512'; $env:RING_HALF='500000'
$env:RING_DUMP_SEEDS='<evidence>\seeds_h1_half_thr20.csv'; $env:SLIME_RING_H1='1'
build\slime_ring_fullmap_bench.exe
```

全图：同上但 `RING_HALF=1875000`（或删除该变量）。基线对照：删除 `SLIME_RING_H1` 即可（同一二进制）。

## 4. 验证结果

### 4.1 半图 A/B（±500,000，thr 0.20，无缓存/无 early-stop，同二进制开关 flag）

| 版本 | prescan_ms（2 次） | center | blocks | weight |
|---|---:|---|---:|---:|
| baseline（flag off） | 10281.9 / 10312.1 | (1904526,-5297191) | 13890 | 13686.609 |
| H1（flag on） | 9161.5 / 9148.0 | (1904526,-5297191) | 13890 | 13686.609 |

- prescan 约 **-11.1%**（均值 10297.0 → 9154.8 ms）；RESULT 三个质量字段逐字段一致；
- **4000 个 prescan 种子逐项一致**：排序后 `(cx,cz,count)` 4000/4000 相同，
  `sha256(sorted csv)` 两侧均为 `2b60965997d3063d5c83226d5991f53482e8fa5bb760618f9776516cff3027c0`
  （不是只看最终 RESULT；导出顺序也相同）。

### 4.2 全图（±1,875,000，thr 0.20，seed=-8180004378910677489，各单次）

| 版本 | total_ms | prescan_ms | center | blocks | weight |
|---|---:|---:|---|---:|---:|
| baseline（同二进制 flag off，对照） | 143618.8 | 142297.1 | (17415252,28556491) | 14739 | 14598.356 |
| H1（flag on） | 128023.6 | 126612.2 | (17415252,28556491) | 14739 | 14598.356 |

- 质量字段（center/blocks/weight/pct=29.678450）逐字段一致；
- prescan **-11.0%**（-15.68 s），total **-10.9%**（-15.60 s）；
- **4000 个 prescan 种子同样逐项一致**：排序后 `(cx,cz,count)` 4000/4000 相同，
  `sha256(sorted csv)` 两侧均为 `8df580a5e7c04e533e8f79cf5e1d23518ddb11e62d0d4ae43f260ec3f7e50f95`。

### 4.3 CPU 侧几何/上界仿真（先于 GPU 对拍）

`build/h1_checks/h1_geometry_sim.py`（numpy，纯 CPU）用**与 kernel 相同的 4 组环缓存调度**重算
每个 block 的 U，并逐项对比真实 18×18 求和；同时验证：

- 每个锚点被恰好一个 tile/block 覆盖一次（含末尾不完整 tile/band、240 整数倍边界、15×15 单锚点区域）；
- kernel 调度的 U == 真实 18×18 超集和（0 差异）；
- `U<thr` 的块中不存在任何 count>=thr 的锚点（认证跳过 0 漏）；
- 发射集合 == 直接窗口求和的参考集合（含低阈值大量块通过、阈值 225 等 7 组用例）。

结果：`ALL PASS`（7/7 用例）。

### 4.4 回归检查

- `slime_kernel_tests.exe --correct-only`：17 项检查 0 失败，`RESULT: ALL PASS`（嵌入内核与磁盘
  `slime_kernel.cl` 逐字节一致，51290 字节；入口签名完整）；
- `slime_ocl_probe.exe`：GPU/CPU parity `PASS (失败 0 项)`（Java/基岩扫描、引擎级密度搜索结果一致）。

## 5. 已知限制与风险

1. **只支持 g=15**：H1 的分块几何与 18 行环缓存按 g=15 写死（生产规格）。其它 g 或提前停止路径
   自动回退基线内核（会打印一次未生效原因）。
2. **列表容量 512**：生产阈值 0.20 时约 45 通过块/tile、0.18 时约 240/tile，均不溢出；
   更低阈值可能溢出 → 触发逐块全量精算回退（结果仍正确，但会变慢）。本轮不把 H1 用于低阈值场景。
3. **stride 240 的哈希代价**：tile 仍是 256×256，但锚点步长 242→240，tile 内有效锚点略少，
   全图哈希工作量约 +1.9%；这是窗口阶段收益的净扣减项。
4. **顺序不保证逐条一致**：H1 的发射顺序与基线不同（GPU 原子顺序本身也不保证）；本轮按
   「排序后的 (cx,cz,count) 多重集」对拍，半图 4000/4000 逐项一致且 sha256 相同，
   全图最终质量逐字段一致。若后续出现 topPerBand 截断边界 tie 顺序差异，需按同一口径比较集合。
5. **已接入 GUI/生产默认**：`GpuSession` 默认选择 H1（`SLIME_RING_H1=0` 回退）；
   GUI k3 全图 E2E（offscreen GPU，无缓存）：`搜索完成…覆盖=14739 用时=134.153s`，
   `[PROBE] RESULT … blocks=14739 weight=14598.356105`，`seedCache=false`。
6. 本轮不改版本元数据（`CMakeLists.txt`/`version.json`/`MainWindow*` 均未动），不 push/不打包。

## 6. 证据文件

全部位于 `D:\DeepSeek harness\MV\work\3.14.0\h1\`：

| 文件 | 内容 |
|---|---|
| `half_base_final.log` | 半图 baseline（flag off）干净对照，prescan 10283.5 ms |
| `half_h1_final.log` | 半图 H1（flag on），含 stderr 启用行 `[gpu] H1 认证式两级预筛已启用：kernel=density_stream_h1 g=15 tile=256 stride=240`，prescan 9153.6 ms |
| `seeds_base_half_final.csv` / `seeds_h1_half_final.csv` | 半图 4000 种子（sha256 相同，见 §4.1） |
| `half_base_rep1/2.log`、`half_h1final_rep1/2.log` | 半图重复计时（baseline 10281.9/10312.1；H1 9161.5/9148.0） |
| `seeds_base_half_thr20.csv`、`seeds_h1final_half_thr20.csv` | 半图种子导出（与 final 相同集合） |
| `full_base_control.log` / `full_h1_final.log` | 全图 baseline 对照 / H1，RESULT 见 §4.2 |
| `seeds_base_full_thr20.csv` / `seeds_h1_full_thr20.csv` | 全图 4000 种子（sha256 相同，见 §4.2） |
| `kernel_tests_correct_only.log`、`ocl_probe.log` | 回归检查输出（§4.4） |

CPU 仿真脚本与输出：`build/h1_checks/h1_geometry_sim.py`（7/7 用例 ALL PASS，见 §4.3）。

## 7. 正常使用验证（2026-12-04）

- 全量 GUI 自检（offscreen，`SLIME_SELFTEST=1`）：exit 0，`[UI自检] 全部通过 ✔`，wall 202.1s；
  覆盖搜索页/算法选择/环形下拉/构建页/设置页/取消等流程；
- GUI k3 全图正常搜索（无缓存、无提前停止）：H1 标记出现，结果
  `覆盖=14739 用时=134.153s`，`seedCache=false`，`blocks=14739 weight=14598.356105`；
- 普通构建页/图案/密度路径不受 H1 影响（H1 仅 g=15 非 early-stop 密度预筛，其他路径自动回退）；
- `SLIME_RING_H1=0` 回退路径由同一 binary 的 bench A/B 覆盖；
- 本地部署已同步：`dist\SlimeFinder\SlimeFinder.exe` SHA256
  `5055268561F15E298973A160B4CF3C07DEA25A4564CC530BC05E8B8A79950106`。

结论：H1 已作为应用默认预筛正常使用；H2 认证探针保留在 bench，H1 研究数据继续作为质量对照/认证证据。

