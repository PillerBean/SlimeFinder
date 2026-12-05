# 3.15.5 单人农场（环形/AFK）CPU 第二轮科研级精确优化：整行 AVX2 判定 + 粗扫桶条目融合 + 散射去 idiv + 局部 top-M 命中 + 排序键化

- 分支 / 工作区：`singlefarm-deep2-3155`（`D:\DeepSeek harness\MV\work\multi-farm\sfdeep2_3155`，base `680c24a`，
  v3.15.5 开发版，已含第一轮 CPU 分桶 + GPU H1 K1/K2 优化）
- 日期：2026-12-06
- 变更文件：`src/core/SlimeEngine.{h,cpp}`、`src/core/AfkPlanner.{h,cpp}`、
  `src/gui/mainwindow/MainWindowRingMap.inc`、`tests/unit/test_slime.cpp`；
  文档 `docs/research/3.15.5/singlefarm_deep2.md`、`docs/research/3.15.5/work_log.md`
- 结论先行（全部**质量零损失**、实测均 ≥5% 门槛，全部提交）：
  1. **CPU D2（主结果）**：环形规划的粗扫/散射/精修/排序全链路做 7 项精确优化（§2~§8）。
     CPU-only `--bench-ring` 双二进制交错 A/B（4 轮 × 每进程 8 次重复、取热态中位数）：
     **span 400/1000/2000 加权 = -50.2% / -50.8% / -47.9%**；
     无权重 400/1000/2000 = **-49.7% / -50.6% / -43.1%**；
     候选密集（4000 种子）400/1000/2000 = **-28.8% / -26.3% / -27.8%**；
     R=192 的 2000 加权 / 候选密集 = **-42.2% / -30.1%**；64 档 = -16.8%。
     冷启动（进程内第一次 plan，含一次性核构建）同向 **-15.0%~-42.7%**。
  2. **全输出逐字节一致**：22 个用例（span 64/400/1000/2000/4000 × 加权/无权重 × R=128/192 ×
     候选密集 × 强制 scanStride 1/2/3/5/200 × 多 z 带 4000²）的**全部规划候选（topN=200，
     位置/覆盖格数/区块数/覆盖率/双精度重心/中心距/角点/排序）+ 严格统计覆盖字段**，
     SHA256 **22/22 与基线二进制逐字节相同**。
  3. **GPU 零改动、零回归（实测）**：本轮只改 CPU 路径；生产流程 GPU 四分之一图 A/B
     （`ring_fullmap_bench`，RING_HALF=131072，5 个交错对）：GPU 预筛 `prescan_ms`
     **529.7 → 531.0 ms（+0.25%，噪声内）**，质量字段 10 次运行全部一致
     `cx=-1658805 cz=333605 blocks=13154 weight=12690.398 pct=26.486894`（与
     `h1_deep_perf.md` 记录逐位相同）；同一流程里 CPU `plan_ms 8.6 → 7.0 ms（-18.6%）`。
  4. **负结果/未采纳**（已实测或论证，不改产品）：`refineChunk` 的 int32 累加 AVX2 化（本轮未做，
     估计候选密集档再 -10% 量级，留作后续）；占用阶段 `threadBuckets` 交叉调用复用池（省
     ~1.3 ms/次大范围，但静态缓存与内存预算语义冲突，不采纳）；一次性卷积核积分图重建
     （只影响首轮冷启动 ~0.5~1 ms，风险收益比不达标）；GPU 侧本轮无「>5% 且可证明精确」的新方向
     （H1 K2b 已 -17.5%）。详见 §10。

---

## 1. 判定口径

沿用 3.15.3/3.15.4/3.15.5 研究口径：

1. **质量零损失**：同一 `plan` 返回的**全部候选**（位置/覆盖格数/区块数/覆盖率/重心/中心距/排序）
   逐字段一致；严格统计后的覆盖值也一致。拒绝任何近似/近似上界替代精确判定。
2. **测量**：同机双二进制交错 A/B（偶数轮 base→new、奇数轮 new→base），每个进程内用
   `SLIME_RING_REPS=N` 连续跑 N 次 `plan`：第 0 次为冷启动（含一次性静态核构建），其余为
   热态；取「每进程热态中位数」的跨轮中位数（本文件主结论），冷启动另列。
3. **门槛**：热态中位数稳定 >5% 才采纳；冷启动同向。
4. 机器为共享多任务环境（同时段其他 DSH 工作流会跑构建/基准），全部 A/B 交错执行并取中位数。

