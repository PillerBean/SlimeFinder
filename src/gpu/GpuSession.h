// GpuSession.h - GPU 加速会话（v3.2.1；自 v3.2.0 引入）
//
// 职责：
//   1. 扫描候选 OpenCL 模块，选取含可用 GPU 设备的最优平台/设备
//      （v3.19.0 严格后端：只接受真实 CL_DEVICE_TYPE_GPU，绝不回退 OpenCL CPU 设备；
//        全部失败则 available()==false，由调用方在「GPU 自检通过」前决定是否使用 CPU 模式）
//   2. 建立 context + command queue，编译并缓存内核（Java LCG / 基岩 MT19937）
//   3. 提供矩形区域扫描接口（结果 1 字节/区块，行主序，与 CPU 判定逐位一致）
//   4. v3.19.0：严格自检 selfCheck() —— 设备类型、全部必需内核、GPU 数值 parity、
//      单次分配/回读探针；通过后 selfCheckPassed() 才为 true。
//
// v3.15.0：方形密度搜索已从引擎删除。本文件仍保留 density_stream 系内核，
//          仅用于「环形/k3 预筛」（PrescanParams），不再有 square-density 匹配接口。
//
// 本类 Qt 无关、无全局状态；线程模型：同一会话的调用由内部互斥量串行化。
#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "core/GpuBiomeWeight.h"

namespace slime {
struct RingStrictStatsRequest;
struct RingStrictStatsResult;
struct RingHeightGpuRequest;
struct RingHeightGpuResult;
struct RingHeightBatchRequest;
} // namespace slime

namespace slimegpu {

// 设备信息（用于展示/选优，均为普通类型，便于跨模块使用）
struct GpuDeviceInfo {
    bool isGpu = false;        // false = CPU/其他类型设备
    std::string platformName;  // 平台名（如 "AMD Accelerated Parallel Processing"）
    std::string platformVendor;
    std::string platformVersion;
    std::string name;          // 设备名（如 "AMD Radeon RX 6750 GRE"）
    std::string vendor;
    std::string driverVersion; // 驱动版本
    std::string deviceVersion; // 设备支持的 OpenCL 版本
    std::string extensions;    // 空格分隔
    uint64_t maxComputeUnits = 0;  // 计算单元数
    uint32_t maxClockMhz = 0;      // 最大时钟（MHz）
    uint64_t globalMemBytes = 0;   // 全局显存
    uint64_t localMemBytes = 0;    // 工作组本地内存
    uint64_t maxWorkGroupSize = 0; // 工作组最大规模
    uint32_t addressBits = 0;
    uint64_t maxMemAllocBytes = 0; // 单次分配上限（CL_DEVICE_MAX_MEM_ALLOC_SIZE）
    uint64_t maxWorkItemSizes[3] = { 0, 0, 0 }; // 各维度工作组上限
};

class GpuSession {
public:
    GpuSession() = default;
    ~GpuSession(); // 释放全部 OpenCL 资源
    GpuSession(const GpuSession&) = delete;
    GpuSession& operator=(const GpuSession&) = delete;

    // 初始化：选取设备、创建上下文/队列、编译内核。
    // err 非空时输出错误描述（中文）。返回是否就绪（available()）。
    // v3.2.1：外层异常兜底——任何 C++ 异常都转换为失败返回，绝不外抛（不崩溃）。
    bool init(std::string* err = nullptr);

    bool available() const noexcept { return m_ready; }
    // 是否真实物理 GPU（OpenCL CL_DEVICE_TYPE_GPU）。CPU 设备在 init 阶段即被拒绝，
    // 因此只有可用会话才可能返回 true；未就绪/CPU 设备恒为 false。
    bool isGpuDevice() const noexcept { return m_ready && m_impl != nullptr && m_device.isGpu; }
    // v3.19.0：最近一次 strict 自检是否通过（init 后为 false，selfCheck 成功后为 true，
    // 自检失败/运行期失效后为 false）。available() 语义保持不变（诊断仍可见）。
    bool selfCheckPassed() const noexcept { return m_selfCheckPassed.load(std::memory_order_relaxed); }
    // 运行期检测到设备/内核错误时，调用方可显式标记能力失效（不改变 available()）。
    void invalidateSelfCheck() noexcept { m_selfCheckPassed.store(false, std::memory_order_relaxed); }
    const GpuDeviceInfo& device() const noexcept { return m_device; }
    const std::string& modulePath() const noexcept { return m_modulePath; }
    const std::string& lastError() const noexcept { return m_lastError; }

