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
| GPU 运行 | 绿色 | 极简显卡轮廓 + 小风扇高速旋转（约 0.18s/圈） | GPU 计算中 |
| CPU 运行 | 橙色 | 极简芯片轮廓 + 核心升温 + 上方热浪上升 | CPU 计算中 |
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


## 按钮内版本（优先方案）

按最新讨论，硬件提示可以收进搜索按钮，不再占用搜索设置标题行。

### 无准确进度（旋转图标位置）

左侧原来的旋转 refresh 图标替换为「硬件芯片 + 三条活动条」组合：

```text
[ ▂▅▃  CPU 计算中 ] 正在搜索        已用 0:03
[ ▂▅▃  GPU 计算中 ] 正在搜索        已用 0:02
```

- CPU：琥珀色三条小竖条，按 0.9s 阶梯脉冲；
- GPU：绿色三条小竖条，按 0.7s 波浪脉冲；
- 搜索结束：动画停止，图标恢复静态，不显示“CPU/GPU”文字，避免长期占位。

### 确定进度

中央百分比保持唯一视觉重心，只在百分比左侧放一个 6px 呼吸状态点：

- GPU：绿色点；
- CPU：琥珀色点；
- 读不到可靠百分比时不显示点与百分比，切回上面的硬件忙碌态。

### 取消 / 正在取消中

取消遮罩内不显示硬件动画，保持“取消 / 正在取消中…”的明确语义。

### 数据要求

按钮内动画仍然必须绑定**实际执行后端**，不能只看 GPU 开关。需要先补：

```cpp
backend.activeComputeBackend
backend.lastComputeBackend
```

由 MainWindow 在图案搜索、环形预筛/扫描、多人农场、缓存构建路径里真实上报。

### 先做哪一步

1. 先实现数据上报与单元/日志断言；
2. 再在按钮 busy 态加入三柱动画；
3. 最后在 determinate 态加状态点并做深浅色对比度检查。

## HTML 预览

交互预览：docs/ui/hardware-activity-preview.html（支持 ?state=idle|gpu|cpu|off）。

\n完整侧栏交互预览：docs/ui/hardware-activity-preview.html。\n
\n## 极简版调整（最新）\n\n- 去除外圈、扫描环、底部活动条和额外光晕；\n- CPU：极简芯片轮廓 + 核心升温 + 上方热浪；\n- GPU：极简显卡轮廓 + 约 0.18 秒/圈的小风扇；\n- 空闲时风扇静止；不可用时整体灰暗；\n- 预览：docs/ui/hardware-activity-preview.html。\n
