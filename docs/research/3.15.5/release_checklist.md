# 3.15.5 稳定版发布清单审计（README / 版本元数据 / 已知限制 / 文档要求）

> **版本规则已迁移到四段式 `a.b.c.d`**，本文件中的 `X.Y.Z` / `3.15.5` / `3.15.5.0`
> 为 3.15.5 历史审计记录；当前和以后发布以 [`docs/versioning.md`](../../versioning.md) 为准。

> 审计基线：`compat-audit-3155` @ `cd5aae7`（3.15.5 开发分支起点）。
> 本任务**只做审计、补文档与静态校验**：不修改发布版本号、不改 `version.json` / `version-beta.json`、
> 不打 tag、不打包、不发布。稳定版发布动作由发布负责人在合并后按 `docs/release_process_decision.md` 执行。

## 0. 结论摘要

| 项目 | 状态 |
|---|---|
| 版本号单一来源 | `src/platform/windows/app.rc` 的 `APP_VERSION`；audit_corruption 已按此推导并交叉校验主要字面量 |
| 版本字面量一致（CMake/main/MainWindow/NSIS/发布脚本默认值） | 通过（3.15.5），已纳入新增静态校验脚本 |
| README 三语版本声明（正式版/测试版/开发中） | 与 `version.json`(3.13.18) / `version-beta.json`(3.15.4) 一致；已纳入静态校验 |
| README「版本号统一四段」 | **过期**（当前为三段 `X.Y.Z`）→ 本次已修正三语 README |
| README「已知限制」章节 | 原缺失 → 本次已新增三语同步章节（含无签名/平台/诊断语言/卸载删数据/GPU 可选） |
| 发布说明固定段落要求 | 原无强制；本次新增静态校验：`docs/release_notes/vX.Y.Z.md` 必须含 `本版重点/验证/兼容性/已知限制/安装包` |
| exe VERSIONINFO 字符串 | `FileVersion/ProductVersion=3.15.5`（构建产物实测） |
| exe VERSIONINFO 固定数字段 | `FILEVERSION/PRODUCTVERSION=3,13,17,0` **未随版本更新**（3.13.17 起一直如此）→ 发布前需决策/修复；新增静态校验 WARN |
| Setup.exe 版本属性 | `install.nsi` 无 `VIProductVersion` → Setup.exe 文件属性无版本；「应用和功能」显示注册表 DisplayVersion 不受影响；建议正式版前补 |
| GITHUB_PUBLISH_GUIDE 发版命令 | 原为旧四段版本/旧脚本路径且直接 `package_release + build_installer`（会打出带 config.json 的 Setup）→ 本次已更新为当前工具链与 `build_setup_release.ps1` |
| release_process_decision 版本位置清单 | 原路径过期（`src/main.cpp`、`src/app.rc`）→ 本次已更新，并补静态校验/升级/安装文档引用 |
| 稳定版升级兼容文档 | 新增 `docs/research/3.15.5/upgrade_compat.md`（3.13.18 → 3.15.5） |
| 安装/升级验证文档 | 新增 `docs/research/3.15.5/install_readiness.md`（静态审计 + 干净机/管理员命令矩阵） |
| Wiki 当前正式版声明 | Home / Getting-Started 仍写 v3.13.18（发布前正确）；**稳定版发布后必须同步**（清单见 §5） |

## 1. 版本元数据：唯一来源与同步点

**唯一来源**：`src/platform/windows/app.rc`

```c
#define APP_VERSION "3.15.5.0"   // 4 段式；发布版本 = 去掉最后一段 = 3.15.5
FILEVERSION 3,13,17,0            // ← 固定数字段，当前未同步（见 §3 缺口 G1）
PRODUCTVERSION 3,13,17,0
...
VALUE "FileVersion",      "3.15.5"
VALUE "ProductVersion",   "3.15.5"
```

发布前必须同步的版本出现点（新增 `scripts/release/verify_package_content.ps1` 逐项断言）：

