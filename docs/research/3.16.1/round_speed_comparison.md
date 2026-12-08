# 本轮提速测量（2026-12-08）

硬件/环境：

- GPU：AMD Radeon RX 6750 GRE，gfx1031，18 CU，OpenCL 2.0 AMD-APP 3652.0
- CPU：12 逻辑核
- 构建：Release / MSVC / Ninja；仓库 HEAD `216808a` 之后（相位原语 + rare 修复）

## 1. X/Z 相位打包字原语（主要新增路径）

命令：

```powershell
$env:SLIME_GPU_PHASE_WORDS="1"
.uild\slime_phase_words_probe.exe
```

`old` = 逐平面调用旧 `scan_java_words`；`new` = 一次相位内核；e2e 含回读，不含 host rare 成本。

| tile(基准格) | 平面 | chunks | old | new | speedup |
|---|---:|---:|---:|---:|---:|
| 1024×1024 | 30 | 31.5M | 5.81 ms | 0.90 ms | **6.46×** |
| 4096×1024 | 30 | 125.8M | 10.97 ms | 2.64 ms | **4.16×** |
| 2048×2048 | 16 | 67.1M | 8.75 ms | 2.29 ms | **3.82×** |
| 4096×4096 | 30 | 503.3M | 32.34 ms | 8.92 ms | **3.62×** |

- 逐字节对拍 PASS；
- rare 修正 PASS；关闭修正会丢 rare 位；
- 字扫描原语默认关闭；H1 相位生产分派在 AMD 默认自动启用，因此**AMD 全图默认有提速**。

## 2. rare 修复对 Java 打包字扫描的影响

同一探针，`scan_java_words` 16384×16384：

```text
268,435,456 chunks: 4.80 ms -> 55,896 M chunks/s
```

与本轮修复前记录的 ~4.82 ms 基本一致，说明补齐 cross<<32 的状态计算没有带来可测性能回归。

## 3. CPU 精确档锚点并行化

新增 `slime_exact_plan_bench`，固定：

```text
area=-64..63, R=128, inner=24, topN=8
3 次取最小；相同 checksum
```

| 线程 | 总耗时 | 候选 | checksum |
|---:|---:|---:|---:|
| 1（模拟旧串行） | 1.9 ms | 8 | -874756832302 |
| 12 | 0.9 ms | 8 | -874756832302 |

coarse 阶段日志约 1.3 ms → 0.5 ms。属于小块精确规划路径，不是全图 H1 主路径。

## 4. 默认全图 H1 路径

当前 `SLIME_PRESCAN_BENCH=1` / half=1875000：

```text
Java 4000 seeds hash=6ae1aa59d4b05309, 101036.3 ms
Bedrock 4000 seeds hash=eb2442d35b6ff445, 9406.5 ms
```

- 哈希未变；
- **默认 H1 没有提速**：相位 streaming 内核尚未实现，相位原语只覆盖字扫描原语；
- 因此本轮不是“默认全图快了一倍”，而是新增了可验证的相位原语并修复 rare 正确性。

## 结论

- 相位字扫描原语：**3.6–6.5×**（默认关闭）；
- rare 修复：性能基本不变，正确性提升；
- CPU 精确微基准：**约 2.1×**（1.9 → 0.9 ms，输出一致）；
- 产品默认全图 H1：**无提速**，仍待 H1 streaming 相位内核。

## 5. H1 streaming 相位原型（AMD 默认自动）

`slime_h1_phase_probe.exe`（`SLIME_RING_H1_PHASE=1`），AMD RX 6750 GRE：

| 项 | 结果 |
|---|---:|
| 30 平面 bitmap vs CPU/旧实现 | 4,406,400 bit，逐位一致 |
| rare 修正 | 修正后与 CPU 一致；关闭修正丢位 |
| 命中多重集 thr=41 / 38 | 276/276、2269/2269 一致 |
| fill 内核 | 0.28–0.33 ms，约旧 fill 的 4.0–5.1× |
| 两内核 e2e（同锚点规模） | 0.86–1.05 ms，对旧 H1 1.49–1.98×（中位约1.6×） |
| host rare 预计算 | +6.4–7.4 ms，当前 e2e 主要瓶颈 |

限制：未接入生产分派；2×15 覆盖矩形与生产 4096 行分带不匹配；未做单内核 18 行 ring 融合；4000 种子全图门禁未跑。

## 6. H1 相位生产分派（第二轮；默认关闭，未合并）

隔离分支 `h1-phase-kernel` 新增：`SLIME_RING_H1_PHASE=1` 时 `scanWindowCounts` 走相位
路径（语义与旧 H1 一致），`prescanSeeds` 按 2P×15P 小片扫描并复现逐带 topPerBand，
避免 4096 行分带的 15× 浪费。AMD RX 6750 GRE 实测：

| 项 | 结果 |
|---|---:|
| half=131072 4000 seeds hash | 旧路径/相位路径均 `4fa6f4d964112ec7` |
| half=1875000 4000 seeds hash | 旧路径/相位路径均 `6ae1aa59d4b05309` |
| half=1875000 e2e | 旧 101205.4 ms → 相位 **57452.8 ms（1.76×）** |
| 语义门禁（多重集/hist/mode1/keepTop/earlyStop/截断/回退） | 18/18 PASS |
| half=131072 强制相位 | 1678.6 ms vs 旧 556.0 ms（eff 13%，默认门禁回退，不启用） |

默认仍关闭：无 `SLIME_RING_H1_PHASE` 时行为与旧路径完全一致。剩余：单内核 18 行
ring 融合（全图预计 ~2.3×）、全图 rare 预计算缓存、NVIDIA/Intel A/B、产品默认启用。
详见 `h1_phase_streaming_prototype.md` §9。

## 6. H1 相位生产分派（AMD 默认自动）

`slime_h1_phase_probe.exe --prescan-hash`，4000 seeds，参数与 `ocl_probe` 同口径。

| 配置 | 旧路径 | 相位生产分派 | hash |
|---|---:|---:|---|
| half=131072 | 554.8 ms | 554.6 ms（eff 13% → 回退旧 H1） | `4fa6f4d964112ec7` 一致 |
| 全图 half=1875000 | 101205.4 ms | **57452.8 ms / 独立复跑 58217.7 ms** | `6ae1aa59d4b05309` 一致 |

- 全图加速约 **1.74–1.76×**；
- production `scanWindowCounts` 语义门禁 18/18 PASS（hist、mode1、keepTop、earlyStop、maxHits/truncated、窄带回退）；
- 默认无 env：AMD 自动启用（覆盖效率不足回退），NVIDIA/Intel 需 `SLIME_RING_H1_PHASE=1`；`=0` 强制关闭；
- 仍为 fill/stage 两内核，单内核 ring 融合预计可到约 2.3×。