本机：AMD Ryzen 5 5600（6C/12T，12 逻辑核），17 GB RAM；MSVC 14.51 + Ninja，Release；
GPU：AMD RX 6750 GRE 10GB（本轮 GPU 路径未改，仅作无回归对照）。构建：`scripts\build\configure.cmd`
+ `scripts\build\build_repo.cmd`（clean 全量 333 目标）。

## 2. 优化总览（全部在 CPU 侧）

`AfkPlanner::plan` 的加权/大范围路由是 `planChunkCoarse`：
「占用（逐区块判定史莱姆）→ 按列带分桶 → 散射卷积（每个史莱姆区块把环带核叠加到锚点分数表）
→ 取前 M 个粗点 → 逐候选 1 格核精修 → 前 8 名 3×3 抛光 → minCoverage 过滤 + pickSpread」。
本轮热点定位（开发期临时 PROBE 插桩，提交前已删除）与对应优化：

| 序号 | 热点（2000² 加权，优化前） | 优化 | 章节 |
|---|---|---|---|
| D2-a | 逐区块 `isSlime` 谓词/逐字节占用图（4.1M 格/档） | 整行 64 位打包判定（AVX2 16-lane），占用图按字遍历命中位 | §3 |
| D2-b | 整幅权重数组 `wq`（ow×oh int16 ≈8 MB：分配/清零/随机写读）+ 每区块 2 次 `idiv` 分列带 | 权重与列带对齐余数并入桶条目，删除 `wq`；列带边界改 LUT | §4 |
| D2-c | 散射内层每个核项 1 次 `(scx-di-ax0)/stride` 硬件 idiv（2000² 7.23M 项 / R=192 15.6M 项） | 索引递减 + 精确快除法（只在对齐起点用） | §5 |
| D2-d | 命中全量收集 + 大块临时内存（2000² 25 万命中 ≈4 MB）+ 全局 partial_sort | 每个（z 带, 列带）任务局部 top-M 最大堆，只合并 ≤ 任务数×M 个命中 | §6 |
| D2-e | `pickSpread` 对 100+ 字节候选整体排序（候选密集 4000 个）+ `filtered` 整表拷贝 | 排序键（32B）+ 过滤下推到输出阶段 | §7 |
| D2-f | `refineChunk` 逐区块谓词建窗（R=192：625 次/候选）+ 第二遍扫描建稀疏表 | 行回调建窗 + 命中位解码时直接建稀疏表/算权重，一遍完成 | §8 |
| D2-g | `partial_sort` 比较器重复构造 | 复用统一「命中全序」比较器（`hitBetter`） | §6 |

## 3. D2-a：整行 64 位打包判定（AVX2 16-lane）

### 3.1 现状

占用图阶段对每个区块调用 `isSlime` 谓词（`std::function` 间接调用 + Java LCG）；行回调
`fillSlimeRowJava` 是标量实现（每区块约 2 次 32 位乘法求 `xTail` + 48 位 LCG + `%10`）。
2000² 档占用图 2024×2024 ≈ 4.1M 格/带，该阶段实测 CPU 合计 ~15 ms（12 线程墙钟 ~2.5 ms）。

### 3.2 改动

1. 新增 `SlimeEngine::fillSlimeRowJavaWords(seed, cz, cx0, n, outWords)`：`words = ceil(n/64)`，
   `bit i = isSlimeChunkJava(cx0+i, cz)`，尾字高位清零。AVX2 可用时复用既有
   `fastjava::scanRowJava`（16-lane，已验证与标量逐位一致）；**行长度先向上取整到 16 的倍数**
   再计算（多算的尾部区块用于凑满 SIMD lane，计算后按 n 掩掉），避免 17/25 区块的小窗口
   「16 lane + 标量尾巴」退化。AVX2 不可用时逐区块标量填充，结果相同。
2. `fillSlimeRowJava`（0/1 字节版）同样改走 `fastjava::scanRowJava`，命中掩码用 8-bit→8-byte
   展开表一次写 8 格（小端顺序即位序）；AVX2 不可用时保留原标量循环。
3. `AfkPlanOptions` 新增可选回调 `rowSlimeWords`；GUI（Java 环形）与 CPU 基准同时提供
   `rowSlime` 与 `rowSlimeWords`，规划器**优先用打包字回调**：占用阶段对每行按 64 位字取
   `ctz` 逐个命中位（只访问 ~10% 的命中格），不再扫描整行字节。