    // 人类可读摘要（含模块来源、设备参数）
    std::string describe() const;

    // v3.19.0（strict-backend）：严格自检。实际执行并 CPU 对拍：
    //   - 设备必须是真实 CL_DEVICE_TYPE_GPU（非 CPU / 加速器）
    //   - 所有模式必需的内核都必须存在（缺任一 → 失败并给出内核名）
    //   - Java/Bedrock 字节与打包字扫描、window_scores、multi_farm_top_candidates、
    //     biome_weights_grid（v3.19.x，Java 1.18+ 群系权重；同时强制 cl_khr_fp64）、
    //     sample_ring_scores、sample_ring_scores_weighted、annulus_cov、pattern_stream、density_stream(_h1)、
    //     H1 相位（fill1/stage1、fill15/stage15、packed fillc15/stagec15）等 CPU parity
    //   - 一次有界（≤64MiB，按 maxMemAlloc 收缩）的分配/写入/回读探针
    // report 非空时写入逐项 PASS/FAIL 人类可读报告；失败时 err 给出首个具体原因。
    // 成功/失败会更新 selfCheckPassed()；本函数不抛异常。
    bool selfCheck(std::string* report = nullptr, std::string* err = nullptr);

    // 扫描矩形区域（区块坐标，含边界），结果写入 out（尺寸恰为 w*h，行主序）。
    // 与 CPU 判定（SlimeEngine::isSlimeChunk*）逐位一致。
    bool scanJava(int64_t worldSeed, int minX, int minZ, int w, int h,
                  std::vector<uint8_t>& out, std::string* err = nullptr);
    // v3.7.3：Java 版打包字扫描（每 64 个区块一个 64 位字，行主序；wpr = ceil(w/64)）
    bool scanJavaWords(int64_t worldSeed, int minX, int minZ, int w, int h,
                       std::vector<uint64_t>& out, std::string* err);

    // v3.16.x 原型（默认关闭）：X/Z 相位复用打包字填充。
    //   覆盖几何：base tile [baseX, baseX+tileW) x [baseZ, baseZ+tileH) 的
    //   2 个 x 相位（步进 2^17）x nBand 个 z 带；输出平面优先（plane = k*nBand+b），
    //   每平面行主序 packed ulong（与 scanJavaWords 相同的 word 布局，wpr = ceil(tileW/64)）。
    //   仅当环境变量 SLIME_GPU_PHASE_WORDS=1、nBand ∈ {4,8,15} 且坐标/尺寸不溢出 int32 时
    //   才执行；否则返回 false（调用方应回退逐平面 scanJavaWords）。
    //   输出中的 rare-rejection 命中由 host 用 slime::findJavaRareHits OR 修正
    //   （SLIME_GPU_PHASE_NO_RARE=1 可关闭修正，仅用于诊断/A-B；
    //     SLIME_GPU_PHASE_TIMING=1 打印 kernel/read/merge 耗时拆分）。
    bool scanJavaWordsPhase(int64_t worldSeed, int baseX, int baseZ, int tileW, int tileH,
                            int nBand, std::vector<uint64_t>& out, std::string* err);

    // v3.7.4：基岩版打包字扫描（回读量 1/8）
    bool scanBedrockWords(int minX, int minZ, int w, int h, std::vector<uint64_t>& out,
                          std::string* err);

