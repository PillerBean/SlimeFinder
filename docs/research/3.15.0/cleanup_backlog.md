# 3.15.0 移除后遗留清理

分支：`flow-315-cleanup`  
基线：`main` 的 3.15.0 多人农场合并提交。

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

2. **隐藏的 GUI 算法控件/配置**
   - `matchGroup`、`algExactRadio / algLayeredRadio / algSampleRadio`；
   - `layerBlock / layerRatio / sampleStep / sampleExact`；
   - `currentAlgorithm()`、`updateAlgorithmPanels()`、`saveAlgorithmToConfig()`、`loadAlgorithmFromConfig()`；
   - 相关 i18n 键、config 字段、命令/设置残留。

3. **旧结果文本/表分支**
   - `Mode::Density` 专属的结果说明、日志字段、GPU 匹配分支；
   - 确认图案搜索、环形搜索、多人农场结果不受影响。

4. **GPU 实机验收**
   - 当前开发环境未检测到 GPU；需要在有 OpenCL 设备的机器上验证多人农场 GPU 位图预取、取消、回退 CPU。

5. **打包前检查**
   - 本轮禁止打包/发布；清理完成后仍需用户验收，再按发布流程处理。

## 验收基线

```powershell
cmake --build build --target SlimeFinder slime_tests slime_multi_farm_tests -- -j 10
build\slime_tests.exe --unit
build\slime_multi_farm_tests.exe
$env:QT_QPA_PLATFORM='offscreen'; $env:SLIME_SELFTEST='1'; build\SlimeFinder.exe
```

要求：单元测试全部通过、多人农场测试 OK、GUI 自检 `[UI315] ALL PASS`，且多人农场/单人农场/图案搜索三条路径均可运行。
