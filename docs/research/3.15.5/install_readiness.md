# 3.15.5 安装/发布内容预审计（静态，无管理员权限）

> 审计基线：`compat-audit-3155` @ `cd5aae7`（3.15.5 开发分支）。
> 约束：本任务**没有打包、没有运行安装器**（当前会话不能提权、任务书明确禁止 packaging）。
> 因此本文件是**静态审计 + 可执行的静态校验脚本 + 后续手动验证矩阵**，不是安装实测报告。
> 覆盖：`packaging/windows/install.nsi`、`scripts/release/{package_release,build_installer,build_setup_release,verify_release}.ps1`、
> 运行期文件依赖（源码证据）。

## 0. 结论摘要

| 项目 | 结论 | 级别 |
|---|---|---|
| 安装器 OS/架构门槛 | 已实现：x64 only、Windows 10 1809（build 17763）+、安装盘 ≥300 MB；失败退出码 2/3/4 | 通过 |
| 管理员/全机器安装 | `RequestExecutionLevel admin`、`$PROGRAMFILES64`、HKLM（显式 64 位注册表视图）、所有用户开始菜单 | 通过 |
| 应用内自动更新路径 | 程序以 `/UPDATE=1` 启动 Setup 并 200ms 后退出 ⇒ 保留 config/cache，但存在「应用尚未完全退出、文件被占用」竞态 | 风险 |
| 手动/全新安装路径 | **会先把旧 `config.json` 改名 `.legacy`，再安装语言默认 config ⇒ 用户设置被重置**（可手工恢复但无 UI 导入） | 高风险（需发布说明） |
| 卸载 | 删除整目录（含用户 config/cache/logs）+ 注册表项；额外删除 `HKLM\Software\Classes\.cache`（安装器从未创建） | 风险 |
| 应用本地 VC++ 运行时 | `package_release.ps1` 从 `VCToolsRedistDir`/`System32` 复制 10 个 DLL；`vcomp140.dll` 因 OpenMP 必需；缺文件只 Warning，仍会打出 Setup | 风险（干净机） |
| Qt 运行时/插件 | windeployqt + 显式补 `qwindows/qoffscreen/qminimal`；自检依赖 offscreen/minimal | 通过（需干净机实测） |
| OpenCL | 不随包（运行期动态加载系统 `OpenCL.dll`；无驱动自动回退 CPU） | 设计如此 |
| i18n/帮助/默认 config | 源仓库 `assets/i18n/*.json`、`assets/help/*.html`、`config.{zh,zh-TW,en}.json` 已打包 | 通过 |
| **随包基岩全图预筛种子表** | **原 `package_release.ps1` 未复制 `assets/prescan/bedrock_fullmap.seeds`（运行期读取），本次已补** | 已修复 |
| 打包残留（config/cache/logs/状态文件） | 原脚本清理 logs/crashes/cache/`*.slimecache`/`*.log` 等，但漏 `gpu_session.flag`、`timing_*.tsv`、`*.legacy`、`prescan_cache/`、`selftest_logs/`；本次已补 | 已修复 |
| Setup 版本元数据 | `install.nsi APP_VERSION` 与构建版本一致；但 **Setup.exe 无 `VIProductVersion`**、exe 的 `FILEVERSION/PRODUCTVERSION` 固定值仍为 3.13.17.0 | 风险（元数据） |
| 卸载升级残留 | `File /r` 只覆盖/新增，旧版本删除的文件会残留（无清理步骤） | 风险（低） |
| 代码签名 | 无签名（已知限制）；SmartScreen/杀软误报需在发布说明声明 | 已知限制 |
| 静态校验 | 新增 `scripts/release/verify_package_content.ps1`，并接入 `verify_release.ps1` 第 9 步；`build_installer.ps1` 增加 payload 缺失/`config.json` 硬闸 | 通过 |

## 1. 发布产物链路

