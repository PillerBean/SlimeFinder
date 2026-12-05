# 3.15.5 升级兼容性审计：v3.13.18（正式版）→ v3.15.5（开发分支）

> 审计基线：`compat-audit-3155` @ `cd5aae7`（3.15.5 开发分支起点，版本号统一为 3.15.5）。
> 对照版本：`v3.13.18`（tag `dcb2bfa`，当前 Latest 正式版）。
> 范围：`config.json` 读写/迁移、旧缓存（`.slimecache` / pack 目录）、GPU/语言/窗口等默认值、
> 已删除的密度算法键、从未持久化的多人农场键。
> 约束：本审计**不修改发布版本号/tag**，不做打包；只记录结论、补可自动化的回归断言。

## 0. 结论摘要（TL;DR）

| 项目 | 结论 | 风险级别 |
|---|---|---|
| `config.json` 读取 | 文本扫描式读取，**未知键一律忽略**；缺键回默认；坏值回默认；旧版未转义路径有专门还原启发式 | 低 |
| `config.json` 写入 | 整文件重写，**只写当前认识的键**；旧 `algorithm` 块、`ringInner/ringOuter`、`autoCheckGpuAtStartup`、`gpuResultSelfOptimize` 等首次保存后消失 | 低（有意清理） |
| 已删除的密度算法键 | 3.15.0 起密度引擎整体移除：`algorithm.*`、`settings.defaultAlgorithm`、`settings.gpuResultSelfOptimize` 无对应值，读取时忽略 | 中（旧值静默丢失） |
| 环形内外半径 | **v3.14.1 起不再可配**：Java 固定 [24,128]；Bedrock 外沿由 `bedrockSimulationDistance`(默认 8) 决定。3.13.18 的 `settings.ringInner/ringOuter` 自定义值升级后丢失 | 中（行为变化，无迁移） |
| GPU 默认 | 旧默认关 / 新默认关；`gpu.enabled` 与 `settings.defaultGpu` 语义保留；`autoCheckGpuAtStartup` 删除后改为「启用即启动时自动检测」 | 低（方向更安全） |
| 语言 | 默认 `zh` 不变；`settings.language` 原样沿用（`zh`/`zh-TW`/`en`）；非法值回退中文 | 低 |
| 窗口记忆 | `window.w/h/x/y` 键与恢复条件不变（`rememberWindow` 且 w≥1000,h≥650） | 低 |
| 多人农场 | **从未写过 config.json 键**：搜索中心/范围/收集范围/K/时间预算每次启动都是安全默认值（0,0 / 128 区块 / 64 格 / 4 / 0.5h），不存在旧单位误读 | 低（本来就不可持久化） |
| pack 缓存（主缓存） | 3.13.18 与 3.15.5 的 pack 格式/索引结构一致（仅新增磁盘预算淘汰 `pruneToFit`）；`cache/` 目录直接可用 | 低 |
| `.slimecache` 单文件缓存 | 3.13.18 起正常运行本就不再自动加载（仅 GUI 自检路径加载）；手动「导入缓存」仍可读 v1/v2；魔数/版本/文件头损坏均有明确错误文案 | 低（已有测试） |
| 打包默认 config | Setup 自带 `config.<lang>.json`；**手动覆盖安装（不带 `/UPDATE=1`）会改名旧 config 并重置为默认设置**，仅保留 `config.json.legacy` 供手工恢复 | 高（升级风险，见 install_readiness） |
| `cacheDownload` 块 | 打包默认 config 里带该块（可覆盖缓存下载源），但 `writeConfigFile` 不写它 ⇒ 首次保存设置后该块消失；当前其值与编译期默认完全一致，故暂无功能影响 | 低（潜在失效点） |

## 1. config.json 读写机制（3.15.5）

### 1.1 读取

实现位于 `src/gui/mainwindow/MainWindow.cpp`（`cfgRawValue/cfgString/cfgInt/cfgDouble/cfgBool`），
以及 `src/gui/mainwindow/MainWindowSettingsUi.inc::loadAppSettings()`。

- 不是标准 JSON 解析器，而是「在整段文本里定位 `"block"`，再找 `"key"`、`:`、值」的扫描实现；
  `key = "block.name"` 时先找**第一次出现**的 `"block"`，块内键名必须唯一。
