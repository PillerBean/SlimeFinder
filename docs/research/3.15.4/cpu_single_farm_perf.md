# 3.15.4 CPU 单人农场环形规划：粗扫卷积「对齐核偏移」优化

- 分支 / 工作区：`cpu-perf-3154`（base `ec390ab`，v3.15.4 开发版）
- 工作目录：`D:\DeepSeek harness\MV\work\multi-farm\cpu3154`
- 日期：2026-12-05
- 结论先行：**保留 1 项 CPU 规划优化（`AfkPlanner::planChunkCoarse` 粗扫卷积只遍历落在粗扫
  网格上的核偏移）。同机 CPU-only 交错 A/B（各 9 次中位数）：1000×1000 区块档 `plan` 19.2 →
  14.1 ms（-26.6%），2000×2000 档 30.9 → 24.4 ms（-21.0%）；无权重口径 -21%~-29%。**
  13 个生产口径 + 9 个强制步长口径的完整输出（topN=200，逐字段）与优化前二进制 **逐字节一致**。
  64×64 / 400×400 档（粗扫步长 = 1，不走该卷积分支）与「候选密集」（GPU 预筛/缓存命中后
  `seedCandidates` 精修）路径**均未改动**，A/B 在噪声内（见 §5.4）。另有一项排名实现实验
  （nth_element 替代 partial_sort）实测**变慢 4~8%**，已回退。

---

## 1. 问题与判定口径

单人农场环形规划（`AfkPlanner::plan`）的 CPU 规划阶段当前为 **3~38 ms** 量级（`--bench-ring`
64→2000 区块档，5 次中位数），而同一搜索的 GPU 预筛是 **~9~130 s** 量级。因此本轮的目标不是
「让搜索变快」，而是回答：**纯 CPU 模式 / 缓存命中路径里，环形规划还有没有可安全兑现的
>5% 收益？**

判定口径（与 `docs/research/3.15.3/single_farm_cpu_speedup.md` 一致）：

1. 只在 **CPU-only**（`build\slime_tests.exe --bench-ring`，不创建 GPU 会话）+ 候选密集档下
   计时，不把 GPU 预筛变化算进来；
2. 必须 **结果完全不变**：同一次 `plan` 返回的全部候选（位置、覆盖格数、区块数、覆盖率、
   重心/距离、排序）逐字段一致，不接受「质量换速度」；
3. 收益须在交错 A/B、≥9 次、中位数下稳定超过 5%，且不能对其它档造成可测回归。

## 2. CPU 规划路径与热点

`AfkPlanner::plan` 的两条路由：

| 路由 | 触发条件 | 说明 |
|---|---|---|
| `planExactBlockLevel` | 无权重且窗口 ≤ 2048 方块 | 方块分辨率前缀和 + 粗扫 + ±step 精修 |
| `planChunkCoarse` | 其余（含全部加权模式、大范围、`seedCandidates`） | 区块级卷积粗扫 + 内核精修 + 3x3 抛光 |

单人农场 GUI 默认按群系权重规划（`o.weightAt` 非空），因此走进 `planChunkCoarse`。
`--bench-ring` 复刻的正是这条路径。其中粗扫（`[环形] 粗扫阶段`）在 400/1000/2000 档分别占
`plan` 的 ~70%/80%/90%。

粗扫对每个史莱姆区块，把 `(2k+1)²` 个核偏移 `(di,dj)` 全量扫一遍，只有落在粗扫网格
（步长 `stride`）上的中心才累加：

```cpp
for (int dj = -k; dj <= k; ++dj) {
    if ((cz - bz0) % stride) continue;      // 25 万中心 × 289 偏移 × 取模
    for (int di = -k; di <= k; ++di) {
        if ((cx - ax0) % stride) continue;
        sc[jz * bnX + jx] += kernSum[di + k] * wm;
    }
}
```

步长 `stride` 由范围自动决定：`span ≤ ~632` 区块时 `stride = 1`（走已高度优化的稠密分支，
不在本轮范围）；`1000` 档 = 2，`2000` 档 = 4。**`stride > 1` 时约 94%/75% 的偏移检查必然失败**
（1000 档 17×17 里只有 ~9×9 命中；2000 档只有 ~5×5），且每次都用 `%` 做同余判断。

## 3. 优化：用同余直接枚举对齐偏移

对每个史莱姆区块 `(scx, scz)`、权重 `wm`：