```text
build/                      (Release 构建：SlimeFinder.exe + 5 个工具 exe)
   │ package_release.ps1
   ▼
dist/SlimeFinder/           (payload: exe + windeployqt Qt + app-local VC++ + assets/i18n|help|prescan
   │                         + config.{zh,zh-TW,en}.json + build_date.txt；不含 config.json/缓存/日志)
   │ build_setup_release.ps1  (先删 payload 的 config.json，再调用 build_installer.ps1)
   ▼
dist/SlimeFinder-3.15.5-Setup.exe   (NSIS，x64 安装器，admin，压缩 payload)
dist/SHA256SUMS-3.15.5.txt
```

- **正确入口**：`build_setup_release.ps1`（会先删除 `dist/SlimeFinder/config.json`，保证 `/UPDATE=1`
  更新不覆盖用户设置）。`package_release.ps1` 生成的便携 zip 里仍带默认 `config.json`（供解压即用），
  但 Release 只发 Setup（`docs/release_process_decision.md` §4）。
- **风险**：若绕过 `build_setup_release.ps1` 直接跑 `build_installer.ps1`（payload 里还有 `config.json`），
  Setup 在 `/UPDATE=1` 时也会把默认 config 覆盖用户设置。本次已在 `build_installer.ps1` 加硬闸拒绝
  payload 含 `config.json`，并新增 payload 必需文件校验。

## 2. 运行期文件依赖（源码证据）

| 运行期路径 | 读取点 | 是否随包 | 说明 |
|---|---|---|---|
| `assets/i18n/zh-CN.json`、`zh-TW.json`、`en-US.json` | `i18n/UiText.cpp` | 是 | 缺语言包会回退/空文案 |
| `assets/i18n/legacy-zh-en.json` | `i18n/UiStrings.cpp` | 是（打包 `*.json` 全复制） | 旧 key 兼容表，可缺省但会降低旧命令兼容 |
| `assets/help/tutorial-{zh-CN,zh-TW,en-US}.html` | `gui/dialogs/HelpDialog.cpp` | 是 | F1 帮助正文外置 |
| `assets/prescan/bedrock_fullmap.seeds` | `gui/mainwindow/MainWindowRingMap.inc` | **原缺失→已补** | 基岩版种子无关全图预筛表（约 48 KB），命中可免整图扫描；缺失只降速不报错 |
| `config.{zh,zh-TW,en}.json` | `install.nsi` 首次安装时复制为 `config.json` | 是 | 安装语言 = 首次启动语言；`/UPDATE=1` 不动 |
| `config.json` | 全部设置/GPU/窗口/日志/`cacheDownload` | 运行时生成 | **不得随 Setup payload** |
| `build_date.txt` | `MainWindowSettingsUi.inc` 更新提醒 | 是 | ISO 日期，缺失回退编译期默认 |
| `cache/index.json` + `cache/local|downloaded/*.slmz` | `cache/CacheStore` | 用户/下载生成 | 安装器不携带，升级保留（卸载删目录） |
| `logs/`、`crashes/`、`cache/`、`prescan_cache/`、`timing_*.tsv`、`gpu_session.flag` | 运行时 | 否 | 打包必须清理（静态校验会 FAIL） |

## 3. install.nsi 静态审计明细

### 3.1 已具备的门槛/行为（校验脚本逐条断言）

- `Unicode true`（UTF-16LE + BOM，`audit_corruption.py` 对 nsi 做 UTF-16 白名单）、MUI2 五页 + 卸载两页、
  简中/繁中/英文语言表。
- `.onInit` 环境门槛：`${RunningX64}`（失败退出码 2）、`${AtLeastWin10}` + `CurrentBuildNumber >= 17763`
  （失败 3）、`${DriveSpace}` 安装盘 ≥ `MIN_DISK_MB=300`（失败 4）；目录页选完路径后在安装 Section 再查一次。
  静默安装同样退出（MessageBox `/SD IDOK` 不弹窗但 `Quit` 生效）。
- 全机器安装：`RequestExecutionLevel admin`、`InstallDir $PROGRAMFILES64\SlimeFinder`、
  `SetShellVarContext all`（开始菜单/公共桌面）、`SetRegView 64` 安装与卸载各一次。
- 卸载信息：`WriteUninstaller`、`UNINST_KEY`、DisplayName/DisplayVersion/Publisher/DisplayIcon/
  InstallLocation/UninstallString/QuietUninstallString/NoModify/NoRepair/EstimatedSize；
  卸载时删除快捷方式、`HKLM\Software\SlimeFinder`、卸载键。
