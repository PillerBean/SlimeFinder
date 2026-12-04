# H1 与 H2 交叉验证（3.14.0 研究分支）

分支：`flow-314-h1h2`（基于 `a7d7065`；合并 H1 commit `22bd247`、H2 commit `b1d639f`）
状态：**H1 已接入应用默认（`SLIME_RING_H1=0` 可回退）；H2 仍为 bench 认证探针；未发布。**

## 1. 交叉验证设计

同一台机器：Ryzen 5 5600 6C/12T + RX 6750 GRE 10GB；seed=-8180004378910677489；
全图 ±1,875,000；grid=15；threshold=0.20（count≥45，除非 H2 用 T=48）；inner24/outer128；
无结果缓存复用、无提前停止。

| 方案 | 做什么 | 质量证据 |
|---|---|---|
| Baseline | 3.14.0 生产 kernel + threshold0.20 | seed 集/最终 quality |
| H1 | 4×4 anchor 块 + 18×18 superset 上界；U<thr 整块认证跳过 | seed 集 4000/4000 对拍 |
| H2 | T=48 全部窗口；β_max 认证丢弃；精修所有可胜者 | cert / strict quality |
| H1+H2 | H1 内核产出全部阈值命中，H2 认证 | cert / strict quality |

H2 公式：`C(c) ≤ 256·S(v) + β_max`，β_max=2546（默认环几何）；
`T=48` 时 bound=`256·47+2546=14,578`；最终 `C_best > bound` 即 certification。

## 2. 结果矩阵

### Baseline

```text
RESULT total_ms=143,618.8 prescan_ms=142,297.1
center=(17415252,28556491) blocks=14739 weight=14598.356
```

### H1 alone（H1 flag on，baseline off；同一 binary）

```text
H1: total_ms=128,023.6 prescan_ms=126,612.2
center=(17415252,28556491) blocks=14739 weight=14598.356
seed set 4000/4000 与 baseline 相同；SHA256=8df580a5...e50f95
```

- 半图 A/B：baseline prescan 10,281.9–10,312.1 ms → H1 9,148.0–9,161.5 ms（-11.0%）；
  半图 seed 集 4000/4000 相同（SHA256=2b609659...3027c0）；
- 全图 **-10.9%**，质量/种子集逐字段一致。

### H2 alone（baseline kernel，T=48）

```text
H2 scan hits=6,705,893 scan_ms=146,710.4
H2 base best_blocks=14,739
H2 RESULT cert=1 strict_blocks=14,739 strict_weight=14,598.356105
             cert_bound=14,578 total_ms=159,702.6
```

- H2 单独跑：**质量认证通过**（14739 > 14578），但总耗时159.7s，慢于 baseline/H1；
- 半图 T=48：hits479,576，cert=0（C=13890≤14578，符合预期；认证只在全图量级成立）。

### H1 + H2 组合

同一 binary，设置 `SLIME_RING_H1=1 RING_H2=1 RING_H2_COUNT=48`：

```text
[gpu] H1 认证式两级预筛已启用：kernel=density_stream_h1 g=15 tile=256 stride=240
H2 scan hits=6,705,893 scan_ms=128,236.0
H2 base best_blocks=14,739 cx=17415252 cz=28556491
H2 selected=6,705,893
H2 RESULT cert=1 strict_blocks=14,739 strict_weight=14,598.356105
             cx=17415252 cz=28556491 cert_bound=14,578
             scan_ms=128,236.0 plan_ms=11,235.2 total_ms=141,410.6
```

- **H1+H2：141.4s，cert=1，strict quality 14739 / 14598.356105；**
- 命中数6,705,893 与 H2-alone 完全一致（H1 只改了 kernel/几何，不改变阈值命中多重集）；
- H1 的128.0s 比组合快13.4s，但 H1 单独只是 seed 集对拍，不提供 β_max 全局认证；
- 组合把“可证明”与“接近140秒”同时拿到。

## 3. 交叉一致性结论

1. **H1 的命中集与 baseline 完全一致**（半图/全图 seed 4000/4000，count 一致），
   因此 H2 在 H1 上看到的 6,705,893 个 T=48 命中与 baseline kernel 上的相同；
2. **H2 的 cert=1**：最终 strict_blocks=14739 > bound14578，证明全图 block-count 最优；
3. H1+H2 的 strict center/blocks/weight 与 H1-alone、baseline 全部一致；
4. 三条路径互相不矛盾：H1 是精确加速，H2 是认证层，组合是“精确加速 + 认证”。

## 4. 保留判断

按用户本轮“耗时或质量任一不劣/更优即保留”：

| 方案 | 耗时 | 质量 | 认证 | 建议 |
|---|---:|---|---|---|
| H1 | **128.0s** | 与 k3 完全一致 | 无全局证明 | **保留为速度主线** |
| H2 | 159.7s | 与 k3 一致 | cert=1 | 保留为质量认证探针 |
| H1+H2 | 141.4s | 与 k3 一致 | cert=1 | 保留为“可认证的140s级”方案 |
| Baseline threshold0.20 | 143.6s | 与 k3 一致 | 无 | 现有生产路径 |

## 5. 应用对接（H1）

`SlimeFinder.exe` 默认走 H1（`SLIME_RING_H1=0` 才回退基线），GUI k3 全图 offscreen GPU 实测：

```text
[环形] 搜索完成：候选=1 最优=(17415252,28556491) 覆盖=14739 用时=134.153s
[环形] 预筛来源：GPU（cachePrescanUsed=false seedCache=false）
[PROBE] RESULT ... blocks=14739 weight=14598.356105 ...
```

- GUI E2E 134.153s（H1 bench 128.0s + GUI/高度/严格统计开销）；
- 相对之前 threshold0.20 GUI 基线148.158s 约 **-9.5%**；
- 最终质量与基线逐字段一致；无 seed cache 命中。

## 6. 限制

- H1 仅支持 g=15、非 early-stop 通用密度路径；early-stop/pattern 仍走 baseline；
- H1 默认启用，但保留 `SLIME_RING_H1=0` 回退；低于0.16阈值可能触发正确但较慢的溢出回退；
- H2 是 bench `RING_H2=1` 研究探针，尚未接入 GUI；
- H2 认证的是 **block-count** 指标；weighted strict quality 已验证同中心/同值，但
  strict weighted 认证需后续把 β filter 换成 weighted C；
- H1/H2 都需要更大 seed 集与 GUI 回归才能进入正式发布；
- 本分支未发布、未 push、未打包。