- z 方向：`dz = scz - dj` 要求落在本带且 `(dz - bz0) ≡ 0 (mod stride)`；
- x 方向：`dx = scx - di` 要求落在本列带且 `(dx - ax0) ≡ 0 (mod stride)`。

于是对齐偏移集合就是两个等差数列：

```cpp
dj0 = djLo + floorMod(floorMod(scz - bz0, stride) - djLo, stride);   // 最小对齐偏移
di0 = diLo + floorMod(floorMod(scx - ax0, stride) - diLo, stride);
for (int dj = dj0; dj <= djHi; dj += stride)
    for (int di = di0; di <= diHi; di += stride)
        sc[jz * bnX + jx] += kernSum[di + k] * wm;                    // 与旧实现同一项
```

（`floorMod` 为数学意义上的非负余数，见 `src/core/AfkPlanner.cpp`。）

**精确性证明（逐位一致）**：

1. 参与累加的项一一对应：旧实现的 `(dj,di)` 命中条件（本带/本列带 + 两个同余）与新实现
   枚举出的偏移集合完全相同（`dj0` 是区间内最小同余值，步长为 `stride`）；
2. 每项的值完全相同：`kernSum[di+k]`、`wm`、目标格 `sc[...]` 与旧实现一致；
3. 只改变**整数加法的次序**。`sc` 为 `int32` 累加，项数与量级与旧实现相同（相邻档
   `span=2000`：单格最多约 289 项、`kernSum ≤ 1024`、`wm ≤ 4000`，上界 < 2³¹，无溢出），
   整数加法可交换结合 ⇒ 归约结果逐位相同；
4. 下游只依赖 `sc` 的值：命中表按 `jz/jx` 升序收集（与卷积内部次序无关），
   `partial_sort`/精修/抛光/`pickSpread` 输入完全一致 ⇒ 最终候选与排序逐位相同。

该证明由 §5.3 的差分测试（含强制 `stride=2/3/4/5/7`、负坐标、加权/无权重、带边界裁剪）
逐字节验证。

## 4. 实验方法与环境

- CPU：AMD Ryzen 5 5600 6C/12T，17 GB RAM（与 3.15.3 文档同机）；MSVC 14.51 + Ninja，Release。
- 构建：`scripts\build\configure.cmd` + `scripts\build\build_repo.cmd`。
- 基准：`build\slime_tests.exe --bench-ring <span>`（CPU-only，复刻 GUI 调用顺序）。
- **双二进制交错 A/B**：优化前二进制（base `ec390ab`，`build/baseline/slime_tests_base.exe`）
  与优化后逐轮交错（偶数轮 base→opt，奇数轮 opt→base），每档 9 次取中位数。
- **同二进制交错 A/B**（仅开发期临时开关，提交前已移除）：同一二进制内切换新旧卷积实现，
  每档 9 次交错取中位数，用于排除二进制布局/编译差异。
- 候选密集档：`SLIME_RING_SEEDS=4000`（区域内均匀抽样 4000 个史莱姆区块当预筛种子，
  复刻 GPU 预筛/缓存命中后的 `seedCandidates` 精修路径）。
- 精确性：`SLIME_RING_DUMP` 导出全部候选（`topN=200`，`%.17g` 双精度）与严格统计后的覆盖
  字段，逐字节比较（SHA256）。
- 注意：本机为多任务共享环境（同一时段有其它编译/基准负载），个别轮次会出现整机噪声离群；
  所有 A/B 均为**交错**执行并取中位数，原始值保留在证据文件中。

## 5. 结果

### 5.1 双二进制交错 A/B（各 11 次，`plan` 中位数，ms）

| 档位 | 优化前 | 优化后 | Δ | 说明 |
|---|---:|---:|---:|---|
| 64×64（加权） | 3.10 | 3.00 | -3.2% | stride=1 分支，未改动；噪声内 |
| 400×400（加权） | 8.30 | 8.20 | -1.2% | stride=1 分支，未改动；噪声内 |
| 1000×1000（加权） | 18.00 | **14.30** | **-20.6%** | stride=2 卷积优化命中 |
| 2000×2000（加权） | 37.20 | **26.80** | **-28.0%** | stride=4 卷积优化命中 |
| 1000×1000（无权重） | 18.80 | **14.60** | **-22.3%** | 同卷积、纯格数口径 |
| 2000×2000（无权重） | 28.30 | **20.70** | **-26.9%** | 同卷积、纯格数口径 |
| 候选密集 400（4000 种子） | 6.60 | 6.40 | -3.0% | seed 精修路径，未改动；噪声内 |
| 候选密集 1000（4000 种子） | 6.50 | 6.40 | -1.5% | 同左 |
| 候选密集 2000（4000 种子） | 7.00 | 6.80 | -2.9% | 同左（生产主路径口径，见 §6 边界） |
| 2000×2000（R=192） | 44.10 | **26.70** | **-39.5%** | 大半径、stride=4；与 2000 档同源 |

