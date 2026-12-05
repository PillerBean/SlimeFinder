# 3.15.0 移除后遗留清理

分支：`flow-315-cleanup`  
基线：`main` 的 3.15.0 多人农场合并提交（`28437cb`）。

回滚准备：`backup/pre-density-cleanup` 分支固定在 `ef314ad`；本地另有 `pre-density-cleanup.bundle` 全量备份。

## 背景

3.15.0 已完成：

- 搜索大类拆分为「图案搜索 / 农场搜索」；
- 单人农场 = 原环形搜索；
- 多人农场 = 多传送门新模式；
- 方形密度的可见 UI、正方形网格命令、旧方形密度专用 GUI 自检已删除。

但底层仍保留一部分旧密度匹配代码，因为构建缓存和部分兼容路径仍直接引用。

## 遗留清单

1. ~~**`SlimeEngine` 的密度模式及分层/采样算法**~~ **已完成（本轮两个 commit）**
   - 构建缓存已改用 Strict + 1×1 占位图案，不再依赖 `Mode::Density`（b7caafc）；
   - 前后对比：256×256 Bedrock 区域下 strict/density 构建的缓存条目数、范围数、覆盖完全一致；
   - 分层/采样/保守算法（`Algorithm::Layered/Sample/Brute`）已删除（commit `80628ae`）；
   - 方形密度引擎本体已删除：`Mode` 枚举、`gridSize/minDensity/ignoreThreshold/allowHomogeneousResults`、
     `runBestDensity`、`runZeroThresholdFast`、密度 GPU 匹配接口（`GpuScan::matchDensity` /
     `DensityMatchParams`）、密度滑窗（vertSum）与 AVX2 密度内核、`MatchResult::density`、
     `SearchStats::slideWindowMs`、`SearchOutcome::windowsSkipped/ignoredThreshold` 等全部移除；
   - 保留：严格图案匹配（位并行/AVX2）、GPU 判定扫描、GPU 图案流式匹配、环形/k3 预筛
     （预筛命名已改为 `PrescanParams` / `PrescanSeed` / `prescanSeeds`）、缓存构建/读写、
     分块/分带执行、提前停止、进度/取消；
   - 旧密度相关测试组、基准、集成测试与 experimental GPU 自检一并删除；其余测试改为全绿图案等价覆盖。

2. ~~隐藏的 GUI 算法控件/配置~~ **已完成（a9aa114）**
   - 已删除匹配算法单选/分层/采样控件、默认算法设置、algorithm config 块、命令/持久化入口；
   - 结果区模式标题改为「图案搜索 / 单人农场 / 多人农场」。

3. ~~旧结果文本/表算法分支~~ **已完成（63a17b5）**
   - `RunInfo` 的算法/分层/采样字段已删除；
   - 结果文本、进度日志、遥测里的算法分支已收敛为固定精确判定；
   - 核心 `Mode::Density` / `Algorithm::Layered/Sample` 仍被缓存构建路径引用。

4. ~~GPU 实机验收~~ **已覆盖基础路径**
   - 清理过程中检测到真实 OpenCL 设备；
   - 单元测试新增 `scanRect` / `scanRectWords` 与 CPU 逐位一致性断言并通过；
   - 多人农场取消/CPU 回退仍由现有测试覆盖。

5. **打包前检查**
   - 本轮禁止打包/发布；清理完成后仍需用户验收，再按发布流程处理。

## 当前进度

- 回滚点：`backup/pre-density-cleanup`（ef314ad）
- GUI 算法/配置清理：`a9aa114`
- 结果算法字段清理：`63a17b5`
- 构建缓存与密度模式解耦：`b7caafc`
- 分层/采样/保守算法删除：`80628ae`
- 方形密度引擎本体删除：见本轮 commit（`Mode` 枚举 / 密度参数 / 密度 GPU 匹配 / 旧测试）
- 验证：SlimeFinder 构建、单元测试、多人农场测试、GUI `[UI315] ALL PASS` 均通过；
  另跑通 kernel/cache/ring/multi-farm/search-job/memory-budget 等集成测试
- 剩余：旧 `src/gpu/experimental/*.wip` 历史快照（不参与构建，作为历史资料保留）；无生产密度引用

## 验收基线

```powershell
cmake --build build --target SlimeFinder slime_tests slime_multi_farm_tests -- -j 10
build\slime_tests.exe --unit
build\slime_multi_farm_tests.exe
$env:QT_QPA_PLATFORM='offscreen'; $env:SLIME_SELFTEST='1'; build\SlimeFinder.exe
```

要求：单元测试全部通过、多人农场测试 OK、GUI 自检 `[UI315] ALL PASS`，且多人农场/单人农场/图案搜索三条路径均可运行。

## 2026-12-05 完整性核查

- 全目标干净重建、单元/内核/严格参考 91 项、集成测试、缓存构建/导入/分带、GPU、GUI 自检均通过。
- 修复模式切换残留/单选回退（8bea54d）、恢复严格参考 CLI（b1ab018）、修复全量回归脚本。
- 详细报告：`docs/research/3.15.0/integrity_audit.md`。

## 2026-12-05 命名与 i18n 清理

- 环形预筛/农场覆盖率遗留命名已统一：`DensitySeed`→`PrescanSeed`、`DensityPrescanParams`→`PrescanParams`、`prescanDensitySeeds`→`prescanSeeds`、`gridSize`→`windowSize`、`minDensity`→`minCoverage`。
- GUI 内部 `densityRadio`→`farmRadio`、`densityThresholdRow`→`coverageThresholdRow`、`minDensity`→`minCoverage`。
- 删除 3 个语言文件中 80 个未被引用的密度/网格/算法文案键，以及 `UiStrings` 中对应死枚举。
- README 三语恢复为「图案搜索 / 农场搜索（单人/多人）」描述。