- 升级/语言：`GetOptions "/UPDATE="`；非 `/UPDATE=1` 时旧 `config.json`→`.legacy`、
  `slime_cache.slimecache`/`slime_cache.cache`→`.legacy`，然后按 `$LANGUAGE` 把 `config.{zh,zh-TW,en}.json`
  复制为 `config.json` 并删除三份模板。
- Setup 文件名：`OutFile "..\..\dist\SlimeFinder-${APP_VERSION}-Setup.exe"`。

### 3.2 风险点（本次只记录，不做不可验证的安装器改动）

1. **手动覆盖安装重置设置（高）**：不带 `/UPDATE=1` 的 Setup 会重命名旧 config 并用语言默认 config 替代。
   程序内「检查更新」走 `/UPDATE=1`；用户从 GitHub 手动下载 Setup 双击安装则丢失设置（旧值保留在
   `config.json.legacy`，但程序没有 config 导入 UI，只能手工改名恢复）。→ 发布说明必须显著提示
   「优先使用程序内更新」；可后续给安装器加「检测到已安装则默认按更新处理」的页面。
2. **更新竞态（中）**：`UpdateDialog::startInstallerAndQuit()` 启动 Setup 后仅 200ms 就 `quit()`，
   安装器可能先于进程完全退出开始覆盖 `SlimeFinder.exe`/DLL → NSIS 报「文件被占用」，
   用户点「忽略」可留下新旧混合文件。→ 干净机矩阵需覆盖「程序运行中/刚退出时更新」；
   后续可让安装器检测运行实例（或延长退出延迟/由安装器等待）。
3. **卸载删除整目录（中）**：`RMDir /r "$INSTDIR"` 连同用户 config/cache/logs 一起删除（安装器头注释
   声明这是设计），若用户把安装目录选到其它软件共用目录会误删。→ 发布说明写明；可后续改为只删已知文件。
4. **卸载删除 `.cache` 文件关联（中低）**：卸载段 `DeleteRegKey HKLM "Software\Classes\.cache"` /
   `"Software\Classes\SlimeFinder.CacheFile"`，但安装段从未创建它们。`.cache` 是通用扩展名，
   其它软件可能注册过 → 卸载此程序会误删他人关联。→ 建议确认历史上是否创建过，否则移除这两行。
5. **旧文件残留（低）**：`File /r` 不会删除新版已移除的文件（旧工具 exe、旧 Qt 插件/DLL）。
   同目录升级若跨 Qt 版本，残留 DLL 可能造成加载冲突。→ 升级矩阵加「先装 3.13.18 再覆盖升级」检查；
   可后续在安装器加 known-stale-file 清理列表。
6. **Setup/exe 版本元数据（低）**：`install.nsi` 无 `VIProductVersion`（Setup.exe 版本属性为空；
   「应用和功能」显示的是注册表 DisplayVersion，不受影响）；`src/platform/windows/app.rc` 的
   `FILEVERSION/PRODUCTVERSION` 固定值仍为 `3,13,17,0`（StringFileInfo 为 3.15.5）。
   部分工具（安装器/更新器/杀软启发式）会读固定版本 → 建议正式发版时一起 bump（静态校验以 WARN 提示）。
7. **VC++ 运行时缺文件只 Warning（中，干净机）**：`package_release.ps1` 复制 10 个 MSVC DLL，
   任一缺失只打印 Warning 仍继续打包；干净 Windows 10（未装 VC++ 2015-2022 Redistributable）会启动失败。
   `vcomp140.dll`（OpenMP 动态运行库）是必需项。→ 本次新静态校验把必需子集（含 vcomp140）列为 FAIL；
   手动矩阵必须在「未装 VC++ Redistributable 的干净 VM」验证。
8. **OpenCL 不随包（可接受）**：`ClApi.cpp` 只从系统目录动态加载 `OpenCL.dll`；无驱动时 GPU 探测失败
   → 回退 CPU，不崩溃。矩阵需覆盖「无 OpenCL 驱动的干净 Win10」。