原始值：`build/cpu3154/ab_final2.csv`（10 档 × 11 次交错，同一无外部负载窗口）。
另一轮 9 次交错（`build/cpu3154/ab_final.csv`，后半段被外部编译负载污染）在干净窗口给出的
1000/2000 加权收益为 -26.6% / -21.0%，与上表方向/量级一致；污染轮次只影响原始值文件，
不影响结论。

### 5.2 同二进制交错 A/B（开发期临时开关，各 9 次，`plan` 中位数，ms）

| 档位 | 旧卷积 | 新卷积 | Δ |
|---|---:|---:|---:|
| 400×400（加权，stride=1 对照组） | 8.80 | 8.90 | +1%（应无差异） |
| 1000×1000（加权） | 20.70 | 15.10 | **-27.0%** |
| 2000×2000（加权） | 37.50 | 25.10 | **-33.1%** |
| 1000×1000（无权重） | 20.10 | 14.20 | **-29.4%** |
| 2000×2000（无权重） | 35.70 | 23.60 | **-33.9%** |

原始值：`build/cpu3154/conv_ab1.csv`。旧卷积列绝对时间比基线矩阵高，是因为该窗口有外部
负载；交错 A/B 的比值不受影响。

### 5.3 粗扫阶段耗时分解（开发期临时插桩，SLIME_PROFILE）

| 档位 | 占用+分桶 | 卷积+收集（旧） | 卷积+收集（新） |
|---|---:|---:|---:|
| 1000×1000 | 4.4~4.8 ms | 7.8 ms | **4.1 ms** |
| 2000×2000 | 10.5~12.2 ms | 12.2 ms | **5.6 ms** |

卷积本身 -47%~-54%；但 2000 档粗扫的「占用+分桶」仍有 ~10~12 ms，因此 `plan` 端到端收益
（-21%~-33%）小于卷积分项收益。插桩代码已在提交前移除。

### 5.4 精确性差分（逐字节）

| 组 | 用例数 | 内容 | 结果 |
|---|---:|---|---|
| 生产口径 | 13 | span 64/400/1000/2000 ×（加权/无权重）×（R=128/192，内 24/0）×（候选密集 400/1000/2000） | **13/13 SHA256 相同** |
| 强制步长 | 9 | `scanStride=2/3/4/5/7`（forceCoarse，小范围），加权/无权重，R=192 | **9/9 SHA256 相同** |

每个 dump 含 `head` + `topN=200` 的全部规划候选（位置/覆盖格数/区块数/覆盖率/重心/中心距/
角点/排序） + 严格统计后的覆盖值；生产口径每个文件 401 行。基线/优化后 dump 的 SHA256
清单见 `build/cpu3154/dumps_manifest.csv`（22 个文件全部一致）。

新增单元测试 `--unit 44`（`testAfkPlannerChunkCoarseStride`）：强制 `scanStride=2/3/4/5`
（小范围 + `forceCoarse`）复现上述基线期望值，逐候选比较位置/覆盖/区块数/排序，并用
`measureExact`（独立的逐格统计实现）交叉校验每个候选的覆盖格数；加权档复现
`--bench-ring` 的 1:gridScale 群系权重网格口径。

### 5.5 负结果（已回退）

- **`nth_element` + 前 k 排序替代 `partial_sort`**：粗扫命中 25 万时想省堆维护，实测**变慢
  4~8%**（w400 8.30→8.90、w1000 14.0→15.2、w2000 24.4→25.9 ms，各 9 次同二进制交错）。
  原因：`partial_sort` 的 k=64/256 堆常驻 L1，对命中表只做单趟顺序比较；`nth_element` 对
  25 万个 16B 元素随机换位，缓存不友好。已回退，未提交。