- 未知块/未知键：不报错、不影响其它键（`gpu.enabled` 曾因整段文本搜 `1/true` 误判，v3.3.0 已改精确取值）。
- 缺键：`cfg*` 返回调用点给的默认值；类型转换失败（`std::stoi/stod` 抛异常）同样回默认值。
- 字符串转义：写入端 `jsonEscapeUtf8`；读取端 `jsonUnescape` 对称还原 `\" \\ \n \t \r \b \f \uXXXX`。
  v3.4.12 之前的旧文件不转义（`D:\new` 会被误当 `\n`），读取端用「反转义后出现控制字符而原文没有 ⇒
  按旧文件原样返回」的启发式兼容。
- 布尔：只认 `true/1/false/0`，其它值回默认。**3.15.5 审计修复**：非引号值扫描在 `}`/`,`/换行处收尾，
  旧实现不 trim 尾部空白 —— 若配置被编辑器/格式化工具写成 `"enabled": true }`（JSON 合法），布尔值会被
  误判为缺省并静默丢弃用户显式设置；现按 JSON 空白语义去掉尾部空格/制表符后再解析
  （`cfgRawValue` 仍保持「读到分隔符为止」的既有行为，只有 `cfgBool` 做 trim）。
- 读取入口：`loadAppSettings()`（设置）、`gpuEnabledFromConfig()`、`cacheMaxBytes()`、窗口记忆、
  `gpuBench.*`、`log.mode`、命令终端历史（`terminal.history`）。
- **读取时没有任何 schema/版本校验**：`version` 字段只写不读，旧版/新版文件都按当前键表尽力解析。

### 1.2 写入

实现位于 `src/gui/mainwindow/MainWindowConfig.inc::writeConfigFile()`。

- 先读取需要保留的旧值（`cache.maxSizeMB`），再 `std::ofstream(trunc)` **整文件重写**。
  因此任何未列入写入清单的键都会在首次保存时被删除（包括旧版遗留键与打包自带 `cacheDownload` 块）。
- 写入块 = `version / search(seed,targetCount) / cache(maxSizeMB) / gpu(enabled) / log(mode) /
  terminal(history ≤100) / settings(约 40 键) / gpuBench(cpuRate,gpuRate,device,cores) / window(w,h,x,y)`。