9. **代码签名（已知限制）**：无签名 → SmartScreen 提示/杀软误报；发布说明/README 已声明，安装矩阵需记录
   SmartScreen 实际提示与绕过步骤（仅用于验证，不建议引导用户关闭防护）。
10. **i18n/帮助/预筛表缺失（已由校验脚本覆盖）**：`packaging` 复制源在仓库；静态校验会检查 3 语言 JSON、
    3 份帮助 HTML、`bedrock_fullmap.seeds`、`config.*.json` 是否齐全。
11. **`EstimatedSize` 依赖 ${GetSize}**：返回 KB 后 `IntFmt "0x%08X"` 写入 DWORD，单位是 KB（Windows 约定），
    仅显示用途，无功能风险。
12. **安装包未内置 VC++ Redistributable 安装器**：只有 app-local DLL（这是设计选择：免管理员安装 VC++，
    但要求这些 DLL 与构建工具链同版本，见 7）。

## 4. 本次代码/脚本改动（预防性）

| 文件 | 改动 | 目的 |
|---|---|---|
| `scripts/release/verify_package_content.ps1`（新增） | 静态校验版本元数据一致性、install.nsi 门槛、payload 必需文件/运行时/插件/i18n/帮助/预筛表、禁止残留、Setup 名称/大小/版本；`-Strict` 把 WARN 当 FAIL；**不执行安装器、不打包、不需提权** | 把上述审计变成可重复执行的发布闸门 |
| `scripts/release/verify_release.ps1` | 新增第 9 步调用上述脚本；修正过时的密度引擎注释与 reference 数量说明 | 发布验证一键覆盖安装内容 |
| `scripts/release/package_release.ps1` | ① 打包 `assets/prescan/*.seeds`（运行期需要，原来漏发）；② 清理新增 `prescan_cache/`、`selftest_logs/`、`gpu_session.flag`、`timing_*.tsv`、`*.legacy` | 修 payload 缺文件 + 防运行时残留进安装包 |
| `scripts/release/build_installer.ps1` | 打包前硬校验：payload 必须齐全（Qt/VC++/插件/i18n/help/prescan/config.*/build_date），且**拒绝** payload 含 `config.json` | 防止直接跑 build_installer 打出「更新会重置设置」的 Setup |

## 5. 后续手动验证矩阵（干净 VM / 管理员，**本任务未执行**）

> 说明：以下命令在待测 VM 的**管理员 PowerShell**（或普通用户配合 UAC）执行；`$Setup` 指
> `SlimeFinder-3.15.5-Setup.exe`，`$SHA` 指同页 `SHA256SUMS-3.15.5.txt`。先做快照，便于回滚重测。
> 不需要提权的检查（哈希/文件清单/版本信息/静态脚本）可在任意会话跑；安装/卸载相关步骤需要管理员。

### 5.1 环境矩阵（建议 VM 快照）

| # | 环境 | 目的 |
|---|---|---|
| M1 | Windows 10 21H2 x64，**未装** VC++ 2015-2022 Redist，无 OpenCL 驱动 | 干净机启动/CPU 回退/VC++ app-local |
| M2 | Windows 11 x64，装 VC++ Redist，有 GPU/OpenCL 驱动 | 正常机 + GPU 探测 |
| M3 | Windows 10 1809 x64（build 17763，边界） | OS 门槛下界通过 |
| M4 | Windows 10 1803（17763 以下，若可搭） | 应拒绝安装（退出码 3） |
| M5 | 32 位 Windows 10（若可搭） | 应拒绝安装（退出码 2） |
| M6 | 安装盘可用空间 < 300 MB 的虚拟机 | 应拒绝安装（退出码 4） |
| M7 | 已安装 v3.13.18 的 VM，用**手动双击** Setup 覆盖升级 | 验证旧 config 改名 `.legacy` 与重置行为（预期：重置） |
| M8 | 已安装 v3.13.18 的 VM，用**程序内检查更新**（/UPDATE=1）升级 | 验证 config/cache 保留 |
| M9 | M7/M8 之后执行卸载；再全新安装 | 验证卸载残留/注册表清理/重装 |
| M10 | 中文/繁体/英文系统语言各一次安装（或 /LANG=1033 等） | 语言页/首次启动语言/config.<lang> 选择 |
| M11 | 安装到含中文/空格的路径（如 `D:\史莱姆 区块 查找器`） | 非 ASCII 路径 |
| M12 | 安装/更新时 SlimeFinder 正在运行（或刚点退出） | 更新竞态（风险 2） |
| M13 | 卸载前在安装目录放一个用户文件（模拟共用目录） | 验证 `RMDir /r` 破坏性（风险 3） |