### 3.3 精确性证明

1. `fillSlimeRowJavaWords` 与 `fillSlimeRowJava`、`isSlimeChunkJava` 均基于同一
   `javaRowBase/javaXTail/javaSlimeFromTail` 语义（`fastjava` 使用相同的 48 位 LCG/`%10` 判定，
   且已有引擎侧全量对拍与参考实现回归）。新增单元测试 45 对 5 组种子 × 4 组坐标 × 13 种长度
   （1/7/15/16/17/31/32/33/63/64/65/100/1025，覆盖 16-lane 与 1024 分批边界）共 **29,380 个区块**
   校验三种实现逐区块一致，并断言尾字超出 n 的位为 0。
2. 占用阶段只是「读取命中位并把 (cx,cz) 入桶」，命中集合相同 ⇒ 与旧实现的桶内容逐项相同
   （入桶次序也相同：行升序、行内位升序）。
3. `text` 行向上取整计算多出的区块坐标仍在 int32 安全范围（GUI 环形坐标 ≤ ±1.9M 区块；
   单元测试含 ±10⁹ 与负坐标）；尾部掩码保证不产生越界列号。

## 4. D2-b：桶条目携带权重/对齐余数 + 删除权重数组 + 列带边界 LUT

### 4.1 现状与改动

- 旧实现为整带分配 `wq`（`ow×oh` 个 int16；2000² 档 ≈8 MB），占用阶段对每个史莱姆区块写
  `wq[j*ow+i]`，散射阶段再按 `(scz-oz0)*ow + (scx-ax0+k)` 随机读回。权重只被「该区块参与
  散射」用到。**改为 `BucketEntry { int32 cx, cz; int16 wm; int8 mx, mz; }`（12 B）随条目携带
  权重（wm = 千分比 0..4000），`wq` 整幅删除。** wm==0 的区块在入桶前直接跳过（旧实现是在
  散射时跳过，等价：不产生任何累加）。
- 列带入桶边界 `b0/b1` 旧公式是 2 次运行期除数整数除法（硬件 idiv）。占用阶段行内列号
  `i` 与区块坐标满足 `cx = ax0 - k + i`，因此
  `b0 = clamp((cx-k-ax0)/bucketQ) = clamp((i-2k)/bucketQ)`、
  `b1 = clamp((cx+k-ax0)/bucketQ) = clamp(i/bucketQ)`；预先算成两张 `ow` 长的 LUT，
  每区块 2 次 LUT 读取代 2 次 idiv。
- 散射阶段需要的对齐余数 `mx=(cx-ax0) mod stride`、`mz=(cz-bz0) mod stride` 在占用阶段用
  精确快除法算出（`i-k`/`j-k` 的取模），以 int8 随条目携带（stride ≤ 127 的快路径；
  stride > 127 只可能来自诊断用 `SLIME_RING_STRIDE` 覆盖，回退旧公式，语义不变）。

### 4.2 精确性证明

1. **入桶集合相同**：b0/b1 的 LUT 与旧公式逐值相同（`i-2k<0` 时 C++ 截断除法结果 ≤0，
   clamp 到 0；`i≥0` 时 `(i-2k)/bucketQ` 为数学 floor；`i/bucketQ` 同理）——见 §11 差分。
2. **散射项相同**：每个入桶条目的权重与旧 `wq` 中同一 (cx,cz) 的值逐位相同（同一函数、同一
   参数、同一 `lround` 表达式）；`wm==0` 提前跳过与旧散射时 `continue` 等价（无累加）。
3. **对齐余数相同**：`mx/mz` 就是旧散射公式里 `floorMod(cx-ax0,stride)` /
   `floorMod(cz-bz0,stride)` 的精确值（`FastDiv` 见 §5，整数精确）。
4. `sc` 为 int32 累加，项数与量级不变（单格 ≤ 289 项 × kernSum≤1024 × wm≤4000 上界远小于
   2³¹），整数加法可交换结合 ⇒ 累加结果逐位相同；下游只依赖 `sc` 值 ⇒ 命中集合/排序不变。
   该等价由 §11 的 22 用例全输出 SHA256 差分逐字节验证。

## 5. D2-c：散射内层索引递减（消掉每个核项的硬件 idiv）

### 5.1 现状与改动

