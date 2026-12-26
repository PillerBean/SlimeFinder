# v3.12.0：所有构建目标从根 CMakeLists 拆出，由根文件 include。

# ---------------------------------------------------------------- zstd（BSD）：缓存块压缩
# 自包含 vendored 源码，不依赖系统 zstd。
file(GLOB ZSTD_COMMON_SRC CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zstd/lib/common/*.c)
file(GLOB ZSTD_COMPRESS_SRC CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zstd/lib/compress/*.c)
file(GLOB ZSTD_DECOMPRESS_SRC CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zstd/lib/decompress/*.c)
add_library(zstd STATIC ${ZSTD_COMMON_SRC} ${ZSTD_COMPRESS_SRC} ${ZSTD_DECOMPRESS_SRC})
target_include_directories(zstd PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zstd/lib)
target_compile_definitions(zstd PRIVATE ZSTD_LEGACY_SUPPORT=0 ZSTD_MULTITHREAD=1)
if(MSVC)
    target_compile_options(zstd PRIVATE /W0)
endif()

# ---------------------------------------------------------------- cubiomes（MIT）：群系生成
# 来源：Cubitect/cubiomes + xpple/cubiomes fork（MIT，见 third_party/cubiomes/VENDORED.md）
# 用途：v3.5.2 地图彩色预览（Java 1.0~1.21 群系）与后续「群系权重」数据基础。
# 注：基岩版群系暂不支持（cubiomes 不提供），地图只画史莱姆区块。
add_library(cubiomes STATIC
    third_party/cubiomes/biomes.c
    third_party/cubiomes/biomenoise.c
    third_party/cubiomes/generator.c
    third_party/cubiomes/layers.c
    third_party/cubiomes/noise.c
    third_party/cubiomes/util.c
    third_party/cubiomes/xrms.c)
target_include_directories(cubiomes SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cubiomes)
target_compile_definitions(cubiomes PRIVATE _CRT_SECURE_NO_WARNINGS)
if(MSVC)
    target_compile_options(cubiomes PRIVATE /W0)
else()
    target_compile_options(cubiomes PRIVATE -w)
endif()

# ---------------------------------------------------------------- cubiomes-bedrock（MIT）：基岩版群系生成
# 来源：https://github.com/FragrantResult186/cubiomes-bedrock
# 仅链接独立的 bedrock biome 查询工具；绝不和 Java cubiomes 进入同一可执行文件。
add_library(cubiomes_bedrock STATIC
    third_party/cubiomes-bedrock/biomes.c
    third_party/cubiomes-bedrock/biomenoise.c
    third_party/cubiomes-bedrock/generator.c
    third_party/cubiomes-bedrock/layers.c
    third_party/cubiomes-bedrock/mt.c
    third_party/cubiomes-bedrock/noise.c
    third_party/cubiomes-bedrock/util.c)
target_include_directories(cubiomes_bedrock SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cubiomes-bedrock)
target_compile_definitions(cubiomes_bedrock PRIVATE _CRT_SECURE_NO_WARNINGS)
if(MSVC)
    target_compile_definitions(cubiomes_bedrock PRIVATE "_Thread_local=__declspec(thread)")
endif()
if(MSVC)
    target_compile_options(cubiomes_bedrock PRIVATE /W0)
else()
    target_compile_options(cubiomes_bedrock PRIVATE -w)
endif()

add_library(miniz STATIC
    third_party/miniz/miniz.c
    third_party/miniz/miniz_zip.c
    third_party/miniz/miniz_tdef.c
    third_party/miniz/miniz_tinfl.c
)
target_include_directories(miniz PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniz)
target_compile_definitions(miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
if(MSVC)
    target_compile_options(miniz PRIVATE /W0)
endif()

add_library(slime_core STATIC
    src/core/RandomGenerators.cpp
    src/core/SlimeEngine.cpp
    src/core/SearchMath.cpp
    src/cache/CachePack.cpp
    src/cache/CacheStore.cpp
    src/core/FastMatch.cpp
    src/core/FastMt.cpp
    src/core/JavaRare.cpp   # rare rejection coordinate solver
    src/core/FastJava.cpp   # v3.6.16：Java 版判定 AVX2（16 lane）
    src/core/CacheManager.cpp
    src/core/CachePrescan.cpp # v3.15.x（flow-k3-cache）：缓存位图 → 环形/k3 预筛种子
    src/core/PrescanSeedCache.cpp # v3.15.x（基岩精确提速）：与种子无关的基岩预筛种子缓存
    src/core/TimingModel.cpp # v3.15.x：本地耗时样本 + 自动模型选择（CV）
    src/core/SearchTask.cpp
    src/core/SearchProgress.cpp
    src/core/SearchReport.cpp
    src/core/SearchJob.cpp
    src/core/MemoryBudget.cpp
    src/core/AfkPlanner.cpp       # v3.5.2（任务 1）：环形覆盖挂机点规划（1/16 区块精度）
    src/core/MultiFarmPlanner.cpp # v3.15.0：多人农场核心
    src/core/MultiFarmGpuWeights.cpp # v3.19.x：GPU 群集权重整网格（严格 multi-farm）
    src/core/MultiFarmTools.cpp   # v3.15.2：多人农场挂机点（24 格禁刷球/128 球/Y 自动）模型与后处理
    src/core/MultiFarmFastPlanner.cpp # v3.15.x：多人农场快速全图档（粗→细采样）
    src/core/MultiFarmPredictor.cpp # v3.15.2（sim-upper）：模拟上界 V1 纯计算模型
    src/core/MultiFarmPrune.cpp # v3.15.2（brute）：精确窗口得分表 + 可证明上界剪枝基础件
    src/core/MultiFarmStream.cpp # v3.15.2（brute-stream 研究原型）：全图流式精确档
    src/core/HeightRefiner.cpp # v3.15.x：高度感知最终评分
    src/core/BedrockFarm.cpp   # v3.16.x: Bedrock layered farm model
    src/core/FarmProjection.cpp # v3.18.1.6: Litematica 26.3 farm projection
    src/core/BiomeMap.cpp     # v3.5.2（任务 2/3）：cubiomes 群系地图（彩色预览 / 权重数据底座）
    src/core/SpawnWeights.cpp # v3.5.2（任务 3）：群系 → 史莱姆刷怪效率权重（Wiki 数据）
    src/core/PerfLog.cpp        # E3.3.7.2（任务书步骤 2 / P1-D）：引擎侧性能事件
    src/utils/IncidentLog.cpp   # E3.3.7.2：移入核心库 —— 引擎需要写关键信息日志（Qt 无关）
)
target_include_directories(slime_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_core PUBLIC OpenMP::OpenMP_CXX cubiomes zstd)
target_compile_definitions(slime_core PUBLIC _CRT_SECURE_NO_WARNINGS)
if(WIN32)
    # IncidentLog / PerfLog 用 GetProcessMemoryInfo 统计工作集与内存峰值
    target_link_libraries(slime_core PUBLIC psapi)
endif()

# E3.3.0：AVX2 内核单独编译单元（其余文件保持 SSE2 兼容；运行时由 cpuHasAvx2 把关）
if(MSVC)
    set_source_files_properties(src/core/FastMatch.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
    set_source_files_properties(src/core/FastMt.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
    set_source_files_properties(src/core/FastJava.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
else()
    set_source_files_properties(src/core/FastMatch.cpp PROPERTIES COMPILE_OPTIONS "-mavx2")
    set_source_files_properties(src/core/FastMt.cpp PROPERTIES COMPILE_OPTIONS "-mavx2")
    set_source_files_properties(src/core/FastJava.cpp PROPERTIES COMPILE_OPTIONS "-mavx2")
endif()

# ---------------------------------------------------------------- GPU 加速模块（E3.2.0）
# slime_kernel.cl 构建期嵌入为 C++ 原始字符串（单一事实来源）
set(SLIME_GPU_GEN ${CMAKE_CURRENT_BINARY_DIR}/generated)
add_custom_command(
    OUTPUT ${SLIME_GPU_GEN}/slime_kernel_embed.h
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SLIME_GPU_GEN}
    COMMAND ${CMAKE_COMMAND} -DKERNEL_IN=${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/slime_kernel.cl
            -DKERNEL_OUT=${SLIME_GPU_GEN}/slime_kernel_embed.h
            -P ${CMAKE_CURRENT_SOURCE_DIR}/scripts/build/embed_kernel.cmake
    DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/slime_kernel.cl
        ${CMAKE_CURRENT_SOURCE_DIR}/scripts/build/embed_kernel.cmake
    COMMENT "嵌入 slime_kernel.cl -> slime_kernel_embed.h"
    VERBATIM
)
add_custom_target(slime_kernel_embed DEPENDS ${SLIME_GPU_GEN}/slime_kernel_embed.h)

# v3.19.x (strict-biome): Java 1.18+ GPU biome weight kernel is a **separate**
# OpenCL program because it needs cl_khr_fp64 + FP_CONTRACT OFF; devices without
# fp64 must still be able to run the other GPU kernels (and fail only the biome
# self-check / weighted features, not all GPU acceleration).
add_custom_command(
    OUTPUT ${SLIME_GPU_GEN}/biome_kernel_embed.h
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SLIME_GPU_GEN}
    COMMAND ${CMAKE_COMMAND} -DKERNEL_IN=${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/biome_kernel.cl
            -DKERNEL_OUT=${SLIME_GPU_GEN}/biome_kernel_embed.h
            -DKERNEL_PREFIX=kBiomeKernel
            -P ${CMAKE_CURRENT_SOURCE_DIR}/scripts/build/embed_kernel.cmake
    DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/biome_kernel.cl
        ${CMAKE_CURRENT_SOURCE_DIR}/scripts/build/embed_kernel.cmake
    COMMENT "嵌入 biome_kernel.cl -> biome_kernel_embed.h"
    VERBATIM
)
add_custom_target(slime_biome_kernel_embed DEPENDS ${SLIME_GPU_GEN}/biome_kernel_embed.h)

# ---------------------------------------------------------------- 头文件依赖跟踪（E3.3.1 重要）
# 背景：Ninja 通过 msvc_deps_prefix 匹配 cl.exe /showIncludes 的输出前缀，二者必须逐字节一致。
# 中文（本地化）MSVC 输出的是 GBK 字节，而写进 rules.ninja 的必须是可读文本，两者不匹配时
# Ninja 会**静默丢弃全部头文件依赖**（实测 ninja -t deps 显示 #deps 0）——改头文件后不重编译，
# 曾导致「旧 OpenCL 内核被静默使用」「虚表不匹配崩溃」等极难定位的问题。
# VSLANG=1033 不能切换 /showIncludes 的语言（本机实测无效），故这里显式声明对象依赖头文件：
# 本项目头文件不足 20 个、整包重编译仅数十秒，用「头文件变更即重编译」换取构建正确性。
file(GLOB_RECURSE SLIME_HEADERS CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/src/*.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/*.inc
)
list(APPEND SLIME_HEADERS ${SLIME_GPU_GEN}/slime_kernel_embed.h ${SLIME_GPU_GEN}/biome_kernel_embed.h)

add_library(slime_gpu STATIC
    src/gpu/ClApi.cpp
    src/gpu/GpuSession.cpp
    src/gpu/GpuSessionDescribe.cpp
    src/gpu/GpuScanAdapter.cpp
    src/gpu/GpuBiome.cpp
)
add_dependencies(slime_gpu slime_kernel_embed slime_biome_kernel_embed)
target_include_directories(slime_gpu PRIVATE
    ${SLIME_GPU_GEN}
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/OpenCL-Headers
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cubiomes
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
# v3.19.x: GpuBiome packs cubiomes noise tables and builds the spawn-weight
# LUT via core's SpawnWeights, so slime_gpu now links slime_core/cubiomes.
target_link_libraries(slime_gpu PRIVATE slime_core cubiomes)
if(WIN32)
    target_link_libraries(slime_gpu PRIVATE version) # GetFileVersionInfo*
endif()

# ---------------------------------------------------------------- GUI 主程序
add_executable(SlimeFinder WIN32
    src/app/main.cpp
    assets/appicon.qrc    # v3.3.9（任务书 5.1）：程序图标（窗口/任务栏/托盘）
    src/gui/dialogs/AfkDialog.cpp   # v3.5.2（任务 1）：挂机点（环形覆盖）对话框
    src/gui/services/BedrockRiverFilter.cpp # v3.15.x：Bedrock 河流结果过滤
    src/gui/widgets/MapPreviewWidget.cpp # v3.5.2（任务 2）：地图预览控件（缩放/平移/图层）
    src/gui/widgets/CacheCoverageMap.cpp # v3.12.3：缓存覆盖地图
    src/gui/dialogs/CacheDownloadDialog.cpp
    src/gui/dialogs/CacheZipImportDialog.cpp
    src/gui/dialogs/MapDialog.cpp       # v3.5.2（任务 2）：地图预览对话框
    src/gui/mainwindow/MainWindow.cpp
    src/gui/widgets/PatternEditor.cpp
    src/gui/widgets/PatternEditorPanel.cpp
    src/gui/dialogs/UpdateDialog.cpp # v3.10.12.10：检查更新（GitHub Releases + 镜像加速 + 网盘备用）
    src/gui/services/TelemetryClient.cpp # v3.10.12.12：匿名统计（默认关闭）
    src/gui/services/CacheDownloadClient.cpp # v3.12.3：缓存联网下载
    src/cache/CacheZipImporter.cpp # v3.12.3：网盘 zip 严格校验/导入
    src/i18n/UiText.cpp # v3.11.0：外部 JSON 语言包
    src/i18n/UiStrings.cpp # v3.11.0：兼容语言 API（数据在 JSON）
    src/gui/dialogs/HelpDialog.cpp
    src/gui/dialogs/SettingsDialog.cpp # E3.3.5（优化 5）：程序设置（五标签页）
    src/gui/panels/FeedbackPanel.cpp   # E3.3.4（任务书 2.2）：反馈面板（E3.3.6 改版：时间顺序 + 过滤成功）
    src/gui/panels/LogPanel.cpp        # E3.3.4（任务书 2.3）：日志面板（默认关闭 + 两级选项）
    src/gui/panels/CommandTerminal.cpp # E3.3.4（任务书 2.4）：命令终端（命令可插队）
    src/gui/panels/ProgressStreamPanel.cpp # E3.3.6（任务书 调整 3）：进度分类（累积式纯文字流水）
    src/gui/pages/PrescanCachePanel.cpp # v3.16.2.x：预筛缓存管理
    src/utils/Logger.cpp
    src/utils/LogBus.cpp        # E3.3.4（任务书 2.3）：日志总线（按日期分文件 + 两级模式）
    src/utils/CrashDump.cpp
    # E3.3.7.2：IncidentLog.cpp 已移入 slime_core（引擎侧性能事件也要写关键信息日志）
    src/utils/ThemeManager.cpp  # E3.3.6（任务书 4.7）：夜间模式三档（QSS + 注册表检测）
    src/utils/SoundPlayer.cpp   # E3.3.6（任务书 4.2）：搜索完成提示音（winmm，带音量）
    src/platform/windows/SystemMetrics.cpp # 顶栏实时 CPU/GPU/RAM 占用率
    src/platform/windows/app.rc            # E3.3.3（任务书 2.1）：VERSIONINFO（属性→详细信息→文件版本）
                          # v3.3.9（任务书 5.1）：IDI_APPICON 程序图标（assets/appicon.ico）
)
# v3.3.9（任务书 5.1）：让 rc.exe 能在 assets/ 下找到 appicon.ico（rc 的相对路径基准不可依赖）
if(WIN32)
    set_source_files_properties(src/platform/windows/app.rc PROPERTIES COMPILE_FLAGS
        "/I\"${CMAKE_CURRENT_SOURCE_DIR}/assets\"")
endif()
target_include_directories(SlimeFinder PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(SlimeFinder PRIVATE
    slime_core
    miniz
    slime_gpu
    Qt6::Widgets
    Qt6::Network
    OpenMP::OpenMP_CXX
)

# 自动化探针：检查更新（GitHub/镜像测速）端到端验证；不随发布包分发
add_executable(slime_update_probe
    tools/probes/update_probe.cpp
    src/gui/dialogs/UpdateDialog.cpp
    src/i18n/UiText.cpp
    src/i18n/UiStrings.cpp
)
target_include_directories(slime_update_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

# v3.11.0：外部 JSON 语言包（程序目录/assets/i18n）
add_custom_command(TARGET SlimeFinder POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/assets/i18n
            $<TARGET_FILE_DIR:SlimeFinder>/assets/i18n)
add_custom_command(TARGET slime_update_probe POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/assets/i18n
            $<TARGET_FILE_DIR:slime_update_probe>/assets/i18n)
add_custom_command(TARGET SlimeFinder POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/assets/help
            $<TARGET_FILE_DIR:SlimeFinder>/assets/help)
# v3.15.x（基岩精确提速）：基岩预筛种子缓存（基岩判定与种子无关，随包发布，全图搜索免扫描）
add_custom_command(TARGET SlimeFinder POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/assets/prescan
            $<TARGET_FILE_DIR:SlimeFinder>/assets/prescan)
target_link_libraries(slime_update_probe PRIVATE Qt6::Widgets)

if(WIN32)
    target_link_libraries(SlimeFinder PRIVATE dbghelp pdh)
    # E3.3.6（任务书 4.2）：提示音用 waveOut（winmm）；WIN32_LEAN_AND_MEAN 会隐藏 mmsystem.h，
    # 因此 SoundPlayer.cpp 显式包含它，链接库也必须显式声明。
    target_link_libraries(SlimeFinder PRIVATE winmm)
endif()

# ---------------------------------------------------------------- 测试/命令行工具（纯引擎）
add_executable(slime_tests
    tests/unit/test_slime.cpp
    src/utils/Logger.cpp
)
target_include_directories(slime_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_tests PRIVATE slime_core slime_gpu)
if(WIN32)
    target_link_libraries(slime_tests PRIVATE dbghelp)
endif()
# E3.3.1：为崩溃定位保留链接映射文件（仅构建目录产物，不影响交付体积）
if(MSVC)
    target_link_options(slime_tests PRIVATE /MAP)
endif()

# ---------------------------------------------------------------- OpenCL 探测工具（E3.2.0 阶段一）
add_executable(slime_cache_bench
    tools/gpu/cache_bench.cpp
)
target_include_directories(slime_cache_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_cache_bench PRIVATE slime_core slime_gpu)
if(MSVC)
    target_compile_options(slime_cache_bench PRIVATE /utf-8 /EHsc /permissive-)
endif()
if(WIN32)
    target_link_libraries(slime_cache_bench PRIVATE dbghelp)
endif()

add_executable(slime_chunk_bench
    tools/bench/chunk_determine_bench.cpp
)
target_include_directories(slime_chunk_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_chunk_bench PRIVATE slime_core slime_gpu)
if(MSVC)
    target_compile_options(slime_chunk_bench PRIVATE /utf-8 /EHsc /permissive- /O2)
endif()
if(WIN32)
    target_link_libraries(slime_chunk_bench PRIVATE dbghelp)
endif()

add_executable(slime_mode_bench
    tools/bench/mode_bench.cpp
)
target_include_directories(slime_mode_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_mode_bench PRIVATE slime_core slime_gpu)
if(MSVC)
    target_compile_options(slime_mode_bench PRIVATE /utf-8 /EHsc /permissive- /O2)
endif()
if(WIN32)
    target_link_libraries(slime_mode_bench PRIVATE dbghelp)
endif()

add_executable(slime_cache_lru_bench
    tools/bench/cache_lru_bench.cpp
)
target_include_directories(slime_cache_lru_bench PRIVATE \/src)
target_link_libraries(slime_cache_lru_bench PRIVATE slime_core slime_gpu)
if(MSVC)
    target_compile_options(slime_cache_lru_bench PRIVATE /utf-8 /EHsc /permissive- /O2)
endif()

add_executable(slime_flow_bench
    tools/bench/flow_bench.cpp
)
target_include_directories(slime_flow_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_flow_bench PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_flow_bench PRIVATE /utf-8 /EHsc /permissive- /O2)
endif()

# 环形全图实战基准：方形预筛 + 精扫，加权覆盖 top1
add_executable(slime_ring_fullmap_bench
    tools/bench/ring_fullmap_bench.cpp
)
target_include_directories(slime_ring_fullmap_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_ring_fullmap_bench PRIVATE slime_core slime_gpu)
if(MSVC)
    target_compile_options(slime_ring_fullmap_bench PRIVATE /utf-8 /EHsc /permissive- /O2)
endif()

# Exact block-level planner microbenchmark (round speed comparison)
add_executable(slime_exact_plan_bench
    tools/bench/exact_plan_bench.cpp
)
target_include_directories(slime_exact_plan_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_exact_plan_bench PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_exact_plan_bench PRIVATE /utf-8 /EHsc /permissive- /O2)
endif()

# v3.15.x: fixed-height 2D annulus weighted-coverage local search (community metric reference)
add_executable(slime_ring_local_weight
    tools/bench/ring_local_weight.cpp
)
target_include_directories(slime_ring_local_weight PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_ring_local_weight PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_ring_local_weight PRIVATE /utf-8 /EHsc /permissive- /O2)
endif()

# 基岩 CPU 链数探针：8 lane/链，改变每批链数（实验工具，不接入产品）
add_executable(slime_bedrock_chain_probe
    tools/bench/bedrock_chain_probe.cpp
)
target_include_directories(slime_bedrock_chain_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_bedrock_chain_probe PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_bedrock_chain_probe PRIVATE /utf-8 /EHsc /permissive- /O2 /arch:AVX2)
endif()

# 上限审计微基准：向量乘法峰值 / 内存带宽
add_executable(slime_roofline_probe
    tools/bench/roofline_probe.cpp
)
if(MSVC)
    target_compile_options(slime_roofline_probe PRIVATE /utf-8 /EHsc /permissive- /O2 /arch:AVX2)
endif()

add_executable(slime_ocl_probe
    tools/gpu/ocl_probe.cpp
)
target_include_directories(slime_ocl_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_ocl_probe PRIVATE slime_core slime_gpu)
if(WIN32)
    target_link_libraries(slime_ocl_probe PRIVATE dbghelp)
endif()

# v3.16.x 原型：相位复用打包字扫描（scan_java_words_phase）独立对拍/基准探针。
# 默认关闭（需 SLIME_GPU_PHASE_WORDS=1）；不参与产品默认路径。
add_executable(slime_phase_words_probe
    tools/gpu/phase_words_probe.cpp
)
target_include_directories(slime_phase_words_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_phase_words_probe PRIVATE slime_core slime_gpu)
if(MSVC)
    target_compile_options(slime_phase_words_probe PRIVATE /utf-8 /EHsc /permissive-)
    # 与其它测试目标一致：显式绑定项目头文件依赖（本机 MSVC /showIncludes 前缀被本地化）。
    get_target_property(_phase_probe_srcs slime_phase_words_probe SOURCES)
    if(_phase_probe_srcs)
        set_source_files_properties(${_phase_probe_srcs} PROPERTIES OBJECT_DEPENDS "${SLIME_HEADERS}")
    endif()
endif()
if(WIN32)
    target_link_libraries(slime_phase_words_probe PRIVATE dbghelp)
endif()

# v3.16.x 原型：H1 相位复用 streaming（dens_h1_phase_fill/stage）独立对拍+基准探针。
# 默认关闭（需 SLIME_RING_H1_PHASE=1）；不参与产品默认路径。
add_executable(slime_h1_phase_probe
    tools/gpu/h1_phase_probe.cpp
)
target_include_directories(slime_h1_phase_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_h1_phase_probe PRIVATE slime_core slime_gpu)
if(MSVC)
    target_compile_options(slime_h1_phase_probe PRIVATE /utf-8 /EHsc /permissive-)
    get_target_property(_h1_phase_probe_srcs slime_h1_phase_probe SOURCES)
    if(_h1_phase_probe_srcs)
        set_source_files_properties(${_h1_phase_probe_srcs} PROPERTIES OBJECT_DEPENDS "${SLIME_HEADERS}")
    endif()
endif()
if(WIN32)
    target_link_libraries(slime_h1_phase_probe PRIVATE dbghelp)
endif()

# ---------------------------------------------------------------- E3.3.1：SIMD 内核独立自检（不依赖引擎/OpenCL）
# 覆盖：基岩种子查表、跨步采样扫描、密度 g×g 窗口计数（均与独立教科书参考逐位比对）
add_executable(slime_cache_band_tests
    tests/integration/cache_band_test.cpp
)
target_include_directories(slime_cache_band_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_cache_band_tests PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_cache_band_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_repack_packs
    tools/cache/repack_1024_to_8192.cpp
)
target_include_directories(slime_repack_packs PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_repack_packs PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_repack_packs PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_cache_stream_tests
    tests/integration/cache_stream_test.cpp
    src/gui/services/CacheDownloadClient.cpp
    src/i18n/UiText.cpp
    src/i18n/UiStrings.cpp
)
target_include_directories(slime_cache_stream_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_cache_stream_tests PRIVATE Qt6::Core Qt6::Network)
if(MSVC)
    target_compile_options(slime_cache_stream_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_i18n_tests
    tests/integration/i18n_test.cpp
    src/i18n/UiText.cpp
    src/i18n/UiStrings.cpp
)
target_include_directories(slime_i18n_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_i18n_tests PRIVATE Qt6::Core)
if(MSVC)
    target_compile_options(slime_i18n_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_cache_zip_tests
    tests/integration/cache_zip_import_test.cpp
    src/cache/CacheZipImporter.cpp
)
target_include_directories(slime_cache_zip_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniz
)
target_link_libraries(slime_cache_zip_tests PRIVATE slime_core miniz Qt6::Core)
if(MSVC)
    target_compile_options(slime_cache_zip_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_cache_build
    tools/cache/cache_build.cpp
)
target_include_directories(slime_cache_build PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_cache_build PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_cache_build PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_search_job_tests
    tests/integration/search_job_test.cpp
)
target_include_directories(slime_search_job_tests PRIVATE \/src)
target_link_libraries(slime_search_job_tests PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_search_job_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_memory_budget_tests
    tests/integration/memory_budget_test.cpp
)
target_include_directories(slime_memory_budget_tests PRIVATE \/src)
target_link_libraries(slime_memory_budget_tests PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_memory_budget_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()



# v3.15.2（fast-tier 研究）：多人农场快速全图档探针（真实 SlimeEngine + BiomeMap 回调，
# 可用预算/耗时/得分批量对比快速档与精确档；不参与发布包）。
add_executable(slime_multi_farm_fast_probe
    tools/bench/multi_farm_fast_probe.cpp
)
target_include_directories(slime_multi_farm_fast_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# v3.15.5（fast-gpu）：探针可注入真实 GpuScan（SLIME_MF_GPU=1），用于 GPU/CPU 对照与
# GPU 微基准；不注入时不触碰 OpenCL（保持原有数据点可比）。
target_link_libraries(slime_multi_farm_fast_probe PRIVATE slime_core slime_gpu)
if(MSVC)
    target_link_libraries(slime_multi_farm_fast_probe PRIVATE dbghelp)
    target_compile_options(slime_multi_farm_fast_probe PRIVATE /utf-8 /EHsc /permissive- /O2)
endif()

# v3.15.0: multiplayer farm core tests
add_executable(slime_multi_farm_tests
    tests/integration/multi_farm_test.cpp
)
target_include_directories(slime_multi_farm_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_multi_farm_tests PRIVATE slime_core)
if(MSVC)
    target_link_libraries(slime_multi_farm_tests PRIVATE dbghelp)
    target_compile_options(slime_multi_farm_tests PRIVATE /utf-8)
endif()

# v3.15.2：多人农场挂机点模型/优化器单元测试（24 格禁刷球全局并集、128 格激活球、Y 自动选择）。
add_executable(slime_multi_farm_tools_tests
    tests/integration/multi_farm_tools_test.cpp
)
target_include_directories(slime_multi_farm_tools_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_multi_farm_tools_tests PRIVATE slime_core)
if(MSVC)
    target_link_libraries(slime_multi_farm_tools_tests PRIVATE dbghelp)
    target_compile_options(slime_multi_farm_tools_tests PRIVATE /utf-8)
endif()
add_executable(slime_afk_cancel_tests
    tests/integration/afk_cancel_test.cpp
)
target_include_directories(slime_afk_cancel_tests PRIVATE \/src)
target_link_libraries(slime_afk_cancel_tests PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_afk_cancel_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()

# v3.15.2: 快速全图档预算/质量专项测试（预算驱动、取消/超时、不限时收敛、估计模型、回调契约）
add_executable(slime_multi_farm_fast_tests
    tests/integration/multi_farm_fast_test.cpp
)
target_include_directories(slime_multi_farm_fast_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_multi_farm_fast_tests PRIVATE slime_core)
if(MSVC)
    target_link_libraries(slime_multi_farm_fast_tests PRIVATE dbghelp)
    target_compile_options(slime_multi_farm_fast_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()

# v3.15.2（sim-upper）：「模拟上界」V1 纯计算模型单元测试（候选数/分位数/单调性/ratio 边界）。
add_executable(slime_multi_farm_predictor_tests
    tests/unit/multi_farm_predictor_test.cpp
)
target_include_directories(slime_multi_farm_predictor_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_multi_farm_predictor_tests PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_multi_farm_predictor_tests PRIVATE /utf-8 /EHsc /permissive-)
    # 与其它测试目标一致：显式绑定项目头文件依赖（本机 MSVC /showIncludes 前缀被本地化，Ninja 头依赖不可靠）。
    get_target_property(_predictor_srcs slime_multi_farm_predictor_tests SOURCES)
    if(_predictor_srcs)
        set_source_files_properties(${_predictor_srcs} PROPERTIES OBJECT_DEPENDS "${SLIME_HEADERS}")
    endif()
endif()



add_executable(slime_hit_estimate_tests
    tests/integration/hit_estimate_test.cpp
)
target_include_directories(slime_hit_estimate_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_hit_estimate_tests PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_hit_estimate_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_probability_model_tests
    tests/integration/probability_model_test.cpp
)
target_include_directories(slime_probability_model_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_probability_model_tests PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_probability_model_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_ring_synthetic_tests
    tests/integration/ring_synthetic_test.cpp
)
target_include_directories(slime_ring_synthetic_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_ring_synthetic_tests PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_ring_synthetic_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_ring_counterexample
    tools/bench/ring_counterexample.cpp
)
target_include_directories(slime_ring_counterexample PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_ring_counterexample PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_ring_counterexample PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_timing_estimate_tests
    tests/integration/timing_estimate_test.cpp
)
target_include_directories(slime_timing_estimate_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_timing_estimate_tests PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_timing_estimate_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_search_speed_matrix
    tools/bench/search_speed_matrix.cpp
)
target_include_directories(slime_search_speed_matrix PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_search_speed_matrix PRIVATE slime_core slime_gpu)
if(MSVC)
    target_compile_options(slime_search_speed_matrix PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_thread_scaling_bench
    tools/bench/thread_scaling_bench.cpp
)
target_include_directories(slime_thread_scaling_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_thread_scaling_bench PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_thread_scaling_bench PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_bedrock_hash_check
    tools/bench/bedrock_hash_check.cpp
)
target_link_libraries(slime_bedrock_hash_check PRIVATE cubiomes_bedrock)
if(MSVC)
    target_compile_options(slime_bedrock_hash_check PRIVATE /utf-8 /EHsc /permissive-)
endif()
add_executable(slime_cache_real_probe
    tools/bench/cache_real_probe.cpp
)
target_link_libraries(slime_cache_real_probe PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_cache_real_probe PRIVATE /utf-8 /EHsc /permissive-)
endif()
add_executable(slime_bedrock_biome_query
    tools/bench/bedrock_biome_query.cpp
)
target_link_libraries(slime_bedrock_biome_query PRIVATE cubiomes_bedrock)
if(MSVC)
    target_compile_options(slime_bedrock_biome_query PRIVATE /utf-8 /EHsc /permissive-)
endif()
add_executable(slime_biome_weight_dump
    tools/bench/biome_weight_dump.cpp
)
target_include_directories(slime_biome_weight_dump PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_biome_weight_dump PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_biome_weight_dump PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_height_block_refine
    tools/bench/height_block_refine.cpp
)
target_include_directories(slime_height_block_refine PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_height_block_refine PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_height_block_refine PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_height_local_search
    tools/bench/height_local_search.cpp
)
target_include_directories(slime_height_local_search PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_height_local_search PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_height_local_search PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_cache_store_tests
    tests/integration/cache_store_test.cpp
)
target_include_directories(slime_cache_store_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_cache_store_tests PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_cache_store_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()

add_executable(slime_cache_pack_tests
    tests/integration/cache_pack_test.cpp
)
target_include_directories(slime_cache_pack_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_cache_pack_tests PRIVATE slime_core)

add_executable(slime_kernel_tests
    tests/integration/kernel_selftest.cpp
)
target_include_directories(slime_kernel_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${SLIME_GPU_GEN} # 嵌入内核头（自检 D 段：长度/校验和/逐字节比对）
)
# 自检需要知道 .cl 的磁盘路径，用于运行期逐字节比对（UTF-8 路径由宽字符打开）
target_compile_definitions(slime_kernel_tests PRIVATE
    SLIME_KERNEL_CL_PATH="${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/slime_kernel.cl"
)
target_include_directories(slime_kernel_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# 自检本体不启用 /arch:AVX2（验证头文件可在无 AVX2 的编译单元中安全包含）；
# 内核实现随 slime_core 链接（FastMt/FastMatch 在 CMake 中单独加 /arch:AVX2）。
target_link_libraries(slime_kernel_tests PRIVATE slime_core)
# v3.19.0（strict-backend）：kernel_selftest 增加 [E] GPU 严格自检段（无真实 GPU 时 SKIP；
# SLIME_REQUIRE_GPU=1 / --require-gpu 时视为失败）。需要 slime_gpu 的 GpuScanAdapter。
target_link_libraries(slime_kernel_tests PRIVATE slime_gpu)

# v3.19.0（strict-backend）：GPU 严格自检测试。
#   真实 GPU：selfCheck 必须通过（设备类型/22 个必需内核/数值 parity/分配回读）；
#   失败注入：SLIME_GPU_FORCE_CPU_DEVICE=1 必须拒绝 CPU 设备；
#             SLIME_GPU_DISABLE_KERNELS=... 必须让 selfCheck 失败并点名缺失内核。
add_executable(slime_gpu_selftest
    tests/integration/gpu_selftest_test.cpp
)
target_include_directories(slime_gpu_selftest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_gpu_selftest PRIVATE slime_core slime_gpu)
if(MSVC)
    target_compile_options(slime_gpu_selftest PRIVATE /utf-8 /EHsc /permissive-)
    if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
        target_compile_options(slime_gpu_selftest PRIVATE /O2)
    endif()
endif()

# v3.19.x（strict-biome）：真 GPU 群系权重 / 严格 multi-farm 探针（API parity、exact、fast）。
add_executable(slime_multi_farm_biome_gpu_probe
    tools/bench/multi_farm_biome_gpu_probe.cpp
)
target_include_directories(slime_multi_farm_biome_gpu_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_multi_farm_biome_gpu_probe PRIVATE slime_core slime_gpu)
if(MSVC)
    target_compile_options(slime_multi_farm_biome_gpu_probe PRIVATE /utf-8 /EHsc /permissive- /O2)
endif()
if(WIN32)
    target_link_libraries(slime_multi_farm_biome_gpu_probe PRIVATE dbghelp)
endif()

# ---------------------------------------------------------------- E3.3.1：GPU 密度匹配内核（已废弃）
# v3.15.0：方形密度搜索已从引擎删除，GPU 密度匹配接口（GpuScan::matchDensity）、其单元测试
# 与独立自检程序一并删除；src/gpu/experimental/ 仅保留历史 .wip 快照（不加入构建）。

# ---------------------------------------------------------------- 编译选项
if(MSVC)
    foreach(tgt SlimeFinder slime_core slime_tests slime_gpu slime_ocl_probe slime_kernel_tests)
        target_compile_options(${tgt} PRIVATE /utf-8 /EHsc /permissive-)
        # /Brepro: deterministic timestamps in the PE header (and hashed link timestamp),
        # so rebuilding the same sources yields byte-identical binaries - this makes the
        # "build Es dist Es zip SHA256 equal" release check meaningful.
        target_compile_options(${tgt} PRIVATE /Brepro)
        target_link_options(${tgt} PRIVATE /Brepro)
        if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
            # Release/RelWithDebInfo 下开启优化 + OpenMP + 链接时代码生成(LTCG, E3.1.0)
            target_compile_options(${tgt} PRIVATE /O2 /openmp /GL)
            target_link_options(${tgt} PRIVATE /LTCG)
        endif()
    endforeach()
else()
    foreach(tgt SlimeFinder slime_core slime_tests slime_gpu slime_ocl_probe slime_kernel_tests)
        target_compile_options(${tgt} PRIVATE -O3 -fopenmp)
    endforeach()
endif()

# 关闭第三方头文件噪音告警级别
if(MSVC)
    target_compile_options(SlimeFinder PRIVATE /W3)
    target_compile_options(slime_core PRIVATE /W3)
    target_compile_options(slime_tests PRIVATE /W3)
    target_compile_options(slime_gpu PRIVATE /W3)
    target_compile_options(slime_ocl_probe PRIVATE /W3)
    target_compile_options(slime_kernel_tests PRIVATE /W3)
endif()

# ---------------------------------------------------------------- 头文件依赖绑定（配合上文说明）
# 所有目标的源文件显式依赖全部项目头文件（含构建期生成的 slime_kernel_embed.h）：
# 任何头文件变更都会重编译受影响的对象，不依赖 /showIncludes（本地化前缀不可靠）。
if(MSVC)
    foreach(_tgt SlimeFinder slime_core slime_tests slime_gpu slime_ocl_probe slime_kernel_tests
                  slime_multi_farm_tests slime_multi_farm_tools_tests slime_gpu_selftest)
        get_target_property(_srcs ${_tgt} SOURCES)
        if(_srcs)
            set_source_files_properties(${_srcs} PROPERTIES OBJECT_DEPENDS "${SLIME_HEADERS}")
        endif()
    endforeach()
endif()

add_executable(slime_height_region_local
    tools/bench/height_region_local.cpp
)
target_include_directories(slime_height_region_local PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_height_region_local PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_height_region_local PRIVATE /utf-8 /EHsc /permissive-)
endif()

# 环形/k3 预筛对拍探针（GPU prescanSeeds vs cachePrescanSeeds）
add_executable(k3_prescan_parity_probe
    tools/bench/k3_prescan_parity_probe.cpp
)
target_include_directories(k3_prescan_parity_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(k3_prescan_parity_probe PRIVATE slime_core slime_gpu)
if(MSVC)
    target_compile_options(k3_prescan_parity_probe PRIVATE /utf-8 /EHsc /permissive- /O2)
endif()
if(WIN32)
    target_link_libraries(k3_prescan_parity_probe PRIVATE dbghelp)
endif()

# 环形/k3 端到端对照探针（缓存预筛 vs GPU 预筛 → 规划结果/耗时；支持真实 CacheStore）
add_executable(cache_prescan_compare
    tools/bench/cache_prescan_compare.cpp
)
target_include_directories(cache_prescan_compare PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(cache_prescan_compare PRIVATE slime_core slime_gpu)
if(MSVC)
    target_compile_options(cache_prescan_compare PRIVATE /utf-8 /EHsc /permissive- /O2)
endif()
if(WIN32)
    target_link_libraries(cache_prescan_compare PRIVATE dbghelp)
endif()

# v3.15.2（brute）：多人农场「保最优性」加速/上界剪枝基础件测试。
#   unit 部分：窗口得分表 vs 朴素实现、区域 top-K 上界 vs 暴力并集、排名/收集等价。
add_executable(slime_multi_farm_prune_tests
    tests/unit/multi_farm_prune_test.cpp
)
target_include_directories(slime_multi_farm_prune_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_multi_farm_prune_tests PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_multi_farm_prune_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()
if(WIN32)
    target_link_libraries(slime_multi_farm_prune_tests PRIVATE dbghelp)
endif()

# v3.15.2（brute-stream 研究原型）：全图流式精确档与生产 Exhaustive 档的逐位等价/确定性测试。
# 只新增原型测试；生产路径（MultiFarmPlanner）行为不变。
add_executable(slime_multi_farm_stream_tests
    tests/integration/multi_farm_stream_test.cpp
)
target_include_directories(slime_multi_farm_stream_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_multi_farm_stream_tests PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_multi_farm_stream_tests PRIVATE /utf-8 /EHsc /permissive-)
    # 与其它测试目标一致：显式绑定项目头文件依赖，保证 MultiFarmStream.h 变更后必然重编译
    # （本机 MSVC /showIncludes 前缀被本地化，Ninja 头文件依赖不可靠）。
    get_target_property(_stream_srcs slime_multi_farm_stream_tests SOURCES)
    if(_stream_srcs)
        set_source_files_properties(${_stream_srcs} PROPERTIES OBJECT_DEPENDS "${SLIME_HEADERS}")
    endif()
endif()
if(WIN32)
    target_link_libraries(slime_multi_farm_stream_tests PRIVATE dbghelp)
endif()

# v3.15.2（brute）：精确档剪枝开/关、串行/并行 的最优分与同分方案集合逐位等价测试。
add_executable(slime_multi_farm_prune_equiv_tests
    tests/integration/multi_farm_prune_equiv_test.cpp
)
target_include_directories(slime_multi_farm_prune_equiv_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(slime_multi_farm_prune_equiv_tests PRIVATE slime_core)
if(MSVC)
    target_compile_options(slime_multi_farm_prune_equiv_tests PRIVATE /utf-8 /EHsc /permissive-)
endif()
if(WIN32)
    target_link_libraries(slime_multi_farm_prune_equiv_tests PRIVATE dbghelp)
endif()