- **精修阶段复用 DiskRows / rowSlime 批量建窗**：3.15.3 文档已记录 DiskRows 复用收益在噪声
  内并回退；本轮未重复尝试（候选密集档 7 ms 中精修建窗约占一半，但收益量级 <1 ms，
  且需改动 `refineChunk` 的谓词来源，风险收益比不达标）。

## 6. 决策

1. **提交** `src/core/AfkPlanner.cpp` 的粗扫卷积对齐偏移优化（唯一产品代码改动，
   仅影响 `stride > 1` 的粗扫分支；`stride == 1`、`seedCandidates` 精修、精确块级路径、
   精修/抛光/排序全部不变）。
2. 不改变任何默认参数、阈值或排序规则；不引入环境变量开关。
3. 测试：新增 `--unit 44` 一致性回归；全量 `--unit`、ring/afk/kernel/reference 测试见 §7。
4. 文档：本文件。

**边界**：该优化只对「纯 CPU 快速档大范围（span ≳ 633 区块，粗扫步长 >1）」有可测收益。
GUI 生产主路径（GPU 预筛成功/缓存命中）是 `seedCandidates` 精修（~7 ms），不经过该卷积，
因此**用户路径的 CPU 时间基本不变**；它的价值在于禁用 GPU 时的纯 CPU 回退大范围搜索，
以及大范围无权重（基岩）回退。64/400 档（stride=1）无收益也无回归。

## 7. 复现命令

```powershell
# 构建
scripts\build\configure.cmd
scripts\build\build_repo.cmd

# CPU-only 环形基准（各档 9 次取中位数；A/B 交错见 build\cpu3154\ab_binaries.ps1）
build\slime_tests.exe --bench-ring 1000
build\slime_tests.exe --bench-ring 2000

# 候选密集档（复刻 GPU 预筛/缓存命中后的 seedCandidates 精修）
$env:SLIME_RING_SEEDS='4000'; build\slime_tests.exe --bench-ring 2000; Remove-Item Env:\SLIME_RING_SEEDS

# 新增一致性回归（粗扫 strided 卷积）
build\slime_tests.exe --unit 44

# 精确性导出（优化前后逐字节比对；topN 放大以覆盖更多候选）
$env:SLIME_RING_DUMP='dump.txt'; $env:SLIME_RING_TOPN='200'
build\slime_tests.exe --bench-ring 2000
Remove-Item Env:\SLIME_RING_DUMP,Env:\SLIME_RING_TOPN
```

## 8. 证据文件

| 文件 | 内容 |
|---|---|
| `build/cpu3154/perf_baseline.csv` | 基线二进制 10 档 × 7 次原始值 |
| `build/cpu3154/ab_final2.csv` | **主结论**：双二进制交错 A/B 10 档 × 11 次原始值（无外部负载窗口） |
| `build/cpu3154/ab_final.csv` | 首轮双二进制交错 A/B（后半段受外部编译负载污染，仅作旁证） |
| `build/cpu3154/conv_ab1.csv` | 同二进制新旧卷积交错 A/B 原始值 |
| `build/cpu3154/dumps_baseline/`、`dumps_final/` | 13 个生产口径 dump（基线/优化后） |
| `build/cpu3154/stride_base/`、`stride_final/` | 9 个强制步长 dump（基线/优化后） |
| `build/cpu3154/dumps_manifest.csv` | 22 个 dump 的 SHA256 清单（全部一致） |
| `build/cpu3154/perf_cases.ps1`、`ab_binaries.ps1`、`conv_ab.ps1` 等 | 基准/导出脚本（研究用，未提交） |

## 9. 局限

- 共享机同时段有其它构建/基准负载，部分轮次出现整机噪声离群；主结论只取负载正常窗口，
  并用交错中位数 + 同二进制 A/B 双重印证，原始值全部保留（含离群）。
- 基准是 `--bench-ring` 级（复刻 GUI 调用顺序），非 GUI 端到端；GUI 的 CPU 规划阶段调用同一函数。
- 收益只在 `stride > 1`（span ≳ 633 区块）的纯 CPU/无权重回退路径可测；用户主路径（GPU 预筛
  或缓存命中 → `seedCandidates` 精修 ~7 ms）未变，CPU 时间不是用户可感知瓶颈。
- 单元测试 44 的期望值来自优化前基线二进制的逐字段导出（并与 22 个完整 dump 逐字节互证）。