    // v3.8.1（流程优化）：全 GPU 流式窗口计数扫描（判定 + 窗口统计都在 GPU，只回传命中）
    struct WindowCountHit {
        int x = 0;
        int z = 0;
        unsigned char count = 0;   // 窗口内史莱姆区块数（≤ 255；windowSize > 15 时调用方不用流式）
    };
    // v3.16.x 原型（默认关闭；SLIME_RING_H1_PHASE=1 启用）：H1 相位复用分组原型。
    //   覆盖几何（显式、可验证）：group (gi,gj) 的基 tile 原点 =
    //     (baseX + gi*256, baseZ + gj*256)，gi<groupsX, gj<groupsZ；
    //   每组含 2*nBand 个 tile 平面（平面 p = k*nBand+b，tile 原点 = 基 tile 原点 +
    //   (k*2^17, b*2^17)，k∈{0,1}，b∈[0,nBand)），每个 tile 填 272×270 bitmap
    //   （锚点 = 左上 256×256，步长 256 的锚点网格），再做与 density_stream_h1 相同的
    //   阶段 A/B，按 [axMin,axMax]×[azMin,azMax] 过滤后以相同 dens_h1_emit 语义发射。
    //   nBand 仅支持 1/15（编译期展开）；未启用、参数/几何越界 → 返回 false（调用方回退旧 H1）。
    //   host 用 slime::findJavaRareHits 预计算 rare 命中并注入阶段内核
    //   （SLIME_H1_PHASE_NO_RARE=1 可关闭，仅诊断用）；SLIME_H1_PHASE_TIMING=1 打印拆分。
    //   outBitmap 非空时按 group→plane→row(270)→word(9) 回读 bitmap（uint；仅供探针/诊断）。
    struct H1PhaseParams {
        int64_t worldSeed = 0;
        int baseX = 0, baseZ = 0;       // group(0,0) 基 tile 原点（区块坐标）
        int groupsX = 0, groupsZ = 0;   // 每轴 group 数（≥1）
        int nBand = 15;                 // 1 或 15
        int thr = 41;                   // 15×15 窗口阈值（1..225）
        int axMin = 0, axMax = 0, azMin = 0, azMax = 0;  // 锚点过滤范围（含端点）
        uint32_t maxHits = 0;
        int mode = 0;                   // 0 = 全部命中（距离直方图），1 = 只回写 d2<=cutoffD2
        int bucketShift = 0;
        int64_t start2x = 0, start2z = 0, cutoffD2 = 0;
    };
    bool h1PhaseGroups(const H1PhaseParams& p, std::vector<WindowCountHit>& out,
                       uint32_t* outTotal, std::string* err,
                       std::vector<uint32_t>* outBitmap = nullptr);

    // v3.16.x 生产接入（默认关闭；SLIME_RING_H1_PHASE=1）：H1 相位路径的
    // `scanWindowCounts` 语义包装。输入是锚点区域 [axMin,axMax]×[azMin,azMax]（含端点，
    // 窗口左上角坐标），按 256 步长锚点 tile 划分、按 2P×15P group 覆盖块小批派发
    // （避免全图 bitmap 一次分配）。输出语义与 `scanWindowCounts` 通用路径一致：
    //   hits 全量（total 可能 > maxHits，此时只回传前 maxHits 条并置 truncated）、
    //   total/maxHits 计数、mode 0/1、start2x/start2z/cutoffD2、1024 桶 hist。
    // 覆盖效率不足（低于 SLIME_H1_PHASE_MIN_EFF，默认 0.5）或几何/参数不满足时返回 false，
    // 调用方应回退旧 H1 内核（不会改变任何默认行为）。
    struct H1PhaseScanResult {
        std::vector<WindowCountHit> hits;
        uint32_t total = 0;      // 发射总数（可能 > maxHits）
        bool truncated = false;  // total > maxHits
        uint32_t hist[1024] = {};
        int bucketShift = 0;
        double fillEfficiency = 0.0;  // 需要 tile / 实际填充 tile
        long long filledTiles = 0;
        long long neededTiles = 0;
    };
    bool h1PhaseScanCounts(int64_t worldSeed, int axMin, int axMax, int azMin, int azMax, int thr,
                           uint32_t maxHits, int mode, int64_t start2x, int64_t start2z,
                           int64_t cutoffD2, const std::atomic<bool>& cancel,
                           H1PhaseScanResult& out, std::string* err);