### 5.2 通用命令（管理员 PowerShell）

```powershell
# 0) 校验下载文件（任何会话）
Get-FileHash .\SlimeFinder-3.15.5-Setup.exe -Algorithm SHA256
Get-Content .\SHA256SUMS-3.15.5.txt

# 1) 记录环境
[Environment]::OSVersion.Version; (Get-CimInstance Win32_OperatingSystem).OSArchitecture
(Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion').CurrentBuildNumber
Get-Command OpenCL.dll -ErrorAction SilentlyContinue
Test-Path "$env:SystemRoot\System32\vcruntime140.dll"; Test-Path "$env:SystemRoot\System32\vcomp140.dll"
Get-ChildItem C:\Windows\System32\*140*.dll -ErrorAction SilentlyContinue | Select-Object Name

# 2) 交互安装（记录 UI 每页 + 语言页）
Start-Process .\SlimeFinder-3.15.5-Setup.exe -Wait -PassThru | Select-Object ExitCode

# 3) 静默安装（自动化；注意静默安装不弹语言页，按系统语言）
$p = Start-Process .\SlimeFinder-3.15.5-Setup.exe -ArgumentList '/S' -Wait -PassThru
$p.ExitCode   # 成功 0；环境门槛失败 2/3/4

# 4) 安装结果检查
$inst = 'C:\Program Files\SlimeFinder'
Get-ChildItem $inst | Select-Object Name, Length
Test-Path "$inst\config.json"                  # 首次安装应为 True（由 config.<lang>.json 复制）
Test-Path "$inst\platforms\qwindows.dll"
Test-Path "$inst\vcruntime140.dll"; Test-Path "$inst\vcomp140.dll"
Test-Path "$inst\assets\i18n\zh-CN.json"
Test-Path "$inst\assets\help\tutorial-zh-CN.html"
Test-Path "$inst\assets\prescan\bedrock_fullmap.seeds"
Get-ChildItem $inst -Recurse -File | Where-Object { $_.Name -match '\.(log|dmp|slimecache|cache)$' -or $_.Name -in @('gpu_session.flag','timing_samples.tsv','timing_predictions.tsv') }
Get-Content "$inst\config.json"                 # 应为合法 JSON、gpu.enabled=false、version=v3.15.5

# 5) 启动（干净机重点：无 VC++ Redist / 无 OpenCL）
& "$inst\SlimeFinder.exe"
#   观察：能否显示主界面；设置→GPU 状态显示「未启用」；勾选 GPU 后无驱动应显示不可用并回退 CPU
Get-Process SlimeFinder -ErrorAction SilentlyContinue | Stop-Process

# 6) 版本信息/注册表
(Get-Item "$inst\SlimeFinder.exe").VersionInfo | Format-List FileVersion,ProductVersion
reg query 'HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\SlimeFinder' /s
reg query 'HKLM\SOFTWARE\SlimeFinder' /s
#   卸载信息应在 64 位视图（不是 WOW6432Node）；DisplayVersion=3.15.5；EstimatedSize 存在
[Microsoft.Win32.Registry]::LocalMachine.OpenSubKey('SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\SlimeFinder')  # 期望 $null

# 7) 更新（/UPDATE=1）保留设置
#   先改一个设置（例如关日志/改语言）→ config.json 里记录 → 运行：
$p = Start-Process .\SlimeFinder-3.15.5-Setup.exe -ArgumentList '/UPDATE=1','/S' -Wait -PassThru
$p.ExitCode
Select-String "$inst\config.json" -Pattern 'language|cacheMaxMB'   # 应保留用户值

# 8) 卸载（静默）
$uninst = Join-Path $inst 'Uninstall.exe'
Start-Process $uninst -ArgumentList '/S' -Wait -PassThru | Select-Object ExitCode
Test-Path $inst                                   # 期望 False
reg query 'HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\SlimeFinder'  # 期望不存在
reg query 'HKLM\SOFTWARE\SlimeFinder'             # 期望不存在
Test-Path 'HKLM:\SOFTWARE\Classes\.cache'         # 风险 4：观察是否被误删
Test-Path "$env:ProgramData\Microsoft\Windows\Start Menu\Programs\史莱姆区块查找器"
Test-Path "$env:PUBLIC\Desktop\史莱姆区块查找器.lnk"
```

