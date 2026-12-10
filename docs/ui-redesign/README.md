# SlimeFinder UI / 视觉双重构设计方案 v1

> 状态：设计评审稿  
> 日期：2026-12-10  
> 目标版本：**v4.0.0.0**（完全重构，按版本规则走 a 段）  
> 原则：核心功能与算法不变；表现层完全重建；保留品牌绿，但视觉与交互不再延续旧 Qt 布局。


## 原型

- 可交互 HTML：[search-workbench.html](search-workbench.html)
- 浅色搜索工作台：![浅色搜索工作台](search-workbench.png)
- 深色搜索工作台：![深色搜索工作台](search-workbench-dark.png)
- 高级设置抽屉：![高级设置抽屉](search-workbench-advanced.png)

原型可交互项：侧栏主题切换、高级设置抽屉、活动托盘展开、开始/取消搜索演示、图案格切换、结果行悬停/选中、深浅色切换。

打开方式：浏览器打开 `search-workbench.html`；`#advanced` 直接展开高级设置，`#dark` 直接进入深色主题。

---

## 0. 核心决策

| # | 决策 | 结论 |
|---|---|---|
| 1 | 表现层技术 | **Qt Quick / QML** 重建全部 UI，C++ 核心原样保留 |
| 2 | 旧 UI | 开发期用构建开关保留旧 Widgets UI 作回退；**v4.0 发布时移除** |
| 3 | 窗口边框 | v4.0 使用 **Windows 原生窗口边框**；站内壳层做完整 Web 风格。无边框自定义标题栏仅作为后续可选增强 |
| 4 | 全局导航 | 左侧可收起产品侧栏 + 三个一级页面：搜索工作台 / 缓存中心 / 设置 |
| 5 | 搜索工作区 | 左配置面板 + 右地图/结果工作区；**高级设置使用右侧抽屉**，不再藏“高级模式折叠区” |
| 6 | 活动面板 | 底部可收起活动托盘：进度 / 反馈 / 日志 / 命令终端；运行中默认保留 42px 状态条 |
| 7 | 主题 | 浅色默认 + 完整深色主题；品牌绿只作为主操作与状态强调 |
| 8 | 动画 | 动画是基础能力而非装饰；统一 motion token，支持“减少动画” |
| 9 | 菜单 | 菜单功能保留，但改成产品内全局菜单 + 命令面板（Ctrl+K）；全部快捷键保留 |
| 10 | i18n | 继续使用现有 `ui.*` 翻译键；QML 侧通过 `Tr` 桥接，不硬编码新中文 |

---

## 1. 设计目标

### 要做

- 让 SlimeFinder 看起来像一个现代桌面产品，而不是“很多 QGroupBox 堆起来的工具”。
- 保持桌面工具的信息密度，不照搬网页的大留白。
- 让核心路径更短：开始搜索、看地图、看结果、切换缓存、改设置。
- 动画流畅但克制，不干扰计算、滚动和输入。
- 所有旧功能、命令、快捷键、配置项、自检能力都要有对应落点。
- 浅色/深色、1000×650 与 1280×860、125%–150% DPI 都可正常使用。

### 不做

- 不改搜索、缓存、算法、GPU、缓存格式。
- 不为了“网页感”牺牲表格密度和键盘效率。
- 不重写 C++ 核心。
- 不保留旧页面结构、旧信息分组、旧底部固定工作流，除非功能需要。

---

## 2. 信息架构

### 2.1 一级导航

```text
搜索工作台
缓存中心
设置
```

- 搜索工作台：图案匹配 / 农场规划（单人/多人/环形）。
- 缓存中心：下载优先、本地构建、缓存管理、预扫描。
- 设置：通用、搜索、缓存、日志、高级。

### 2.2 全局壳层