stride > 1 时散射内层对每个核项计算 `jx = (scx - di - ax0)/stride - jx0`、
`jz = (scz - dj - bz0)/stride`，都是运行期除数的整数除法（硬件 idiv）。2000²（stride=4）
散射项 7.23M，R=192（stride=4）15.6M，每项 1 次 idiv 是散射的主要成本。

改动：

- **索引递减**：对固定史莱姆区块，`dj += stride` 时 `anchor_z = scz-dj` 恰好减 stride ⇒
  `jz` 每步减 1；`di += stride` 时 `jx` 每步减 1。只需在对齐起点做 1 次除法，内层改为
  `--jz` / `--jxCur` 计数，乘法累加循环里不再有任何除法。
- **对齐起点用精确快除法**：`FastDiv`（double 倒数 + 余数修正）给出精确 `floorDiv/floorMod`，
  每入桶条目只需 3 次（jz/jx 起点 + 每行项数），而不是每项一次。
- `dj0/di0` 由条目携带的 `mz/mx` 直接得到：
  `dj0 = djLo + floorMod(mz - djLo, stride)`（与旧式 `djLo + floorMod(floorMod(scz-bz0,stride) - djLo, stride)` 逐值相同）。

### 5.2 精确性证明

1. **内层递减恒等**：`di = di0 + t·stride` 时 `anchor_x = scx - di = (scx-di0) - t·stride`，
   而 `scx-di0-ax0` 是对齐的非负倍数 ⇒ `jx(t) = jx(0) - t` 严格成立（整数除法精确）。
   旧实现每个 t 用 idiv 得到同一值。jz 同理。
2. **FastDiv 精确性**：`q = (int)floor((double)v * (1.0/s))`。对 |v| ≤ 2³¹、1 ≤ s，
   double 的 53 位尾数与一次舍入使 q 与真实 floor(v/s) 相差至多 1；随后用
   `r = v - q*s; while (r<0){--q;r+=s;} while (r>=s){++q;r-=s;}` 修正到唯一满足
   `0 ≤ r < s` 的整数对 ⇒ 结果与整数除法逐位相同（不是近似）。
3. 参与累加的 `(dj,di)` 集合、`kernSum[dj+k][di+k]` 取值、目标格 `sc[jz][jx]` 与旧实现完全
   一致（只是索引计算方式不同）；§11 的 SHA 差分逐字节验证。

## 6. D2-d：局部 top-M 命中堆（取代全量命中收集/排序）

### 6.1 现状与改动

旧实现把散射后所有 `sc>0` 的锚点全部 push 进每列带的 `bandHits`，串行合并进 `hits`
（2000² 档 25 万个 `Hit`：4 MB 写入 + 拷贝），再对 `hits`（实际是全部命中）做
`partial_sort` 取前 M。命中/排序/大块内存的分配释放合计在 2000² 档实测 ~2~3 ms。

改为：散射任务在**收集阶段**直接维护一个大小 M 的最大堆（M 与后续精修前的 M 公式一致：
小范围 200 / 常规 48 / topN×8 / minCoverage>0 时 ≥256，上限 4000；M 在扫描前即可确定，
非种子模式下不依赖 `hits.size()`）：

- 堆未满：push（满的那一刻 `make_heap`）；堆满：若新命中按「命中全序」优于堆顶（当前第 M 名）
  则 `pop_heap + 替换 + push_heap`；
- 任务结束只把 ≤M 个命中合并进全局 `hits`；全局 `partial_sort` 只对 ≤ 任务数×M 个元素做。

### 6.2 精确性证明（集合与排序不变）

1. 锚点位置唯一 ⇒ 「分数降序、cx 升序、cz 升序」是全序（无并列不可区分元素）。
2. **全局 top-M ⊆ 各分段局部 top-M 的并集**：设某命中 h 不在其分段（z 带, 列带）的局部前 M，
   则该分段内已有 M 个按上述全序严格优于 h 的命中，h 不可能进入全局前 M。
3. 全局 `keep = min(M, hits_old.size())`；合并后的 `hits_new` 满足
   `|hits_new| = Σ_段 min(count_段, M) ≥ min(Σ count_段, M) = min(hits_old.size(), M)`，
   因此 `keep = min(M, hits_new.size())` 与旧值相同；且新的 `hits_new` 包含旧 `hits` 的全部
   top-keep 候选 ⇒ `partial_sort` 后前 keep 个元素及其顺序逐项相同。
4. M 公式与旧实现完全相同（小范围 200 / 常规 48 / topN 放大 / minCoverage ≥256 / 上限 4000），
   种子模式不走该分支（`hits` 就是种子列表）。