| 文件 | 字段 |
|---|---|
| `src/platform/windows/app.rc` | `APP_VERSION`（唯一来源；固定数字段见 G1） |
| `CMakeLists.txt` | `project(SlimeFinder VERSION ...)` |
| `src/app/main.cpp` | `kVersion`、`QApplication::setApplicationVersion` |
| `src/gui/mainwindow/MainWindow.cpp` | `kAppVersion`（窗口标题/反馈栏/升级清单共用） |
| `packaging/windows/install.nsi` | `!define APP_VERSION`（Setup 文件名/注册表 DisplayVersion） |
| `scripts/release/package_release.ps1` / `build_installer.ps1` / `build_setup_release.ps1` | `param([string]$Version=...)` 默认值 |
| `README.md` / `README.en.md` / `README.zh-TW.md` | 开发中版本声明（`vX.Y.Z` 必须出现） |
| `version.json` / `version-beta.json` | **发布后才更新**（stable/beta 通道清单），本分支保持 3.13.18 / 3.15.4 |

校验命令（任意会话、无需提权）：

```powershell
powershell -ExecutionPolicy Bypass -File scripts\release\verify_package_content.ps1
# 或全量发布门禁（第 9 步会调用它）
powershell -ExecutionPolicy Bypass -File scripts\release\verify_release.ps1
```

当前结果（未打包模式）：`total=69 pass=61 warn=6 fail=0 skip=2`，WARN = §3 的已知待办（含 3.15.5
release notes 尚未编写、以及 5 项安装器/版本元数据观察项）。

## 2. README 审计

本次核对三语 README（`README.md` / `README.en.md` / `README.zh-TW.md`）：

- **版本声明一致**：正式版 v3.13.18、测试版 v3.15.4（Pre-release）、v3.15.5 开发中；
  静态校验会把它与 `version.json` / `version-beta.json` 对照，防止发版后 README 未更新。
- **更新方式声明一致**：v3.12.3 起只提示、不自动下载/安装；只发 Setup、核对 SHA256 —— 与
  `docs/release_process_decision.md` / `GITHUB_PUBLISH_GUIDE.md` 一致。
- **已修正**：三语 README「版本号统一四段」→ 改为「以 app.rc `APP_VERSION` 为唯一来源（当前三段 X.Y.Z）」。
- **已新增**：三语「已知限制 / Known limitations」章节（见 §4）。
- 其它：下载/渠道表、系统要求、构建命令、许可证与 NOTICE 均未见与 3.15.5 冲突的表述；
  Wiki 链接为 GitHub wiki 绝对地址（发布后由 `gen_version_index.py + publish_wiki.ps1` 维护）。

## 3. 缺口与处置