```text
┌──────────────┬──────────────────────────────────────────────────────────┐
│ 品牌          │ 面包屑                 平台/版本/种子  CPU/GPU/RAM  [活动] [开始] │
│ 搜索工作台    ├──────────────────────────────────────────────────────────┤
│ 缓存中心      │ 页面标题 + 页面级操作                                     │
│ 设置          │                                                          │
│              │ 页面内容                                                 │
│              │                                                          │
│ 主题/更新/版本 │ 活动托盘（进度 / 反馈 / 日志 / 命令）                      │
└──────────────┴──────────────────────────────────────────────────────────┘
```

- 侧栏宽 232px；窗口 < 1180px 时压成 192px 或图标栏。
- 全局开始/取消固定在顶栏右侧，页面内不再重复第二个主操作。
- 平台/版本/种子是全局上下文；缓存页自动隐藏种子并把平台锁定为基岩版。
- CPU/GPU/RAM 是全局状态，不进入页面内容。
- 活动托盘收起时保留运行状态、进度摘要和一个展开按钮；错误时自动打开反馈页。

### 2.3 搜索工作台

```text
页面头：搜索工作台          [图案匹配 | 农场规划]      [高级设置]
┌─────────────────────┬──────────────────────────────────────────────┐
│ 配置列（可滚动）      │ 地图卡片（主视图）                            │
│                     │                                              │
│ 搜索内容/图案        │                                              │
│ 范围与目标           │                                              │
│ 模式专属参数         ├──────────────────────────────────────────────┤
│ 高级设置入口         │ 结果面板（表格 / 文本报告）                    │
└─────────────────────┴──────────────────────────────────────────────┘
```

- 图案模式：图案编辑器、尺寸、方向锁定、范围、起点、目标。
- 农场模式：单人/多人切换；多人展开搜索中心、搜索半区、收集半区、K、档位、时间预算、模拟上界。
- 环形：扫描档、最低覆盖率、基岩模拟距离、环形成本确认。
- 高级设置（右侧抽屉）：线程、GPU 主开关/流式匹配、内存预算、缓存使用、预筛缓存记录、同质化、方向锁定、日志/动画等辅助项。
- 地图与结果上下排列，支持拖拽分割；窄窗口下地图/结果可占满并可切换。
- 结果面板保留文本报告与表格双形态，多人农场自动使用报告。

### 2.4 缓存中心

沿用已评审的下载优先方向，并适配新壳层：

- 顶部下载 Hero：下载官方缓存（主 CTA）、导入网盘、已下载摘要。
- 标签页顺序：下载缓存 → 本地缓存 → 预扫描缓存。
- 本地构建卡：范围、缓存上限、预计大小、开始构建；范围与搜索页同步。
- 管理列表全高度、工具栏刷新/删除/打开目录/筛选。
- 不提供缓存覆盖地图。
- 下载/导入使用新的大尺寸模态流程，保留原来的三个下载来源与 ZIP 导入全部功能。

### 2.5 设置

- 页面内左侧二级导航，右侧卡片内容。
- 保留现有全部设置项和 60ms 自动应用 + 500ms 合并落盘。
- “需要重启”的设置显示明显标记；底部固定恢复全部设置。
- 语言、主题、缓存目录、内存上限等关键操作即时预览。

### 2.6 活动托盘与命令终端

- 四个页签：进度、反馈、日志、命令终端。
- 命令终端保留：补全浮层、历史、格式提示、全部命令与 `setting` 键。
- 面板高度可拖拽，记忆上次高度。
- 搜索/构建开始时，活动托盘只显示状态条，不抢占地图空间；用户可一次点击展开。

### 2.7 全局菜单与命令面板

- 产品内“应用菜单”替代传统菜单栏，分组：文件、编辑、视图、工具、帮助。
- 快捷键全部保留：`Ctrl+O/S/Q/C/L/0/M`、`F1`、`F11`、`Ctrl+1/2/3`、`Esc`。
- 新增命令面板 `Ctrl+K`：搜索页面、命令、设置项、缓存包；保留但不依赖。
- 修复现状中的死入口：导入缓存、清除缓存、清空结果、更新徽章点击、`gpu_limit` 空指针风险。

---

## 3. 视觉系统

### 3.1 颜色

保留品牌绿与暖色纸张感，但降低绿色面积，增加中性色层级。

