# 搜索状态 / 执行后端重构与自检方案

## 为什么需要重构
当前搜索按钮、进度、取消、空结果和 GPU/CPU 选择分散在三层：

- `QmlUiBridge`：轮询隐藏 Widgets 的进度条、计数和任务状态；
- `MainWindow*`：每个搜索模式各自维护 running / cancel / progress / results；
- `SearchPage.qml`：根据零散属性自行推断“当前是什么状态”。

这导致每次修改都要同时改三层，并且经常出现“修了取消、空结果又坏；修了进度、GPU 又回退”的拆东补西。

## 目标结构
### 1. 单一搜索会话状态机
在 C++ 增加 `SearchSessionController`（QObject），只暴露一个状态和不可变快照：

```text
Idle
Preparing
Running {
    backend: CPU | GPU
    progress: Indeterminate | Determinate(value)
}
Cancelling
Finishing
Completed { results > 0 }
Empty
Failed { reason }
```

QML 只做渲染：

```qml
switch (backend.sessionState) { ... }
```

不再在 QML 里通过 `progressDeterminate / patternGpuActive / cancelledLastSearch / empty / hadSearch` 组合推断。

### 2. 唯一取消令牌
`SearchJob` 持有 `CancellationToken`：

- 图案、环形、多人农场、缓存构建都只接收这一个 token；
- GPU 每批 dispatch 检查 token；
- 取消后状态机立即进入 `Cancelling`，引擎确认停止后进入 `Idle`；
- 主动取消永远不会进入 `Empty`；
- 关窗调用 `cancel + wait(5s)`，超时强制退出。

### 3. 执行后端策略
`ExecutionPolicy` 在启动前确定唯一后端：

```cpp
enum class Backend { CPU, GPU };
```

- CPU：允许任意范围；大范围使用 CPU 预筛（正方形窗口采样）+ K3 精修，不再退化为随机快速抽样；
- GPU：必须实际使用 GPU；GPU 启动/预筛/匹配失败直接 `Failed`，不静默回退 CPU；
- 不允许在搜索中途切换后端；
- 硬件指示只读取真实执行后端。

### 4. QML 纯视图
提取 `SearchActionBar.qml`：

```text
props: state, backend, progress, elapsed, hover, cancelRequested
events: start, cancel
```

不在按钮内部再维护空结果/取消/进度真值。

## 自检体系
### 单元测试（C++）
- 状态机合法/非法转移；
- CPU/GPU 策略选择；
- GPU 失败必须 Failed，不得 CPU 回退；
- 取消令牌：图案、环形、构建；
- 空结果只在 Completed(0) 出现；取消不出现；
- 进度单调/确定/不确定语义。

### 假后端集成测试
实现 `FakeSearchBackend`：
- 可脚本化推送：GPU 启动、GPU 失败、CPU 进度、取消延迟、空结果；
- 测试 QML 状态图（QQuickTest / 截图矩阵）：
  - idle / disabled / GPU busy / CPU busy / determinate / cancelling / empty / failed。
- 每个状态断言：
  - 文案；
  - 高度 50px；
  - 圆角；
  - 百分比显示规则；
  - 动画是否运行。

### 回归矩阵
| 场景 | 期望 |
|---|---|
| CPU 全图 K3 | 使用 CPU 预筛，不能是快速随机抽样 |
| CPU 全图精确 | 可启动；有界内存；可取消 |
| GPU 图案正常 | busy 无百分比，GPU 动画 |
| GPU 图案失败 | Failed，不跑 CPU |
| GPU 中途取消 | 1 批内停止，不残留进程 |
| 普通完成 0 结果 | Empty，红色过渡 |
| 主动取消 0 结果 | Idle，不出现 Empty |
| 关窗搜索中 | 进程退出，无后台残留 |

## 迁移步骤
1. 新增 `SearchSessionController` 与 `CancellationToken`，旧路径并行运行；
2. QML 改为只读新状态机快照；
3. 删除 QmlUiBridge 中的零散推断属性；
4. 所有模式接入同一个 cancel/shutdown；
5. 加入 FakeSearchBackend + QML 截图矩阵；
6. 删除旧状态推断代码。

## 暂不做
一次性重写全部搜索算法；先建立统一状态/取消层，再逐模式迁移，避免引入更大回归。
