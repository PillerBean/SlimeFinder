# 3.16.x GPU 环形成绩研究：采样路径 GPU 化（尤其基岩版）

> 日期：2026-12-07  
> 环境：Windows 11 x64，Ryzen 5 5600 6C/12T，Radeon RX 6750 GRE 10GB（gfx1031）
> 对象：基岩版单人农场环形搜索，`mode=0`（撒点抽取/等距抽样），模拟距离 8
> 对照：GPU 关闭 vs GPU 开启；固定 `SLIME_RING_SCATTER_SEED` 保证同一组采样点

## 1. 问题

大范围环形搜索在 `AfkPlanner::planChunkCoarse` 里会走
「撒点抽取 / 等距抽样」：每个采样中心都要在 `(2k+1)^2` 个区块上调用
`isSlime`。基岩版每次调用要跑 MT19937 判定，400k 采样点 × 361 区块 =
约 1.44 亿次判定；实测单次环形成绩被这一阶段拖到十几秒。

此前 `gpuScan` 只用于 `planExactBlockLevel` 的整图环形覆盖，采样路径完全没用 GPU。

## 2. 实现

### 2.1 GPU 直接采样打分

新增 `GpuScan::sampleRingScores(SampleRingRequest)` 与内核
`sample_ring_scores`：

- 输入：任意采样中心 `(cx,cz)`、核半径 `k`、`(2k+1)^2` 权重 `kernSum`、
  平台版本与世界种子；
- 每个 work-item 算一个采样中心：循环核窗口，GPU 内调用
  `java_is_slime` / `bedrock_is_slime_fast`，按权重累加覆盖分数；
- 只回传 `count` 个 int 分数，不建整区域位图，因此范围不受位图内存限制。

### 2.2 回退链

```
GPU 直接采样打分
  → 失败/不支持：原逐点 isSlime 路径
```

缓存语义优先：`opt.cache != nullptr` 时跳过 GPU 位图/直接采样，保持 predicate 的缓存行为。

## 3. 结果（同一采样种子）

| 范围（区块半径） | GPU off | GPU on | 加速 |
|---|---:|---:|---:|
| 1024 | 17.3 s | **1.21 s** | 14.3× |
| 4096 | 15.25 s | **1.10 s** | 13.9× |
| 32768 | 14.92 s | **0.88 s** | 17.0× |

- 结果完全一致：同一采样种子、同一候选、同一覆盖/折算面积；
- 400k 中心的 GPU 采样打分约 **54 ms**，不建整区域位图。

## 4. 正确性验证

- `slime_ocl_probe` 新增 `sample_ring_scores` 一致性测试：
  - Java 2000 个采样中心，GPU vs CPU 分数 `mismatch=0`；
  - 基岩版 2000 个中心，`mismatch=0`；
- GUI A/B（固定 `SLIME_RING_SCATTER_SEED=12345`）：
  - 基岩版 1024：GPU/CPU 均 `(-3682,-1836) / 6519`；
  - 基岩版 4096：GPU/CPU 均 `(-48047,-20640) / 7360`；
  - 基岩版 32768：GPU/CPU 均 `(520704,342608) / 6300`。

## 5. 后续

- 采样点数、核权重都由 CPU 生成，后续可考虑 GPU 内生成采样点；
- 非加权环形路径继续使用 GPU annulus 覆盖；加权模式仍走 CPU。

## 6. 复现

GUI 探针：

```powershell
$env:SLIME_RING_PROBE=1
$env:SLIME_PROBE_VERSION='bedrock'
$env:SLIME_PROBE_SEED='0'
$env:SLIME_PROBE_MODE='0'
$env:SLIME_PROBE_RANGE='4096'
$env:SLIME_PROBE_TARGET='1'
$env:SLIME_PROBE_SIM='8'
$env:SLIME_RING_GPU='1'
$env:SLIME_RING_SCATTER_SEED='12345'
.\build\SlimeFinder.exe
```

关键日志：

```text
[环形] GPU 采样打分：396900 个中心，命中 396900，53.8 ms
[环形] 搜索完成：... 用时=1.194s
```