### 5.3 门槛/失败路径命令（预期拒绝安装）

```powershell
# 低版本/32 位/低磁盘：无法在正常机器伪造，需对应 VM 快照；记录退出码与提示语言
$p = Start-Process .\SlimeFinder-3.15.5-Setup.exe -ArgumentList '/S' -Wait -PassThru
$p.ExitCode   # 32 位=2，OS 过低=3，磁盘不足=4
# 低磁盘可用动态挂载小容量 VHD 到安装盘测试（管理员）：
New-VHD -Path D:\tiny.vhdx -SizeBytes 200MB -Dynamic
```

### 5.4 每项通过的判定

- 安装/卸载退出码 0；`Program Files\SlimeFinder` 内容与 §2/§4 清单一致；
- 干净机 M1 启动成功且 GPU 状态明确（未启用/不可用+CPU），无缺失 DLL 弹窗；
- 手动覆盖升级 M7：旧设置被改名 `.legacy`、新 config 为安装语言默认（这是**预期**，发布说明需写明）；
- /UPDATE=1 升级 M8：`config.json` 用户值保留、`cache/` 仍在；
- 卸载后目录/快捷方式/注册表键干净；记录 `.cache` 关联是否被删除（风险 4）；
- 更新竞态 M12：记录是否出现「文件被占用」以及最终文件版本是否一致（`(Get-Item SlimeFinder.exe).VersionInfo`）。

## 6. 静态校验脚本用法与当前结果

```powershell
# 源码级（不需要 dist、不需要打包）
powershell -ExecutionPolicy Bypass -File scripts\release\verify_package_content.ps1

# 打包后（payload + Setup 已存在时追加检查）
powershell -ExecutionPolicy Bypass -File scripts\release\verify_package_content.ps1 `
  -PayloadDir dist\SlimeFinder -SetupPath dist\SlimeFinder-3.15.5-Setup.exe

# 严格模式：WARN 也算失败（正式发布门禁建议使用）
powershell -ExecutionPolicy Bypass -File scripts\release\verify_package_content.ps1 -Strict

# 全量发布验证（含单测/参考/GUI/打包内容静态校验）
powershell -ExecutionPolicy Bypass -File scripts\release\verify_release.ps1
```

本分支当前（未打包）运行结果：

```text
total=69 pass=61 warn=6 fail=0 skip=2 strict=off
STATIC PACKAGE VERIFY OK
```

WARN 项 = 已知且已记录的发布前待办：3.15.5 release notes 尚未编写、app.rc 固定版本号未 bump、
Setup 无 VIProductVersion、卸载段删除 `HKLM\Software\Classes\.cache`、卸载 `RMDir /r` 破坏性、
缺少运行中实例检测。正式发布前应逐条确认（其中版本元数据两条建议直接修复，其余在发布说明/手动矩阵中记录）。

（补上 `-PayloadDir dist\SlimeFinder` 后 payload 相关项从 SKIP 变为 PASS/FAIL；用模拟 payload 自测：
完整 payload 73 pass/0 fail；注入 `config.json` + 一个 `*.log` 后按预期 2 项 FAIL。）

WARN 项 = 已知且已记录的发布前待办：app.rc 固定版本号未 bump、Setup 无 VIProductVersion、卸载段删除
`HKLM\Software\Classes\.cache`、卸载 `RMDir /r` 破坏性、缺少运行中实例检测。正式发布前应逐条确认
（其中版本元数据两条建议直接修复，其余在发布说明/手动矩阵中记录）。
