# GPU 相位复用打包字扫描原型 `scan_java_words_phase`（隔离分支验证）

> 状态：**隔离 worktree 原型（分支 `phase-words`），默认关闭，未接入生产默认路径**。
> 日期：2026-12-08；环境：Ryzen 5 5600 / AMD RX 6750 GRE 10GB（gfx1031, OpenCL 2.0 AMD-APP 3652.0），MSVC Release。
> 思路来源：li_zi_O_o / SlimeFinder，commit `5dda64d`（公开的 X/Z 相位复用说明与
> `benchmarks/algorithm-optimizations.en.md` §3 等）。**只借鉴思路，独立实现，不复制其代码/PTX/表格**。
> 相位数学与 30 平面可行性见 `docs/research/3.16.1/gpu_phase_reuse_analysis.md` 与
> `C:\Temp\phase_reuse\`（独立原型/基准）。

## 1. 结论

- 已实现 `scan_java_words_phase`（OpenCL，固定 2 x 相位 × N z 带，N ∈ {4,8,15}），
  输出与旧 `scan_java_words` **相同的 packed ulong 布局**（平面优先 + 行主序），
  在小/中规模相位矩形上与旧内核**逐字节一致**，并与 CPU `isSlimeChunkJava` 逐位一致。
- rare-rejection 修正有效：相位内核天然只输出常规命中（rare 态输出 0），host 用
  `findJavaRareHits` 对输出 OR 修正；构造的 rare-hit 用例修正后与 CPU 一致，
  关闭修正则该位丢失（诊断 env 可复现）。
- 端到端填充 A/B（含回读，与生产 `scanJavaWords` 同等口径；**不含** rare 修正 host 成本）：

  | 相位 tile（基准格） | 平面数 | 区块判定量 | 旧路径 | 新路径 | 加速比 |
  |---|---|---:|---:|---:|---:|---:|
  | 1024×1024 | 30 | 31.5M | 5.7–5.8 ms | 0.88–0.89 ms | **6.5×** |
  | 4096×1024 | 30 | 125.8M | 10.7–12.6 ms | 2.8–3.4 ms | **3.2–4.5×** |
  | 2048×2048 | 16 | 67.1M | 6.3–8.5 ms | 1.9–2.3 ms | **3.3–3.7×** |
  | 4096×4096 | 30 | 503.3M | 31.7–33.4 ms | 8.7–8.9 ms | **3.6–3.8×** |

  内核计算本身（`SLIME_GPU_PHASE_TIMING=1` 拆分）约 **350–560 G chunk/s**，
  新路径 e2e 主要受 device→host 回读（5–6 ms for 63 MB）限制；
  旧路径 e2e 约 10–16 G chunk/s。
- **重要发现**：主干旧内核（`scan_java_words` / `density_stream*` 共用的 `java_hit_incr`）
  的 rare 重抽路径有状态错误，会漏判 rare hit（概率 2^-28/区块）。本原型以 CPU 为真值
  对拍时暴露，详见 §7。**本分支未修改该生产代码**（避免改变默认行为），建议单独修复。

## 2. 接口与覆盖几何

`GpuSession::scanJavaWordsPhase(worldSeed, baseX, baseZ, tileW, tileH, nBand, out, err)`

- 基准格（base tile）：`[baseX, baseX+tileW) × [baseZ, baseZ+tileH)` 区块。
- 覆盖几何：2 个 x 相位（步进 `P=2^17`）× `nBand` 个 z 带（步进 P）。
  平面 `(k,b)`（`k∈{0,1}`，`b∈[0,nBand)`）是基准格平移到
  `(baseX + kP, baseZ + bP)` 后的区域；把各平面放回世界坐标，它们的并集恰好无重叠地
  覆盖**相位覆盖矩形** `[baseX, baseX+2P) × [baseZ, baseZ+nBand·P)`
  （基准格只是一次处理的子区域）。
- 输出布局：`out` 为 `2·nBand·tileH·wpr` 个 packed `ulong`（`wpr = ceil(tileW/64)`），
  平面优先（`plane = k·nBand + b`），每平面行主序、每 64 个连续 x 区块一个 word，
  与旧内核 `scanJavaWords(seed, minX+kP, minZ+bP, tileW, tileH)` 的布局逐位可比。
- 限制（host 校验，不满足即返回 false，调用方回退旧内核逐平面扫描）：
  - `nBand ∈ {4,8,15}`（编译期展开三个内核）；x 相位固定 2；
  - 展开后的所有区块坐标必须在 int32 内（含尾 word 的越界位计算）；
  - 只处理一个基准格；N 个带/2 个相位的**流式**接入（H1 场景）未实现。
  - `tileW`/`baseX` 不要求 64 对齐（尾 word 的越界位与旧内核按同一公式计算，
    所以逐字节对拍在奇数宽度也成立）。

## 3. 数学要点（独立推导，Python 原型 + GPU 逐位验证）

记 `A(x) = sext32(x²·4987142) + sext32(x·5947611)`，`B(z)` 由 `java_row_base` 给出，
`s = worldSeed + A(x) + B(z) (mod 2^48)`，`state0 = s ^ 987234911 ^ 0x5DEECE66D`，
`next48 = state0·M + 0xB`，`bits = next48 >> 17`。

1. **相位律**：`A(x+P) − A(x) ≡ P (mod 2^18)` 且低 17 位不变；`B(z+P)` 同理。
   因此 `state0` 按 16 位拆分后：`lo = (s_low16) ^ 0xE432`、`w`、`bias`
   在全部 2×N 个平面间**共享**；每个平面只剩
   `vhi = thi(x+kP) + zhi(z+bP) + carry (mod 2^32)`。
2. **一步 LCG 的 16 位拆分**：`q = next48>>16 = vhi·0xDEECE66D + B (mod 2^32)`，
   `bits = q>>1`。
3. **旋转一乘测试**：`((q − (q&1))·5^{-1} mod 2^32) < 0x33333330`
   精确等价于 `bits % 5 == 0 && bits < 2147483640`（阈值恰好排除 rare 首抽）。
4. **偶侧选择**：首抽 bits 奇偶满足 `parity(k,b) = parity(0,0) ^ k ^ b`
   （相位律推论）。`bits%10==0 ⇒ bits 为偶`，故每个平面只有偶侧可能常规命中；
   每个 (chunk,band) 只需 1 次 32 位乘 + 1 次无符号区间比较。
5. **rare rejection**：首抽 `bits ≥ 2147483640`（概率 2^-28）的稀有态内核一律输出 0
   （一乘测试阈值天然排除），host 用 `findJavaRareHits` 对平面输出 OR 修正。

## 4. 实现

- `src/gpu/slime_kernel.cl`：新增 `scan_java_words_phase4/8/15`（宏生成；每 work-item
  处理 `(halfIdx,row,word)`：一次算 2 个 x 相位 × 15 个带的 32 位结果，两条 tail 递推，
  32 位累加器）。device 端输出为 `[lo32, hi32]` 交错的 uint 数组；
  小端 host 直接回读到 `ulong` 数组（省 ~9 ms 级 host 合并），非小端回退合并。
- `src/gpu/GpuSession.h/.cpp`：
  - `scanJavaWordsPhase(...)`（默认关闭，仅 `SLIME_GPU_PHASE_WORDS=1` 时工作）；
  - rare 修正：逐平面 `findJavaRareHits` + OR 位；`SLIME_GPU_PHASE_NO_RARE=1` 可关闭
    以验证修正必要性；
  - 诊断：`SLIME_GPU_PHASE_TIMING=1` 打印 kernel/read/merge 拆分。
- `tools/gpu/phase_words_probe.cpp`（新目标 `slime_phase_words_probe`）：
  逐字节对拍（固定 + 确定性随机用例，旧内核 + CPU 双重真值）、rare 非命中/命中用例、
  fallback（nBand 不支持/未启用/int32 越界）、填充吞吐基准。
- `cmake/Targets.cmake`：新增探针目标（不进入产品默认构建路径，仅构建工具）。

默认行为不变：没有任何生产代码调用 `scanJavaWordsPhase`；只有显式设置
`SLIME_GPU_PHASE_WORDS=1` 并主动调用该 API 的探针会走新路径。

## 5. 对拍结果（`SLIME_GPU_PHASE_WORDS=1 .\build\slime_phase_words_probe.exe`）

```
[PASS] 相位对拍 seed42 原点 256x8 4bands   words=256  slime=1697 (cpu_mism=0)
[PASS] 相位对拍 seed12345 非对齐/尾word 192x64 words=3072 slime=19741 (cpu_mism=0)
[PASS] 相位对拍 seed大负 64x256 15bands    words=7680 slime=49229 (cpu_mism=0)
[PASS] 相位对拍 seed0 相位边界附近 128x4   words=240  slime=1523 (cpu_mism=0)
[PASS] 相位对拍 seed正 320x1 尾word        words=80   slime=509 (cpu_mism=0)
[PASS] 相位对拍 奇数宽度 65x3 4bands       words=48   slime=325 (cpu_mism=0)
[PASS] 相位对拍 random#0..#3 …             （确定性随机 4 例，旧内核逐字节 + CPU 均一致）
[PASS] rare 非命中（无假阳性，与旧内核/CPU 一致）
[PASS] rare 命中（修正后与 CPU 一致；关闭修正会丢失该位）×2（平面(0,0) 与 (1,3)）
[PASS] fallback(nBand=5) / fallback(未启用) / fallback(坐标越界)
=== 结果: PASS (失败 0 项) ===
```

rare 命中用例（seed=42，`findJavaRareHits(42,-131072,131071,0,50000)` 的候选）：

```
[INFO] rare 命中 (45652,33255)->plane(0,0): cpu_hit=1 old_bit=0 corrected_bit=1
       no_rare_bit=0 diff_vs_old=1 cpu_mism(corrected=0, old=1, no_rare=1)