| Token | 浅色 | 深色 | 用途 |
|---|---|---|---|
| canvas | `#EDF1E9` | `#0F1712` | 页面背景 |
| paper | `#FBFCF8` | `#121B15` | 应用背景 |
| surface | `#FFFFFF` | `#17231B` | 卡片/输入 |
| surface-2 | `#F5F8F3` | `#1C2A21` | 次级区域/表头 |
| ink | `#23302A` | `#E8F0E9` | 主文字 |
| muted | `#6D7B72` | `#93A697` | 次级文字 |
| line | `#DCE7DD` | `#263A2C` | 分隔/边框 |
| brand-700 | `#32734B` | 同色提亮 | 主操作 |
| brand-500 | `#55A96B` | 同色提亮 | 状态/成功 |
| amber | `#B7791F` | 同色提亮 | 结果/警告 |
| danger | `#B74949` | `#E08D8D` | 错误/删除 |

规则：

- 一屏最多一个绿色实心主按钮。
- 卡片之间只用 1px 边框 + 极轻阴影，不使用多层嵌套边框。
- 警告/结果用 amber，不用绿色表达。
- 表格选中行使用浅琥珀底 + 左侧 3px 强调，不使用整行绿色。

### 3.2 字体

- 中文：`Microsoft YaHei UI`；英文回退 `Segoe UI`。
- 基准 13px；辅助 11px/10.5px；页面标题 21px；卡片标题 12.5px；大数字 16–20px。
- 表格行高 36–40px；控件高度 32px，主按钮 36px。
- 不使用外部字体，避免部署与授权问题。

### 3.3 间距与圆角

- 间距：4 / 8 / 12 / 16 / 24 / 32。
- 卡片圆角 12px；输入/按钮 8px；徽章 99px；模态 16px。
- 内容页边距 16–20px；卡片内边距 12–14px。

### 3.4 组件

- Button：primary / secondary / ghost / danger / small / icon。
- SegmentedControl：平台、模式、下载过滤、活动页签。
- Field：label + input + unit + helper；支持错误/警告态。
- Card：标题 + 说明 + 内容 + 操作；嵌套最多一层。
- DataTable：粘性表头、36px 行、数值右对齐、行悬停、选中强调、批量操作。
- Tabs：下划线指示器 + 动画位移。
- Sheet：右侧高级设置抽屉。
- Dialog：帮助/更新/下载/导入/确认；统一 16px 圆角、遮罩淡入。
- Toast/Inline feedback：非阻塞反馈优先。
- EmptyState：图标 + 一句说明 + 主操作。
- 图标：线性 SVG，1.75 描边；不混用 emoji 与线性图标。

### 3.5 密度

- 1280×860 下配置列 348px；地图/结果占剩余。
- 1000×650 下配置列 316px，侧栏 192px，活动托盘默认收起。
- 表格不因视觉间距牺牲可见行数；结果区至少可同时看 6–8 行。

---

## 4. 动画系统

目标：有生命感，但不拖慢操作；所有动画可统一关闭。

| 场景 | 时长 | 缓动 | 属性 |
|---|---:|---|---|
| 页面切换 | 180ms | OutCubic | opacity + translateY 6px |
| 侧栏导航选中 | 180ms | OutCubic | 背景/颜色/图标位移动画 |
| 按钮 hover / press | 120 / 80ms | OutCubic | 背景、边框、位移 1px、scale 0.99 |
| 卡片 hover | 120ms | OutCubic | 边框、阴影、translateY 1px |
| 高级设置抽屉 | 240ms | OutCubic | translateX，遮罩 fade 180ms |
| 活动托盘展开/收起 | 240ms | InOutCubic | max-height + 内容 fade 120ms（延迟 60ms） |
| Tab 指示器 | 200ms | OutCubic | x/width |
| 进度条 | 220ms | Linear/OutCubic | width；不定进度用 shimmer |
| 结果行选中 | 100ms | OutCubic | 背景/左侧强调条 |
| 新增结果行 | 20ms 递增，最多 8 行 | OutCubic | opacity + translateY 4px |
| 地图 marker | 260ms | OutBack | scale 0.4→1 + opacity |
| 地图缩放/平移 | 交互中 0ms，松手 180ms | OutCubic | 视图变换（不阻塞重采样） |
| 图案格切换 | 90ms | OutCubic | background + scale 1.08 |
| Toast / 错误反馈 | 160ms 进 / 240ms 出 | OutCubic | slide + fade |
| 主题切换 | 180ms | OutCubic | 颜色 token 过渡 |
| 加载骨架屏 | 1.2s loop | Linear | shimmer（仅空闲加载） |

