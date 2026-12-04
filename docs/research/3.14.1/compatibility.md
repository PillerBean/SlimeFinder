# 3.14.1 Windows 兼容性评估

日期：2026-12-04
目标：评估当前 x64 构建在 Windows 10/11 及更低 Windows 上的兼容性，给出支持边界与待办。
测试机：Windows 11 企业版 10.0.26300，AMD Ryzen 5 5600，RX 6750 GRE 10GB。
**本轮没有 Win7/8.1/旧 Win10 虚拟机，所以低版本结论来自 Qt/工具链的官方支持范围与 PE 依赖分析，不是逐版本实测。**

## 1. 结论

| 系统 | 结论 | 原因 |
|---|---|---|
| Windows 11 x64 | 支持（本机已运行） | Qt 6.11 官方支持 |
| Windows 10 1809+ x64 | 支持；建议主力基线 | Qt 6.11 官方最低 Windows 10 1809 |
| Windows 10 < 1809 | 不支持/不保证 | Qt 6 官方不支持；Qt 已移除 pre-Win10 兼容代码 |
| Windows 8.1 / 8 / 7 | 不支持 | Qt 6 不再支持 Win7/8/8.1 |
| Windows 10/11 32 位 | 不支持 | 本构建仅 x64；Qt6 也不再支持 32 位 Windows |
| Windows 11 ARM64 | 非官方 | 本包 x64，依赖 x64 仿真；OpenCL/GPU 行为未验证 |
| Windows Server 2019/2022 | 未验证 | Qt 官方支持列表未列；不承诺 |

因此“更低的 Windows”最多只能到 **Windows 10 1809 x64**；Win7/8.1 需要另做 Qt5 版本，不能靠当前包兼容。

## 2. 依赖分析

`build\SlimeFinder.exe` 的直接导入（dumpbin）：

```text
Qt6Widgets.dll Qt6Network.dll Qt6Gui.dll Qt6Core.dll
MSVCP140.dll VCRUNTIME140.dll VCRUNTIME140_1.dll VCOMP140.DLL
dbghelp.dll dwmapi.dll WINMM.dll VERSION.dll KERNEL32/ADVAPI32/SHELL32
api-ms-win-crt-*（Windows 10 自带 UCRT）
```

Qt6 DLL 和平台插件由 `windeployqt` 随包部署；OpenCL 是运行时动态加载，失败自动 CPU。

**VC++ 运行库缺口（已修复打包脚本）：**

- 3.13.18/3.14.0 安装包使用 `windeployqt --no-compiler-runtime`，且没有附带 VC++ 运行库；
- 干净 Windows 10 若未安装 **Microsoft Visual C++ 2015-2022 Redistributable x64**，
  exe 会因缺少 `MSVCP140.dll/VCRUNTIME140*.dll/VCOMP140.dll` 无法启动；
- 3.14.1 起 `package_release.ps1` 把上述运行库 app-local 复制进包，安装不再要求系统 VC++ redist；
- 实测打包日志：`MSVC runtime DLLs: 10/10`，dist 内已包含
  `msvcp140*.dll / vcruntime140*.dll / concrt140.dll / vcomp140.dll`。

## 3. 其他兼容项

- **CPU**：x64 + SSE2 基线；AVX2 只在 FastMatch/FastMt/FastJava 单独编译单元，
  运行时 `cpuHasAvx2` 把关，无 AVX2 走 SSE2，不要求新 CPU。
- **GPU**：OpenCL 1.2 动态加载；无驱动/无 GPU 自动回退 CPU。旧 Windows 10 驱动是否可用取决于显卡厂商。
- **DPI/暗色标题**：`DwmSetWindowAttribute` 失败只影响标题栏暗色，不阻止启动。
- **Qt / OpenGL**：包内带 `opengl32sw.dll` 和 `D3Dcompiler_47.dll`，Qt6 仍以 Win10 为最低平台。
- **VC++ UCRT**：Windows 10 自带 UCRT；Win7 即使补 UCRT 也仍不满足 Qt6 的平台要求。

## 4. 建议

1. 官方支持基线写死：**Windows 10 1809+ x64 / Windows 11 x64**，不要宣传 Win7/8.1。
2. 发布前在 Win10 1809、21H2、22H2、Win11 各做一次启动 + GPU/CPU 搜索冒烟；
3. 3.14.1 起用带 app-local VC++ runtime 的安装包；
4. 如需真正支持 Win7/8.1：单独维护 Qt5 分支，当前 Qt6 代码不能直接降级；
5. 可选：启动时检测 `QOperatingSystemVersion < Windows10_1809` 并提示不支持（Qt6 本身可能已无法启动，价值有限）。

## 5. 证据

- Qt 6.11 官方支持矩阵：https://doc.qt.io/qt-6.11/windows.html （Windows 10 1809+ x86_64；Windows on ARM 为 ARM64）
- 本机 PE 依赖：`dumpbin /imports build\SlimeFinder.exe`
- 3.13.18/3.14.0 包内无 `*140*.dll`；3.14.1 打包脚本新增 app-local runtime 复制。
- 本机 OS：Windows 11 10.0.26300；未在旧版 Windows 实机运行。