    // 相位路径开关/覆盖效率估算（供 scanWindowCounts / prescanSeeds 判断是否可能走相位路径）。
    // 默认策略：AMD 设备自动启用（仍受覆盖效率门禁约束）；其他厂商需 SLIME_RING_H1_PHASE=1。
    // SLIME_RING_H1_PHASE=0 可强制关闭，=1 可强制开启任何厂商。
    bool h1PhaseProductionEnabled() const;
    // 显式算法档位使用：仅影响当前线程的 H1 相位开关。
    //   mode=1 强制开启（任何厂商，忽略自动门禁）；mode=0 恢复自动；mode=-1 强制关闭。
    static void setH1PhaseThreadOverride(int mode);
    static bool h1PhaseEnvEnabled();
    static double h1PhaseMinEfficiency();
    static double h1PhaseCoverageEfficiency(int axMin, int axMax, int azMin, int azMax);

    // v3.8.4：严格图案流式匹配（一个变体一次调用）
    bool patternStream(int64_t worldSeed, bool bedrock, int rows, int cols, int w, int h, int axMin,
                       int axMax, int azMin, int azMax, const uint32_t* enableMasks,
                       const uint32_t* greenMasks, uint32_t maxHits, const std::atomic<bool>& cancel,
                       std::vector<WindowCountHit>& out, std::string* err,
                       bool* outTruncated = nullptr, uint32_t* outTotal = nullptr);

    bool scanWindowCounts(int64_t worldSeed, bool bedrock, int windowSize, int thr, int w, int h, int axMin,
                            int axMax, int azMin, int azMax, uint32_t maxHits, int64_t startX, int64_t startZ,
                            const std::atomic<bool>& cancel, std::vector<WindowCountHit>& out,
                            std::string* err, uint32_t* outTotal = nullptr,
                            bool earlyStop = false, int64_t earlyStopTarget = 0,
                            uint32_t keepTop = 0, bool* outTruncated = nullptr);   // v3.10.12.1：只回传最近的 keepTop 个（0=全部）

    // v3.15.1：批量计算 8 格点阵上 256x256 加权窗口得分（多人农场）。
    // slimeWords/chunkWeights 行主序；chunkWeights 为 1e9 定点权重。
    bool windowScores(const uint64_t* slimeWords, int wpr, const int64_t* chunkWeights,
                      int regionMinCX, int regionMinCZ, int regionW, int regionH,
                      int nxMin, int nxMax, int nzMin, int nzMax, int windowHalf,
                      std::vector<int64_t>& out, std::string* err);

    // v3.18.5：多人农场穷举候选池 top-K 预计算。
    // scores 为行主序得分表（nxCount x nzCount，原点 nxMin/nzMin）；bounds 每个位置
    // 4 个 int：minNx,maxNx,minNz,maxNz（含端点）。每个位置输出 poolN 个候选：
    // 按 score 降序、nz 升序、nx 升序；outIndices 为得分表 flat 索引。
    // 候选不足 poolN 时以 score=-1、index=-1 补齐。
    bool multiFarmTopK(const int64_t* scores, int nxMin, int nzMin, int nxCount, int nzCount,
                       const int32_t* bounds, int positionCount, int poolN,
                       std::vector<int64_t>& outScores, std::vector<int32_t>& outIndices,
                       std::string* err);

    // v3.19.x（strict-biome）：Java 1.18+ 群系权重整网格在 GPU 上生成。
    // 输入见 core/GpuBiomeWeight.h（默认/巨大化、large biomes、single biome；scale 1/4）。
    // 输出 w*h 个 int64（行主序，1e9 定点），逐格等于 CPU 回调
    //   llround(spawnWeight(biomeAtY(bx, weightY, bz, scale), platform) * 1e9)
    // 负 biome id → 0；非正/非有限权重 → 0。需要 biome_weights_grid 内核与
    // cl_khr_fp64（自检强制）；失败返回 false 并写入 err（严格模式不得回退 CPU）。
    bool chunkWeights(const slime::ChunkWeightRequest& req, std::vector<int64_t>& out,
                      std::string* err);

    // v3.7.6：环形覆盖（占用图逐行前缀和 → 每个候选中心的环带格数）
    bool annulusCoverage(const int* pref2d, int w, int h, int originX, int originZ, int step, int nx,
                         int nz, int firstX, int firstZ, int innerRadius, int outerRadius,
                         std::vector<int>& out, std::string* err);

