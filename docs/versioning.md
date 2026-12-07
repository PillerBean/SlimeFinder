# 版本号规则（四段式）

> 权威规则。发布流程、脚本和所有版本字面量都以本文件为准。
> 当前基线：**v3.15.5 已发布（历史三段格式，回溯视为 3.15.5.0）**。
> 从 **3.15.5.1** 起，所有新版本使用四段式 `a.b.c.d`。

## 1. 格式

```text
a.b.c.d
```

| 段 | 何时递增 | 递增后 |
|---|---|---|
| **a** | 只有完全重构 | `b=c=d=0` |
| **b** | 只有新增或移除大功能 | `c=d=0` |
| **c** | 只有对大功能的调整，或新增小功能 | `d=0` |
| **d** | 只有修复/优化 | 只 `d+1` |

补充：

- 一次只递增一个段；
- 同一轮包含多类变化时，按最高类别递增（a > b > c > d）；
- 不跳段、不预支；
- 文档/打包/发布流程等非功能改动：不单独发版；若必须发版，按最低维护级别处理并记录；
- 测试版/正式版是**发布通道**，不占版本段；
- 仅把 Pre-release 提升为正式版、内容无变化时，不改版本号。

## 2. 决策权

- 用户决定：**这一轮是否变更版本号**；
- 版本号由开发者根据本轮变更内容自动选择具体段；
- 用户未批准变更时，不创建新 tag/Release、不覆盖已有版本。

## 3. 当前版本与下一版

| 当前版本 | 下一轮变化 | 下一版本 |
|---|---|---|
| 3.15.5.0 | 修复/优化 | 3.15.5.1 |
| 3.15.5.1 | 小功能 / 大功能调整 | **3.15.6.0** |
| 3.15.6.0 | 修复/优化 | **3.15.6.1** |
| 3.15.6.1 | 小功能 / 大功能调整 | 3.15.7.0 |
| 3.15.6.1 | 大功能新增/移除 | **3.16.0.0** |
| 3.16.0.0 | 修复/优化 | **3.16.0.1** |
| 3.16.0.1 | 修复/优化 | **3.16.0.2** |
| 3.16.0.0 | 小功能 / 大功能调整 | 3.16.1.0 |
| 3.16.0.0 | 大功能新增/移除 | 3.17.0.0 |
| 3.16.x.x | 完全重构 | 4.0.0.0 |

版本规则与工具链迁移属于发布基础设施维护，按 **d** 递增：

```text
3.15.5.0 -> 3.15.5.1
```

顶栏实时占用率等新增小功能，按 **c** 递增：

```text
3.15.5.1 -> 3.15.6.0
```

多人农场可选性修复 + 正式版收尾，按 **d** 递增：

```text
3.15.6.0 -> 3.15.6.1
```

基岩版版本化刷怪机制 + Java 3D 群系农场采样属于大功能新增，按 **b** 递增：

```text
3.15.6.1 -> 3.16.0.0
```

GPU 环形采样直算属于性能优化，按 **d** 递增：

```text
3.16.0.0 -> 3.16.0.1
```

Java/Bedrock 打包字瓦片集成为性能优化，按 **d** 递增：

```text
3.16.0.1 -> 3.16.0.2
```

## 4. 唯一来源与同步点

唯一来源：

```text
src/platform/windows/app.rc  #define APP_VERSION "a.b.c.d"
```

发布前必须一致：

- `CMakeLists.txt` → `project(... VERSION a.b.c.d)`
- `src/app/main.cpp` → `kVersion = "va.b.c.d"`、`setApplicationVersion("a.b.c.d")`
- `src/gui/mainwindow/MainWindow.cpp` → `kAppVersion = "va.b.c.d"`
- `packaging/windows/install.nsi` → `APP_VERSION`、`VIProductVersion`
- `scripts/release/package_release.ps1` / `build_installer.ps1` / `build_setup_release.ps1` 默认 `-Version`
- Release 资产名、notes 文件名、Git tag、`version-beta.json`/`version.json`
- README 三语版本状态

校验命令：

```bat
py -3 scripts\qa\audit_corruption.py
powershell -ExecutionPolicy Bypass -File scripts\release\verify_package_content.ps1
```

## 5. 发布命名

```text
v3.15.6.1
SlimeFinder-3.15.6.1-Setup.exe
SHA256SUMS-3.15.6.1.txt
docs/release_notes/v3.15.6.1.md
```

Git tag 与 `version` 清单字段均为四段；Wiki 排序按数字分段，兼容历史三段版本。

## 6. 更新器兼容

`UpdateDialog::versionNewer` 将版本按 `.` 分段、缺段补 0，因此：

```text
3.15.6.1 > 3.15.5   （旧客户端可识别）
3.15.10.0 > 3.15.9.9
```

旧三段版本仍可读取四段清单；发布后需至少做一次旧版本升级比较验证。