规则：

- 只动画 `opacity`、`transform`、颜色、尺寸；不在滚动/地图重绘期间做复杂布局动画。
- 搜索/构建运行中自动关闭装饰动画，只保留进度与状态。
- “减少动画”：设置开关 + 尊重系统偏好；关闭后所有过渡变为 0ms。
- 不用粒子、粒子背景、持续呼吸光等干扰性能的长期动画。

---

## 5. 功能完整性

完整盘点见：[feature-parity.md](feature-parity.md)。

必须 100% 覆盖的 17 组：

1. 全局平台/版本/种子；
2. 搜索内容/图案编辑器；
3. 农场形状/单人/多人；
4. 环形三档/覆盖率/模拟距离；
5. 范围/起点/预设/整图确认；
6. 执行设置（线程/GPU/内存/缓存/预筛记录）；
7. 地图与全部图层/交互；
8. 结果表/文本报告/复制/导出/高亮；
9. 活动四页签 + 命令终端/命令集；
10. 菜单/工具栏/快捷键；
11. 缓存中心（下载/导入/构建/管理/预扫描）；
12. 设置 5 组全部字段；
13. 帮助/更新/GPU/关于/联系/鸣谢/匿名统计；
14. 确认弹窗与输入锁定；
15. 主题/语言/配置持久化；
16. 自检/探针/截图锚点的替代方案；
17. 旧死入口修复或明确删除。

旧 UI 自检不能直接复用 Widgets 控件断言；将改为：

- 核心算法/缓存/命令/配置测试继续沿用；
- 新增 QML 组件测试与 UI 冒烟；
- 新增特征映射清单，逐项验收；
- 截图回归覆盖浅色/深色/关键尺寸。

---

## 6. 技术架构

### 6.1 技术栈

- QML：Qt Quick、Quick Controls 2（自定义控件，不使用 Material/Universal 默认皮肤）、Quick Layouts、Quick Shapes、Quick Effects（谨慎使用）。
- C++：现有 SlimeEngine、SearchTask、CacheStore、GpuScan、CommandHost、UpdateService、Telemetry、配置解析。
- 原生窗口：QQuickWindow + 原生 Windows 边框；文件对话框继续用 QFileDialog。

### 6.2 新文件树（建议）

```text
src/ui/
  app/Main.qml
  shell/AppWindow.qml
  shell/Sidebar.qml
  shell/TopBar.qml
  shell/ActivityDock.qml
  shell/AppMenu.qml
  shell/CommandPalette.qml
  theme/Theme.qml
  theme/Palette.qml
  theme/Motion.qml
  theme/Icons.qml
  components/Button.qml
  components/Field.qml
  components/Card.qml
  components/DataTable.qml
  components/SegmentedControl.qml
  components/Tabs.qml
  components/Dialog.qml
  components/Toast.qml
  pages/search/SearchPage.qml
  pages/search/PatternEditor.qml
  pages/search/SearchConfig.qml
  pages/search/AdvancedSheet.qml
  pages/search/MapPanel.qml
  pages/search/ResultsPanel.qml
  pages/cache/CachePage.qml
  pages/cache/DownloadHero.qml
  pages/cache/CachePackTable.qml
  pages/settings/SettingsPage.qml
  pages/settings/SettingsNav.qml
  dialogs/CacheDownloadDialog.qml
  dialogs/CacheImportDialog.qml
  dialogs/UpdateDialog.qml
  dialogs/HelpDialog.qml
  models/SearchResultsModel.*
  models/CachePacksModel.*
  models/SettingsModel.*
  bridge/AppController.*
  bridge/SearchViewModel.*
  bridge/CacheViewModel.*
  bridge/ActivityViewModel.*
```