5. 顺带把全局 `partial_sort` 与堆比较器统一成同一 `hitBetter` 全序（纯重构，无行为变化）。
6. 该等价由 §11 的 22 用例 SHA 差分（包含 topN=200 放大、minCoverage=0、多 z 带 4000²）逐字节验证。

## 7. D2-e：`pickSpread` 排序键化 + 过滤下推

### 7.1 现状与改动

候选密集（种子模式）`plan` 结尾对最多 4000 个 `AfkCandidate`（约 100+ 字节/个）做一次
`std::sort` 再按间距选择；minCoverage>0 时还先整表拷贝一份 `filtered`。实测该阶段占候选密集
档 `plan` 的 ~25%（4000×log4000 次 100+ 字节搬移 + 一次 400KB 拷贝）。

改为：

- 提取 32 字节排序键 `PickKey{ double w, double dist, int x, int z, uint32_t idx }`，
  比较器逐字保留旧字段与 1e-9 容差逻辑，对键排序后按 idx 输出候选（只对最终 topN 拷贝候选）；
- minCoverage 过滤改为 `pickSpread` 输出阶段跳过（`keep` 谓词），不再构造 `filtered` 拷贝。

### 7.2 精确性证明

1. 比较器只读 `(coveredWeight/coveredBlocks → w, centerDist, x, z)` 四个字段；键里是同样的
   值，初始顺序同为候选下标升序。`std::sort` 的决策序列只由比较结果决定 ⇒ 键排序得到的下标
   序列与旧「直接排序候选」的排列逐项相同（含全部并列/容差情形）。
2. 过滤不改变相对次序：旧「先过滤后排序」与「先排序后跳过不满足者」得到相同的保留序列；
   间距选择只看保留候选按序扫描 ⇒ 输出候选及其顺序逐项相同。
3. §11 差分 + 单元测试 44 的确定性断言（同参数连跑两次逐字段一致）验证。

## 8. D2-f：`refineChunk` 建窗 + 稀疏表一遍完成（优先行回调）

旧实现逐区块 `isSlime` 建 16 选 1 窗口（R=192：25×25=625 次谓词），然后再扫一遍窗口建稀疏表。
改为：

- 有 `rowSlimeWords` 时按行取 64 位命中字，解码命中位时**同时**写 `winOcc`、收集稀疏表
  `spKoff/spW`（权重用同一 `chunkWeightMilli` 函数、同一参数计算）；有 `rowSlime` 时同理用
  字节行；都没有时退回逐区块谓词（旧行为）。
- 输出窗口占用与稀疏表内容与旧实现逐元素相同（dj/di 升序展开；`nsp<1024` 截断条件保留）。

精确性：`winOcc`/稀疏表内容相同 ⇒ 后续 256 子格累加、区块数/重心统计、候选字段全部不变；
§11 差分逐字节验证；单元测试 45 另做「打包字/字节/谓词」三来源 plan 输出逐字段一致校验。

## 9. 实测

### 9.1 CPU `--bench-ring` 双二进制交错 A/B（主结论）

协议：base = 基线二进制（`680c24a` 产品代码 + 仅测试侧 `SLIME_RING_REPS` 支持，
`build/baseline/slime_tests_reps.exe`）；new = 本轮二进制。每个进程跑 8 次 `plan`
（第 0 次冷启动、1~7 热态），4 个交错轮（base/new 顺序交替）。表中为「每进程热态中位数」
的跨轮中位数（ms）与冷启动（第 0 次）中位数。R=128 inner=24 topN=8 minCoverage=0.05，
候选密集档 `SLIME_RING_SEEDS=4000`，R=192 档 `SLIME_RING_R=192`。

