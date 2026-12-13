# 预筛缓存质量门槛（v3.18.1.1）

日期：2026-12-13  
分支：`main`  
关联版本：v3.18.1.1（修复 v3.18.1.0 正式版缺陷）

## 1. 问题

v3.18.1.0 的预筛种子缓存（`prescan_cache`）只校验文件头 magic/format/keyHash：

- 不校验 `.meta` 里的 appVersion、gameVersion、specVersion；
- 不校验预筛来源；
- 不校验候选数量和 `count` 阈值；
- 不校验坐标/排序。

更关键的是：无 GPU 或 GPU 预筛失败时，代码会使用 **CPU 采样回退**
`cpuSquarePrescanSeeds`。该回退只按自适应步长采样，不是完整预筛，但旧代码
会在 `cachePrescanOk`/`gpuPrescanOk`/`cpuPrescanOk` 任一成功时把结果写入同一个
参数 key。下一次搜索命中该缓存后，会跳过 GPU 全图预筛，直接使用采样结果进入
k3/精修，导致“缓存命中但结果质量下降”。

## 2. 修复

### 2.1 元数据门槛

`.meta` 升级为 `format=3`，写入：

```text
format=3
specVersion=3
appVersion=<当前程序版本>
gameVersion=<Java 群系版本 / Bedrock 版本标签>
source=gpu|bitmap
key=<完整参数 key>
```

读取时必须同时满足：

- `specVersion == 3`；
- `appVersion` 为当前版本；
- `gameVersion` 为当前游戏/群系版本；
- `key` 完全一致；
- `source` 只能是 `gpu` 或 `bitmap`。

用户缓存缺少 `.meta` 一律拒绝；只有随包资产
`assets/prescan/bedrock_fullmap.seeds` 允许无 meta，但仍必须通过内容门槛。

### 2.2 内容门槛

- 候选数 ≥ `max(32, requestedTopN)`，且不超过 `maxSeeds`；
- 每个 `count` ≥ `ceil(minCoverage × windowSize² - 1e-9)`，且 ≤ `windowSize²`；
- 中心坐标在当前预筛范围内；
- 按 `count` 降序、`cx` 升序、`cz` 升序，且无重复中心。

### 2.3 来源门槛

- `gpu`：GPU 全图 `prescanSeeds`；
- `bitmap`：CPU 位图完整预筛 `cachePrescanSeeds`；
- CPU 采样回退 `cpuSquarePrescanSeeds` **不写入缓存**。

### 2.4 清理

启动时调用 `cleanupPrescanCache(cacheRoot, kAppVersion)`，删除旧 appVersion 的
预筛缓存；不兼容缓存会记录具体拒绝原因。

## 3. 测试

新增 `tests/unit/test_slime.cpp [40]` 规范门槛用例：

- 有效缓存通过；
- 缺少 meta、旧 appVersion、旧 gameVersion、旧 specVersion 拒绝；
- 低 `count`、乱序、坐标越界、候选数不足拒绝；
- `source=sampled-cpu` 拒绝；
- 随包资产允许无 meta，但仍需内容合格。

实测：

```text
旧 specVersion=2 缓存 → 拒绝
新 GPU 缓存写入 source=gpu → 重启后命中
```

完整回归日志：

```text
build\regress-31811-final\regress-20261213-120303.log
```