- 写入使用 `jsonEscapeUtf8`，保证非法 UTF-8（如个别 OpenCL 驱动返回的 GBK 设备名）被替换为 U+FFFD，
  文件始终是合法 UTF-8；字符串中的 `"`、`\`、控制字符按 JSON 规则转义。
- 写入是「合并写」节流：`scheduleConfigWrite()` → 空闲 500ms 或滑块释放时落盘一次（自检断言合并写生效）。
- `settings.cacheMaxMB` 与 `cache.maxSizeMB` **双写**（历史兼容：旧版读 `cache.maxSizeMB`）。
- 新增 `settings.mapVersionSchema: 2` 作为地图版本 schema 标记，供 `mapVersion` 一次性迁移。

## 2. v3.13.18 config 键 → 3.15.5 行为矩阵

v3.13.18 的 `writeConfigFile`（tag `v3.13.18:src/gui/mainwindow/MainWindowConfig.inc`）写出的完整键集，
逐键对照 3.15.5 的读取/写入行为：

### 2.1 顶层块

| 3.13.18 键 | 3.15.5 行为 | 说明 |
|---|---|---|
| `version` = `"v3.13.18"` | 只写不读；新写入为 `"v3.15.5"` | 无版本门槛，不会因旧 version 拒绝启动 |
| `search.seed` | 读（`seedEdit` 初值来源之一）/写 | 语义不变 |
| `search.targetCount` | 读/写 | 语义不变 |
| `cache.maxSizeMB` | 读（作为 `settings.cacheMaxMB` 缺省回退）/写 | 旧值保留；3.13.18 默认 10240 |
| `gpu.enabled` | 读/写 | 默认仍为 `false`（不自动启 GPU） |
| `log.mode` (`off/brief/detailed`) | 读/写 | 语义不变 |
| `algorithm.mode` (`exact/layered/sample/brute`) | **忽略、不再写** | 密度引擎已于 3.15.0 移除；搜索只保留 strict 图案/密度两种模式 |
| `algorithm.layerBlock` / `layerRatio` / `sampleStep` / `sampleExact` | **忽略、不再写** | 同上 |
| `terminal.history`（数组，≤100） | 读/写 | 语义不变；3.15.5 读写同一上限 |
| `gpuBench.cpuRate/gpuRate/device/cores` | 读/写 | 硬件（cores/device）不一致时自动失效重测，语义不变 |
| `window.w/h/x/y` | 读/写 | 恢复条件不变（`rememberWindow` 且 w≥1000,h≥650） |

### 2.2 `settings.*`

| 3.13.18 键 | 3.15.5 | 说明 |
|---|---|---|
| `wheelAdjust` / `rememberWindow` / `autoRestart` | 读/写 | 不变 |
| `defaultAlgorithm` | **忽略、不再写** | 默认算法设置随密度引擎移除 |
| `defaultThreads` / `defaultTargetCount` / `defaultPreset` | 读/写 | `defaultPreset` 语义不变（none/near/local/global/world/bedrock） |
| `defaultGpu` / `defaultStopAtTarget` | 读/写 | 不变；`defaultGpu` 仍可在启动时把 GPU 复选框置为勾选 |
| `autoLoadCache` | 读/写 | 3.15.5 起真正接线（旧实现是死开关）：`false` 时启动不加载缓存索引 |
| `cacheDir` / `cacheMaxMB` | 读/写 | 不变；`cacheMaxMB` 缺省回退 `cache.maxSizeMB` |
| `logAtStartup` / `logLevel` / `logSubDir` / `logKeepDays` / `logAutoScroll` / `logMaxLines` | 读/写 | 不变 |
| `showGpuReminder` / `largeRangeWarnChunks` | 读/写 | 不变 |
| `theme` / `language` / `fullscreenMode` | 读/写 | 取值域不变（theme light/dark/system；language zh/zh-TW/en） |
| `mapVersion` | 读 + **一次性迁移** | 见 §3 |
| `soundOnComplete` / `soundVolume` | 读/写 | 不变 |
| `crashDump` / `debugMode` | 读/写 | 不变 |
| `timingFitEnabled` | 读/写 | 不变 |
| `cpuLimitPercent` / `gpuLimitPercent` / `gpuPatternStream` / `memLimitMB` | 读/写 | 不变；GPU 次级项在 3.15.4 起「每次任务开始真正生效」 |
| `gpuResultSelfOptimize` | **忽略、不再写** | 结果自优化随密度匹配移除 |
| `allowHomogeneousResults` | 读/写 | 控件从设置页前移到搜索页，值仍持久化 |
| `autoCheckGpuAtStartup` | **忽略、不再写**（读取端保留一次 `(void)cfgBool` 显式声明忽略） | 3.15.3 删除该开关：语义改为「GPU 已启用 ⇒ 启动时自动检测一次」 |
| `updateReminderDays` | 读/写 | 不变 |
| `rateUnit` | 读/写 | 注意读取键名是无块前缀的 `rateUnit`（靠全文唯一性），写入仍在 settings 块内——旧文件同样兼容 |
| `ringInner` / `ringOuter` | **忽略、不再写** | v3.14.1 起环形半径不可配：Java 固定 [24,128]，Bedrock 用 `bedrockSimulationDistance`。**用户自定义的 24/128 以外值升级后丢失** |
| `ringCoarseStep` / `ringStatBands` | 读/写 | 不变 |

### 2.3 3.15.5 新写入、3.13.18 不认识的键（降级回滚影响）

3.15.5 新增写出的键：`settings.mapVersionSchema`(=2)、`settings.bedrockSimulationDistance`。
3.13.18 读旧键表时忽略未知键 ⇒ 若用户从 3.15.5 回滚到 3.13.18：

- `bedrockSimulationDistance` 丢失 → 3.13.18 用 `ringInner/ringOuter`（缺失则 24/128），Bedrock 环形行为可能变化；
- `mapVersionSchema` 丢失 → 下次 3.15.5 启动若 `mapVersion` 为 0 会再次迁移（幂等，无额外损失）；
- 其余键语义一致。**回滚不会崩溃，但 3.15.x 专属设置会丢失。**

## 3. 地图版本一次性迁移（`mapVersion` / `mapVersionSchema`）

3.15.5 `loadAppSettings()`：

```cpp
const int schema = cfgInt(path, "settings.mapVersionSchema", 0);
int storedMapVersion = cfgInt(path, "settings.mapVersion", m_mapJavaVersionId);
if (schema < 2 && storedMapVersion == 0) storedMapVersion = slime::defaultJavaVersionId();
m_mapJavaVersionId = storedMapVersion;
```

- 3.13.18 未写 `mapVersionSchema`，且 `mapVersion` 的默认值是 0（旧版「跟随内置默认」）。
- 因此 **3.13.18 用户若从未手动改过地图版本（文件里是 `"mapVersion": 0`），升级后会被迁移到当前最新
  Java 版本（`defaultJavaVersionId()`，本分支为 **26.3**）**；显式选择过版本（id≠0）则原样保留。
- 迁移只发生一次：下次写盘写入 `mapVersionSchema: 2`，之后不再触发。
- 影响：Java 地图/群系权重按新版本计算。这是**有意的数据迁移**（旧 id 0 表示「内置默认」，而内置默认已随
  版本升级），不是配置损坏；审计确认无崩溃路径。

## 4. 缓存兼容性

### 4.1 主缓存 = pack 目录（`cache/index.json` + `cache/local|downloaded/*.slmz`）

- 3.13.18 与 3.15.5 使用同一套 v3.12.3 pack 格式：
  - `CachePack.cpp/h`：两版本逐字节等价（本次 `git diff v3.13.18 cd5aae7 -- src/cache/` 仅新增
    `CacheStore::pruneToFit()` 及其声明）；
  - `CacheStore.cpp/h`：`index.json` 读取/原子写入逻辑一致，仅新增磁盘预算淘汰（3.14.1）。
- 结论：3.13.18 的 `cache/` 目录可直接被 3.15.5 使用，无需迁移；pack 覆盖/命中语义不变。
- 3.14.1 起启动会按 `cache.maxSizeMB` 淘汰最旧 pack（`pruneToFit`）：旧配置默认 10240 MB，升级用户
  沿用旧值，不会突然收窄；只有全新默认配置才是 5120 MB。

### 4.2 旧单文件缓存 `.slimecache` / `.cache`

- 3.13.18 与 3.15.5 的正常运行路径都**不再自动加载**单文件缓存（v3.12.3 起改为 index.json；启动只在
  GUI 自检模式走旧路径），因此升级不涉及单文件格式转换。
- 单文件格式本身（`CacheManager`）：magic `0x534C4D45`（"SLME"），v1（坐标集合，只读兼容）/ v2（按 range
  位图，当前写入版本）。两版本常量与读写逻辑一致；v1/v2 均有单测覆盖（`tests/unit/test_slime.cpp` [21]）。
- 损坏/未知版本诊断已存在且本次补测：
  - 魔数错误 → `"不是有效的史莱姆缓存文件（魔数错误）。"`
  - 版本不支持 → `"缓存版本不受支持（版本 N）。"`
  - 文件头/位图数据不完整 → 明确的中文错误文案；`saveFile` 原子替换（失败保留旧文件）。
- 仍可在「缓存 → 导入缓存」对话框手动选择 `.slimecache`/`.cache`（v1/v2 可读）；`.pkl` 需
  `scripts/maintenance/convert_pkl_cache.py` 转换。历史 `.legacy` 文件可用导入对话框显式回滚。
- 结论：**无需要新增的迁移路径**；本次只补「损坏文件必须给出可诊断错误」的回归断言（见 §7）。

## 5. GPU / 语言 / 窗口 / 多人农场

### 5.1 GPU 默认与开关语义

- `gpu.enabled` 默认 **false**（3.13.18 与 3.15.5 相同），不会因升级自动启用 GPU/触碰 OpenCL。
- 恢复顺序（3.15.5）：`gpu.enabled || settings.defaultGpu` ⇒ 复选框勾选；勾选后启动自动检测一次；
  未勾选则明确显示「未启用」且不探测。
- 已删除 `settings.autoCheckGpuAtStartup` 的兼容处理：
  - 旧配置 `autoCheckGpuAtStartup=true` + `gpu.enabled=true`：新版本仍会在启动时检测一次（结果一致）；
  - 旧配置 `autoCheckGpuAtStartup=true` + GPU 未启用：新版本**不再**在启动时探测 OpenCL（更安全，
    旧行为是「即使 GPU 关闭也探测」，正是驱动崩溃风险来源）；
  - 旧配置 `autoCheckGpuAtStartup=false` + `gpu.enabled=true`：新版本仍会检测（语义改为「启用即检测」）。
- 3.15.4 起主开关关闭 = 全局不注入 GPU（环/多人/图案/基准全部 CPU），并有 GUI 自检假适配器回归。

### 5.2 语言

- 默认 `zh`（简体）。`settings.language` 原样沿用 `zh` / `zh-TW` / `en`；非法值回退中文。
- 3.15.5 自检默认中文；`SLIME_SELFTEST_LANG` 仅影响自检模式的界面语言。
- 打包默认 config 会按安装语言写 `config.<lang>.json` 并在首次安装时复制为 `config.json`；
  `/UPDATE=1` 更新不覆盖用户语言设置（见安装审计）。

### 5.3 窗口

- 键、默认与恢复条件不变；`w<1000` 或 `h<650` 的旧异常值不会被应用（最小尺寸 640×720）。
- 显示器变化导致 x/y 落在屏幕外属旧版既有行为（Windows 会自行回收窗口），非本次升级引入。

### 5.4 多人农场（从未持久化）

- 3.13.18 与 3.15.5 的 `writeConfigFile` **都没有** `multiFarm*` 键（本次用两版本源码逐行核对）。
- 3.15.2 把多人农场输入单位改为「主世界区块 / 地狱格 / 小时」后，不存在「旧方块/分钟值被静默误读」的问题：
  每次启动控件都是安全默认值 —— 搜索中心 (0,0)、搜索半径 128 区块、收集半径 64 地狱格、4 个地狱门、
  0.5 小时（`MainWindowBuildUi.inc` 控件默认值）。
- 若未来要持久化这些输入，必须先加单位 schema 键（如 `settings.multiFarmInputUnits: 2`）再按 schema 迁移，
  不得直接复用旧值（代码注释已固化该约束）。

## 6. 逐项风险与处置

| # | 风险 | 影响 | 处置 |
|---|---|---|---|
| 1 | 3.13.18 的 `settings.ringInner/ringOuter` 自定义值升级后丢失，且无 UI 提示 | 环形搜索内/外半径回到 24/128（Java）或按模拟距离（Bedrock） | 文档记录；发布说明「兼容性」段必须写明；`settings.bedrockSimulationDistance` 默认 8 与旧 24/128 等价 |
| 2 | 手动覆盖安装（非 `/UPDATE=1`）会重命名旧 `config.json` 为 `.legacy` 并重置默认设置 | 用户设置丢失（可从 `.legacy` 手工恢复） | 记录到 install_readiness 的升级矩阵；建议用户走程序内「检查更新」流程 |
| 3 | 旧密度算法（layered/sample/brute）配置被忽略 | 旧用户升级后无该算法可选（产品有意移除） | 发布说明写明「密度引擎已移除，搜索只保留 strict 图案/密度」 |
| 4 | `settings.autoCheckGpuAtStartup` 删除后行为变化 | GPU 关闭时不再启动探测（更安全）；启用时总是探测 | 发布说明写明 |
| 5 | `config.json` 整文件重写会丢未知键（含打包自带 `cacheDownload` 块） | 用户手工加的自定义下载源在首次保存设置后失效；当前值=编译期默认故无功能影响 | 记录；后续可改为保留已知可选块或从打包默认 config 移除该块 |
| 6 | `version` 字段只写不读，无「配置过新/过旧」防护 | 回滚/降级时未知键被忽略（不崩溃），专属设置丢失 | 记录为设计现状；需要时再引入 `configSchema` |
| 7 | 3.13.18 用户的 pack 缓存若超旧预算（>10240 MB）会在启动时被淘汰最旧 pack | 缓存覆盖面积减少（行为与旧版 v3.14.1 起一致） | 记录；UI 缓存页仍有预算摘要 |
| 8 | 单文件 `.slimecache` 不会自动导入 | 旧缓存不参与跳过判定（3.12.3 起既有行为） | 文档指向「导入缓存」手工路径 |
| 9 | 地图版本 id 0 一次性迁移到最新 26.3 | 群系/地图分布按新版本计算 | 发布说明「兼容性」段写明 |

## 7. 本次补充的自动化验证

### 7.1 GUI 自检（`src/gui/mainwindow/MainWindowSelfTest315.inc`）

新增「3.13.18 旧 config 兼容」断言块（在 v3.15.3 GPU 配置块内、使用真实 `loadAppSettings()` /
`writeConfigFile()`）：

1. 写入一份 3.13.18 形态的 config（含 `algorithm` 块、`defaultAlgorithm`、`gpuResultSelfOptimize`、
   `autoCheckGpuAtStartup`、`ringInner/ringOuter`、`unknownFutureBlock`、窗口/终端/gpuBench 等）；
2. `loadAppSettings()` 后断言：`cacheMaxMB=10240`、`language=en`、`theme=dark`、`defaultPreset=near`、
   `defaultThreads=4`、`cpuLimitPercent=80`、`memLimitMB=2048`、`allowHomogeneousResults=true`、
   `autoLoadCache=false`、`cacheDir` 反斜杠路径正确、`mapVersion` 迁移为最新 Java 版本；
3. `writeConfigFile()` 后断言：写出版本 = `v3.15.5`、`mapVersionSchema=2`、
   `bedrockSimulationDistance=8`，且文件**不再包含** `algorithm`/`defaultAlgorithm`/
   `gpuResultSelfOptimize`/`autoCheckGpuAtStartup`/`ringInner`/`ringOuter`/`unknownFutureBlock`/`multiFarm`；
   文件能被 `QJsonDocument::fromJson` 成功解析（合法 JSON）；
4. 再写一份「只有 `cache.maxSizeMB` 的极老 config」验证缺键回退（`settings.cacheMaxMB` 缺省回落）。

### 7.2 单测（`tests/unit/test_slime.cpp` [21]）

新增损坏缓存诊断断言：坏魔数 / 不支持版本号 99 / 截断文件头都必须 `loadFile()` 返回 false 且
`err` 非空（含对应中文诊断），保证「旧缓存不兼容时给用户可诊断错误，而不是静默忽略」。

## 8. 证据与复现命令

```powershell
# 版本基线
git -C . rev-parse HEAD                     # cd5aae7
git -C . rev-parse v3.13.18                 # dcb2bfa

# config 差异（读写两端）
git diff v3.13.18 cd5aae7 -- src/gui/mainwindow/MainWindowConfig.inc `
                              src/gui/mainwindow/MainWindowSettingsUi.inc `
                              src/gui/dialogs/SettingsDialog.h

# 缓存格式差异（应只有 pruneToFit）
git diff v3.13.18 cd5aae7 -- src/cache/

# 现有旧缓存 / v1+v2 兼容单测
build\slime_tests.exe --unit

# GUI 兼容断言（含本审计新增块）
powershell -ExecutionPolicy Bypass -File scripts\qa\gui_selftest.ps1 -GpuOn:$false
```

## 9. 发布说明（3.15.5 正式版）需要写明的兼容性段落（建议稿）

```text
## 兼容性
- 可直接覆盖 v3.13.18 的 config.json（新设置均有默认值，旧设置原样生效）。
- 密度算法（分层/采样/暴力）已移除，旧 algorithm 配置会自动忽略并清理。
- 环形内/外半径自 v3.14.1 起固定（Java 24/128；Bedrock 由模拟距离决定），旧自定义值不再生效。
- GPU 默认关闭；勾选后启动自动检测。旧的「启动时自动检测」开关已删除。
- 缓存格式与 v3.13.18 完全兼容，升级无需重新构建缓存。
- 多人农场输入从未写入 config.json，每次启动使用安全默认值。
- 通过程序内「检查更新」升级会保留 config.json 与缓存；手动下载 Setup 覆盖安装会把旧配置
  改名为 config.json.legacy 并重置默认设置，请优先使用程序内更新入口。
```