| 用例 | base 热 | new 热 | Δ热 | base 冷 | new 冷 | Δ冷 |
|---|---:|---:|---:|---:|---:|---:|
| 64² 加权 | 0.828 | 0.689 | **-16.8%** | 2.865 | 2.435 | -15.0% |
| 400² 加权 | 6.224 | 3.100 | **-50.2%** | 8.435 | 4.984 | -40.9% |
| 1000² 加权 | 10.665 | 5.253 | **-50.8%** | 12.117 | 7.063 | -41.7% |
| 2000² 加权 | 18.419 | 9.604 | **-47.9%** | 19.125 | 12.631 | -34.0% |
| 400² 无权重 | 5.771 | 2.902 | **-49.7%** | 8.065 | 4.746 | -41.2% |
| 1000² 无权重 | 10.113 | 4.995 | **-50.6%** | 11.565 | 6.630 | -42.7% |
| 2000² 无权重 | 15.371 | 8.741 | **-43.1%** | 16.752 | 11.099 | -33.8% |
| 候选密集 400（4000 种子） | 5.339 | 3.801 | **-28.8%** | 6.039 | 4.642 | -23.1% |
| 候选密集 1000 | 5.224 | 3.849 | **-26.3%** | 5.999 | 4.351 | -27.5% |
| 候选密集 2000 | 5.490 | 3.962 | **-27.8%** | 6.315 | 4.631 | -26.7% |
| 2000² R=192 加权 | 21.771 | 12.582 | **-42.2%** | 23.087 | 15.043 | -34.8% |
| 2000² R=192 候选密集 | 8.937 | 6.248 | **-30.1%** | 10.477 | 7.537 | -28.1% |

- 全部 12 档热态 Δ 在 -16.8%~-50.8%，冷启动 -15.0%~-42.7%，符号一致、量级远超 5% 门槛。
- 64 档绝对量仅 ~0.8 ms，收益主要来自排序/分桶等固定开销；其余档位收益与热点占比一致。
- 原始值：`build/research/ab_final_raw.csv` / `ab_final_summary.csv`（研究用，不提交）。

### 9.2 开发期分项增量（同机、各阶段交错 A/B 观察，供归因）

- D2-a/D2-b/D2-c 合计（第一、二批）：1000² -9~-11%、2000² -23~-24%、候选密集 -8~-14%、
  R=192 加权 -15~-21%（各批 A/B 均为对基线交错，机器负载窗口不同，量级一致）。
- D2-d（局部 top-M）：2000² 档从 ~17.7 ms 降到 ~10.5 ms 量级（同窗口 A/B；去掉 25 万命中
  拷贝/排序/大块分配释放，与开发期 PROBE 观测的 post-collect ~1.3~2.7 ms + 排序 ~0.4 ms
  量级相符，差异来自机器窗口）。
- D2-c（散射去 idiv）：1000² 再 -8%、R=192 加权再 -14%（15.1→12.9 ms 量级）。
- D2-e（排序键化）：候选密集档 400/1000/2000 再 -29%/-32%/-24%（3.9 ms 量级 → 3.8~4.0 ms 下探）。
- 最终合并结果以 §9.1 为准；分项数据仅作热点归因。

### 9.3 GPU 无回归（生产流程 A/B）

`build/baseline/slime_ring_fullmap_bench_base.exe`（fc56bed 构建；与 base `680c24a` 的
`src/gpu/**`、`tools/bench/ring_fullmap_bench.cpp` 逐字节相同，`git diff fc56bed..680c24a` 仅
MultiFarmTools/打包/文档差异）vs 本轮 `build\slime_ring_fullmap_bench.exe`，
RING_HALF=131072（四分之一图）、H1 默认、5 个交错对：

| 项 | base 中位 | new 中位 | Δ |
|---|---:|---:|---:|
| GPU 预筛 `prescan_ms` | 529.7 | 531.0 | +0.25%（噪声） |
| CPU `plan_ms`（预筛种子精修路径） | 8.6 | 7.0 | **-18.6%** |
| `strict_ms` | 2.9 | 3.0 | +3.45%（噪声，<0.1ms） |
| `total_ms` | 1952.6 | 1946.1 | -0.33% |

10 次运行（base/new 各 5）的最终候选质量字段**完全相同**：
`cx=-1658805 cz=333605 blocks=13154 weight=12690.398 pct=26.486894`，与
`docs/research/3.15.5/h1_deep_perf.md` §4.2 记录逐位相同。结论：GPU 内核/宿主 prescan/pattern
路径零改动、零回归；本轮收益在 CPU 侧（生产口径候选密集精修 -18.6%）。
原始值：`build/research/gpu_ab_quarter.csv`。

## 10. 负结果与未采纳方向

1. **`refineChunk` 256 子格累加 AVX2 化（未做）**：开发期 PROBE（`SLIME_PROFILE`）显示
   R=192 候选密集档 `refineChunk` 的「建窗+累加」~55 ms CPU/次（4000 候选），其中累加
   `accW[s] += cnt*w` 的 32 位乘法在 SSE2 基线编译单元里不能自动向量化。可新增 AVX2 编译单元
   （项目已有 FastMatch/FastMt/FastJava 先例）做 8-lane 的 `vpmulld` 累加，估计候选密集档再
   -10% 量级；本轮时间/风险预算内未实现，留作后续。
