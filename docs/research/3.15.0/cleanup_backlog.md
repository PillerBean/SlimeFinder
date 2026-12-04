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

1. **`SlimeEngine` 的密度模式及分层/采样算法**
   - `Mode::Density`、`Algorithm::Layered`、`Algorithm::Sample`；
   - `SearchOptions.gridSize / minDensity / algorithm / layerBlock / layerRatio / sampleStep / sampleExact`；
   - 需要先确认构建缓存（`buildMode`）与环形预筛的替代填充路径，再删除，避免算法调用缺失。

2. ~~隐藏的 GUI 算法控件/配置~~ **已完成（a9aa114）**
   - 已删除匹配算法单选/分层/采样控件、默认算法设置、algorithm config 块、命令/持久化入口；
   - 结果区模式标题改为「图案搜索 / 单人农场 / 多人农场」。

3. ~~旧结果文本/表算法分支~~ **已完成（63a17b5）**
   - `RunInfo` 的算法/分层/采样字段已删除；
   - 结果文本、进度日志、遥测里的算法分支已收敛为固定精确判定；
   - 核心 `Mode::Density` / `Algorithm::Layered/Sample` 仍被缓存构建路径引用。

4. **GPU 实机验收**
   - 当前开发环境未检测到 GPU；需要在有 OpenCL 设备的机器上验证多人农场 GPU 位图预取、取消、回退 CPU。

5. **打包前检查**
   - 本轮禁止打包/发布；清理完成后仍需用户验收，再按发布流程处理。

## 当前进度

- 回滚点：`backup/pre-density-cleanup`（ef314ad）
- GUI 算法/配置清理：`a9aa114`
- 验证：SlimeFinder 构建、单元测试、多人农场测试、GUI `[UI315] ALL PASS` 均通过
- 剩余：底层密度引擎替换（缓存构建填充 API 依赖）

## 验收基线

```powershell
cmake --build build --target SlimeFinder slime_tests slime_multi_farm_tests -- -j 10
build\slime_tests.exe --unit
build\slime_multi_farm_tests.exe
$env:QT_QPA_PLATFORM='offscreen'; $env:SLIME_SELFTEST='1'; build\SlimeFinder.exe
```

要求：单元测试全部通过、多人农场测试 OK、GUI 自检 `[UI315] ALL PASS`，且多人农场/单人农场/图案搜索三条路径均可运行。
