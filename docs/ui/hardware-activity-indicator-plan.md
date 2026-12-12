# 当前计算硬件指示器 · 规划

## 问题
搜索页现在只显示一行动态的 GPU 可用性文字（如“GPU 已启用 / GPU 不可用”），用户很难在搜索过程中判断：

- 这次搜索实际用的是 GPU 还是 CPU；
- GPU 已启用但当前阶段回退到 CPU；
- GPU 预筛结束后是否切回了 CPU 扫描。

## 推荐位置
放在“搜索设置”卡片标题行的右侧，与现有 GPU 状态文字同一区域，替换成一个小型硬件活动胶囊：

```text
[ ● GPU 计算中 ]   [ GPU gfx1031 ]
```

- 左侧：8px 状态点 + 当前计算硬件标签；
- 右侧：保留现有 GPU 可用性/设备信息；
- 仅在搜索运行期间播放动画，空闲时静止，避免持续闪烁。

## 状态与动画

| 状态 | 颜色 | 动画 | 文案 |
|---|---|---|---|
| GPU 运行 | 绿色 | 圆点呼吸 + 两道向外扩散的细环，1.2s | GPU 计算中 |
| CPU 运行 | 琥珀色 | 圆点按三段阶梯脉冲，1.1s | CPU 计算中 |
| GPU 预筛 → CPU 扫描 | 绿色 → 琥珀色 | 颜色 250ms 过渡，标签同步切换 | 预筛 GPU / 扫描 CPU |
| GPU 已启用但不可用 | 灰色 | 无动画 | GPU 不可用 |
| 空闲 | 按配置 | 无动画 | 优先 GPU / 仅 CPU |

动画只在 `backend.searchRunning` 为真时启动，搜索结束后停止并保留最后一次实际硬件结果。

## 数据来源
不能只看“GPU 开关”判断实际硬件；需要在底层路径决策后上报：

```cpp
enum class ComputeBackend { Unknown, Cpu, Gpu, GpuPrescanThenCpu };
```

建议新增 bridge 属性：

```qml
backend.activeComputeBackend
backend.lastComputeBackend
```

- `activeComputeBackend`：当前正在执行的硬件；搜索期间实时变化；
- `lastComputeBackend`：最近一次搜索实际使用的硬件，空闲时展示。

MainWindow 在图案搜索、环形预筛/扫描、多人农场、缓存构建各路径入口处设置这两个值；GPU 回退到 CPU 时明确上报，而不是仅根据 `gpuEnabled` 推测。

## 实施顺序
1. MainWindow 增加计算后端状态字段与统一 setter；
2. QmlUiBridge 暴露属性与 `activeComputeBackendChanged` 信号；
3. 新增 QML `ComputeBackendPill.qml`，接入搜索设置标题行；
4. 自动化/截图验证：
   - GPU 搜索：绿色呼吸；
   - GPU 不可用：灰色静态；
   - GPU 预筛后 CPU 扫描：绿→琥珀切换；
   - 取消/结束：动画停止，保留最后状态；
5. 深色/浅色主题对比度检查。

## 暂不实施
本轮只完成搜索按钮 bug 和 GPU 默认开启；硬件指示器按上述方案规划，确认位置和文案后再落 QML。