| # | 缺口 | 影响 | 处置 |
|---|---|---|---|
| G1 | `app.rc` 的 `FILEVERSION/PRODUCTVERSION` 固定数字段仍是 `3,13,17,0`（自 3.13.17 起未随版本 bump；StringFileInfo 是正确的 3.15.5） | 读固定版本的工具（安装器/更新器/杀软启发式）看到旧版本；Explorer 属性页读 StringFileInfo 正常 | **需发布负责人决策**：正式版前把两行改为 `3,15,5,0`（本任务按「不改版本号」约束未改动）；新增静态校验以 WARN 提示，`-Strict` 下失败 |
| G2 | `install.nsi` 无 `VIProductVersion` → Setup.exe 无文件版本属性 | 部分资产核对/安全软件提示缺少版本信息；应用和功能显示正常 | 建议正式版前补 `VIProductVersion "${APP_VERSION}.0"` / `VIFileVersion` / `VIProductVersion`（NSIS 语法按 4 段）；静态校验 WARN |
| G3 | 旧 `GITHUB_PUBLISH_GUIDE.md` 发版命令直接 `package_release + build_installer`，且脚本/路径为旧四段版本 | 若照旧文档操作，会打出 payload 含 `config.json` 的 Setup（`/UPDATE=1` 也会覆盖用户设置） | **已修复文档**；并在 `build_installer.ps1` 加硬闸拒绝 payload 含 `config.json`、缺失运行时/资产文件。权威流程以 `release_process_decision.md` 为准 |
| G4 | 发布说明没有强制段落模板 / 3.15.5 release notes 尚未编写 | 稳定版说明可能漏「已知限制 / 兼容性 / 安装包校验」 | 新增静态校验：文件存在时必须含 5 个规定段落；缺失 `docs/release_notes/v3.15.5.md` 当前仅 WARN，发布前必须补 |
| G5 | `verify_release.ps1` 头部注释/参考数量过期（“111 items”、GPU density kernel 停用说明） | 误导发布操作者 | **已修复**注释；新增第 9 步静态包内容校验 |
| G6 | Wiki Home / Getting-Started 的「当前正式版 v3.13.18」 | 发布后若不更新会显示旧正式版 | 发布清单 §5 强制项（Release 后更新 Wiki） |
| G7 | `docs/wiki/Compatibility.md` 未提及 3.13.18→3.15.5 升级注意点（环形半径固定、密度算法移除） | 升级用户困惑 | 已在该页补「从 3.13.18 升级」小节，指向升级兼容文档 |
| G8 | `version.json` / `version-beta.json` 的 `assets` 大小与 SHA256 依赖实际 Release | 本地/清单不一致会导致更新提示校验失败 | 发布后由 `gen_version_manifest.py` 自动生成；本分支不修改 |

## 4. 已知限制要求（稳定版必须声明）

README 已新增三语「已知限制」章节，内容为**跨版本稳定的用户可见限制**：

1. 仅 Windows 10 1809+ / 11 x64（无 mac/Linux 官方包；32 位/ARM64 非官方）；
2. 安装包无代码签名（SmartScreen/杀软提示，核对 SHA256）；
3. 内部诊断/日志文本按设计为简体中文（界面支持三语）；
4. 卸载会删除安装目录内容（config/cache/logs 在目录内，需先备份）；
5. GPU 为可选加速（无 OpenCL 驱动回退 CPU；超大范围搜索仍可能较慢/依赖缓存）。

**发布说明（docs/release_notes/vX.Y.Z.md）另需列出本版特定限制**。3.15.5 编写时至少覆盖：

- 无代码签名；
- `模拟上界` 等预测/统计口径仍为工程参考而非严格数学上界（以本版实现为准）；
- core 内部错误字符串未做 i18n（按项目决定：内部诊断简中）；
- 安装包无签名、手动覆盖安装会重置 config（引导使用程序内更新）；
- 若 FastFullMap/GPU 精修等能力在 3.15.5 最终合并后仍有档位限制，按实际状态如实写明。

## 5. 稳定版发布文档清单（发布日必须全部完成）

### 5.1 源码/元数据

- [ ] `src/platform/windows/app.rc`：`APP_VERSION`、`FILEVERSION/PRODUCTVERSION`、StringFileInfo 全部 = 发布版本（G1）；
- [ ] CMake/main/MainWindow/install.nsi/三个发布脚本默认 `-Version` = 发布版本；
- [ ] README 三语版本声明更新（正式版 = 新版本；测试版指向当时最新 beta 或“无”）；
- [ ] `docs/release_notes/vX.Y.Z.md`：含 `本版重点 / 验证 / 兼容性 / 已知限制 / 安装包（文件、大小、SHA256、同页校验文件）`；
- [ ] `version.json` / `version-beta.json`：**Release 资产上传成功之后**再更新并推送（顺序见 release_process_decision §5）；
- [ ] `scripts/release/verify_package_content.ps1 -Strict` 全 PASS（WARN 清零，除非已记录并接受）。

### 5.2 构建与验证证据