[INFO] rare 命中 (28863,35516)->plane(1,3): cpu_hit=1 old_bit=0 corrected_bit=1
       no_rare_bit=0 diff_vs_old=1 cpu_mism(corrected=0, old=1, no_rare=1)
```

即：新路径（含修正）与 CPU 真值一致；**旧内核在这两个 rare hit 上给出 0**；
关闭修正则新路径也丢失该位——证明修正逻辑必要且映射正确。

## 6. 基准（e2e：含 GPU 回读；旧路径=30 次 scanJavaWords，新路径=1 次相位内核）

3 次重复（取每轮最优）后的稳定区间：

| tile | planes | chunks | old ms | new ms | speedup |
|---|---:|---:|---:|---:|---:|
| 1024×1024 | 30 | 31,457,280 | 5.68–5.83 | 0.87–0.89 | 6.45–6.67× |
| 4096×1024 | 30 | 125,829,120 | 10.66–12.64 | 2.80–3.35 | 3.19–4.52× |
| 2048×2048 | 16 | 67,108,864 | 6.29–8.47 | 1.91–2.29 | 3.26–3.71× |
| 4096×4096 | 30 | 503,316,480 | 31.74–33.44 | 8.67–8.87 | 3.63–3.77× |

内核/回读拆分（`SLIME_GPU_PHASE_TIMING=1`）：

| tile | words | kernel | read |
|---|---:|---:|---:|
| 1024×1024×30 | 491,520 | ~0.23–0.25 ms | ~0.52–0.61 ms |
| 4096×1024×30 | 1,966,080 | ~0.35–0.39 ms | ~1.9–2.8 ms |
| 2048×2048×16 | 1,048,576 | ~0.26–0.28 ms | ~1.3–1.4 ms |
| 4096×4096×30 | 7,864,320 | ~0.84–0.94 ms | ~5.0–5.8 ms |

即内核填充约 350–560 G chunk/s（503M 区块判定 0.9 ms），e2e 已由回读主导；
旧路径 e2e 10–16 G chunk/s。

**rare 修正成本（原型 host 实现，未包含在上表）**：4096×1024×30 平面逐平面
`findJavaRareHits` 约 **4.7–5.3 ms**（远大于该 tile 的 2.8–3.4 ms 填充）。
生产接入必须按 H1 计划第 3 步做「全局 rare 坐标预计算 + 流式稀疏注入」，
不能逐 tile 重扫；本原型的修正实现只用于正确性验证。

## 7. 重要发现：旧内核 rare 重抽状态错误（未在本分支修复）

`java_hit_incr()`（`src/gpu/slime_kernel.cl`）在 rare 分支把

```c
return java_mod10_from_lcg(a & 0xFFFFFFFFFFFFUL, bits);
```

当作重抽前的 48 位状态。但推导可得

```
next48 = a + (cross << 32)   (mod 2^48)，a = state0_low32·MLO + 0xB
```

其中 `cross = (5·state0_low32 + state0_hi16·0xE66D) & 0xFFFF`；`a & mask48`
缺少 `cross<<32` 这一项。`density_stream`（H1 fill）与 `density_stream_h1` 使用同一
`java_hits_word32`，同样受影响；`scan_java_slime`/`scan_bedrock*` 不走该路径（正确）。

证据（本探针，GPU 实测 + CPU 真值）：

- seed=42, (45652,33255)、(28863,35516)：CPU/Java 参考判定为命中；
  旧 `scanJavaWords` 输出 0（漏判）；修正相位路径输出 1。
- seed=42, (188386,19454)（既有 probe 的 rare 非命中用例）：旧内核/CPU/新路径均为 0
  （该用例恰好无法暴露 bug，所以此前测试通过）。
- 独立 Python 复刻 `java_hit_incr`：对上述 rare hit，`a & mask48` 版本判 0，
  `a + (cross<<32)` 版本判 1，与 CPU 一致（`docs/research/3.16.1/gpu_phase_words_math_model.py`（第 3 节））。

建议修复（另行立项，不在本原型分支应用，以免改变默认行为/命中集）：
把 3 处 `a & 0xFFFFFFFFFFFFUL` / `aA & …` / `aB & …`
改为 `(a + ((ulong)cross << 32)) & 0xFFFFFFFFFFFFUL`（注意 `cross` 为 uint，先扩宽），
并补一条「GPU rare hit 必须为 1」的对拍用例。

## 8. 已知限制 / 风险

1. **不是 H1 streaming 实现**：只实现了「一个 base tile 的 2×N 平面填充」原语；
   host 覆盖几何、18 行 ring、阶段 A/B 门控、全图 rare 预计算注入均未做（H1 计划第 1–3 步）。
2. **rare 修正成本高**：原型逐 tile 逐平面扫 `findJavaRareHits`（4096×1024×30 约 5 ms），
   生产必须全局预计算/流式注入；否则 e2e 加速比会被吃掉。
3. **回读主导**：内核 0.9 ms（503M 区块）但回读 63 MB 需 5–6 ms；生产 H1 streaming
   应避免整块回读（在 GPU 内消费位图），实际收益预期会高于本原型的 e2e A/B。
4. 只测了 AMD gfx1031；NVIDIA/Intel INT32 吞吐更高、相对收益可能不同（H1 计划门禁要求
   厂商各自 A/B ≥2×）。
5. `nBand` 固定 4/8/15（编译期展开），不支持其它带数；x 相位固定 2。
6. 小端假设：device 端 `[lo32,hi32]` 交错输出直接按 `ulong` 回读依赖小端（现状产品
   Windows/x64 + 小端 GPU）；大端走 host 合并回退（未实测）。
7. 尾 word 的矩形外位与旧内核一致（都按公式计算），不在请求矩形内的坐标语义未定义。

## 9. 复现

```powershell
# 1) 构建（隔离 worktree）
#    见分支 phase-words；用主仓库同款 MSVC/Ninja/Qt 环境
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/Qt/6.11.2/msvc2022_64
ninja -C build slime_phase_words_probe

# 2) 默认关闭自检（不改变行为；直接退出 0）
.\build\slime_phase_words_probe.exe

# 3) 启用相位原型：对拍 + rare + fallback + 基准
$env:SLIME_GPU_PHASE_WORDS = "1"
.\build\slime_phase_words_probe.exe

# 4) 可选诊断
$env:SLIME_GPU_PHASE_TIMING = "1"    # 打印 kernel/read 拆分
$env:SLIME_GPU_PHASE_NO_RARE = "1"   # 关闭 rare 修正（验证修正必要性）
```

## 10. 下一步（若要继续）

1. 独立修复旧内核 rare 重抽状态 bug（小改动、影响 `scan_java_words` 与 H1 fill），
   补 GPU rare-hit 对拍门禁 —— 与相位路径解耦，可先行。
2. 按 `h1_phase_streaming_plan.md` 做 streaming 内核（GPU 内 18 行 ring + 阶段 A/B），
   用本原型的填充内核作为 fill 原语；再做全图 SHA256 对拍与厂商 A/B 门禁。
3. rare 坐标全局预计算（一次搜索范围）→ 分块稀疏注入。