2. **占用阶段 `threadBuckets` 复用池（不采纳）**：2000² 档 144 个桶（共 ~5MB）的分配/释放
   实测 ~1.3 ms；用静态/线程本地池复用可省，但会改变规划器的内存占用曲线，与
   `slime_memory_budget_tests` 的预算语义冲突，风险收益比不达标。更彻底的做法是把散射融进
   占用阶段（每线程私有分数表 + 归约），改动面大，本轮不做。
3. **一次性卷积核积分图重建（不采纳）**：冷启动里 4 套 (2k+1)²×16×16 环带核（R=128 约 30 万次
   距离判定）可用积分图降到 ~0.1 ms，但只影响每个进程第一次 plan，且本轮冷启动已全面 -15%~-43%，
   收益占比 <5%，不引入额外实现风险。
4. **GPU H1 进一步优化（本轮无改动）**：H1 K2b 已 -17.5%（`h1_deep_perf.md`），本轮复核未发现
   「>5% 且可证明精确」的新方向；H1 几何/占用/宿主流水线等方向上一轮已用实验否定
   （见该文档 §5）。本轮所有改动均不触碰 GPU，故 GPU A/B 只作无回归对照。
5. **候选级可证明上界剪枝（未做）**：种子模式下 4000 个预筛种子全部精修（生产语义如此），
   若要在精修前剪掉「不可能进 topN」的种子，需要为每个种子算可证明的环带上界（如 k3 的
   Lipschitz 误差界），其计算成本与本轮已做的建窗优化同量级而收益依赖种子分布，本轮未采纳；
   现有 `k3UpperBoundSeeds` 仍按原有语义工作（未改动）。

## 11. 正确性证据（全输出逐字节差分 + 回归）

### 11.1 全输出 SHA256 差分（22 用例，基线 vs 本轮）

每例用 `SLIME_RING_DUMP` 导出 **topN=200 的全部规划候选**（x/z/覆盖格数/区块数/覆盖率/
双精度重心/中心距/角点/所在区块/加权覆盖/平均权重，`%.17g`）+ 严格统计后的覆盖字段，
逐字节比较 SHA256。用例覆盖：span 64/400/1000/2000/4000 × 加权/无权重；R=192（1000/2000/4000）；
候选密集 400/1000/2000；强制 `scanStride=1/2/3/5/200`（含 stride>127 回退路径）；
4000² 多 z 带（bandRows≈2000×2 带）。

**结果：22/22 SHA256 与基线二进制逐字节相同**（清单见 `build/research/dumps_new/manifest.csv`
与 `dumps_base/manifest.csv`，研究用，不提交）。

### 11.2 单元/集成测试

| 项 | 结果 |
|---|---|
| `slime_tests.exe --unit`（45 组） | 全部通过 ✔ |
| `--unit 44`（粗扫 stride 回归，**扩展为三来源平行校验**） | 通过（既有 7 用例的基线期望值 + 新增 6 组：打包字/字节/谓词三种数据来源 plan 输出逐字段一致，含 stride 129/200 回退、R=192、minCoverage=0、候选密集 400 种子） |
| `--unit 45`（**新增**整行判定三实现一致） | 通过（29,380 个区块判定 + 尾字高位全 0） |
| `slime_kernel_tests.exe` | ALL PASS（16 项） |
| `slime_ocl_probe.exe` | PASS（失败 0 项） |
| `slime_ring_synthetic_tests.exe` | `SYNTHETIC-RING OK failures=0 known_gaps=3 traps=12` |
| `slime_ring_counterexample.exe` | `failures=0` |
| `slime_afk_cancel_tests.exe` | `AFK-CANCEL OK`（6 个场景取消响应 0.1~1.7 ms，取消后无半截结果） |
| `slime_search_job_tests` / `slime_memory_budget_tests` / `slime_cache_store_tests` / `slime_cache_band_tests` / `slime_cache_pack_tests` / `slime_hit_estimate_tests` / `slime_i18n_tests` / `slime_probability_model_tests` / `slime_timing_estimate_tests` | 全部 exit 0 |
| 多人农场回归（7 目标） | 全部 exit 0 |
| 参考实现 91 项对照 | 通过 91 项，失败 0 项 |
| GUI 无界面自检（GPU 关 / 开） | exit 0，`[UI315] ALL PASS`（两者） |