### 6.3 迁移方式

开发期保留两套入口：

```text
SlimeFinder.exe        （旧 Widgets UI，回退）
SlimeFinder-qml.exe    （新 QML UI，试验）
```

功能逐页迁移；页面完整通过 parity 清单后再切换默认。v4.0 发布时删除旧 UI 与旧自检 UI 断言。

### 6.4 难点拆分

- **地图**：第一阶段用 `QQuickPaintedItem` 复用现有 MapPreviewWidget 的绘制逻辑；后续可换 Canvas/Shader；交互层在 QML。
- **大表格**：C++ `QAbstractTableModel` + QML `TableView`，排序/筛选代理放 C++；行 delegate 保持轻量。
- **图案编辑**：QML Grid + C++ Pattern model，状态变更即时同步开始按钮。
- **命令终端**：复用 CommandHost/completeCommand；QML 实现输入、浮层、历史和格式提示。
- **设置**：将 AppSettings 读取/写入逻辑提取为共享 SettingsModel；QML 表单绑定；自检改为字段级测试。
- **i18n**：注册 `Tr` QML singleton，内部调用 `slime::ui::t`；继续使用现有 JSON 与检查脚本。

---

## 7. 交付阶段

### M0 设计定稿（当前）

- 视觉方向 + 信息架构 + 动效规范；
- HTML 高保真搜索工作台原型；
- 功能盘点与 parity 清单。

### M1 QML 基础与壳层

- 新构建目标、QML 入口、主题/i18n、Sidebar/TopBar/ActivityDock；
- 设计 token 与基础组件库；
- 动画系统。

### M2 设置 + 缓存中心试点

- 设置页完整迁移；
- 缓存中心完整迁移（下载优先、列表、构建、导入）；
- 验证 QML 表格/设置自动保存。

### M3 搜索工作台 A

- 图案模式、范围/目标、地图、结果表、活动进度；
- 开始/取消/确认/输入锁定。

### M4 搜索工作台 B

- 单人农场/环形/多人农场、模拟上界、结果文本报告；
- 高级设置抽屉、GPU/线程/缓存；
- 全部地图图层与交互。

### M5 命令与外围

- 命令终端、命令面板、菜单、帮助/更新/缓存下载/导入/关于；
- 修复旧死入口。

### M6 收尾与 v4.0.0.0

- 动画打磨、深色、DPI、1000×650/1280/1440；
- 完整 feature parity 验收；
- 性能与内存回归；
- 移除旧 UI，发布 v4.0.0.0。

---

## 8. 验收标准

- 17 组功能全部有入口、有行为、有验收记录；
- 核心算法/缓存/参考对拍/单元测试全部通过；
- 1000×650、1280×860、1440×1000 不横向滚动、不遮挡；
- 浅色/深色/跟随系统正常；
- 125%/150% DPI 正常；
- 键盘快捷键、菜单、命令集全部可用；
- 动画 60fps，搜索运行中不产生持续重绘；
- 启动时间不差于 v3.17.2.0；
- 关闭“减少动画”后所有过渡立即完成；
- 旧 UI 的 i18n 键、帮助资源、缓存格式、配置文件全部兼容。

---

## 9. 需要确认的核心决策

1. 采用 **Qt Quick/QML** 重写表现层；
2. v4.0 使用 **Windows 原生窗口边框**，不先做无边框自绘标题栏；
3. 一级导航采用 **搜索工作台 / 缓存中心 / 设置** 三项；
4. 高级设置采用**右侧抽屉**，活动面板采用**底部可收起托盘**；
5. 大版本号使用 **v4.0.0.0**。

除以上核心决策外，具体控件、间距、动效、文案位置与实现细节由设计/实现侧自主决定。