    // v3.16.x: 任意采样中心的环形覆盖分数（GPU 直接判定，无整区域位图）。
    bool sampleRingScores(bool bedrock, int64_t worldSeed, const int32_t* centers, int count,
                          int k, int kk, const int32_t* kernel, std::vector<int32_t>& out,
                          std::string* err);

    // v3.19.0（strict-ring-weighted）：加权环形采样（sample_ring_scores_weighted）。
    //   weightMilli 为 int32 千分比权重表；映射规则见 slime_kernel.cl 的 srw_floor_div 注释。
    //   outBlocks = Σ kern；outWsum = Σ kern×weightMilli（与 CPU 加权粗扫 int32 sc 同口径）。
    bool sampleRingScoresWeighted(bool bedrock, int64_t worldSeed, const int32_t* centers, int count,
                                  int k, int kk, const int32_t* kernel, const int32_t* weightMilli,
                                  int weightStepBlocks, int weightOriginGX, int weightOriginGZ,
                                  int weightW, int weightH, int defaultWeightMilli,
                                  std::vector<int32_t>& outBlocks, std::vector<int32_t>& outWsum,
                                  std::string* err);

    // v3.19.x（strict-ring-gpu）：单玩家环形严格 1 格统计（GPU ring_strict_stats）。
    //   逐候选按 CPU 同口径构建 1:4 群系权重窗口（chunkWeights；Java 1.18+ 或 single-biome），
    //   再由 kernel 逐格累加 blocks / weight 并统计环带相交的史莱姆区块数。
    //   与 AfkPlanner::measureStrictForCandidates 同口径（见 core/SlimeEngine.h 请求说明）。
    //   失败返回 false 并写 err（严格模式调用方不得回退 CPU）。
    bool ringStrictStats(const slime::RingStrictStatsRequest& req,
                         slime::RingStrictStatsResult& out, std::string* err);

    // v3.19.x（strict-ring-gpu）：GPU 高度精修（单候选；HeightRefiner::refine 同口径）。
    //   粗步长 4 → ±4 细步长 1；H=0..24；返回 bestHeight/等高带/effectiveArea/coveredBlocks。
    //   1:4 群系权重由 chunkWeights 生成（Java 1.18+ 或 single-biome；useBiome=false 时纯格数）。
    bool refineRingHeight(const slime::RingHeightGpuRequest& req,
                          slime::RingHeightGpuResult& out, std::string* err);

    // v3.19.x（strict-ring-gpu）：批量高度精修（同几何/邻域/fixedHeight；sampleY 可按候选）。
    //   N 个候选一次提交：权重窗口/区块表/紧凑块表/评估/最终 profile 各一次 launch。
    bool refineRingHeights(const slime::RingHeightBatchRequest& req,
                           std::vector<slime::RingHeightGpuResult>& out, std::string* err);

    bool scanBedrock(int minX, int minZ, int w, int h,
                     std::vector<uint8_t>& out, std::string* err = nullptr);

private:
    struct Impl; // OpenCL 对象（避免本头文件依赖 CL 类型）
    Impl* m_impl = nullptr;
    bool m_ready = false;
    GpuDeviceInfo m_device;
    std::string m_modulePath;
    std::string m_lastError;
    std::string m_kernelBuildLog; // 内核构建输出（编译失败时并入错误信息）
    std::atomic<bool> m_selfCheckPassed{false}; // v3.19.0：严格自检通过标志（init 后复位）

    bool initImpl(std::string* err); // init() 的内部实现（由 init 的异常兜底包裹）

    bool buildProgram(std::string* err);
    bool buildBiomeProgram(std::string* err);
    // v3.19.x（strict-ring-gpu）：批量生成 per-candidate 群系权重窗口（ring_biome_weight_windows）。
    bool ringWeightWindows(int javaVersionId, int64_t seed, int worldGenType, int singleBiomeId,
                           int weightPlatform, int scale, const int* originX, const int* originZ,
                           const int* yBlocks, int count, int cellsPer, int cellsW, int cellsH,
                           int stepX, int stepZ, std::vector<int64_t>& out, std::string* err);
    bool ensureOutBuffer(size_t bytes, std::string* err);
    bool runScan(int version, int64_t seed, int minX, int minZ, int w, int h,
                 std::vector<uint8_t>& out, std::string* err);
};

} // namespace slimegpu