> 注：clean 全量构建（删除 build 后 333 目标重建）后所有测试重跑，避免增量构建的陈旧对象干扰
> （本轮排查确认过一次 `slime_afk_cancel_tests` 的陈旧目标文件问题，clean 重建后正常）。

## 12. 复现命令

```powershell
# 构建（Clean 全量）
scripts\build\configure.cmd
scripts\build\build_repo.cmd

# CPU 热/冷 A/B（研究脚本，不提交；base = 680c24a 构建的 slime_tests_reps.exe）
build\research\ab.ps1 -Rounds 4 -Reps 8 -Label ab_final

# 全输出差分（22 用例，基线 vs 本轮，逐字节 SHA256）
build\research\dump_matrix.ps1 -Exe build\baseline\slime_tests_reps.exe -OutDir build\research\dumps_base
build\research\dump_matrix.ps1 -Exe build\slime_tests.exe -OutDir build\research\dumps_new

# GPU 四分之一图无回归 A/B（H1 默认；base = fc56bed 构建，GPU 代码与 680c24a 相同）
build\research\gpu_ab.ps1 -Pairs 5 -Label gpu_ab_quarter

# 单档基准
build\slime_tests.exe --bench-ring 2000
$env:SLIME_RING_SEEDS='4000'; build\slime_tests.exe --bench-ring 2000; Remove-Item Env:\SLIME_RING_SEEDS

# 精确性/回归
build\slime_tests.exe --unit
build\slime_tests.exe --unit 44
build\slime_tests.exe --unit 45
build\slime_kernel_tests.exe
build\slime_ocl_probe.exe
build\slime_ring_synthetic_tests.exe
build\slime_ring_counterexample.exe
build\slime_afk_cancel_tests.exe
py -3 tests\reference\verify_against_reference.py tests\reference\SlimeChecker.exe build\slime_tests.exe
```

## 13. 证据文件（均在 `build/research/`，研究用，不提交）

| 文件 | 内容 |
|---|---|
| `ab_final_raw.csv` / `ab_final_summary.csv` | 12 档 × 4 轮 × 2 二进制 × 8 次重复的热/冷原始值与中位数（主结论） |
| `dumps_base/`、`dumps_new/`、`manifest.csv` | 22 个全输出用例的基线/本轮 dump 与 SHA256 清单（22/22 一致） |
| `gpu_ab_quarter.csv` | GPU 四分之一图 5 个交错对：prescan/plan/strict/total 与质量字段 |
| `val/` | clean 重建后的单元/集成/GUI 自检/参考对照日志 |
| `ab.ps1`、`dump_matrix.ps1`、`gpu_ab.ps1` | 复现脚本（研究用，不提交） |

## 14. 局限与风险

- **共享机噪声**：其他 DSH 工作流会同时跑构建/基准；本文件主结论取 4 轮交错的中位数并保留
  原始值。同机绝对耗时在不同窗口可差 10~20%，但 12 档的改善方向与量级在多个窗口一致。
- **热态 vs 冷启动**：主结论为热态（同一进程内第 2 次及以后 `plan`，静态核缓存已建）；GUI 一次
  搜索通常先跑一次快速抽样 `plan` 再跑正式 `plan`，因此热态口径接近用户实际；冷启动（首次
  `plan`，含一次性核构建/静态缓存）也全部同向改善（-15%~-43%）。
- **候选密集路径的残余热点**：R=192 候选密集档精修阶段仍占 ~85%（~5.4 ms CPU 时间中建窗+累加），
  进一步收益需要 AVX2 累加（§10.1）。
- **`rowSlimeWords` 为可选回调**：未提供时自动退回 `rowSlime`/逐区块谓词路径（语义与旧实现相同，
  性能收益不生效）；生产 GUI（Java 环形）与 CPU 基准均已接线。
- **未验证其它编译器/平台**：改动只用标准整数/位运算与 `_BitScanForward64`（MSVC）/`__builtin_ctzll`
  （GCC 分支），无浮点依赖；`FastDiv` 的精确性依赖 double 53 位尾数（IEEE754，全平台一致），
  但本轮只在 MSVC x64 上实测。
- **基准级别**：`--bench-ring` 级（复刻 GUI 调用顺序），非 GUI 端到端像素级；GUI 的 CPU 规划
  阶段调用同一函数。GPU 部分只做四分之一图无回归 A/B（GPU 代码零改动）。