- [ ] `cmd /c scripts\build\build_repo.cmd` 干净全量构建通过；
- [ ] `build\slime_tests.exe --unit` 全部通过；
- [ ] `py -3 tests\reference\verify_against_reference.py` 全通过；
- [ ] `py -3 scripts\qa\audit_corruption.py` CLEAN；
- [ ] `py -3 scripts\qa\check_ui_text.py` 通过（三语 key/占位符/无 CJK 残留）；
- [ ] `scripts\qa\gui_selftest.ps1`（GPU 关 + 开）exit 0 / `[UI315] ALL PASS`；
- [ ] 3.13.18→3.15.5 升级兼容结论：`docs/research/3.15.5/upgrade_compat.md`（配置/缓存问卷）；
- [ ] 安装/升级风险与干净机矩阵：`docs/research/3.15.5/install_readiness.md`（本版已给出待执行矩阵，
      发布前需在干净 VM/管理员会话按矩阵执行并留证据）。

### 5.3 打包与 Release

- [ ] `powershell -ExecutionPolicy Bypass -File scripts\release\build_setup_release.ps1 -Version X.Y.Z`
      （只出 Setup + SHA256SUMS；**不要**单独跑 `build_installer.ps1`）；
- [ ] `powershell -ExecutionPolicy Bypass -File scripts\release\verify_package_content.ps1 -PayloadDir dist\SlimeFinder -SetupPath dist\SlimeFinder-X.Y.Z-Setup.exe -Strict`；
- [ ] Setup 在干净 Windows 10/11 VM 安装、启动、卸载各一次（矩阵 §5 in install_readiness）；
- [ ] Release 资产只含 `SlimeFinder-X.Y.Z-Setup.exe` + `SHA256SUMS-X.Y.Z.txt`；正式版不勾 Pre-release；
- [ ] Release notes 使用 `docs/release_notes/vX.Y.Z.md`。

### 5.4 发布后

- [ ] `version-beta.json` / `version.json` 清单指向正确 tag/资产大小（先资产后清单）；
- [ ] `py -3 scripts/release/gen_version_index.py` + `publish_wiki.ps1`；
- [ ] Wiki 同步：`Version-Index`、`Home`、`Getting-Started`（当前正式版）、`Updates` 页面；
- [ ] `docs/wiki/Compatibility.md` 支持范围/运行库声明与本版一致；
- [ ] 工作区干净、`git status --porcelain` 为空、本地 HEAD == origin/main。

## 6. 本次已执行的验证（3.15.5 开发分支）

| 项目 | 结果 | 证据 |
|---|---|---|
| 增量全量构建（Release Ninja） | 成功（`cmake --build build`） | 构建输出 129/129 目标 |
| `slime_tests.exe --unit` | 通过（含新增缓存损坏诊断断言） | `build/unit_final.log` 末尾「单元测试全部通过 ✔」 |
| GUI 自检（offscreen，GPU 关） | exit 0 + `[UI315] ALL PASS`（含新增 3.13.18 旧 config 兼容断言块） | `build/final_selftest_off/gui_selftest_gpu_off*.log` |
| GUI 自检（offscreen，GPU 开） | exit 0 + `[UI315] ALL PASS` | `build/final_selftest_on/gui_selftest_gpu_on*.log` |
| `scripts/release/verify_package_content.ps1` | PASS（69 项：61 pass / 6 warn / 0 fail / 2 skip，未打包模式） | `build/package_content_final.log` |
| `check_ui_text.py` | 通过：1545 keys × 3 语言、1250 个引用 key 存在、帮助资源齐全 | 控制台输出 |
| `audit_corruption.py` | CLEAN：490 个文件无编码/常量损坏；版本字面量 3.15.5 一致 | `build/audit_corruption_final.log` |

> 发布日仍需在冻结树/干净 VM 上重跑全量 `verify_release.ps1` 与安装矩阵；本分支验证只证明
> 「当前改动未破坏构建/单测/GUI 自检/静态校验」，不代表已打包或已做安装实测。
