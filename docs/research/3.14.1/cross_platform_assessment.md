# macOS / Linux 跨系统开发难度评估（3.14.1）

日期：2026-12-04
范围：当前 Windows x64 / Qt 6.11 / MSVC 2022 代码迁移到 Linux、macOS 的可行性、阻塞点与工作量。
**本文是静态评估 + 官方支持矩阵判断；本轮没有 Linux/macOS 实机或 CI。**

## 1. 结论

| 目标 | 难度 | 结论 |
|---|---|---|
| Linux x86_64 / arm64 | 中 | **CPU 核心 + Qt GUI 可移植**，但 ClApi、路径、AVX2/CPU 探测、打包需要改 |
| macOS x86_64 | 中偏高 | Qt 6.11 支持 macOS 13+；路径/打包/VC 无关，OpenCL 可用但不推荐 |
| macOS arm64（Apple Silicon） | 高 | AVX2 内核不可用；OpenCL 已被 Apple 废弃；需 NEON/标量 + CPU 回退或 Metal |
| Windows 10 1809+ / 11 x64 | 现有基线 | Qt 官方支持 |
| Windows 7/8.1 / 32 位 | 不可行 | Qt6 不支持，需 Qt5 另分支 |

Qt 6.11 官方支持矩阵（Windows 10 1809+、macOS 13+、Linux）：
- https://doc.qt.io/qt-6.11/windows.html
- https://doc.qt.io/qt-6.11/supported-platforms.html

## 2. 代码现状

- 23 个文件、约 46 处 `_WIN32`/`Q_OS_WIN`/`_MSC_VER` 分支；
- 唯一的 `src/platform/windows/app.rc`（VERSIONINFO/图标/清单）与 Windows 强绑定；
- 约 1,700 行 AVX2/intrin 代码：
  - `src/core/FastMatch.cpp`（410 行）
  - `src/core/FastMt.cpp`（953 行）
  - `src/core/FastJava.cpp`（326 行）
- `src/gpu/ClApi.cpp`（297 行）只有 Windows 实现；
- `src/gpu/GpuSession.cpp`（1528 行）直接 `#include <windows.h>`；
- 打包只有 NSIS/`app.rc`，没有 macOS 的 `Info.plist`/`macdeployqt`，也没有 Linux desktop/AppImage。

## 3. 主要阻塞点

### 3.1 OpenCL 加载器（阻塞 Linux/macOS 构建）

`ClApi.cpp` 使用 `LoadLibrary/GetProcAddress`、注册表、DriverStore、`GetFileVersionInfo` 等 Windows API。
Linux 需要改为：

- `dlopen("libOpenCL.so.1")` + `dlsym`；
- 可选搜索 `/etc/OpenCL/vendors/*.icd`；
- 找不到时返回不可用，GUI 自动 CPU 回退。

macOS 需要：

- `OpenCL.framework` 的 `OpenCL` 路径（`dlopen` 或直接 framework link）；
- Apple 自 macOS 10.14 起废弃 OpenCL，Apple Silicon 无官方 OpenCL GPU 支持；
- 建议 macOS 直接 **CPU 回退**，或后续单独做 Metal 后端。

### 3.2 CPU AVX2 / intrin

- `FastMatch.cpp`、`FastJava.cpp` 无条件 `<immintrin.h>` / `<intrin.h>`；`FastMt.cpp` 有 `_MSC_VER` 分支但仍有 AVX2 内核；
- CMake 对非 MSVC 全部加 `-mavx2`，Apple arm64 上没有 AVX2，无法编译；
- `cpuHasAvx2` 使用 `__cpuid/_xgetbv`，需要改为 GCC/Clang 的 `cpuid.h`/`intrin.h` 兼容层；
- arm64 需要 **NEON/标量回退** 或禁用 Fast* 内核，Java/Bedrock CPU 性能会下降；
- 若只做 Linux x86_64，这一项可小改；macOS Apple Silicon 是主要工作量。

### 3.3 数据目录/权限（所有平台）

当前 `MainWindow::appDirPath()` = `applicationDirPath()`，配置/缓存/日志/样本都写在 exe 同级：

- Linux 安装到 `/usr/bin` 或 `/opt` 时目录只读，普通用户无法写；
- macOS `.app` 移到 `/Applications` 后 `Contents/MacOS` 只读；
- 需要引入 `PlatformPaths`：Windows 继续 portable（保持现有行为），
  Linux 用 `QStandardPaths::AppDataLocation/CacheLocation`（XDG），
  macOS 用 `~/Library/Application Support/...` 与 `~/Library/Caches/...`；
- 会影响 config/cache/logs/timing_samples/prescan 缓存/崩溃转储，改动点多但机械。

### 3.4 Windows API 平台层

- `GpuSession.cpp` 包含 `<windows.h>`，并用 SEH guard；
- `CrashDump.cpp`/`SehGuard.h`/`SoundPlayer.cpp`/`TelemetryClient.cpp` 有 Windows 实现
  （部分已有 no-op fallback）；
- `DwmSetWindowAttribute`、`SetThreadPriority/SetPriorityClass`、`GetProcessMemoryInfo`、
  `GetComputerName` 等需要 `#ifdef Q_OS_*` 的平台实现或 no-op；
- 非 Windows 的崩溃转储可以先用 Qt 日志/信号处理器，不要求首版完整。

### 3.5 构建/打包/更新

- `CMakeLists`/`Targets.cmake` 有大量 MSVC `/utf-8 /EHsc /permissive- /GL /Brepro`、
  `WIN32` 可执行、`app.rc`、`dbghelp/winmm/psapi` 链接；
- Linux 需要 Qt6 Widgets/Network、OpenMP、libOpenCL、X11/Wayland 插件；
- macOS 需要 Qt6 + libomp（Homebrew）、`macdeployqt`、`Info.plist`、签名/公证；
- 更新器目前是 Windows `curl.exe`/Setup 路径；mac/Linux 需要新的更新/安装模型；
- 需要 Linux/macOS CI（GitHub Actions）与真实 GPU/CPU 冒烟。

## 4. 工作量估算（1 名熟悉 Qt/C++ 的工程师）

| 范围 | 估算 |
|---|---:|
| Linux CPU-only GUI MVP（跑通构建 + 基本搜索 + offscreen 测试） | 3–5 人日 |
| Linux 完整功能（GPU/OpenCL、打包、更新、CI） | 1.5–3 人周 |
| macOS x86_64 GUI MVP | 5–8 人日 |
| macOS Apple Silicon（NEON/标量 + 无 GPU 回退 + 通用二进制/签名） | 2–4 人周 |
| 三平台持续维护（CI、发布、GPU 差异） | 长期 |

核心算法本身（LCG/cubiomes/zstd/缓存格式）可移植，主要成本在 **平台层 + SIMD + 路径 + 打包**，不在搜索算法。

## 5. 建议

1. 如果要做跨平台，**先 Linux x86_64 CPU-only**：收益/成本最好，适合服务器和 CI；
2. macOS 先明确是否接受 Apple Silicon **无 OpenCL GPU 加速**；若不接受，需要 Metal/NEON，另立项；
3. 保持 Windows 行为不变：以 `PlatformPaths`、`OpenClLoader`、`CpuFeatures`、
   `CrashReporter`、`Sound`、`Packaging` 六个接缝拆平台层；
4. 不建议从 Windows 直接交叉编译 macOS（签名/框架/测试不可省）；Linux 可在 WSL2/Docker 内开发；
5. 不要将 Win7/8.1 纳入跨平台目标；当前 Qt6 已不支持。
