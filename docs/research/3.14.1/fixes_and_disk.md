# 3.14.1 开发记录：问题修复、群系折算与磁盘占用

日期：2026-12-04（内部开发，未发布）
分支：`flow-314-1`（从 `main` 0667057 切出；3.14.0 已撤回正式资格）
源码版本：3.14.1（仅内部构建）

## 1. 初始地图显示默认 seed=0 分布

根因：

- `MapPreviewWidget::paintEvent` 先画底图，再画未填种子占位文字，底图仍会透出；
- 主窗口构造完成后没有主动调用 `updateMapFromForm()`，首帧使用地图控件默认 layer（seed=0、showSlime=true）。

修复：

- 占位状态在 `drawBaseLayers` 之前直接 `return`，只画背景 + 提示；
- 地图控件创建时先设置占位文字；
- 主窗口构造末尾调用 `updateMapFromForm(true)`（不覆盖启动状态栏）；
- `updateMapFromForm(bool suppressStatus)` 允许启动时静默设置占位。

自检：`初始/清空种子时显示占位提示，不绘制默认 seed=0 地图`。

## 2. 切换平台后开始搜索按钮失效

根因：`javaRadio` 没有接 `updateStartEnabled`，`onVersionChanged()` 只更新范围/控件，未重新评估按钮；
按钮状态可能停留旧平台（例如 Java 空种子 / Bedrock 无效种子）。

修复：

- Java 平台切换也触发 `updateStartEnabled()`；
- `onVersionChanged()` 末尾统一 `updateStartEnabled()`；
- 切到目标平台后若种子超出该平台范围，状态栏提示重填；
- 自检：Java/Bedrock 有效种子下切换后开始按钮均可用。

## 3. 群系折算改为双平台默认

移除搜索页环形选项里的「按群系权重」复选框，默认启用，不再可关。

平台差异处理：

- `AfkPlanOptions` 增加 `Platform platform`；
- `BiomeWeightGrid` 使用对应平台的 `spawnWeight`：Java 用比例权重，Bedrock 用 English Wiki 的 100/1 表（河流/冻河/蘑菇岛/深暗等 0）；
- `HeightRefiner` 保存平台，权重调用由硬编码 Java 改为平台参数；
- 权重网格缓存键增加平台，避免 Java/Bedrock 复用错误权重；
- Bedrock 1.18+ 与 Java 同种子群系一致，正常加权；
- Bedrock 1.18 以前群系生成不同，内部回退纯方块数并打日志（不误用 Java 群系）。

自检：Java 默认加权、Bedrock 1.18+ 默认加权仍可出结果；Bedrock 1.4-1.6 回退纯方块数。

## 4. 进度反馈数字异常

根因：`SlimeEngine` 实时命中计数每 4096 次才原子提交一次；低命中搜索整段显示 0，
结束才一次性 flush，出现「0 → 瞬间很多」。

修复：批大小 4096 → 64。命中密集时仅为每 64 次一次原子累加，开销可控；
进度流水更连续，结束时不再出现大跳变。

## 5. 磁盘占用调查（机械硬盘）

实测（本机）：

| 位置 | 修复前 | 说明 |
|---|---:|---|
| 安装目录 `D:\应用\SlimeFinder` | 4576 MB | 其中 cache 4515 MB / 1025 files |
| cache 实际内容 | 4515.75 MB | 1024 个 `downloaded/*.slmz` + index |
| `dist\SlimeFinder` 开发部署 | 4583 MB | 曾含一份重复 cache（已清理） |
| `dist` 下的 netdisk 打包暂存 | 16111 MB | `netdisk-8192` / `netdisk-batches-*` 历史暂存 |
| `cache-build` 测试缓存 | 4863 MB | 生成的测试 cache，不参与运行 |
| `build` 开发构建目录 | 529 MB | 不随安装包分发 |
| release\3.14.0 | 17.32 MB | Setup+SHA+notes |
| logs / crashes / prescan_cache | 0.04 / 0~6 / 0.05~0.34 MB | 不是主因 |

清理后仓库总占用约 **1506 MB**（从约 22.5 GB 降下来）；删除的都是可再生成的
netdisk 暂存、测试 cache、开发部署重复 cache/crashes。安装目录的 4.5GB 运行 cache
会在升级到含预算修复的构建并首次启动时按 `cache.maxSizeMB` 自动收敛。

根因：`cache.maxSizeMB` 只限制内存位图（`CacheManager::pruneToFit`），
`CacheStore` 的磁盘 pack 没有预算约束；配置为 1024MB 时仍可累积 4.5GB。
大量 4.6MB pack 在机械硬盘上带来随机寻址和目录项压力。

修复：

- `CacheStore::pruneToFit(maxBytes)`：按 `createdAt` 从旧到新淘汰 local/downloaded pack，
  直至总压缩字节 ≤ `cache.maxSizeMB`；
- 启动时（非自检）和每次 `saveV3Cache()` 后调用；
- 保留 `createdAt` 顺序，最新 pack 优先保留；
- 磁盘预算与内存预算共用同一设置，不新增 UI 开关；
- **v3.14.1 默认值改为 5120 MB（5GB）**：新安装/无 config 时最多按 5GB 约束磁盘缓存；
  已有 `config.json` 的显式值（如 1024）保持不变，用户可在设置页调整；
- 已清理开发部署 `dist\SlimeFinder\cache` 4.5GB、crashes/logs。

实测 prune：合成 6 个 downloaded pack（26.45MB，预算1MB）启动后 files=0，说明预算生效。
新版本首次启动安装目录时会把 1025 个 pack 收敛到默认 5GB 或用户显式预算
（例如配置 1024MB 时约 220 个 pack）。

机械硬盘建议：

- 默认 5GB 已限制上限；机械硬盘可进一步在设置页降到 1024–2048MB；
- 不要频繁清空/重建缓存；prune 只淘汰最旧 pack；
- 安装目录与 build 分盘/定期清理 build（不参与运行）；
- logs/crashes 不是主要占用，保留便于排障。

## 6. 验证

- Release 构建 exit 0；
- unit：全部通过；
- kernel：ALL PASS；
- OCL parity：PASS；
- GUI 自检：`[UI自检] 全部通过 ✔`；
- 未打包、未发布；版本元数据仍以 3.13.18 为稳定清单。
