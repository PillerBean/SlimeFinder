// v3.12.0：环形搜索、地图联动与挂机点逻辑。

#include <unordered_set>
#include <unordered_map>
#include <mutex>
#include <future>
#include <fstream>
#include <filesystem>
#include <cstring>

// v3.14.5（flow-ring-async）：环形规划的工作线程产物。
//   * 只在 worker 中写入，完成后由 GUI 线程的 finishRingSearch() 读取；
//   * 用 shared_ptr 传递，runRingSearch() 返回后不会留下悬空的栈引用；
//   * options 里含 weightAt/rowSlime 等 std::function（各自按值持有数据），可安全跨线程移动。
struct MainWindow::RingSearchResult {
    slime::AfkPlanOptions options;
    std::vector<slime::AfkCandidate> candidates;
    std::shared_ptr<slime::GpuScan> gpu;   // 预筛/覆盖计算用到的 GPU 会话（可为空）
    slime::Version version = slime::Version::Java;
    int64_t seed = 0;
    int biomeVersion = 0;
    slime::WorldGenOptions worldGen; // Java world type snapshot (default for Bedrock)
    Rect region;
    std::chrono::steady_clock::time_point started;
    double computeSecs = 0.0;
    int ringInner = 24;
    int ringOuter = 128;
    int spanX = 0;
    int spanZ = 0;
    int startX = 0;
    int startZ = 0;
    int targetCount = 1;
    int requestedTopN = 1;
    bool allowHomogeneousResults = false;
    int simDistance = 0;
    std::string bedrockVersionLabel;   // v3.16.x: Bedrock released-version profile label
    bool autoPrescan = false;
    bool bedrock = false;
    bool useBiomeWeight = true;   // v3.15.x：Java 环形是否按群系权重（默认开 = 旧行为）
    bool gpuScanEnabled = false;
    // v3.19.0（strict-backend）：本次是否严格 GPU（GPU 自检通过并注入 ⇒ 运行期 GPU 失败必须中止，
    //   不得回退 CPU）；gpuActivity 记录实际发生的 GPU 阶段（预筛/annulusCoverage/sampleRingScores）
    //   与“GPU 内核正在执行”忙标志，供硬件面板/遥测按实际后端显示，而不是按“请求过 GPU”。
    bool gpuRequired = false;
    slime::AfkGpuActivity gpuActivity;
    bool gpuFailed = false;        // 严格 GPU 模式已中止（原因见 gpuError）
    std::string gpuError;
    // 本次运行 GPU 是否真正参与预筛（QML 面板用）
    bool prescanUsed = false;
    bool prescanFallback = false;
    // v3.15.x（flow-k3-cache）：预筛种子来自缓存位图（cachePrescanSeeds）而非 GPU 全图扫描。
    bool cachePrescanUsed = false;
    bool cpuPrescanUsed = false;   // v3.18.x：无 GPU 时的 CPU 正方形预筛
    // v3.15.x（UX：撒点抽取随机化）：本档是否使用随机撒点、样本数与随机种子（日志/提示用）。
    bool scatterUsed = false;
    int scatterSamples = 0;
    uint64_t scatterSeed = 0;
    bool k3Used = false;
    bool phaseAccelerated = false;
    int k3Candidates = 0;
    bool cancelled = false;
    bool outOfMemory = false;
    bool emptyAfterFilter = false;
    // v3.15.x（UX-4）：环形搜索阶段（GUI 线程只读）——
    //   0=准备 1=预筛 2=基线精修 3=k3 上界复核 4=严格统计 5=建议挂机坐标 6=完成。
    //   原先环形搜索完全没有进度文字，底部「进度」页与顶部进度行都是空的，只有「反馈」有内容。
    std::atomic<int> phase{ 0 };
    bool heightRefined = false;   // v3.15.x：建议挂机坐标（高度精修）是否执行过
    int heightRefinedCount = 0;
    double heightRefineMs = 0.0;
    // v3.15.x（质量优化 Q2）：从预筛种子里按 chunk 级高度近似面积筛出的“高度种子候选”，
    //   已做过块级 HeightRefiner；并入最终候选池参与严格统计与折算面积排序。
    std::vector<slime::AfkCandidate> heightSeedCands;
    // v3.15.x（渐进式结果）：全图预筛期间先用快速抽样给出一批中间候选，GUI 立即显示；
    //   最终结果到达后由 finishRingSearch 整体替换。只允许 worker 写、GUI 线程消费一次。
    std::mutex interimMu;
    std::vector<slime::AfkCandidate> interimCandidates;
    bool interimAvailable = false;
    // v3.15.x（基岩精确提速）：基岩预筛种子与种子无关，可跨搜索复用（命中即免整图扫描）。
    std::atomic<bool> prescanCacheHit{ false };
    std::atomic<bool> cachePrescanHit{ false };
    bool recordPrescanCache = true;
    uint64_t prescanCacheMaxBytes = 0;
    std::atomic<bool> cacheNoticeShown{ false };
    std::atomic<int> uiPhaseAnnounced{ -1 };
    std::string prescanCacheDir;
    std::string appDir;
    uint64_t runId = 0;
};

bool MainWindow::ringPrescanCacheHitNow() const
{
    return m_ringUiState && (m_ringUiState->prescanCacheHit.load(std::memory_order_relaxed) ||
                             m_ringUiState->cachePrescanHit.load(std::memory_order_relaxed));
}

bool MainWindow::ringSearchUsesGpuNow() const
{
    return m_ringSearching && m_ringUiState &&
           m_ringUiState->gpuActivity.busy();
}

namespace {
// v3.15.x（UX-4）：环形搜索阶段名 —— 顶部进度行 progressStage 与底部「进度」流水共用，
//   避免两处各写一套映射。阶段编号与 RingSearchResult::phase 一致。
QString ringPhaseName(int phase)
{
    switch (phase) {
    case 1: return slime::ui::t("ui.ring_phase_prescan");
    case 2: return slime::ui::t("ui.ring_phase_base");
    case 3: return slime::ui::t("ui.ring_phase_k3");
    case 4: return slime::ui::t("ui.ring_phase_stats");
    case 5: return slime::ui::t("ui.ring_phase_height");
    case 6: return slime::ui::t("ui.ring_phase_finish");
    default: return slime::ui::t("ui.ring_phase_prepare");
    }
}

// CPU 正方形窗口预筛：无 GPU / 无缓存时的质量回退。
// 以自适应步长覆盖全范围采样 15x15 窗口，取覆盖率最高的若干窗口种子；
// 之后仍走 K3 上界复核 + 逐 chink 精修，而不是直接退化为随机快速抽样。
std::vector<slime::PrescanSeed> cpuSquarePrescanSeeds(const slime::AfkPlanOptions& o,
                                                       int minX, int maxX, int minZ, int maxZ,
                                                       int windowSize, double minCoverage,
                                                       int maxSeeds, const std::atomic<bool>* cancel)
{
    struct RankedSeed { int count; int cx; int cz; };
    struct Cmp {
        bool operator()(const RankedSeed& a, const RankedSeed& b) const { return a.count > b.count; }
    };
    const int win = (std::max)(3, (std::min)(15, windowSize));
    const int half = win / 2;
    const long long spanX = static_cast<long long>(maxX) - minX + 1;
    const long long spanZ = static_cast<long long>(maxZ) - minZ + 1;
    const long long axMax = maxX - win + 1;
    const long long azMax = maxZ - win + 1;
    if (spanX <= 0 || spanZ <= 0 || axMax < minX || azMax < minZ) return {};
    const long long cells = spanX * spanZ;
    const long long anchorTarget = 300000;
    int step = 1;
    if (cells > anchorTarget) {
        step = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(cells) /
                                                    static_cast<double>(anchorTarget))));
        step = (std::max)(1, step);
    }
    int minCount = static_cast<int>(std::ceil(minCoverage * win * win));
    // 大范围时采样窗很稀疏；沿用 20% 阈值可能一个种子都找不到。降低到 10% 再交给 K3 复核，
    // 比回退随机快速抽样更接近完整预筛的分发质量。
    if (cells > 4000000LL) minCount = (std::max)(8, minCount / 2);
    std::priority_queue<RankedSeed, std::vector<RankedSeed>, Cmp> top;
    long long inspected = 0;
    for (long long az = minZ; az <= azMax; az += step) {
        for (long long ax = minX; ax <= axMax; ax += step) {
            if ((++inspected & 1023) == 0 && cancel && cancel->load(std::memory_order_relaxed))
                return {};
            int count = 0;
            for (int dz = 0; dz < win; ++dz) {
                for (int dx = 0; dx < win; ++dx) {
                    if (slime::SlimeEngine::isSlimeChunk(o.version, o.worldSeed,
                                                         static_cast<int>(ax + dx),
                                                         static_cast<int>(az + dz)))
                        ++count;
                }
            }
            if (count < minCount) continue;
            const RankedSeed rs{ count, static_cast<int>(ax + half), static_cast<int>(az + half) };
            top.push(rs);
            while (static_cast<int>(top.size()) > maxSeeds) top.pop();
        }
    }
    std::vector<RankedSeed> ranked;
    ranked.reserve(top.size());
    while (!top.empty()) { ranked.push_back(top.top()); top.pop(); }
    std::sort(ranked.begin(), ranked.end(), [](const RankedSeed& a, const RankedSeed& b) {
        return a.count > b.count;
    });
    std::vector<slime::PrescanSeed> out;
    out.reserve(ranked.size());
    for (const RankedSeed& r : ranked) out.push_back(slime::PrescanSeed{ r.cx, r.cz, r.count });
    return out;
}

// ---------------------------------------------------------------------------
// v3.18.4.x：环形搜索的“重 CPU 派生数据”缓存（权重网格 / 高度种子候选）。
//
// 缓存命中（预筛种子缓存）时旧路径会跳过 GPU，随后在 CPU 上重算：
//   * 916x916 群系权重网格（原在 GUI 线程同步生成，约 2.3 s，直接卡住界面）；
//   * 4000 个预筛种子的 2D 加权排序 + top48 逐块 HeightRefiner（约 3.8 s，吃满 CPU）。
// 这两项只依赖 seed/版本/范围/worldgen/目标数等确定性参数，不依赖当次选择结果，
// 因此按参数缓存到应用缓存目录；同时把权重网格构建移入后台线程（不再阻塞 GUI）。
// ---------------------------------------------------------------------------
constexpr uint32_t kRingWeightGridSchema = 1;
constexpr uint32_t kRingHeightSeedSchema = 1;

std::filesystem::path ringCacheFsPath(const std::string& utf8)
{
    const std::u8string u8(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size());
    return std::filesystem::path(u8);
}

uint64_t ringCacheFnv1a(const void* data, size_t n)
{
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t ringCacheStrHash(const std::string& s)
{
    return ringCacheFnv1a(s.data(), s.size());
}

std::string ringCacheHex(uint64_t v)
{
    char buf[20] = { 0 };
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
    return std::string(buf);
}

struct RingWeightGridData {
    int gs = 0, x0 = 0, z0 = 0, w = 0, h = 0;
    std::shared_ptr<std::vector<float>> data;
    bool valid() const
    {
        return data && gs > 0 && w > 0 && h > 0 &&
               data->size() == static_cast<size_t>(w) * static_cast<size_t>(h);
    }
};

#pragma pack(push, 1)
struct RingWeightGridHeader {
    char magic[8];
    uint32_t schema;
    int32_t versionId;
    int32_t platform;
    int32_t worldGenType;
    int32_t singleBiomeId;
    int32_t gs, x0, z0, w, h;
    int64_t seed;
    uint32_t count;
    uint32_t reserved;
    uint64_t keyHash;
    uint64_t payloadHash;
};
struct RingHeightSeedHeader {
    char magic[8];
    uint32_t schema;
    int32_t versionId;
    int32_t platform;
    int32_t useBiome;
    int32_t inner;
    int32_t outer;
    int32_t requestedTopN;
    int64_t seed;
    uint32_t count;
    uint32_t reserved;
    uint64_t keyHash;
    uint64_t payloadHash;
};
struct RingHeightSeedRec {
    int32_t x, z, chunkX, chunkZ;
    int32_t bestHeight, bandLo, bandHi, afkBaseY;
    uint8_t hasHeight;
    uint8_t reserved[3];
    double effectiveArea;
    double coveredWeight;
    int64_t heightBlocks;
    int64_t coveredBlocks;
};
#pragma pack(pop)

std::mutex g_ringWeightGridMemMu;
uint64_t g_ringWeightGridMemKey = 0;
std::shared_ptr<RingWeightGridData> g_ringWeightGridMem;

struct RingWeightGridPrep {
    RingWeightGridData data;
    bool cacheHit = false;
    bool gpuUsed = false;      // v3.19.x（strict-ring-gpu）：本次新生成由 GPU chunkWeights 完成
    bool gpuFailed = false;    // 严格 GPU：权重网格生成失败（不写 cache、不回退 CPU）
    std::string gpuError;
    double elapsedMs = 0.0;
};

RingWeightGridPrep prepareRingWeightGrid(int versionId, int64_t seed, const slime::WorldGenOptions& wg,
                                         slime::Platform platform, int gs, int x0, int z0, int w, int h,
                                         const std::string& cacheRoot, bool allowCache,
                                         const std::string& appVersion, const slime::GpuScan* gpu,
                                         bool gpuStrict)
{
    RingWeightGridPrep out;
    const auto t0 = std::chrono::steady_clock::now();
    const std::string key = "wg|app=" + appVersion + "|v=" + std::to_string(versionId) +
                            "|seed=" + std::to_string(seed) + "|wg=" + slime::worldGenKey(wg) +
                            "|p=" + std::to_string(static_cast<int>(platform)) +
                            "|gs=" + std::to_string(gs) + "|x0=" + std::to_string(x0) +
                            "|z0=" + std::to_string(z0) + "|w=" + std::to_string(w) +
                            "|h=" + std::to_string(h);
    const uint64_t keyHash = ringCacheStrHash(key);
    {
        std::lock_guard<std::mutex> lk(g_ringWeightGridMemMu);
        if (g_ringWeightGridMem && g_ringWeightGridMemKey == keyHash &&
            g_ringWeightGridMem->valid()) {
            out.data = *g_ringWeightGridMem;
            out.cacheHit = true;
            out.elapsedMs = std::chrono::duration<double, std::milli>(
                                std::chrono::steady_clock::now() - t0).count();
            return out;
        }
    }
    const std::string dir = cacheRoot + "/weightgrid_cache";
    const std::filesystem::path path = ringCacheFsPath(dir + "/" + ringCacheHex(keyHash) + ".bin");
    if (allowCache) {
        std::ifstream f(path, std::ios::binary);
        if (f) {
            RingWeightGridHeader hd{};
            f.read(reinterpret_cast<char*>(&hd), sizeof(hd));
            const bool headOk = f.good() && std::memcmp(hd.magic, "SFWGRID1", 8) == 0 &&
                                hd.schema == kRingWeightGridSchema && hd.versionId == versionId &&
                                hd.platform == static_cast<int>(platform) &&
                                hd.worldGenType == static_cast<int>(wg.type) &&
                                hd.singleBiomeId == wg.singleBiomeId && hd.gs == gs &&
                                hd.x0 == x0 && hd.z0 == z0 && hd.w == w && hd.h == h &&
                                hd.seed == seed && hd.count == static_cast<uint32_t>(w) * h &&
                                hd.keyHash == keyHash && hd.count <= 2000000u;
            if (headOk) {
                auto data = std::make_shared<std::vector<float>>(static_cast<size_t>(hd.count));
                f.read(reinterpret_cast<char*>(data->data()),
                       static_cast<std::streamsize>(data->size() * sizeof(float)));
                if (f.good() &&
                    ringCacheFnv1a(data->data(), data->size() * sizeof(float)) == hd.payloadHash) {
                    out.data.gs = gs;
                    out.data.x0 = x0;
                    out.data.z0 = z0;
                    out.data.w = w;
                    out.data.h = h;
                    out.data.data = data;
                    out.cacheHit = true;
                    {
                        std::lock_guard<std::mutex> lk(g_ringWeightGridMemMu);
                        g_ringWeightGridMem = std::make_shared<RingWeightGridData>(out.data);
                        g_ringWeightGridMemKey = keyHash;
                    }
                    out.elapsedMs = std::chrono::duration<double, std::milli>(
                                        std::chrono::steady_clock::now() - t0).count();
                    std::fprintf(stderr, "[环形] 权重网格缓存命中：%dx%d 格（跳过 CPU 群系采样）\n", w, h);
                    return out;
                }
            }
        }
    }
    // v3.19.x（strict-ring-gpu）：权重网格生成优先走 GPU chunkWeights（BiomeMap::genAreaAtY
    //   同口径）。注意 CPU genAreaAtY 对非 {1,4,16,64} 的 gs 会归一到 scale 4（r.x=floorDiv(x0*gs,4)，
    //   覆盖 w*4 方块）——GPU 请求按同一口径构造（scale=4、step=4、origin=x0*gs），逐值一致。
    std::vector<float> values;
    bool gpuUsed = false;
    const bool gpuEligible = gpu != nullptr && slime::gpuBiomeWeightSupportedForVersion(versionId);
    if (gpuEligible) {
        const int gpuScale = (gs == 1 || gs == 4 || gs == 16 || gs == 64) ? gs : 4;
        const int gpuStep = (gpuScale == gs) ? gs : 4;
        slime::ChunkWeightRequest rq;
        rq.javaVersionId = versionId;
        rq.seed = seed;
        rq.worldGenType = static_cast<int>(wg.type);
        rq.singleBiomeId = wg.singleBiomeId;
        rq.weightY = 39;
        rq.scale = gpuScale;
        rq.originBlockX = x0 * gs;
        rq.originBlockZ = z0 * gs;
        rq.w = w;
        rq.h = h;
        rq.stepX = gpuStep;
        rq.stepZ = gpuStep;
        rq.weightPlatform = static_cast<int>(platform);
        std::vector<int64_t> w64;
        std::string gerr;
        if (gpu->chunkWeights(rq, w64, &gerr) && w64.size() == static_cast<size_t>(w) * h) {
            values.resize(static_cast<size_t>(w) * h);
            for (size_t i = 0; i < values.size(); ++i)
                values[i] = static_cast<float>(static_cast<double>(w64[i]) * 1.0e-9);
            gpuUsed = true;
        } else if (gpuStrict) {
            out.gpuFailed = true;
            out.gpuError = "环形权重网格 GPU chunkWeights 失败：" +
                           (gerr.empty() ? std::string("内核返回失败") : gerr);
            out.elapsedMs = std::chrono::duration<double, std::milli>(
                                std::chrono::steady_clock::now() - t0).count();
            return out;
        } else {
            std::fprintf(stderr, "[环形] 权重网格 GPU 生成失败，回退 CPU（非严格）：%s\n",
                         gerr.empty() ? "内核返回失败" : gerr.c_str());
        }
    }
    if (!gpuUsed) {
        slime::BiomeMap biome;
        if (!biome.init(versionId, seed, wg)) {
            out.elapsedMs = std::chrono::duration<double, std::milli>(
                                std::chrono::steady_clock::now() - t0).count();
            return out;
        }
        std::vector<int> ids;
        if (!biome.genAreaAtY(gs, x0 * gs, 39, z0 * gs, w, h, ids) ||
            ids.size() != static_cast<size_t>(w) * h) {
            out.elapsedMs = std::chrono::duration<double, std::milli>(
                                std::chrono::steady_clock::now() - t0).count();
            return out;
        }
        values.resize(ids.size());
        for (size_t i = 0; i < ids.size(); ++i)
            values[i] = static_cast<float>(slime::spawnWeight(ids[i], platform));
        if (gpuStrict)
            std::fprintf(stderr, "[环形] 严格 GPU：版本 %d 的群系权重尚无 GPU 实现（仅 Java 1.18+），"
                                 "权重网格仍为 CPU 残差\n", versionId);
    }
    auto data = std::make_shared<std::vector<float>>(std::move(values));
    out.data.gs = gs;
    out.data.x0 = x0;
    out.data.z0 = z0;
    out.data.w = w;
    out.data.h = h;
    out.data.data = data;
    {
        std::lock_guard<std::mutex> lk(g_ringWeightGridMemMu);
        g_ringWeightGridMem = std::make_shared<RingWeightGridData>(out.data);
        g_ringWeightGridMemKey = keyHash;
    }
    out.gpuUsed = gpuUsed;
    std::fprintf(stderr, "[环形] 权重网格 %dx%d 格（1:%d 预取，%s，后台线程）\n", w, h, gs,
                 gpuUsed ? "GPU chunkWeights" : "CPU");
    if (allowCache) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (!ec) {
            RingWeightGridHeader hd{};
            std::memcpy(hd.magic, "SFWGRID1", 8);
            hd.schema = kRingWeightGridSchema;
            hd.versionId = versionId;
            hd.platform = static_cast<int>(platform);
            hd.worldGenType = static_cast<int>(wg.type);
            hd.singleBiomeId = wg.singleBiomeId;
            hd.gs = gs; hd.x0 = x0; hd.z0 = z0; hd.w = w; hd.h = h;
            hd.seed = seed;
            hd.count = static_cast<uint32_t>(data->size());
            hd.keyHash = keyHash;
            hd.payloadHash = ringCacheFnv1a(data->data(), data->size() * sizeof(float));
            std::filesystem::path tmp = path;
            tmp += ".tmp";
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (f) {
                f.write(reinterpret_cast<const char*>(&hd), sizeof(hd));
                f.write(reinterpret_cast<const char*>(data->data()),
                        static_cast<std::streamsize>(data->size() * sizeof(float)));
                f.close();
                if (f.good()) {
                    std::filesystem::remove(path, ec);
                    std::filesystem::rename(tmp, path, ec);
                    if (ec) std::filesystem::remove(tmp, ec);
                }
            }
        }
    }
    out.elapsedMs = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0).count();
    return out;
}

std::string ringHeightSeedCacheKey(int versionId, int64_t seed, const slime::WorldGenOptions& wg,
                                   slime::Platform platform, int requestedTopN, int inner, int outer,
                                   bool useBiome, const std::string& appVersion,
                                   const std::string& prescanIdentity)
{
    return "hs|app=" + appVersion + "|v=" + std::to_string(versionId) +
           "|seed=" + std::to_string(seed) + "|wg=" + slime::worldGenKey(wg) +
           "|p=" + std::to_string(static_cast<int>(platform)) +
           "|top=" + std::to_string(requestedTopN) + "|in=" + std::to_string(inner) +
           "|out=" + std::to_string(outer) + "|biome=" + (useBiome ? "1" : "0") +
           "|" + prescanIdentity;
}

bool loadRingHeightSeedCache(const std::string& cacheRoot, const std::string& key,
                             std::vector<slime::AfkCandidate>& out)
{
    out.clear();
    if (cacheRoot.empty() || key.empty()) return false;
    const uint64_t keyHash = ringCacheStrHash(key);
    const std::filesystem::path path =
        ringCacheFsPath(cacheRoot + "/heightseed_cache/" + ringCacheHex(keyHash) + ".bin");
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    RingHeightSeedHeader hd{};
    f.read(reinterpret_cast<char*>(&hd), sizeof(hd));
    if (!f.good() || std::memcmp(hd.magic, "SFHSEED1", 8) != 0 ||
        hd.schema != kRingHeightSeedSchema || hd.keyHash != keyHash ||
        hd.count == 0 || hd.count > 4096u) return false;
    std::vector<RingHeightSeedRec> recs(hd.count);
    f.read(reinterpret_cast<char*>(recs.data()),
           static_cast<std::streamsize>(recs.size() * sizeof(RingHeightSeedRec)));
    if (!f.good() ||
        ringCacheFnv1a(recs.data(), recs.size() * sizeof(RingHeightSeedRec)) != hd.payloadHash)
        return false;
    out.reserve(recs.size());
    for (const auto& r : recs) {
        if (r.hasHeight > 1 || r.bestHeight < 0 || r.bestHeight > 64 ||
            !std::isfinite(r.effectiveArea) || !std::isfinite(r.coveredWeight))
            return false;
        slime::AfkCandidate c;
        c.x = r.x; c.z = r.z;
        c.chunkX = r.chunkX; c.chunkZ = r.chunkZ;
        c.hasHeight = r.hasHeight != 0;
        c.bestHeight = r.bestHeight;
        c.heightBandLo = r.bandLo;
        c.heightBandHi = r.bandHi;
        c.afkBaseY = r.afkBaseY;
        c.effectiveArea = r.effectiveArea;
        c.coveredWeight = r.coveredWeight;
        c.heightBlocks = r.heightBlocks;
        c.coveredBlocks = r.coveredBlocks;
        out.push_back(c);
    }
    return true;
}

void saveRingHeightSeedCache(const std::string& cacheRoot, const std::string& key,
                             const std::vector<slime::AfkCandidate>& cands)
{
    if (cacheRoot.empty() || key.empty() || cands.empty() || cands.size() > 4096u) return;
    const uint64_t keyHash = ringCacheStrHash(key);
    const std::filesystem::path path =
        ringCacheFsPath(cacheRoot + "/heightseed_cache/" + ringCacheHex(keyHash) + ".bin");
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) return;
    std::vector<RingHeightSeedRec> recs(cands.size());
    for (size_t i = 0; i < cands.size(); ++i) {
        const auto& c = cands[i];
        RingHeightSeedRec& r = recs[i];
        r.x = c.x; r.z = c.z;
        r.chunkX = c.chunkX; r.chunkZ = c.chunkZ;
        r.bestHeight = c.bestHeight;
        r.bandLo = c.heightBandLo;
        r.bandHi = c.heightBandHi;
        r.afkBaseY = c.afkBaseY;
        r.hasHeight = c.hasHeight ? 1 : 0;
        r.effectiveArea = c.effectiveArea;
        r.coveredWeight = c.coveredWeight;
        r.heightBlocks = c.heightBlocks;
        r.coveredBlocks = c.coveredBlocks;
    }
    RingHeightSeedHeader hd{};
    std::memcpy(hd.magic, "SFHSEED1", 8);
    hd.schema = kRingHeightSeedSchema;
    hd.count = static_cast<uint32_t>(recs.size());
    hd.keyHash = keyHash;
    hd.payloadHash = ringCacheFnv1a(recs.data(), recs.size() * sizeof(RingHeightSeedRec));
    std::filesystem::path tmp = path;
    tmp += ".tmp";
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return;
    f.write(reinterpret_cast<const char*>(&hd), sizeof(hd));
    f.write(reinterpret_cast<const char*>(recs.data()),
            static_cast<std::streamsize>(recs.size() * sizeof(RingHeightSeedRec)));
    f.close();
    if (!f.good()) return;
    std::filesystem::remove(path, ec);
    std::filesystem::rename(tmp, path, ec);
    if (ec) std::filesystem::remove(tmp, ec);
}

} // namespace

void MainWindow::runRingSearch()
{
    if (!m_w) return;
    m_lastRingGpuInjected = false;   // v3.15.4：每次运行重新判定 GPU 注入（诊断）
    m_exactProgress = 0.0;
    m_exactProgressValid = false;
    // v3.14.5：环形规划在后台运行，同一时刻只允许一个。重复入口（命令终端/快捷键）
    //   等价于「取消当前」：先两阶段取消，完成后由 finishRingSearch 复位按钮。
    if (m_ringSearching || m_ringJob.active()) {
        m_ringCancel->store(true, std::memory_order_relaxed);
        m_ringJob.requestCancel();
        setStatus(slime::ui::tr(slime::ui::t("ui.dd9a9f769e57")));
        return;
    }
    // v3.10.12.12：图案模式下「区域形状」面板被隐藏，但环形单选按钮可能仍是 checked。
    //   这里必须优先按当前模式判断，否则会继续跑环形搜索并显示环形结果。
    if (m_w->strictRadio && m_w->strictRadio->isChecked()) {
        setStatus(slime::ui::tr(slime::ui::t("ui.53b2e9a1f672")));
        return;
    }
    const bool bedrock = m_w->bedrockRadio->isChecked();
    int64_t seed = 0;
    const bool seedOk = m_w->seedEdit &&
                        parseSeedForVersion(m_w->seedEdit->text(), bedrock ? slime::Version::Bedrock
                                                                           : slime::Version::Java,
                                            &seed);
    const int minX = m_w->minX->value(), maxX = m_w->maxX->value();
    const int minZ = m_w->minZ->value(), maxZ = m_w->maxZ->value();
    if (maxX < minX || maxZ < minZ) {
        setStatus(slime::ui::tr(slime::ui::t("ui.93ec3b99247b")));
        return;
    }
    if (!seedOk) {
        setStatus(slime::ui::tr(slime::ui::t("ui.d2d6c0b7fdb4")));
        return;
    }
    const int spanX = maxX - minX + 1, spanZ = maxZ - minZ + 1;
    // v3.5.16：环形范围跟随「半径」设定值（不再卡 4096x4096）。规划器改成按 z 带流式处理，
    //   内存与范围无关；这里只按「区块总数」兜底（4 亿区块 ≈ 1~3 秒），并给出耗时提示。
    {
        const long long cells = static_cast<long long>(spanX) * static_cast<long long>(spanZ);
        // v3.10.2（用户反馈：环形范围太小、无法全图）：上限放宽到 Java 整图规模
    //   （±1,875,000 区块 ⇒ 3,750,001² ≈ 1.4e13 格）。快速模式成本与面积无关（抽样），
    //   但全图级仍可能需要数分钟；状态栏给出提示，搜索期间可取消。
        if (cells > 16000000000000LL) {
            setStatus(slime::ui::tr(slime::ui::t("ui.dbcd349ec8e3")).arg(spanX).arg(spanZ));
            return;
        }
        if (cells > 1000000000000LL) {
            setStatus(slime::ui::tr(slime::ui::t("ui.84839e3c68cb"))
                          .arg(spanX)
                          .arg(spanZ));
        } else if (cells > 40000000LL) {
            std::fprintf(stderr, "[环形] 大范围：%dx%d 区块 = %.1f 万，预计 0.3~3 秒\n", spanX, spanZ,
                         static_cast<double>(cells) / 10000.0);
        }
    }
    // v3.15.x（耗时函数拟合）：环形搜索开始前用本机历史样本给出预计耗时（含缓存命中判断）。
    QString ringTimingText;
    bool ringTimingOk = false;
    if (m_settings.timingFitEnabled) {
        try {
        // appDirPath() 含中文，std::filesystem::path::string() 在非 UTF-8 ACP 下会抛异常；
        // 统一按 UTF-8 取字节串（与 PrescanSeedCache 的转换一致）。
        const auto appDirUtf8 = [this]() -> std::string {
            const std::u8string u8 = appDirPath().u8string();
            return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
        };
        const int predictMode = m_w->ringScanCombo ? m_w->ringScanCombo->currentData().toInt() : 0;
        bool cacheLikely = false;
        if (predictMode >= 2) {
            slime::PrescanParams pp;
            pp.version = bedrock ? slime::Version::Bedrock : slime::Version::Java;
            pp.worldSeed = seed;
            pp.minX = minX;
            pp.maxX = maxX;
            pp.minZ = minZ;
            pp.maxZ = maxZ;
            pp.windowSize = 15;
            pp.minCoverage = 0.20;   // v3.14：生产预筛阈值 0.18 -> 0.20（质量三 seed 验证一致，命中量/回写下降）
            pp.bandRows = 4096;
            pp.topPerBand = 512;
    pp.maxSeeds = 4000;
    pp.minSeparation = 16;
    if (!bedrock && m_worldGen.type != slime::WorldGenType::DefaultOrAmplified &&
        slime::isWorldGenSupportedForVersion(m_mapJavaVersionId, m_worldGen.type))
        pp.worldGenKey = slime::worldGenKey(m_worldGen);
            const std::string cacheDir = m_settings.cacheDir.isEmpty()
                                             ? appDirUtf8()
                                             : m_settings.cacheDir.toStdString();
            const int predictedTopN =
                (std::max)(1, static_cast<int>(m_w->targetCount ? m_w->targetCount->value() : 1));
            const std::string predictedGameVersion =
                bedrock ? (m_w->bedrockVersionCombo
                               ? m_w->bedrockVersionCombo->currentData().toString().toStdString()
                               : std::string("26.60"))
                        : std::to_string(m_mapJavaVersionId);
            const std::string bundledPrescan =
                appDirUtf8() + "/assets/prescan/bedrock_fullmap.seeds";
            std::vector<slime::PrescanSeed> cachedSeeds;
            if (bedrock) {
                const std::string key = slime::prescanSeedCacheKey(pp);
                std::vector<std::string> paths{ slime::prescanCachePath(cacheDir, true, 0, key),
                                                bundledPrescan };
                for (const auto& path : paths) {
                    std::string reason;
                    if (slime::loadPrescanSeedCacheChecked(
                            path, key, pp, predictedTopN, kAppVersion, predictedGameVersion,
                            path == bundledPrescan, cachedSeeds, &reason)) {
                        cacheLikely = true;
                        break;
                    }
                }
            } else {
                const std::string key = slime::javaPrescanSeedCacheKey(pp);
                const std::string path = slime::prescanCachePath(cacheDir, false, seed, key);
                std::string reason;
                if (slime::loadPrescanSeedCacheChecked(
                        path, key, pp, predictedTopN, kAppVersion, predictedGameVersion, false,
                        cachedSeeds, &reason)) {
                    cacheLikely = true;
                }
            }
        }
        slime::TimingContext tc;
        tc.kind = slime::TimingKind::Ring;
        tc.version = bedrock ? slime::Version::Bedrock : slime::Version::Java;
        // v3.15.4（GPU 开关审计）：预测的实际执行来源必须与本次运行一致 ——
        //   主开关已关闭/不可用 ⇒ CPU（0），不能因为「曾经检测到 GPU」就预测成 GPU 档。
        // v3.19.0（strict-backend）：一旦注入 GPU 即为严格 GPU 模式，预筛种子缓存不再参与，
        //   所以“缓存命中”不能把本次 GPU 运行预测成缓存路径。
        const bool ringGpuWillRun = gpuAccelerationEnabled() && m_gpuAvailable && m_gpuScan;
        const bool ringPrescanFromCacheLikely = cacheLikely && !ringGpuWillRun;
        tc.sourceClass = predictMode == 0 ? 0 : (ringPrescanFromCacheLikely ? 2 : (ringGpuWillRun ? 1 : 0));
        tc.variant = predictMode;
        tc.gpuUsed = tc.sourceClass == 1;
        tc.cacheUsed = ringPrescanFromCacheLikely;
        tc.threads = 1;
        const int64_t areaChunks = static_cast<int64_t>(spanX) * static_cast<int64_t>(spanZ);
        tc.workChunks = tc.sourceClass == 2 ? 0
                                            : (tc.sourceClass == 1
                                                   ? areaChunks
                                                   : (std::min)(areaChunks, int64_t{ 400000 }));
        tc.targetCount = m_w->targetCount ? m_w->targetCount->value() : 1;
        tc.deviceKey = slime::TimingModel::currentDeviceKey(
            ringGpuWillRun && m_gpuScan ? m_gpuScan->deviceName() : std::string());
        const auto prediction = slime::TimingModel::instance().predict(tc);
        if (prediction.ok) {
            ringTimingOk = true;
            ringTimingText = prediction.fromDefault
                                 ? slime::ui::t("ui.timing_predict_default").arg(prediction.seconds, 0, 'f', 1)
                                 : slime::ui::t("ui.timing_predict_info")
                                       .arg(prediction.seconds, 0, 'f', 1)
                                       .arg(prediction.lowSec, 0, 'f', 1)
                                       .arg(prediction.highSec, 0, 'f', 1)
                                       .arg(prediction.sampleCount)
                                       .arg(QString::fromStdString(prediction.modelName));
            slime::LogBus::info("[耗时拟合] 环形：" + ringTimingText.toStdString());
            std::fprintf(stderr, "[耗时拟合] 环形：%s\n", ringTimingText.toUtf8().constData());
            if (!prediction.formula.empty())
                std::fprintf(stderr, "[耗时拟合] 公式：%s\n", prediction.formula.c_str());
            if (!m_uiQuiet) {
                addFeedback(2, ringTimingText);   // Info：Success 级不显示
                statusBar()->showMessage(ringTimingText, 8000);
            }
        }
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "[耗时拟合] 预测异常：%s\n", ex.what());
        } catch (...) {
            std::fprintf(stderr, "[耗时拟合] 预测未知异常\n");
        }
    }
    // 环形模式此前没有“开始前预计耗时”弹窗；按扫描档位给出明确预估。
    if (!m_uiQuiet) {
        const int confirmMode = m_w->ringScanCombo ? m_w->ringScanCombo->currentData().toInt() : 0;
        QString model;
        if (confirmMode == 2) model = slime::ui::t("ui.ring_time_square");
        else if (confirmMode == 3) model = slime::ui::t("ui.ring_time_k3");
        else if (confirmMode == 4) model = slime::ui::t("ui.ring_time_phase");
        else if (confirmMode == 1) model = slime::ui::t("ui.ring_time_exact");
        else model = slime::ui::t("ui.ring_time_fast");
        QString body = slime::ui::t("ui.ring_time_confirm_body").arg(spanX).arg(spanZ).arg(model);
        if (ringTimingOk)
            body += slime::ui::t("ui.ring_time_predict")
                        .arg(ringTimingText.contains("约") ? ringTimingText : ringTimingText);
        const auto answer = QMessageBox::question(this, slime::ui::t("ui.ring_time_confirm_title"), body);
        if (answer != QMessageBox::Yes) return;
    }
    // v3.14.1（环形双平台隔离）：Java 固定 [24,128]；Bedrock 外沿由模拟距离决定。
    const bool ringBedrock = m_w->bedrockRadio && m_w->bedrockRadio->isChecked();
    const int kRingInner = 24;
    int kRingOuter = 128;
    if (ringBedrock) {
        const int simChunks = m_w->simDistance ? std::clamp(m_w->simDistance->value(), 4, 12) : 8;
        // v3.16.x：模拟距离 4 -> 24~44；>=6 -> 24~128（区块 taxicab mask 由分层模型处理）
        kRingOuter = (simChunks <= 4) ? 44 : 128;
    }
    slime::AfkPlanOptions o;
    const slime::WorldGenOptions ringWorldGen =
        (!ringBedrock && slime::isWorldGenSupportedForVersion(m_mapJavaVersionId, m_worldGen.type))
            ? m_worldGen : slime::WorldGenOptions{};
    o.worldGen = ringWorldGen;
    o.area = slime::Rect{ minX, maxX, minZ, maxZ };
    o.radius = kRingOuter;
    m_lastRingOuter = kRingOuter;   // v3.6.18：自检/状态可见的有效外沿
    o.innerRadius = kRingInner;
    o.topN = (std::max)(1, static_cast<int>(m_w->targetCount ? m_w->targetCount->value() : 5));
    const int requestedTopN = o.topN;
    // v3.15.x（质量优化，Q1）：高度感知重排需要更大的候选池 —— 规划器先多给一些 2D 候选，
    //   再按“最佳 H 下的折算面积”重排后截断到 requestedTopN。
    //   requestedTopN 仍是“最终目标数量/最小间距”的口径（反馈、提示、列表都用它）。
    //   “撒点抽取”档主打速度 ⇒ 只扩到 8；质量档（预筛/复核/暴力）扩到 32。
    {
        const int scanModeEarly = m_w->ringScanCombo ? m_w->ringScanCombo->currentData().toInt() : 0;
        const int poolMin = (scanModeEarly == 0) ? 8 : 32;
        o.topN = (std::max)(requestedTopN, poolMin);
    }
    // 同质化关闭时不扩大候选池：质量种类不足时返回少于 N，并明确提示。
    o.minCoverage = (m_w->minCoverageEnabled && m_w->minCoverageEnabled->isChecked() && m_w->minCoverage)
                    ? (std::max)(0.0, (std::min)(1.0, m_w->minCoverage->value()))
                    : 0.0;
    // v3.6.0：目标数量较大时放宽最小间距（24 → 8 区块），否则密集区域挑不出足够多结果
    o.minSeparation = (requestedTopN > 8) ? 8 : 24;
    o.coarseStep = std::clamp(m_settings.ringCoarseStep, 1, 64);
    // v3.10.3 / v3.18.x：只有「快速」允许无上限抽样；平衡限制粗扫强度，
    //   精确不使用自动粗扫（由 scanStride=1 逐区块处理）。
    {
        const int coarseMode = m_w->ringScanCombo ? m_w->ringScanCombo->currentData().toInt() : 0;
        const int64_t spanBlocks = static_cast<int64_t>((std::max)(spanX, spanZ)) * 16;
        int64_t autoStep = 1;
        int maxStep = 1;
        if (coarseMode == 1) {
            // 精确：强制 1 格粗扫，不再沿用设置里的 4 格
            o.coarseStep = 1;
            autoStep = 1;
        } else if (coarseMode == 3) {
            // 平衡：保持历史质量基准使用的 coarseStep，不做自动放大
            autoStep = o.coarseStep;
            maxStep = o.coarseStep;
        } else {
            autoStep = std::clamp<int64_t>(spanBlocks / 512, 1, 1 << 20);
            maxStep = 1 << 20;
        }
        if (autoStep > o.coarseStep) {
            std::fprintf(stderr, "[环形] 精度档位=%d：粗扫步长 %d → %lld（上限 %d）\n",
                         coarseMode, o.coarseStep, static_cast<long long>(autoStep), maxStep);
            o.coarseStep = static_cast<int>(autoStep);
        }
    }
    o.statBands = std::clamp(m_settings.ringStatBands, 1, 16);
    // v3.7.6：环形覆盖可交给 GPU；v3.16.x 起 GPU 启用时不再因区域小自动跳过。
    // v3.19.0（strict-backend）：只要注入了 GPU 会话（= 自检通过）就进入严格 GPU 模式 ——
    //   gpuRequired=true 会禁止预筛种子缓存/CPU 预筛/annulus/sample 的静默 CPU 回退；
    //   运行期 GPU 失败会带明确原因中止本次环形搜索，而不是切到 CPU 继续。
    // v3.15.4（GPU 开关审计）：是否注入 GPU 必须看**主开关实时状态**（gpuScanForNewRun）；
    //   不能只看 m_gpuScan/m_gpuAvailable（那是上次检测结果）——旧实现导致「先勾选探测成功、
    //   再取消勾选」后环形搜索仍把 GpuScan 传给预筛/覆盖计算，GPU 继续工作。
    {
        const bool needProbe = gpuAccelerationEnabled() && (!m_gpuProbeDone || !m_gpuAvailable);
        if (needProbe) {
            if (!m_uiQuiet) {
                setStatus(slime::ui::tr(slime::ui::t("ui.85e816a88b92")));
                QApplication::setOverrideCursor(Qt::WaitCursor);
                QCoreApplication::processEvents(QEventLoop::AllEvents, 30);
            }
        }
        o.gpuScan = gpuScanForNewRun();
        o.gpuRequired = (o.gpuScan != nullptr);
        if (needProbe && !m_uiQuiet) QApplication::restoreOverrideCursor();
    }
    m_lastRingGpuInjected = (o.gpuScan != nullptr);
    std::fprintf(stderr, "[环形] 后端：%s\n",
                 o.gpuRequired ? "GPU（严格：gpuRequired，运行期不回退 CPU）" : "CPU（不注入 GPU）");
    applyGpuRuntimeTuningEnv();   // v3.15.4：次级 GPU 选项在环形任务开始时同样生效
    // v3.5.17：0 = 快速（粗扫+精修），1 = 精确（逐区块）
    // v3.10.12.11：2 = 自动正方形预筛 + 环形精修
    // v3.15.x：3 = 方形预筛 + k=3 环带上界复核 + 精修
    const int ringScanMode = m_w->ringScanCombo ? m_w->ringScanCombo->currentData().toInt() : 0;
    const bool k3Mode = (ringScanMode == 3);
    const bool phaseMode = false;   // v3.16.2.2: 相位加速档已移除；保留内部兼容分支
    const bool autoPrescan = k3Mode || phaseMode;
    o.scanStride = (ringScanMode == 1) ? 1 : 0;
    // v3.15.x（UX：撒点抽取随机化）：「撒点抽取」（档位 0）改为真随机撒点 —— 每次运行不同；
    //   预筛精修 / k3 上界复核 / 暴力遍布保持确定性（可复现）。
    if (ringScanMode == 0) {
        const long long cells = static_cast<long long>(spanX) * spanZ;
        long long samples = (std::max)(512LL, cells / 2);
        samples = (std::min)(samples, 400000LL);
        samples = (std::min)(samples, cells);
        uint64_t seed =
            static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) *
                0x9E3779B97F4A7C15ULL ^
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(this));
        if (const char* ss = std::getenv("SLIME_RING_SCATTER_SEED")) {
            char* endp = nullptr;
            const unsigned long long v = std::strtoull(ss, &endp, 10);
            if (endp != ss) seed = static_cast<uint64_t>(v);   // 诊断/GPU-CPU A/B 可复现
        }
        o.scatterSamples = static_cast<int>(samples);
        o.scatterSeed = seed;
        std::fprintf(stderr, "[环形] 撒点抽取：随机撒点 %d 个（种子 %llu，范围 %lld 区块）\n",
                     o.scatterSamples, static_cast<unsigned long long>(seed), cells);
    }
    // v3.18.x：精确档解除 400 万格拦截。规划器使用有界候选池/逐带扫描，
    // 大范围允许启动；取消检查保持不变，绝不自动降级为抽样。
    const slime::Version v = bedrock ? slime::Version::Bedrock : slime::Version::Java;
    o.version = v;
    o.worldSeed = seed;
    // v3.15.x: Bedrock 且缓存完整覆盖本区域时，环形/k3 的 predicate 直接读缓存。
    // v3.19.0（strict-backend）：严格 GPU 模式不得把缓存位图当作判定来源（GPU 直接按种子计算），
    //   所以此时不构建 CacheManager（o.cache 保持空）。
    std::shared_ptr<slime::CacheManager> ringCache;
    if (!o.gpuRequired && bedrock && m_w->useCache && m_w->useCache->isChecked() && m_cacheStore) {
        const slime::cache::CacheSnapshot snap = m_cacheStore->snapshot();
        if (m_cacheStore->coversRange(snap, o.area)) {
            auto cm = std::make_shared<slime::CacheManager>();
            std::string err;
            if (m_cacheStore->fillCacheManagerRange(snap, *cm, o.area, &err) && cm->hasData()) {
                ringCache = cm;
                o.cache = cm.get();
                Logger::info("环形缓存：区域完整覆盖，使用 CacheManager");
            }
        }
    }
    const auto pred = [v, seed, ringCache](int cx, int cz) {
        if (ringCache) {
            const int hit = ringCache->lookup(cx, cz);
            if (hit >= 0) return hit == 1;
        }
        return slime::SlimeEngine::isSlimeChunk(v, seed, cx, cz);
    };
    // v3.5.15：Java 版给规划器一个「整行批量判定」回调（行基座只算一次，占用图快数倍）
    // v3.15.5：同时给 64 位打包版本（AVX2 16-lane；占用图/精修窗口按字遍历命中位）。
    if (!bedrock) {
        o.rowSlime = [seed](int cz, int cx0, int n, uint8_t* out) {
            slime::SlimeEngine::fillSlimeRowJava(seed, cz, cx0, n, out);
        };
        o.rowSlimeWords = [seed](int cz, int cx0, int n, uint64_t* outWords) {
            slime::SlimeEngine::fillSlimeRowJavaWords(seed, cz, cx0, n, outWords);
        };
    }
    // v3.15.x：群系权重可关（仅 Java 环形）。默认勾选 = 与旧行为完全一致；
    //   关闭后不建群系图、不设 weightAt，排序/统计退化为纯方块数口径（Bedrock 始终如此）。
    const slime::Platform weightPlatform = bedrock ? slime::Platform::Bedrock : slime::Platform::Java;
    o.platform = weightPlatform;
    // v3.14.1（用户要求）：群系折算默认双平台生效，移除开关。
    //   Java/Bedrock 使用各自 spawn weight 表；Bedrock 1.18+ 与 Java 同种子群系一致。
    //   Bedrock 1.18 以前群系生成不同，内部回退纯方块数，避免用 Java 群系算错权重。
    bool bedrockLegacy = false;
    if (bedrock) {
        const QString bv = m_w->bedrockVersionCombo ? m_w->bedrockVersionCombo->currentData().toString() : QString();
        const QStringList parts = bv.split(QLatin1Char('.'));
        if (parts.size() >= 2 && parts[0].toInt() == 1 && parts[1].toInt() < 18) bedrockLegacy = true;
    }
    const bool useBiomeWeight = !bedrockLegacy;
    if (bedrockLegacy) {
        std::fprintf(stderr, "[环形] Bedrock 1.18 以前群系与 Java 不同：本次回退纯方块数口径\n");
    }
    // v3.18.4.x：权重网格构建移入后台线程（并与 GPU 预筛重叠），不再在 GUI 线程同步执行；
    //   结果按 seed/版本/范围/worldgen/网格档位缓存（内存 + 磁盘），缓存命中时跳过 CPU 生成。
    //   具体在 ringRunner 内 prepareRingWeightGrid() 完成并设置 o.weightAt。
    // v3.6.19：环形搜索同样要先清掉上一次的结果（此前只有引擎路径清），
    //   否则「环形搜索无果」时列表/地图仍显示旧内容，切换方式后看起来像没生效。
    clearResultsForNewSearch();
    // v3.14.5（flow-ring-async）：环形规划完全异步 —— 结果放进 shared_ptr，
    //   runRingSearch() 只准备参数、切运行态并启动 SearchJob，随后立即返回。
    auto state = std::make_shared<RingSearchResult>();
    state->options = std::move(o);
    // v3.19.0（strict-backend）：把状态对象里的 GPU 观测/错误缓冲挂到规划选项上
    //   （options 会被按值复制进 plan / base / planChunkCoarse 等，指针随之共享）。
    state->gpuRequired = state->options.gpuRequired;
    state->options.gpuActivity = &state->gpuActivity;
    state->options.gpuError = &state->gpuError;
    state->version = v;
    state->seed = seed;
    state->biomeVersion = m_mapJavaVersionId;
    state->worldGen = ringWorldGen;
    state->region = slime::Rect{ minX, maxX, minZ, maxZ };
    state->started = std::chrono::steady_clock::now();
    state->ringInner = kRingInner;
    state->ringOuter = kRingOuter;
    state->spanX = spanX;
    state->spanZ = spanZ;
    state->startX = m_w->startX ? startChunkX() : 0;
    state->startZ = m_w->startZ ? startChunkZ() : 0;
    {
        const std::u8string u8 = appDirPath().u8string();
        const std::string appDirUtf8(reinterpret_cast<const char*>(u8.data()), u8.size());
        state->prescanCacheDir = m_settings.cacheDir.isEmpty()
                                     ? appDirUtf8
                                     : m_settings.cacheDir.toUtf8().toStdString();
        state->appDir = appDirUtf8;
    }
    state->recordPrescanCache = !m_w->recordPrescanCache || m_w->recordPrescanCache->isChecked();
    state->prescanCacheMaxBytes = static_cast<uint64_t>((std::max)(1, m_settings.prescanCacheMaxMB)) * 1024ULL * 1024ULL;
    state->targetCount = (std::max)(1, static_cast<int>(m_w->targetCount ? m_w->targetCount->value() : 1));
    state->requestedTopN = requestedTopN;
    // v3.15.x（P1）：结果同质化现在由搜索页「结果要求」里的可见开关决定（方案预设会同步勾选）。
    state->allowHomogeneousResults =
        m_w->allowHomogeneous ? m_w->allowHomogeneous->isChecked() : m_settings.allowHomogeneousResults;
    state->scatterUsed = (o.scatterSamples > 0);
    state->scatterSamples = o.scatterSamples;
    state->scatterSeed = o.scatterSeed;
    state->simDistance = m_w->simDistance ? m_w->simDistance->value() : 0;
    state->bedrockVersionLabel = (m_w->bedrockVersionCombo
                                      ? m_w->bedrockVersionCombo->currentData().toString()
                                      : QStringLiteral("26.60"))
                                     .toStdString();
    state->autoPrescan = autoPrescan;
    state->k3Used = k3Mode;
    state->phaseAccelerated = phaseMode;
    state->bedrock = bedrock;
    state->useBiomeWeight = useBiomeWeight;
    state->gpuScanEnabled = (state->options.gpuScan != nullptr);
    // 预筛/覆盖计算用到的 GPU 会话用 shared_ptr 持有，避免后台线程读到已被释放的成员。
    // v3.15.4（GPU 开关审计）：只有本次真的注入了 GPU 才把会话交给后台任务；
    //   旧实现无条件按 m_gpuScan && m_gpuAvailable 传，等于绕过主开关。
    if (state->options.gpuScan) state->gpu = m_gpuScan;

    m_ringCancel->store(false, std::memory_order_relaxed);
    m_activeSearchUsesGpu = m_lastRingGpuInjected;
    m_ringSearching = true;
    m_ringFinishDiscard = false;
    // v3.14.1：环形搜索期间同样锁死全部搜索条件（取消后恢复）。
    setInputsEnabled(false);
    // v3.15.x（UX-4）：环形搜索接进度体系 —— 顶部进度行（阶段/已用时）+ 底部「进度」流水。
    //   此前环形只有忙碌进度条，底部「进度」页永远空白（反馈页反而正常），用户已反馈。
    m_ringUiState = state;
    m_searchStartMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::system_clock::now().time_since_epoch())
                          .count();
    m_streamScanned = 0;
    m_streamTick = 0;
    if (m_elapsedTimer) m_elapsedTimer->start(200);
    if (m_streamTimer) m_streamTimer->start(500);
    if (m_w->progressStage) m_w->progressStage->setText(ringPhaseName(0));
    if (m_w->searchStage) m_w->searchStage->setText(slime::ui::t("ui.ring_progress_started"));
    if (m_w->progressElapsed) m_w->progressElapsed->setText(slime::ui::t("ui.1bb9e1587450").arg(0.0, 0, 'f', 1));
    if (m_w->progressEta) m_w->progressEta->setText(slime::ui::t("ui.f00785313fdc"));
    if (m_w->progressInfo) m_w->progressInfo->setText(slime::ui::t("ui.ring_progress_started"));
    {
        const QString scanText = phaseMode ? slime::ui::t("ui.ring_scan_phase")
                                        : (k3Mode ? slime::ui::t("ui.ring_scan_k3")
                                                  : (autoPrescan ? slime::ui::t("ui.7ae0cd5f9a0b")
                                                                 : ((state->options.scanStride == 1)
                                                                        ? slime::ui::t("ui.277ba15949a6")
                                                                        : slime::ui::t("ui.6c29e3499ee0"))));
        setStatus(slime::ui::tr(slime::ui::t("ui.09d9fb4b92b6"))
                      .arg(spanX).arg(spanZ).arg(scanText));
    }
    // v3.6.0（用户反馈：点开始后按钮卡在"按下"、取消不可点）——
    //   一开始就切到运行态，并把按钮的按下/焦点状态清掉
    if (m_w->start) {
        m_w->start->setDown(false);
        m_w->start->clearFocus();
        m_w->start->setEnabled(false);
    }
    if (m_w->cancel) m_w->cancel->setEnabled(true);
    if (m_w->progress) {
        m_w->progress->setStyleSheet(QString());
        m_w->progress->setRange(0, 0);   // v3.5.26：环形没有细粒度进度 → 忙碌滚动
        if (m_w->progressPercent) m_w->progressPercent->setText(QStringLiteral("…"));
    }
    // v3.14.5（flow-ring-async）：工作线程只做纯计算，结果/标志直接写入 shared state；
    //   捕获的都是值拷贝（含 state），runRingSearch() 返回后不会悬空。
    // v3.15.x（flow-ring-cancel2）：取消标志也按值捕获 shared_ptr —— worker 不再通过 this
    //   访问 MainWindow 成员，窗口析构时即使线程被安全丢弃也不会 UAF。
    const auto ringCancel = m_ringCancel;
    // v3.15.x（flow-k3-cache）：ringCache 按值捕获 shared_ptr —— 后台线程可安全读取位图，
    //   且生命周期不再依赖 runRingSearch 的栈（pred 也持有同一份引用）。
    const auto ringRunner = [state, ringCancel, ringCache, autoPrescan, k3Mode, phaseMode, minX, maxX, minZ, maxZ, v,
                             seed, pred, bedrock, weightPlatform](const SearchOptions&,
                                      const std::atomic<bool>& jobCancel,
                                      const ProgressFn&) -> SearchOutcome {
        // v3.5.26：后台降到「低于普通」优先级，避免把 UI 线程饿死（精确模式尤其明显）
#ifdef _WIN32
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
        // Algorithm tier: phase mode forces H1 phase for this worker thread.
        slimegpu::setH1PhaseThreadOverride(phaseMode ? 1 : 0);
        // 引用 state 里的成员：写法与同步版一致，但生命周期由 shared_ptr 保证。
        auto& o = state->options;
        auto& cands = state->candidates;
        const int biomeVersionForStats = state->biomeVersion;
        auto& ringEmptyAfterFilter = state->emptyAfterFilter;
        auto& ringOutOfMemory = state->outOfMemory;
        auto& prescanUsed = state->prescanUsed;
        auto& prescanFallback = state->prescanFallback;
        auto& ringCancelled = state->cancelled;
        const bool gpuStrict = state->options.gpuRequired;
        const auto cancelRequested = [&jobCancel, ringCancel]() {
            return jobCancel.load(std::memory_order_relaxed) ||
                   ringCancel->load(std::memory_order_relaxed);
        };
        if (cancelRequested()) ringCancel->store(true, std::memory_order_relaxed);
        // v3.19.x（strict-ring-gpu）：严格 GPU 模式下的高度精修（主阶段 + AFK 联合精修 +
        //   高度种子候选）统一走 GpuScan::refineRingHeights 批处理（ring_*_batch：一次提交
        //   N 个候选，权重窗口/区块/紧凑块表/评估/profile 各一次 launch）。
        //   Java 1.18+（或 unweighted）才支持 GPU 群系权重；旧版加权保留 CPU 残差并在下方打印。
        const bool ringHeightBiomeGpu =
            !state->useBiomeWeight || slime::gpuBiomeWeightSupportedForVersion(biomeVersionForStats);
        const bool ringHeightGpu = gpuStrict && o.gpuScan && ringHeightBiomeGpu;
        const auto gpuRefineHeightBatch = [&](const std::vector<int>& xs, const std::vector<int>& zs,
                                              const std::vector<int>& ys, int rad, int fixedHeight,
                                              std::vector<slime::RingHeightGpuResult>& out) -> bool {
            const int n = static_cast<int>(xs.size());
            out.assign(static_cast<size_t>(n), slime::RingHeightGpuResult{});
            if (n <= 0) return true;
            std::vector<int32_t> centers(static_cast<size_t>(n) * 2);
            for (int i = 0; i < n; ++i) {
                centers[static_cast<size_t>(i) * 2] = xs[static_cast<size_t>(i)];
                centers[static_cast<size_t>(i) * 2 + 1] = zs[static_cast<size_t>(i)];
            }
            slime::RingHeightBatchRequest rq;
            rq.version = v;
            rq.worldSeed = seed;
            rq.centers = centers.data();
            rq.count = n;
            rq.innerRadius = (std::max)(0, o.innerRadius);
            rq.outerRadius = (std::max)(1, state->ringOuter);
            rq.neighborhoodRadius = rad;
            rq.useBiome = state->useBiomeWeight;
            rq.javaVersionId = biomeVersionForStats;
            rq.worldGenType = static_cast<int>(state->worldGen.type);
            rq.singleBiomeId = state->worldGen.singleBiomeId;
            rq.weightPlatform = bedrock ? 1 : 0;
            rq.biomeSampleY = 39;
            rq.biomeSampleYByIndex = ys.empty() ? nullptr : ys.data();
            rq.fixedHeight = fixedHeight;
            std::string gerr;
            bool ok = false;
            state->gpuActivity.enterBusy();
            ok = o.gpuScan->refineRingHeights(rq, out, &gerr);
            state->gpuActivity.leaveBusy();
            if (ok && out.size() != static_cast<size_t>(n)) {
                ok = false;
                gerr = "GPU 高度精修批处理输出数量不符（期望 " + std::to_string(n) + "，实际 " +
                       std::to_string(out.size()) + "）";
            }
            if (ok) {
                state->gpuActivity.recordHeightOk();
                return true;
            }
            state->gpuActivity.failures.fetch_add(1, std::memory_order_relaxed);
            state->gpuError = "严格 GPU 模式：已中止（未回退 CPU）：环形高度精修 GPU refineRingHeights 失败：" +
                              (gerr.empty() ? std::string("内核返回失败") : gerr);
            state->gpuFailed = true;
            std::fprintf(stderr, "[环形] %s\n", state->gpuError.c_str());
            return false;
        };
        try {
            // v3.18.4.x：权重网格（916x916 群系采样）原在 GUI 线程同步生成，会冻结界面；
            //   现在放到后台 async，与 GPU 预筛/种子排序重叠，并在 plan 前 join。
            //   缓存命中路径直接读磁盘/内存缓存（~毫秒），不再重复 2.3s CPU 采样。
            std::future<RingWeightGridPrep> weightGridFuture;
            if (state->useBiomeWeight) {
                const int wgSpanX = state->spanX;
                const int wgSpanZ = state->spanZ;
                const int wgRadius = o.radius;
                const slime::WorldGenOptions wgOpt = state->worldGen;
                const std::string wgCacheDir = state->prescanCacheDir;
                const bool wgAllowCache = state->recordPrescanCache;
                const std::string wgAppVersion = kAppVersion;
                weightGridFuture = std::async(
                    std::launch::async,
                    [wgSpanX, wgSpanZ, minX, maxX, minZ, maxZ, wgRadius, biomeVersionForStats,
                     seed, wgOpt, weightPlatform, wgCacheDir, wgAllowCache, wgAppVersion,
                     wgGpu = o.gpuScan, wgGpuStrict = gpuStrict]() {
                        int gs = slime::AfkPlanner::rankingGridScale(
                            (std::max)(wgSpanX, wgSpanZ));
                        const int pad = (wgRadius + 15) / 16 + 2;
                        const int b0x = (minX - pad) * 16, b0z = (minZ - pad) * 16;
                        const int b1x = (maxX + pad) * 16, b1z = (maxZ + pad) * 16;
                        {
                            const int64_t spanBx = static_cast<int64_t>(b1x) - b0x + 1;
                            const int64_t spanBz = static_cast<int64_t>(b1z) - b0z + 1;
                            while (static_cast<int64_t>((spanBx / gs) + 1) *
                                       ((spanBz / gs) + 1) > 2000000LL &&
                                   gs < (1 << 20)) {
                                gs <<= 1;
                            }
                        }
                        const int x0 = b0x >= 0 ? b0x / gs : -((-b0x + gs - 1) / gs);
                        const int z0 = b0z >= 0 ? b0z / gs : -((-b0z + gs - 1) / gs);
                        const int x1 = b1x >= 0 ? b1x / gs : -((-b1x + gs - 1) / gs);
                        const int z1 = b1z >= 0 ? b1z / gs : -((-b1z + gs - 1) / gs);
                        const int w = x1 - x0 + 1, h = z1 - z0 + 1;
                        if (w <= 0 || h <= 0) return RingWeightGridPrep{};
                        return prepareRingWeightGrid(biomeVersionForStats, seed, wgOpt,
                                                     weightPlatform, gs, x0, z0, w, h,
                                                     wgCacheDir, wgAllowCache, wgAppVersion,
                                                     wgGpu, wgGpuStrict);
                    });
            }
            if (autoPrescan) {
                state->phase.store(1, std::memory_order_relaxed);   // 预筛
                // v3.15.x（flow-k3-cache）：预设参数对两种种子来源完全一致。
                slime::PrescanParams pp;
                pp.version = v;
                pp.worldSeed = seed;
                pp.minX = minX;
                pp.maxX = maxX;
                pp.minZ = minZ;
                pp.maxZ = maxZ;
                pp.windowSize = 15;
                pp.minCoverage = 0.20;   // v3.14：生产预筛阈值 0.18 -> 0.20（三 seed 质量验证一致）
                pp.bandRows = 4096;
                pp.topPerBand = 512;
                pp.maxSeeds = 4000;
                pp.minSeparation = 16;
                if (state->worldGen.type != slime::WorldGenType::DefaultOrAmplified)
                    pp.worldGenKey = slime::worldGenKey(state->worldGen);
                std::vector<slime::PrescanSeed> seeds;
                std::string perr;
                const std::string prescanGameVersion =
                    bedrock ? state->bedrockVersionLabel
                            : std::to_string(biomeVersionForStats);
                const std::string bundledPrescan =
                    state->appDir + "/assets/prescan/bedrock_fullmap.seeds";
                // v3.15.x（基岩精确提速）：基岩版的预筛种子与世界种子无关，可按扫描参数/范围缓存。
                //   命中则完全跳过整图扫描，后续规划/统计/高度精修不变 ⇒ 质量与实时扫描逐位一致。
                // v3.19.0（strict-backend）：严格 GPU 模式不允许“缓存预筛种子”替代本次 GPU 预筛
                //   （用户要求：即使更慢也必须真正由 GPU 计算），所以跳过所有种子/位图缓存读取。
                //   预筛结果仍可写回磁盘缓存（属于本次 GPU 计算结果的导出，不是回退）。
                bool prescanFromSeedCache = false;
                // 只有 GPU 全图预筛 / CPU 位图完整预筛（cachePrescanSeeds）的结果才允许写缓存；
                // CPU 采样回退（cpuSquarePrescanSeeds）不是完整预筛，写入会拉低后续结果质量。
                std::string cacheablePrescanSource;
                if (!gpuStrict && bedrock && !cancelRequested()) {
                    // 基岩：种子无关，可查用户缓存 / 随包全图种子表。
                    const std::string cacheKey = slime::prescanSeedCacheKey(pp);
                    std::vector<std::string> cachePaths;
                    if (!state->prescanCacheDir.empty())
                        cachePaths.push_back(slime::prescanCachePath(state->prescanCacheDir, true, 0, cacheKey));
                    if (!state->appDir.empty())
                        cachePaths.push_back(bundledPrescan);
                    for (const auto& cachePath : cachePaths) {
                        std::string cacheReason;
                        if (slime::loadPrescanSeedCacheChecked(
                                cachePath, cacheKey, pp, state->requestedTopN, kAppVersion,
                                prescanGameVersion, cachePath == bundledPrescan, seeds,
                                &cacheReason)) {
                            prescanFromSeedCache = true;
                            state->prescanCacheHit = true;
                            std::fprintf(stderr,
                                         "[环形] 基岩版预筛种子缓存命中：%zu 个种子（免整图扫描，质量一致）\n",
                                         seeds.size());
                            break;
                        } else if (!cacheReason.empty()) {
                            std::fprintf(stderr, "[环形] 基岩版预筛缓存被规范门槛拒绝：%s\n",
                                         cacheReason.c_str());
                        }
                    }
                } else if (!gpuStrict && !bedrock && !cancelRequested() &&
                           !state->prescanCacheDir.empty()) {
                    // Java：种子相关，但同种子/同范围/同参数的重复搜索可复用预筛种子（~50KB，非位图）。
                    const std::string cacheKey = slime::javaPrescanSeedCacheKey(pp);
                    const std::string cachePath =
                        slime::prescanCachePath(state->prescanCacheDir, false, seed, cacheKey);
                    std::string cacheReason;
                    if (slime::loadPrescanSeedCacheChecked(
                            cachePath, cacheKey, pp, state->requestedTopN, kAppVersion,
                            prescanGameVersion, false, seeds, &cacheReason)) {
                        prescanFromSeedCache = true;
                        state->prescanCacheHit = true;
                        std::fprintf(stderr,
                                     "[环形] Java 预筛种子缓存命中：%zu 个种子（免整图扫描，质量一致）\n",
                                     seeds.size());
                    } else if (!cacheReason.empty()) {
                        std::fprintf(stderr, "[环形] Java 预筛缓存被规范门槛拒绝：%s\n",
                                     cacheReason.c_str());
                    }
                }
                // v3.15.x（渐进式结果）：缓存未命中时才先跑快速抽样；缓存命中时最终结果很快，不需要中间结果。
                // v3.15.x（flow-k3-cache，集成实测后定稿）预筛来源优先级：
                //   1) GPU 全图预筛 —— 实测生产参数（10% 命中、阈值 0.18）下比 CPU 位图预筛快
                //      1.5~3.5×（8192²：69ms vs 111ms；16384²：190ms vs 662ms），默认仍走它；
                //   2) GPU 不可用/失败 且 Bedrock 缓存完整覆盖本区域 ⇒ cachePrescanSeeds
                //      （确定性种子、免 GPU 依赖；无 GPU 用户首次获得完整质量的预筛精修/k3 档）；
                //   3) 两路都不可用 ⇒ 回退快速抽样（原行为，语义不变）。
                // 数据与取舍见 docs/planning/k3_cache_prescan.md §6/§7。
                // 注意：候选数量、count 阈值、坐标范围、确定性排序、app/game/spec 版本
                // 已在 loadPrescanSeedCacheChecked 内统一校验；这里不再使用旧的
                // max(8, requestedTopN) 低门槛，避免半成品/旧版缓存拉低结果质量。
                bool gpuPrescanOk = false;
                bool gpuPrescanAttempted = false;
                bool gpuPrescanSemanticEmpty = false;
                if (!prescanFromSeedCache && state->gpu &&
                    ((maxX - minX + 1) < pp.windowSize || (maxZ - minZ + 1) < pp.windowSize)) {
                    // 范围内放不下一个 15x15 预筛窗口：GPU 预筛语义上不适用（不是失败/回退）。
                    // 后续直接由 GPU 规划（精确路径/采样）处理；严格模式也不因此中止。
                    std::fprintf(stderr, "[环形] 范围 %dx%d 小于预筛窗口 %d：跳过 GPU 预筛（语义）\n",
                                 maxX - minX + 1, maxZ - minZ + 1, pp.windowSize);
                } else if (!prescanFromSeedCache && state->gpu) {
                    gpuPrescanAttempted = true;
                    // v3.19.0：busy 只覆盖 GPU 内核真正执行的时间（failed 立即复位）；
                    //   只有 prescanSeeds 真正成功才记 gpuPrescanUsed（CPU/缓存预筛不得标成 GPU）。
                    state->gpuActivity.enterBusy();
                    gpuPrescanOk = state->gpu->prescanSeeds(pp, *ringCancel, seeds, &perr);
                    state->gpuActivity.leaveBusy();
                    if (gpuPrescanOk) {
                        state->gpuActivity.recordPrescanOk();
                    } else {
                        state->gpuActivity.failures.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                // prescanSeeds 在“GPU 扫描成功但阈值内没有任何窗口/分散种子”时会返回 false + 明确文案；
                // 这是语义空结果（不是 GPU 故障），严格模式应允许后续 GPU 规划而不是报错。
                if (!gpuPrescanOk && gpuPrescanAttempted &&
                    (perr.find("没有候选") != std::string::npos ||
                     perr.find("没有分散种子") != std::string::npos)) {
                    gpuPrescanSemanticEmpty = true;
                    std::fprintf(stderr, "[环形] GPU 预筛语义空结果（非故障）：%s\n", perr.c_str());
                }
                // 严格 GPU：预筛只能由 GPU 完成。失败（非取消）⇒ 明确中止；不再走缓存位图预筛 /
                // CPU 正方形预筛 / 随机抽样回退。取消是语义退出，不记失败。
                if (gpuStrict && !gpuPrescanOk && !cancelRequested() && gpuPrescanAttempted &&
                    !gpuPrescanSemanticEmpty) {
                    state->gpuFailed = true;
                    state->gpuError =
                        std::string("严格 GPU 模式：GPU 预筛 prescanSeeds 失败，已停止（未回退 CPU）") +
                        (perr.empty() ? std::string() : "：" + perr);
                    std::fprintf(stderr, "[环形] %s\n", state->gpuError.c_str());
                }
                bool cachePrescanOk = false;
                if (!gpuStrict && !prescanFromSeedCache && !gpuPrescanOk && ringCache) {
                    std::string cerr;
                    cachePrescanOk =
                        slime::cachePrescanSeeds(*ringCache, pp, ringCancel.get(), seeds, &cerr);
                    if (!cachePrescanOk && perr.empty()) perr = cerr;
                    if (!cachePrescanOk) {
                        std::fprintf(stderr, "[环形] 缓存预筛不可用，回退快速抽样：%s\n",
                                     cerr.empty() ? "原因未知" : cerr.c_str());
                    }
                }
                if (!prescanFromSeedCache && gpuPrescanOk) cacheablePrescanSource = "gpu";
                // 无 GPU / GPU 预筛失败 / 无缓存时，用 CPU 正方形窗口预筛保住 K3 质量，
                // 不再直接退化为随机快速抽样。
                bool cpuPrescanOk = false;
                if (!gpuStrict && !prescanFromSeedCache && !gpuPrescanOk && !cachePrescanOk &&
                    seeds.empty() && !cancelRequested()) {
                    seeds = cpuSquarePrescanSeeds(o, minX, maxX, minZ, maxZ, pp.windowSize,
                                                  pp.minCoverage, pp.maxSeeds, ringCancel.get());
                    cpuPrescanOk = !seeds.empty();
                    if (!cpuPrescanOk) perr = "CPU 正方形预筛未得到种子";
                    else {
                        state->cpuPrescanUsed = true;
                        std::fprintf(stderr, "[环形] CPU 正方形预筛：%zu 个种子（阈值 %.2f）\n",
                                     seeds.size(), pp.minCoverage);
                    }
                }
                if (!prescanFromSeedCache && !gpuPrescanOk && cachePrescanOk)
                    cacheablePrescanSource = "bitmap";
                if ((prescanFromSeedCache || gpuPrescanOk || cachePrescanOk || cpuPrescanOk) &&
                    !seeds.empty() && !cancelRequested()) {
                    if (!prescanFromSeedCache && !cacheablePrescanSource.empty() &&
                        !state->prescanCacheDir.empty() && state->recordPrescanCache) {
                        const std::string cacheKey =
                            bedrock ? slime::prescanSeedCacheKey(pp) : slime::javaPrescanSeedCacheKey(pp);
                        const std::string cachePath =
                            slime::prescanCachePath(state->prescanCacheDir, bedrock, seed, cacheKey);
                        if (slime::savePrescanSeedCache(cachePath, cacheKey, seeds)) {
                            slime::writePrescanCacheMeta(cachePath, cacheKey, kAppVersion,
                                                         prescanGameVersion,
                                                         cacheablePrescanSource);
                            std::fprintf(stderr, "[环形] %s预筛种子已缓存：%s\n",
                                         bedrock ? "基岩版" : "Java", cachePath.c_str());
                        }
                    }
                    o.seedCandidates.reserve(seeds.size());
                    for (const auto& sd : seeds) o.seedCandidates.emplace_back(sd.cx, sd.cz);
                    prescanUsed = true;
                    if (cachePrescanOk) {
                        state->cachePrescanUsed = true;
                        state->cachePrescanHit.store(true, std::memory_order_relaxed);
                        std::fprintf(stderr, "[环形] 缓存预筛：%zu 个分散种子（阈值 %.2f）\n",
                                     seeds.size(), pp.minCoverage);
                    } else if (prescanFromSeedCache) {
                        std::fprintf(stderr, "[环形] 预筛种子缓存：%zu 个分散种子（阈值 %.2f）\n",
                                     seeds.size(), pp.minCoverage);
                    } else {
                        std::fprintf(stderr, "[环形] 正方形预筛：%zu 个分散种子（阈值 %.2f）\n",
                                     seeds.size(), pp.minCoverage);
                    }
                    // v3.15.x（社区口径 Q2）：固定高度 2D 加权预筛种子筛选 —— 4000 个方形预筛种子
                    //   按 chunk 级 2D 环带加权近似面积排序，取前 48 个再做块级高度精修（只为建议 Y），
                    //   作为额外候选并入候选池；排序/显示仍以固定高度 2D 加权（社区口径）为准。
                    if (seeds.size() > 8 && !cancelRequested()) {
                        // v3.18.4.x：预筛种子缓存命中时，2D 加权排序 + top48 高度精修仍是纯 CPU 重活
                        // （全图实测 ~3.8 s，会吃满 CPU 并拖慢界面）。结果只依赖种子/版本/范围/
                        // worldgen/目标数等确定性参数，按这些参数缓存；命中则直接复用候选。
                        std::string heightSeedKey;
                        if (!state->prescanCacheDir.empty()) {
                            const std::string prescanIdentity =
                                bedrock ? slime::prescanSeedCacheKey(pp)
                                        : slime::javaPrescanSeedCacheKey(pp);
                            heightSeedKey = ringHeightSeedCacheKey(
                                biomeVersionForStats, seed, state->worldGen, weightPlatform,
                                state->requestedTopN, (std::max)(0, o.innerRadius),
                                (std::max)(1, state->ringOuter), state->useBiomeWeight,
                                kAppVersion, prescanIdentity);
                        }
                        bool heightSeedCacheHit = false;
                        if (prescanFromSeedCache && !heightSeedKey.empty() &&
                            loadRingHeightSeedCache(state->prescanCacheDir, heightSeedKey,
                                                    state->heightSeedCands)) {
                            heightSeedCacheHit = true;
                            std::fprintf(stderr,
                                         "[环形] 高度种子候选缓存命中：%zu 个（跳过 2D 加权排序/高度精修）\n",
                                         state->heightSeedCands.size());
                        }
                        if (!heightSeedCacheHit) {
                        const auto tSeedRank0 = std::chrono::steady_clock::now();
                        const int inner = (std::max)(0, o.innerRadius);
                        const int outer = (std::max)(1, state->ringOuter);
                        slime::BiomeMap seedBiome;
                        const bool seedBiomeOk = state->useBiomeWeight &&
                            seedBiome.init(biomeVersionForStats, seed, state->worldGen);
                        auto seedWeight = [&seedBiome, seedBiomeOk, weightPlatform](int bx, int bz) -> double {
                            if (!seedBiomeOk) return 1.0;
                            return slime::spawnWeight(seedBiome.biomeAtY(bx, 39, bz, 4), weightPlatform);
                        };
                        std::vector<std::pair<double, std::pair<int, int>>> ranked;
                        ranked.reserve(seeds.size());
                        for (const auto& sd : seeds) {
                            if (cancelRequested()) break;
                            const double a =
                                state->useBiomeWeight
                                    ? slime::AfkPlanner::approximateAnnulusWeight(sd.cx, sd.cz, inner, outer, pred,
                                                                                   seedWeight)
                                    : static_cast<double>(sd.count);
                            if (a > 0.0) ranked.emplace_back(a, std::make_pair(sd.cx, sd.cz));
                        }
                        // 目标数量较大时同步扩大高度种子候选池，避免最终结果数低于目标。
                        const int wantedSeeds = (std::max)(48, state->requestedTopN);
                        const int blockTop = (std::min)(wantedSeeds, static_cast<int>(ranked.size()));
                        if (blockTop > 0) {
                            std::partial_sort(ranked.begin(), ranked.begin() + blockTop, ranked.end(),
                                              [](const auto& a, const auto& b) { return a.first > b.first; });
                            const slime::Platform platform =
                                bedrock ? slime::Platform::Bedrock : slime::Platform::Java;
                            const bool useBiome = state->useBiomeWeight;
                            slime::HeightRefiner seedRefiner(v, seed, biomeVersionForStats, platform, useBiome, 39,
                                                             state->worldGen);
                            // v3.19.x（strict-ring-gpu）：严格 GPU 模式下，高度种子候选的
                            //   固定高度 2D 精修（= refineFixedHeightWeighted，rad=8）与建议 Y
                            //   精修（= HeightRefiner::refine，rad=0）都由 GPU 完成。
                            if (ringHeightGpu || seedRefiner.valid()) {
                                const int baseY = slime::afkBaseYForVersion(biomeVersionForStats, bedrock);
                                state->heightSeedCands.reserve(static_cast<size_t>(blockTop));
                                bool seedHeightAborted = false;
                                // 基岩版 CPU 判定昂贵：同一候选邻域内按 chunk 记忆化，避免每个方块重复跑 MT。
                                std::unordered_map<int64_t, bool> refineSlimeMemo;
                                auto refinePred = [&pred, &refineSlimeMemo, bedrock](int cx, int cz) -> bool {
                                    if (!bedrock) return pred(cx, cz);
                                    const int64_t key =
                                        (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
                                    auto it = refineSlimeMemo.find(key);
                                    if (it != refineSlimeMemo.end()) return it->second;
                                    const bool slime = pred(cx, cz);
                                    refineSlimeMemo.emplace(key, slime);
                                    return slime;
                                };
                                if (ringHeightGpu) {
                                    // v3.19.x（strict-ring-gpu）：两段批处理（每段一次提交）：
                                    //   (1) 固定高度 2D 精修（rad=8, h=0, sampleY=39）→ best2d
                                    //   (2) 建议 Y 精修（rad=0, sampleY=39）→ bestHeight / 折算面积
                                    std::vector<int> sx(static_cast<size_t>(blockTop)),
                                        sz(static_cast<size_t>(blockTop));
                                    for (int i = 0; i < blockTop; ++i) {
                                        sx[static_cast<size_t>(i)] =
                                            ranked[static_cast<size_t>(i)].second.first * 16 + 8;
                                        sz[static_cast<size_t>(i)] =
                                            ranked[static_cast<size_t>(i)].second.second * 16 + 8;
                                    }
                                    std::vector<slime::RingHeightGpuResult> b2s, grs;
                                    if (blockTop > 0 && !cancelRequested()) {
                                        if (!gpuRefineHeightBatch(sx, sz, {}, 8, 0, b2s)) {
                                            seedHeightAborted = true;
                                        } else {
                                            std::vector<int> rx(static_cast<size_t>(blockTop)),
                                                rz(static_cast<size_t>(blockTop));
                                            for (int i = 0; i < blockTop; ++i) {
                                                rx[static_cast<size_t>(i)] =
                                                    b2s[static_cast<size_t>(i)].x;
                                                rz[static_cast<size_t>(i)] =
                                                    b2s[static_cast<size_t>(i)].z;
                                            }
                                            if (!gpuRefineHeightBatch(rx, rz, {}, 0, -1, grs))
                                                seedHeightAborted = true;
                                            if (!seedHeightAborted) {
                                                for (int i = 0; i < blockTop; ++i) {
                                                    const auto& b2 = b2s[static_cast<size_t>(i)];
                                                    const auto& gr = grs[static_cast<size_t>(i)];
                                                    if (!b2.valid) continue;
                                                    slime::AfkCandidate c;
                                                    c.x = b2.x;
                                                    c.z = b2.z;
                                                    c.chunkX = c.x >= 0 ? c.x / 16 : -((-c.x + 15) / 16);
                                                    c.chunkZ = c.z >= 0 ? c.z / 16 : -((-c.z + 15) / 16);
                                                    if (gr.valid) {
                                                        c.hasHeight = true;
                                                        c.bestHeight = gr.bestHeight;
                                                        c.heightBandLo = gr.bandLo;
                                                        c.heightBandHi = gr.bandHi;
                                                        c.effectiveArea = gr.effectiveArea;
                                                        c.heightBlocks = gr.coveredBlocks;
                                                        c.afkBaseY = baseY;
                                                    }
                                                    c.coveredWeight = b2.effectiveArea;
                                                    c.coveredBlocks =
                                                        static_cast<int64_t>(b2.effectiveArea);
                                                    state->heightSeedCands.push_back(c);
                                                }
                                            }
                                        }
                                    }
                                } else {
                                    for (int i = 0; i < blockTop && !cancelRequested(); ++i) {
                                        const int cx = ranked[static_cast<size_t>(i)].second.first;
                                        const int cz = ranked[static_cast<size_t>(i)].second.second;
                                        // 中心保持预筛中心（社区口径按该中心算 2D 加权），只求建议 Y。
                                        const auto best2d = slime::AfkPlanner::refineFixedHeightWeighted(
                                            cx * 16 + 8, cz * 16 + 8, 8, inner, outer, refinePred,
                                            seedWeight, 0);
                                        if (!best2d.valid) continue;
                                        const auto r =
                                            seedRefiner.refine(best2d.x, best2d.z, inner, outer, 0);
                                        slime::AfkCandidate c;
                                        c.x = best2d.x;
                                        c.z = best2d.z;
                                        c.chunkX = c.x >= 0 ? c.x / 16 : -((-c.x + 15) / 16);
                                        c.chunkZ = c.z >= 0 ? c.z / 16 : -((-c.z + 15) / 16);
                                        if (r.valid) {
                                            c.hasHeight = true;
                                            c.bestHeight = r.bestHeight;
                                            c.heightBandLo = r.bandLo;
                                            c.heightBandHi = r.bandHi;
                                            c.effectiveArea = r.effectiveArea;
                                            c.heightBlocks = r.coveredBlocks;
                                            c.afkBaseY = baseY;
                                        }
                                        // 2D 覆盖字段先给近似值（后面严格统计会逐候选重算）。
                                        c.coveredWeight = best2d.area;
                                        c.coveredBlocks = static_cast<int64_t>(best2d.area);
                                        state->heightSeedCands.push_back(c);
                                    }
                                }
                                if (seedHeightAborted) state->heightSeedCands.clear();
                                std::fprintf(stderr,
                                             "[环形] 2D 加权种子%s：%zu 个预筛种子 → top%d 高度精修，"
                                             "得到 %zu 个候选（最优近似折算面积=%.1f，%.1f ms）\n",
                                             ringHeightGpu ? "（GPU ring_height_*）" : "",
                                             seeds.size(), blockTop, state->heightSeedCands.size(),
                                             ranked.empty() ? -1.0 : ranked.front().first,
                                             std::chrono::duration<double, std::milli>(
                                                 std::chrono::steady_clock::now() - tSeedRank0).count());
                            }
                        }
                        if (!heightSeedKey.empty() && state->recordPrescanCache &&
                            (prescanFromSeedCache || gpuPrescanOk || cachePrescanOk) &&
                            !state->heightSeedCands.empty()) {
                            saveRingHeightSeedCache(state->prescanCacheDir, heightSeedKey,
                                                    state->heightSeedCands);
                        }
                        }
                    }
                    if (state->gpuFailed) {
                        // v3.19.x（strict-ring-gpu）：高度种子 GPU 阶段失败 ⇒ 跳过 k3/基线规划（已中止）。
                        std::fprintf(stderr, "[环形] 高度种子 GPU 阶段失败，跳过 k3/基线规划：%s\n",
                                     state->gpuError.c_str());
                    } else if (phaseMode) {
                        std::fprintf(stderr, "[环形] 相位加速：保留全部 %zu 个预筛候选并精修（不做 k3 上界过滤）\n",
                                     o.seedCandidates.size());
                    } else if (k3Mode && bedrock) {
                        // v3.15.x（基岩精确提速）：基岩 CPU 判定昂贵，k3 上限复核会跑数十万次 MT。
                        //   跳过复核、直接用全部预筛种子精修 —— 候选集只增不减，质量不降。
                        std::fprintf(stderr,
                                     "[环形] 基岩版：跳过 k3 上限复核（CPU 判定昂贵），"
                                     "直接精修全部 %zu 个预筛种子（质量不降）\n",
                                     o.seedCandidates.size());
                    } else if (k3Mode) {
                        state->phase.store(2, std::memory_order_relaxed);   // 基线精修
                        AfkPlanOptions base = o;
                        if (gpuStrict) state->gpuError.clear();
                        const auto baseCands = slime::AfkPlanner::plan(base, pred, ringCancel.get());
                        if (gpuStrict && !state->gpuError.empty()) {
                            // v3.19.0：基线 GPU 规划失败 ⇒ 保持错误并中止；不再做 k3 复核/最终 plan。
                            state->gpuFailed = true;
                            std::fprintf(stderr, "[环形] 基线 GPU 规划失败，跳过 k3 复核：%s\n",
                                         state->gpuError.c_str());
                        } else {
                        const int lower = baseCands.empty()
                                              ? 0
                                              : static_cast<int>(baseCands.front().coveredBlocks);
                        state->phase.store(3, std::memory_order_relaxed);   // k3 上界复核
                        const auto filtered = slime::AfkPlanner::k3UpperBoundSeeds(
                            o, o.seedCandidates, pred, lower);
                        if (gpuStrict && !state->gpuError.empty()) {
                            // v3.19.0：k3 的 GPU 采样失败也必须中止（不得带着旧种子继续）。
                            state->gpuFailed = true;
                            std::fprintf(stderr, "[环形] k3 GPU 复核失败，已中止：%s\n",
                                         state->gpuError.c_str());
                        } else {
                        state->k3Candidates = static_cast<int>(filtered.size());
                        if (!filtered.empty() &&
                            static_cast<int>(filtered.size()) >= state->requestedTopN) {
                            o.seedCandidates = filtered;
                        } else if (!filtered.empty()) {
                            // k3 过滤后不足以满足目标数量：保留全部预筛种子继续精修，
                            // 避免结果数低于目标（质量不降，候选只增不减）。
                            std::fprintf(stderr,
                                         "[环形] k3 过滤后 %zu < 目标 %d，保留全部 %zu 个预筛种子\n",
                                         filtered.size(), state->requestedTopN,
                                         o.seedCandidates.size());
                        }
                        }
                        }
                    }
                } else if (!state->gpuFailed) {
                    prescanFallback = true;
                    o.seedCandidates.clear();
                    // CPU 回退：小范围保留逐区块 K3；大范围改用有界抽样，避免被规划器上限拒绝。
                    {
                        const long long fallbackCells =
                            (static_cast<long long>(maxX) - minX + 1) *
                            (static_cast<long long>(maxZ) - minZ + 1);
                        o.scanStride = (k3Mode && fallbackCells <= 4000000LL) ? 1 : 0;
                    }
                    if (gpuStrict) {
                        std::fprintf(stderr,
                                     "[环形] GPU 预筛未产生种子（%s），直接进入 GPU 规划（不回退 CPU%s）\n",
                                     gpuPrescanAttempted
                                         ? (perr.empty() ? "语义空结果" : perr.c_str())
                                         : "范围小于预筛窗口",
                                     gpuPrescanSemanticEmpty ? "；语义空结果" : "");
                    } else if (!state->gpu) {
                        std::fprintf(stderr, "[环形] GPU 不可用%s，正方形预筛回退快速抽样%s%s\n",
                                     ringCache ? "且缓存预筛不可用" : "", perr.empty() ? "" : "：",
                                     perr.c_str());
                    } else {
                        std::fprintf(stderr, "[环形] 正方形预筛不可用，回退快速抽样：%s\n", perr.c_str());
                    }
                }
            }
            if (weightGridFuture.valid()) {
                const auto tWgJoin0 = std::chrono::steady_clock::now();
                RingWeightGridPrep wgPrep = weightGridFuture.get();
                if (wgPrep.gpuUsed) state->gpuActivity.recordWeightGridOk();
                if (wgPrep.gpuFailed) {
                    // v3.19.x（strict-ring-gpu）：严格 GPU 权重网格失败 ⇒ 中止（不回退 CPU 权重、不写 cache）。
                    state->gpuFailed = true;
                    state->gpuError = "严格 GPU 模式：已中止（未回退 CPU）：" + wgPrep.gpuError;
                    state->gpuActivity.failures.fetch_add(1, std::memory_order_relaxed);
                    std::fprintf(stderr, "[环形] %s\n", state->gpuError.c_str());
                } else if (wgPrep.data.valid()) {
                    const auto data = wgPrep.data.data;
                    const int c64x0 = wgPrep.data.x0;
                    const int c64z0 = wgPrep.data.z0;
                    const int gw = wgPrep.data.w;
                    const int gh = wgPrep.data.h;
                    const int gs = wgPrep.data.gs;
                    o.weightAt = [c64x0, c64z0, gw, gh, data, gs](int bx, int bz) {
                        const int cx = bx >= 0 ? bx / gs : -((-bx + gs - 1) / gs);
                        const int cz = bz >= 0 ? bz / gs : -((-bz + gs - 1) / gs);
                        const int ix = cx - c64x0, iz = cz - c64z0;
                        if (ix < 0 || iz < 0 || ix >= gw || iz >= gh) return 1.0;
                        return static_cast<double>((*data)[static_cast<size_t>(iz) * gw + ix]);
                    };
                    // v3.19.0（strict-ring-weighted）：把同一份粗粒度群系权重网格交给 GPU 加权采样
                    //   （sample_ring_scores_weighted 用 stepBlocks=gs + floorDiv 逐值复现上面的 weightAt；
                    //   values 的生命周期由 weightAt 闭包里的 shared_ptr 保证）。
                    o.weightGrid.stepBlocks = gs;
                    o.weightGrid.x0 = c64x0;
                    o.weightGrid.z0 = c64z0;
                    o.weightGrid.w = gw;
                    o.weightGrid.h = gh;
                    o.weightGrid.values = data->data();
                    std::fprintf(stderr,
                                 "[环形] 权重网格准备完成：%.1f ms（%s），join 等待 %.1f ms\n",
                                 wgPrep.elapsedMs, wgPrep.cacheHit ? "缓存命中" : "新生成",
                                 std::chrono::duration<double, std::milli>(
                                     std::chrono::steady_clock::now() - tWgJoin0).count());
                } else {
                    std::fprintf(stderr, "[环形] 权重网格准备失败，本次不启用群系权重\n");
                }
            }
            if (cancelRequested()) {
                ringCancelled = true;
            } else if (state->gpuFailed) {
                // 严格 GPU 预筛/基线阶段已失败：不调用规划器（也不会回退 CPU）。
                cands.clear();
                std::fprintf(stderr, "[环形] 严格 GPU 已中止，跳过规划：%s\n",
                             state->gpuError.c_str());
            } else {
                state->phase.store(2, std::memory_order_relaxed);   // 基线精修（快速/精确档）
                if (gpuStrict) state->gpuError.clear();   // 顶层 plan 前清空；保留早先阶段已报的错误
                cands = slime::AfkPlanner::plan(o, pred, ringCancel.get());
                if (gpuStrict && !state->gpuError.empty()) {
                    state->gpuFailed = true;
                    cands.clear();
                    std::fprintf(stderr, "[环形] 严格 GPU 规划失败，已停止：%s\n",
                                 state->gpuError.c_str());
                }
                // 规划器已在主循环内检查取消；返回后仍复核一次并丢弃不完整结果。
                if (cancelRequested()) {
                    ringCancelled = true;
                    cands.clear();
                }
            }
        } catch (const std::bad_alloc&) {
            ringOutOfMemory = true;
        } catch (...) {
            ringOutOfMemory = true;
        }
    // v3.5.9：plan() 的粗扫/卷积是近似值 —— 对每个候选做「严格 1 格」重算：
    //   用游戏地形的最小单位 1:4 群系网格逐格累加，得到游戏口径的有效格与总权重。
    // v3.15.x（质量优化 Q2）：把从预筛种子里筛出的高度候选并入候选池，
    //   与规划器的 2D 候选一起做严格统计/折算面积重排（相距 ≤8 格视为同一候选）。
    if (state->gpuFailed) {
        // 严格 GPU 已中止：丢弃预筛阶段派生出的高度种子候选，绝不拿它拼出“成功结果”。
        state->heightSeedCands.clear();
    }
    if (!state->heightSeedCands.empty()) {
        size_t added = 0;
        for (const auto& hc : state->heightSeedCands) {
            if (cancelRequested()) break;
            bool dup = false;
            for (const auto& c : cands) {
                if (std::abs(c.x - hc.x) <= 8 && std::abs(c.z - hc.z) <= 8) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                cands.push_back(hc);
                ++added;
            }
        }
        std::fprintf(stderr, "[环形] 高度种子候选并入：新增 %zu 个，候选池共 %zu 个\n", added,
                     cands.size());
    }
    if (!cands.empty()) {
        state->phase.store(4, std::memory_order_relaxed);   // 严格 1 格统计
        // v3.5.12：8 个候选的 1:4 群系网格互相独立 → OpenMP 并行（每个线程用自己的 BiomeMap：
        //           cubiomes 生成器有状态，不可共用；init 仅 ~0.1ms，开销可忽略）。
        //           这一步原本是环形搜索的最大头（8 个候选 × 18ms ≈ 150ms）。
        // v3.5.14：把「候选 × 行带」摊成任务并行走（8 个候选 × 6 条行带 = 48 个任务），
        //           每个线程自带一个 BiomeMap，不必每个候选都重建生成器。实现见 core（基准也复用它）。
        const auto tStrict0 = std::chrono::steady_clock::now();
        const slime::AfkPlanner::StrictStatsInfo info =
            slime::AfkPlanner::measureStrictForCandidates(cands, o, pred, biomeVersionForStats, seed,
                                                          state->useBiomeWeight,
                                                          ringCancel.get());
        const double strictMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tStrict0).count();
        if (gpuStrict && !state->gpuError.empty()) {
            // v3.19.x（strict-ring-gpu）：GPU 严格统计失败 ⇒ 中止（不回退 CPU、不写回半截统计）。
            state->gpuFailed = true;
            cands.clear();
            std::fprintf(stderr, "[环形] 严格 GPU 统计失败，已停止：%s\n", state->gpuError.c_str());
        } else if (info.gpuUsed) {
            std::fprintf(stderr, "[环形] 严格 1 格统计（GPU ring_strict_stats）：%.1f ms\n", strictMs);
        } else {
            std::fprintf(stderr, "[环形] 严格统计耗时：%.1f ms\n", strictMs);
        }
        if (ringCancel->load(std::memory_order_relaxed)) {
            ringCancelled = true;
            cands.clear();
        }
        if (info.cells > 0)
            std::fprintf(stderr, "[环形] 候选权重网格：按需采样 %zu / %zu 格（%.1f%%）\n", info.samples,
                         info.cells, info.samples * 100.0 / static_cast<double>(info.cells));
        const bool weighted = static_cast<bool>(o.weightAt);
        std::stable_sort(cands.begin(), cands.end(),
                         [weighted](const slime::AfkCandidate& a, const slime::AfkCandidate& b) {
                             return weighted ? (a.coveredWeight > b.coveredWeight)
                                             : (a.coveredBlocks > b.coveredBlocks);
                         });

        // v3.15.x（质量优化，Q1）：高度感知重排 —— 对候选池逐个计算“最佳 H 下的折算面积”，
        //   按折算面积重新排序后再做最小覆盖率/同质化/截断。社区对比口径（折算面积）就是这里的
        //   effectiveArea：群系权重 × 位于三维球壳 24..128 内的史莱姆方块数，H=0..24 取最大。
        //   此前高度只用于最终结果的“建议坐标”展示，排序仍按 2D，所以质量显示/上限吃不到高度收益。
        if (!cands.empty() && !cancelRequested()) {
            state->phase.store(5, std::memory_order_relaxed);   // 建议挂机坐标 / 高度折算
            const auto th = std::chrono::steady_clock::now();
            const slime::Platform platform = bedrock ? slime::Platform::Bedrock : slime::Platform::Java;
            const bool useBiome = state->useBiomeWeight;
            // v3.19.x（strict-ring-gpu）：严格 GPU 模式下，建议挂机高度整段走 GPU
            //   （ring_height_*）；AFK 联合精修、farmLayer 复核同样由 GPU 完成。
            const bool heightGpu = ringHeightGpu;
            slime::HeightRefiner refiner(v, seed, biomeVersionForStats, platform, useBiome, 39,
                                          state->worldGen);
            if (heightGpu || refiner.valid()) {
                const int baseY = slime::afkBaseYForVersion(biomeVersionForStats, bedrock);
                const int inner = (std::max)(0, o.innerRadius);
                const int outer = (std::max)(1, state->ringOuter);
                const size_t cap = 128;
                int done = 0;
                bool heightAborted = false;
                // v3.19.x（strict-ring-gpu）：高度精修整段走批量 GPU（ring_*_batch）。
                if (ringHeightGpu) {
                    std::vector<size_t> need;
                    for (size_t i = 0; i < cands.size() && i < cap; ++i) {
                        if (cancelRequested()) break;
                        if (cands[i].hasHeight) {   // Q2 种子候选已算过建议 Y，直接复用
                            ++done;
                            continue;
                        }
                        need.push_back(i);
                    }
                    std::vector<int> xs, zs;
                    for (size_t idx : need) {
                        xs.push_back(cands[idx].x);
                        zs.push_back(cands[idx].z);
                    }
                    std::vector<slime::RingHeightGpuResult> g1s;
                    if (!gpuRefineHeightBatch(xs, zs, {}, 0, -1, g1s)) {
                        heightAborted = true;
                    } else if (!bedrock && !xs.empty()) {
                        // CPU 同序：主层求 H → 以 baseY+H 为群系采样层再求一次（不移动中心）。
                        std::vector<int> fy(xs.size());
                        for (size_t j = 0; j < xs.size(); ++j) fy[j] = baseY + g1s[j].bestHeight;
                        std::vector<slime::RingHeightGpuResult> g2s;
                        if (!gpuRefineHeightBatch(xs, zs, fy, 0, -1, g2s)) {
                            heightAborted = true;
                        } else {
                            for (size_t j = 0; j < xs.size(); ++j)
                                if (g2s[j].valid) g1s[j] = g2s[j];
                        }
                    }
                    if (!heightAborted) {
                        for (size_t j = 0; j < need.size(); ++j) {
                            const auto& g = g1s[j];
                            if (!g.valid) continue;
                            auto& c = cands[need[j]];
                            c.hasHeight = true;
                            c.bestHeight = g.bestHeight;
                            c.heightBandLo = g.bandLo;
                            c.heightBandHi = g.bandHi;
                            c.effectiveArea = g.effectiveArea;
                            c.heightBlocks = g.coveredBlocks;
                            c.afkBaseY = baseY;
                            c.x = g.x;
                            c.z = g.z;
                            c.chunkX = c.x >= 0 ? c.x / 16 : -((-c.x + 15) / 16);
                            c.chunkZ = c.z >= 0 ? c.z / 16 : -((-c.z + 15) / 16);
                            ++done;
                        }
                    }
                    // AFK 联合精修 ±16（前 12 名）：主层 ±16 → 以 (x,z, baseY+H) rad0 复核。
                    if (!heightAborted && !bedrock && !cancelRequested()) {
                        const size_t jointCap = (std::min)(static_cast<size_t>(12), cands.size());
                        std::vector<int> jx(jointCap), jz(jointCap);
                        for (size_t i = 0; i < jointCap; ++i) {
                            jx[i] = cands[i].x;
                            jz[i] = cands[i].z;
                        }
                        std::vector<slime::RingHeightGpuResult> j1s;
                        if (!gpuRefineHeightBatch(jx, jz, {}, 16, -1, j1s)) {
                            heightAborted = true;
                        } else {
                            std::vector<int> fx(jointCap), fz(jointCap), fy(jointCap);
                            for (size_t i = 0; i < jointCap; ++i) {
                                fx[i] = j1s[i].x;
                                fz[i] = j1s[i].z;
                                fy[i] = baseY + j1s[i].bestHeight;
                            }
                            std::vector<slime::RingHeightGpuResult> j2s;
                            if (!gpuRefineHeightBatch(fx, fz, fy, 0, -1, j2s)) {
                                heightAborted = true;
                            } else {
                                int jointDone = 0;
                                for (size_t i = 0; i < jointCap; ++i) {
                                    if (!j1s[i].valid) continue;
                                    auto& c = cands[i];
                                    slime::RingHeightGpuResult g = j1s[i];
                                    if (j2s[i].valid) g = j2s[i];
                                    c.hasHeight = true;
                                    c.bestHeight = g.bestHeight;
                                    c.heightBandLo = g.bandLo;
                                    c.heightBandHi = g.bandHi;
                                    c.effectiveArea = g.effectiveArea;
                                    c.heightBlocks = g.coveredBlocks;
                                    c.afkBaseY = baseY;
                                    c.x = g.x;
                                    c.z = g.z;
                                    c.chunkX = c.x >= 0 ? c.x / 16 : -((-c.x + 15) / 16);
                                    c.chunkZ = c.z >= 0 ? c.z / 16 : -((-c.z + 15) / 16);
                                    ++jointDone;
                                }
                                std::fprintf(stderr, "[环形] AFK 联合精修 (x,z,H ±16)：%d/%zu 个候选\n",
                                             jointDone, jointCap);
                            }
                        }
                    }
                } else {
                    for (size_t i = 0; i < cands.size() && i < cap; ++i) {
                        if (cancelRequested()) break;
                        auto& c = cands[i];
                        if (c.hasHeight) {   // Q2 种子候选已算过建议 Y，直接复用
                            ++done;
                            continue;
                        }
                        // v3.15.x（社区口径）：质量指标是“固定高度 2D 加权”，因此高度精修
                        //   只在该 2D 中心上求最佳 H（邻域=0，不移动中心，避免改变 2D 口径数值）。
                        auto r = refiner.refine(c.x, c.z, inner, outer, 0);
                        if (!r.valid) continue;
                        if (!bedrock) {
                            slime::HeightRefiner farmLayerRefiner(v, seed, biomeVersionForStats, platform,
                                                                  useBiome, baseY + r.bestHeight,
                                                                  state->worldGen);
                            const auto r2 = farmLayerRefiner.refine(c.x, c.z, inner, outer, 0);
                            if (r2.valid) r = r2;
                        }
                        c.hasHeight = true;
                        c.bestHeight = r.bestHeight;
                        c.heightBandLo = r.bandLo;
                        c.heightBandHi = r.bandHi;
                        c.effectiveArea = r.effectiveArea;
                        c.heightBlocks = r.coveredBlocks;
                        c.afkBaseY = baseY;
                        c.x = r.x;
                        c.z = r.z;
                        c.chunkX = c.x >= 0 ? c.x / 16 : -((-c.x + 15) / 16);
                        c.chunkZ = c.z >= 0 ? c.z / 16 : -((-c.z + 15) / 16);
                        ++done;
                    }
                    // v3.18.2.x（用户反馈：AFK 参考点要按三维实际价值选）：
                    //   前一轮只固定 2D 中心调 H。这里对前列候选把 AFK 的 (x,z,H)
                    //   一起做 ±16 邻域联合精修（粗4→细1），仍以原始三维折算面积
                    //   为目标；最终可刷怪面积会由下面的投影实际布局再裁决。
                    if (!bedrock && !cancelRequested()) {
                        const size_t jointCap = (std::min)(static_cast<size_t>(12), cands.size());
                        int jointDone = 0;
                        for (size_t i = 0; i < jointCap; ++i) {
                            if (cancelRequested()) break;
                            auto& c = cands[i];
                            auto r = refiner.refine(c.x, c.z, inner, outer, 16);
                            if (!r.valid) continue;
                            slime::HeightRefiner farmLayerRefiner(v, seed, biomeVersionForStats, platform,
                                                                  useBiome, baseY + r.bestHeight,
                                                                  state->worldGen);
                            const auto r2 = farmLayerRefiner.refine(r.x, r.z, inner, outer, 0);
                            if (r2.valid) r = r2;
                            c.hasHeight = true;
                            c.bestHeight = r.bestHeight;
                            c.heightBandLo = r.bandLo;
                            c.heightBandHi = r.bandHi;
                            c.effectiveArea = r.effectiveArea;
                            c.heightBlocks = r.coveredBlocks;
                            c.afkBaseY = baseY;
                            c.x = r.x;
                            c.z = r.z;
                            c.chunkX = c.x >= 0 ? c.x / 16 : -((-c.x + 15) / 16);
                            c.chunkZ = c.z >= 0 ? c.z / 16 : -((-c.z + 15) / 16);
                            ++jointDone;
                        }
                        std::fprintf(stderr, "[环形] AFK 联合精修 (x,z,H ±16)：%d/%zu 个候选\n",
                                     jointDone, jointCap);
                    }
                }
                if (heightAborted) {
                    // 严格 GPU 高度精修失败：清空候选，绝不拿半截高度/旧结果继续（gpuError 已写）。
                    cands.clear();
                } else {
                // v3.15.x（社区口径）：按“固定高度 2D 加权折算面积”（coveredWeight）重排，
                //   与社区工具一致；高度信息只作为建议 Y/参考，不参与质量排序。
                const bool weightedOut = static_cast<bool>(o.weightAt);
                std::stable_sort(cands.begin(), cands.end(),
                                 [weightedOut](const slime::AfkCandidate& a, const slime::AfkCandidate& b) {
                                     return weightedOut ? (a.coveredWeight > b.coveredWeight)
                                                        : (a.coveredBlocks > b.coveredBlocks);
                                 });
                state->heightRefined = done > 0;
                state->heightRefinedCount = done;
                state->heightRefineMs = std::chrono::duration<double, std::milli>(
                                            std::chrono::steady_clock::now() - th)
                                            .count();
                std::fprintf(stderr,
                             "[环形] 建议挂机高度%s：%d/%zu 个候选，%.1f ms（内=%d 外=%d 基准Y=%d）；"
                             "最优折算面积=%.1f（固定高度 2D 加权）\n",
                             heightGpu ? "（GPU ring_height_*）" : "",
                             done, cands.size(), state->heightRefineMs, inner, outer, baseY,
                             cands.empty() ? -1.0
                                           : (weightedOut ? cands.front().coveredWeight
                                                          : static_cast<double>(cands.front().coveredBlocks)));
                }
            }
        }

        // v3.18.2.x（关键修正）：等效面积不再只看“尝试点在 24..128 球壳内的
        //   史莱姆方块”。游戏规则是：
        //     * 24 只检查尝试点 (x+0.5, F+1, z+0.5) 到玩家脚部的距离；
        //     * 另做 2.08^3 刷怪碰撞箱检查（1.20.5+，史莱姆 4x spawn AABB），
        //       黑曜石门框等碰撞方块会占掉相邻刷怪格。
        //   这里用投影核心的真实布局逐候选、逐架构计算“可刷怪面积”，
        //   直接以它作为环形结果的最终质量 / 排序 / 显示口径。
        if (!bedrock && !cands.empty() && !cancelRequested()) {
            std::string projVer;
            for (const auto& jv : slime::javaVersionOptions()) {
                if (jv.id == biomeVersionForStats) { projVer = jv.label; break; }
            }
            if (!projVer.empty()) {
                const auto tu = std::chrono::steady_clock::now();
                const int ubaseY = slime::afkBaseYForVersion(biomeVersionForStats, false);
                const size_t altCap = (std::min)(static_cast<size_t>(6), cands.size());
                int evaluated = 0;
                // v3.18.4（GPU 全图降速修复）：可用面积投影实算本身是纯 CPU、纯局部
                //   状态，按候选并行；此前顺序 50 候选 × 3 架构 × 高度多档，在全图
                //   会额外占掉约 6 s，看起来像 GPU 预筛变慢。排序/结果与串行完全一致。
#pragma omp parallel for schedule(dynamic, 1) reduction(+:evaluated)
                for (int ii = 0; ii < static_cast<int>(cands.size()); ++ii) {
                    if (cancelRequested()) continue;
                    const size_t i = static_cast<size_t>(ii);
                    auto& c = cands[i];
                    int hs[6] = {c.bestHeight, 0, 24, c.heightBandLo, c.heightBandHi, c.bestHeight};
                    int hCount = 3;
                    if (i < altCap) {
                        for (int k = 3; k < 5; ++k) {
                            bool dup = false;
                            for (int q = 0; q < hCount; ++q) if (hs[q] == hs[k]) dup = true;
                            if (!dup) hs[hCount++] = hs[k];
                        }
                    }
                    double bestPct = -1.0;
                    int bestBlocks = 0;
                    int bestH = c.bestHeight;
                    std::string bestArch;
                    for (int hi = 0; hi < hCount && !cancelRequested(); ++hi) {
                        const int h = hs[hi];
                        if (h < 0 || h > 24) continue;
                        for (const char* archId : {"regular_stacked", "cut", "checker"}) {
                            slime::FarmProjectionPreview pv;
                            std::string pe;
                            if (!slime::previewSlimeFarmProjection(
                                    seed, c.x, c.z, ubaseY + h, projVer, archId, "z", &pv, &pe) ||
                                !pv.supported) {
                                continue;
                            }
                            if (pv.usableSpawnPercent > bestPct + 1e-9 ||
                                (std::abs(pv.usableSpawnPercent - bestPct) <= 1e-9 &&
                                 pv.usableSpawnBlocks > bestBlocks)) {
                                bestPct = pv.usableSpawnPercent;
                                bestBlocks = pv.usableSpawnBlocks;
                                bestH = h;
                                bestArch = archId;
                            }
                        }
                    }
                    if (bestPct >= 0.0) {
                        c.hasUsableArea = true;
                        c.usableBlocks = bestBlocks;
                        c.usablePercent = bestPct;
                        c.bestArchitecture = bestArch;
                        c.hasHeight = true;
                        c.bestHeight = bestH;
                        c.afkBaseY = ubaseY;
                        ++evaluated;
                    }
                }
                if (evaluated > 0) {
                    std::stable_sort(cands.begin(), cands.end(),
                                     [](const slime::AfkCandidate& a, const slime::AfkCandidate& b) {
                                         if (a.hasUsableArea != b.hasUsableArea) return a.hasUsableArea;
                                         if (std::abs(a.usablePercent - b.usablePercent) > 1e-9)
                                             return a.usablePercent > b.usablePercent;
                                         if (a.usableBlocks != b.usableBlocks)
                                             return a.usableBlocks > b.usableBlocks;
                                         return a.coveredWeight > b.coveredWeight;
                                     });
                    state->phase.store(5, std::memory_order_relaxed);
                }
                const double ums = std::chrono::duration<double, std::milli>(
                                       std::chrono::steady_clock::now() - tu).count();
                std::fprintf(stderr,
                             "[环形] 可刷怪面积（24 点距 + 2.08^3 碰撞，投影实算）：%d/%zu 个候选，%.1f ms；"
                             "最优 %.2f%% = %lld 格（%s, H=%d）\n",
                             evaluated, cands.size(), ums,
                             cands.empty() ? 0.0 : cands.front().usablePercent,
                             cands.empty() ? 0LL : static_cast<long long>(cands.front().usableBlocks),
                             cands.empty() ? "-" : (cands.front().bestArchitecture.empty()
                                                          ? "-" : cands.front().bestArchitecture.c_str()),
                             cands.empty() ? 0 : cands.front().bestHeight);
            }
        }

        // v3.5.16（用户反馈）：plan() 里用的是近似覆盖率，严格重算后的覆盖率可能低于阈值。
        //   这里按严格值再筛一遍，并按「目标数量」截断 —— 保证结果覆盖率一定 >= 设定的最小覆盖率。
        // v3.16.x（Bedrock 多层农场）：固定农场 footprint，逐层 24~128 ∩ 模拟区块，
        //   三维群系允许性 + 硫黄洞穴 0.4 权重竞争，按 16/10 层平均效率重排。
        if (bedrock && !cands.empty()) {
            const int simChunks = std::clamp(state->simDistance > 0 ? state->simDistance : 8, 4, 12);
            slime::BiomeMap farmBiome;
            if (farmBiome.init(biomeVersionForStats, seed, state->worldGen)) {
                const auto bt = std::chrono::steady_clock::now();
                slime::BedrockFarmOptions fo;
                fo.innerRadius = (std::max)(0, o.innerRadius);
                fo.outerRadius = (std::max)(fo.innerRadius + 1, state->ringOuter);
                fo.simDistance = simChunks;
                fo.biomeVersionId = biomeVersionForStats;
                fo.seed = seed;
                fo.versionLabel = state->bedrockVersionLabel;
                size_t layered = 0;
                for (auto& c : cands) {
                    if (cancelRequested()) break;
                    fo.centerX = c.x;
                    fo.centerZ = c.z;
                    const auto fr = slime::BedrockFarmAnalyzer::analyze(fo, farmBiome, pred);
                    if (!fr.valid) continue;
                    c.bedrockLayered = true;
                    c.farmCenterX = c.x;
                    c.farmCenterZ = c.z;
                    c.x = fr.afkX;
                    c.z = fr.afkZ;
                    c.chunkX = c.x >= 0 ? c.x / 16 : -((-c.x + 15) / 16);
                    c.chunkZ = c.z >= 0 ? c.z / 16 : -((-c.z + 15) / 16);
                    c.hasHeight = true;
                    c.afkBaseY = 0;
                    c.bestHeight = fr.afkY;
                    c.heightBandLo = c.heightBandHi = fr.afkY;
                    c.farmLayers = fr.layers;
                    c.farmValidLayers = fr.validLayers;
                    c.farmActiveLayers = fr.activeLayers;
                    c.farmSulfurLayers = fr.sulfurLayers;
                    c.farmAverageEfficiency = fr.averageEfficiency;
                    c.effectiveArea = fr.averageEfficiency;
                    c.coveredWeight = fr.averageEfficiency;
                    c.coveredBlocks = static_cast<int64_t>(std::llround(fr.averageEfficiency));
                    c.heightBlocks = c.coveredBlocks;
                    ++layered;
                }
                std::stable_sort(cands.begin(), cands.end(),
                                 [](const slime::AfkCandidate& a, const slime::AfkCandidate& b) {
                                     return a.farmAverageEfficiency > b.farmAverageEfficiency;
                                 });
                const double ms = std::chrono::duration<double, std::milli>(
                                      std::chrono::steady_clock::now() - bt).count();
                std::fprintf(stderr,
                             "[环形] Bedrock 多层模型：%zu/%zu 个候选，层数/平均面积=%.1f/%.1f，耗时 %.1f ms\n",
                             layered, cands.size(),
                             cands.empty() ? 0.0 : static_cast<double>(cands.front().farmLayers),
                             cands.empty() ? 0.0 : cands.front().farmAverageEfficiency, ms);
            }
        }
        if (o.minCoverage > 0.0) {
            const size_t before = cands.size();
            cands.erase(std::remove_if(cands.begin(), cands.end(),
                                       [&](const slime::AfkCandidate& c) {
                                           // v3.5.26：按**界面显示值**（3 位小数）比较，
                                           //   避免 0.2996 在表格里显示成 30.0% 却又不满足 0.300 的矛盾
                                           const double shown = std::round(c.coveragePercent / 100.0 * 1000.0) / 1000.0;
                                           const double want = std::round(o.minCoverage * 1000.0) / 1000.0;
                                           return shown < want;
                                       }),
                        cands.end());
            if (cands.size() != before) {
                std::fprintf(stderr, "[\u73af\u5f62] \u6700\u5c0f\u5bc6\u5ea6\u590d\u6838\uff1a%zu \u2192 %zu \u4e2a\n", before,
                             cands.size());
                if (cands.empty()) ringEmptyAfterFilter = true;
            }
        }
        if (!state->allowHomogeneousResults) {
            // 关闭“允许相似密度”时，无论是否设置最低密度，都只保留每个有效格数量最近的一个。
            // 旧实现仅在 minCoverage>0 时去重，导致关闭开关但未设阈值时仍返回同密度重复结果。
            std::unordered_set<int64_t> seenQuality;
            std::vector<slime::AfkCandidate> kept;
            kept.reserve(cands.size());
            for (const auto& c : cands) {
                // “同质量”= 界面显示百分比相同（两位小数）；有可刷怪面积后用可刷怪百分比。
                const int64_t key = c.hasUsableArea
                    ? static_cast<int64_t>(std::llround(c.usablePercent * 100.0))
                    : c.coveredBlocks;
                if (!seenQuality.insert(key).second) continue;
                kept.push_back(c);
            }
            cands.swap(kept);
        }
        // 最终规范排序：显示百分比 = 排序主键。必须在所有筛选/精修/去重之后、
        // topN 截断之前执行；QML 不再二次排序，保证列表严格非递增。
        {
            bool anyUsable = false;
            for (const auto& c : cands) if (c.hasUsableArea) { anyUsable = true; break; }
            if (anyUsable) {
                std::stable_sort(cands.begin(), cands.end(),
                                 [](const slime::AfkCandidate& a, const slime::AfkCandidate& b) {
                                     if (a.hasUsableArea != b.hasUsableArea) return a.hasUsableArea;
                                     if (std::abs(a.usablePercent - b.usablePercent) > 1e-9)
                                         return a.usablePercent > b.usablePercent;
                                     if (a.usableBlocks != b.usableBlocks)
                                         return a.usableBlocks > b.usableBlocks;
                                     if (std::abs(a.effectiveArea - b.effectiveArea) > 1e-9)
                                         return a.effectiveArea > b.effectiveArea;
                                     return a.coveredWeight > b.coveredWeight;
                                 });
            }
        }
        if (static_cast<int>(cands.size()) > state->requestedTopN)
            cands.resize(static_cast<size_t>(state->requestedTopN));
        // （高度精修已在截断前完成：见上方“高度感知重排”块，结果按折算面积排序/截断。）
        // v3.6.1：结果少于目标数量时在日志里说明被什么限制（避免以为程序只能出这么几个）
        if (static_cast<int>(cands.size()) < state->requestedTopN)
            std::fprintf(stderr, "[环形] 结果 %zu < 目标 %d：受最小密度(%.3f)/间距(%d)/质量种类限制\n",
                         cands.size(), state->requestedTopN, o.minCoverage, o.minSeparation);
        if (!cands.empty()) {
            std::fprintf(stderr, "[环形] 严格 1 格重算完成：%zu 个候选（最优 %lld 格 / 权重 %lld）\n",
                         cands.size(), static_cast<long long>(cands.front().coveredBlocks),
                         static_cast<long long>(cands.front().coveredWeight));
        }
    }

        // 取消发生在严格统计期间：最重的一步跑完后不再把结果交给界面。
        if (cancelRequested() && !cands.empty()) {
            ringCancelled = true;
            cands.clear();
        }
        state->computeSecs =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - state->started).count();
        return SearchOutcome{};
    };
    state->runId = m_ringJob.runId() + 1;
    {
        // 允许本窗口接收完成事件。析构会把 window 置空，之后 worker 不会再投递。
        std::lock_guard<std::mutex> lk(m_ringUiGate->mu);
        m_ringUiGate->window = this;
    }
    const auto ringUiGate = m_ringUiGate;
    const auto ringDone = [ringUiGate, state](const slime::SearchReport&) {
        // DoneFn 在工作线程执行：只在窗口仍存活时经 Qt 队列投递到 GUI 线程。
        // v3.15.x：用 shared gate + 互斥锁与「窗口析构」握手 —— 持锁期间才允许调用
        //   invokeMethod，析构方先把 window 置空，因此不会向已销毁的 this 投递。
        std::lock_guard<std::mutex> lk(ringUiGate->mu);
        MainWindow* w = ringUiGate->window;
        if (!w) return;
        QMetaObject::invokeMethod(w, [w, state]() { w->finishRingSearch(state); }, Qt::QueuedConnection);
    };
    if (!m_ringJob.start(SearchOptions{}, SearchProgressSink{}, ringDone, ringRunner)) {
        // 启动失败（线程未创建/状态机拒绝）也必须恢复界面，不能在运行态卡死。
        m_ringSearching = false;
        m_ringUiState.reset();
        if (m_elapsedTimer) m_elapsedTimer->stop();
        if (m_streamTimer) m_streamTimer->stop();
        updateStartEnabled();
        setInputsEnabled(true);
        if (m_w->start) m_w->start->setEnabled(true);
        if (m_w->cancel) {
            m_w->cancel->setEnabled(false);
            m_w->cancel->setDown(false);
        }
        if (m_w->progress) {
            m_w->progress->setRange(0, 1000);
            m_w->progress->setValue(1000);
            if (m_w->progressPercent) m_w->progressPercent->setText(QStringLiteral("100%"));
        }
        setStatus(slime::ui::tr(slime::ui::t("ui.ring_async_start_failed")));
        Logger::warning("环形搜索：后台 SearchJob 启动失败");
        return;
    }
    std::fprintf(stderr, "[环形] 后台规划已启动（runId=%llu）\n",
                 static_cast<unsigned long long>(state->runId));
}

// v3.14.5（flow-ring-async）：环形规划完成后的 GUI 线程收尾。
//   只由 ringDone 投递的队列回调进入；所有控件/地图/遥测操作都在 GUI 线程执行。
void MainWindow::finishRingSearch(const RingSearchResultPtr& result)
{
    if (!result) return;
    // 陈旧完成事件（已被新任务取代）不能改动当前界面。
    if (result->runId != 0 && result->runId != m_ringJob.runId()) return;
    // closeEvent 已判定可以关闭窗口：丢弃排队回调，避免窗口销毁过程中触碰控件。
    if (m_ringFinishDiscard) return;

    m_ringSearching = false;
    updateStartEnabled();
    setInputsEnabled(true);

    const std::vector<slime::AfkCandidate>& cands = result->candidates;
    const slime::AfkPlanOptions& o = result->options;
    // v3.19.0（strict-backend）：实际发生的 GPU 阶段（不是“请求过 GPU”）。
    const bool gpuPrescanUsed = result->gpuActivity.prescanUsed.load(std::memory_order_relaxed);
    const bool gpuCoverageUsed = result->gpuActivity.coverageUsed.load(std::memory_order_relaxed);
    const bool gpuSampleUsed = result->gpuActivity.sampleUsed.load(std::memory_order_relaxed);
    // v3.19.x（strict-ring-gpu）：严格 1 格统计 / 高度精修 / 权重网格 实际 GPU 调用。
    const bool gpuStatsUsed = result->gpuActivity.statsCalls.load(std::memory_order_relaxed) > 0;
    const bool gpuHeightUsed = result->gpuActivity.heightCalls.load(std::memory_order_relaxed) > 0;
    const bool gpuWeightGridUsed = result->gpuActivity.weightGridCalls.load(std::memory_order_relaxed) > 0;
    const bool gpuAnyUsed = gpuPrescanUsed || gpuCoverageUsed || gpuSampleUsed || gpuStatsUsed ||
                            gpuHeightUsed || gpuWeightGridUsed;
    if (result->cancelled) {
        setStatus(slime::ui::tr(slime::ui::t("ui.397b1272aec8")));
    } else if (result->gpuFailed) {
        // 严格 GPU：GPU 阶段失败/不可用 ⇒ 明确报错；本次没有回退 CPU，也没有结果。
        const QString msg = result->gpuError.empty()
                                ? QStringLiteral("严格 GPU 模式失败（未回退 CPU）")
                                : QString::fromStdString(result->gpuError);
        setStatus(msg);
        addFeedback(0, msg);
        Logger::warning("环形搜索已中止（严格 GPU）：" + msg.toStdString());
    } else if (result->phaseAccelerated && result->prescanUsed) {
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.ring_phase_used")));
    } else if (result->k3Used && result->prescanUsed) {
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.ring_k3_used"))
                           .arg(result->k3Candidates));
    } else if (result->autoPrescan && result->prescanUsed) {
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.29d84f827fc6")));
    } else if (result->autoPrescan && result->prescanFallback) {
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.c736d29daa5b")));
    }
    // v3.15.x（flow-k3-cache）：预筛来源（缓存位图 / GPU）只进日志，不改 UI 文案。
    if (result->autoPrescan && result->prescanUsed) {
        std::fprintf(stderr, "[环形] 预筛来源：%s（cachePrescanUsed=%s seedCache=%s cpuPrescan=%s gpuPrescan=%s）\n",
                     result->prescanCacheHit
                         ? "预筛种子缓存"
                         : (result->cpuPrescanUsed
                                ? "CPU 正方形预筛"
                                : (result->cachePrescanUsed
                                       ? "缓存位图"
                                       : (gpuPrescanUsed ? "GPU prescanSeeds" : "未知"))),
                     result->cachePrescanUsed ? "true" : "false",
                     result->prescanCacheHit ? "true" : "false",
                     result->cpuPrescanUsed ? "true" : "false", gpuPrescanUsed ? "true" : "false");
    }
    if (gpuCoverageUsed || gpuSampleUsed || gpuStatsUsed || gpuHeightUsed || gpuWeightGridUsed) {
        std::fprintf(stderr,
                     "[环形] GPU 规划阶段：annulusCoverage=%s（%d 次成功），sampleRingScores=%s（%d 次成功），"
                     "ringStrictStats=%s（%d 次成功），ringHeightRefine=%s（%d 次成功），"
                     "ringWeightGrid=%s（%d 次成功）\n",
                     gpuCoverageUsed ? "true" : "false",
                     result->gpuActivity.coverageCalls.load(std::memory_order_relaxed),
                     gpuSampleUsed ? "true" : "false",
                     result->gpuActivity.sampleCalls.load(std::memory_order_relaxed),
                     gpuStatsUsed ? "true" : "false",
                     result->gpuActivity.statsCalls.load(std::memory_order_relaxed),
                     gpuHeightUsed ? "true" : "false",
                     result->gpuActivity.heightCalls.load(std::memory_order_relaxed),
                     gpuWeightGridUsed ? "true" : "false",
                     result->gpuActivity.weightGridCalls.load(std::memory_order_relaxed));
    }
    if (m_resultsNotice) {
        const int got = static_cast<int>(cands.size());
        const int want = (std::max)(1, result->targetCount);
        if (got == 0)
            m_resultsNotice->setText(slime::ui::t("ui.e682244d5bfe"));
        else if (got < want) {
            QString text = slime::ui::t("ui.af6b2c0e44d3").arg(got).arg(want);
            // v3.15.x（P1/B1）：同质化关闭时明确说明结果数受“不同质量种类”限制，
            //   并指引到 ③ 结果要求里的可见开关（不再只写进反馈页）。
            if (!result->allowHomogeneousResults) {
                text += QLatin1Char('\n') + slime::ui::t("ui.homogeneous_short_notice").arg(got).arg(want);
            }
            m_resultsNotice->setText(text);
        } else
            m_resultsNotice->setText(QString());
        m_resultsNotice->setVisible(!m_resultsNotice->text().isEmpty());
        if (!result->allowHomogeneousResults && got < result->requestedTopN) {
            addFeedback(2, slime::ui::t("ui.homogeneous_fewer").arg(got).arg(result->requestedTopN));
        }
    }
    // v3.6.0：结束（含异常/空结果）一律恢复按钮态
    if (m_w->start) m_w->start->setEnabled(true);
    if (m_w->cancel) m_w->cancel->setEnabled(false);
    if (m_w->cancel) m_w->cancel->setDown(false);
    if (m_w->progress) {
        m_w->progress->setRange(0, 1000);
        m_w->progress->setValue(1000);
        if (m_w->progressPercent) m_w->progressPercent->setText(QStringLiteral("100%"));
    }
    // v3.15.x（UX-4）：环形进度收尾 —— 停表、补最终流水行、清运行态（取消/异常也走这里）。
    {
        const double elapsedSecs =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - result->started).count();
        if (m_elapsedTimer) m_elapsedTimer->stop();
        if (m_streamTimer) m_streamTimer->stop();
        m_ringUiState.reset();
        if (m_w->progressStage) m_w->progressStage->setText(ringPhaseName(6));
        if (m_w->searchStage)
            m_w->searchStage->setText(
                result->cancelled
                    ? slime::ui::t("ui.ring_progress_cancelled_short")
                    : (result->gpuFailed ? slime::ui::t("ui.ring_stage_failed_short") : ringPhaseName(6)));
        if (m_w->progressElapsed)
            m_w->progressElapsed->setText(slime::ui::t("ui.1bb9e1587450").arg(elapsedSecs, 0, 'f', 1));
        if (m_w->progressInfo)
            m_w->progressInfo->setText(
                result->cancelled
                    ? slime::ui::t("ui.ring_progress_cancelled_short")
                    : (result->gpuFailed ? QString::fromStdString(result->gpuError)
                                         : slime::ui::t("ui.ring_progress_done_short")));
        if (m_progressStream) {
            const QString stamp = QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
            if (result->cancelled) {
                m_progressStream->appendRawLine(
                    slime::ui::t("ui.ring_progress_cancelled").arg(stamp).arg(elapsedSecs, 0, 'f', 1));
            } else if (result->gpuFailed) {
                m_progressStream->appendRawLine(
                    slime::ui::t("ui.ring_progress_gpu_failed")
                        .arg(stamp)
                        .arg(elapsedSecs, 0, 'f', 1)
                        .arg(QString::fromStdString(result->gpuError)));
            } else {
                QString source = slime::ui::t("ui.ring_source_sampling");
                if (result->prescanUsed) {
                    if (result->prescanCacheHit)
                        source = slime::ui::t("ui.ring_source_seed_cache");
                    else if (result->cpuPrescanUsed)
                        source = slime::ui::t("ui.ring_source_cpu_prescan");
                    else if (result->cachePrescanUsed)
                        source = slime::ui::t("ui.ring_source_cache");
                    else if (gpuPrescanUsed)
                        source = slime::ui::t("ui.ring_source_gpu");
                } else if (gpuCoverageUsed || gpuSampleUsed || gpuStatsUsed || gpuHeightUsed ||
                           gpuWeightGridUsed) {
                    // 快速/精确档没有预筛：GPU 覆盖/采样阶段也必须在来源里算作 GPU。
                    source = slime::ui::t("ui.ring_source_gpu_plan");
                }
                QString extra = slime::ui::t("ui.6c29e3499ee0");
                if (result->phaseAccelerated)
                    extra = slime::ui::t("ui.ring_scan_phase");
                else if (result->k3Used)
                    extra = slime::ui::t("ui.ring_scan_k3");
                else if (result->autoPrescan)
                    extra = slime::ui::t("ui.7ae0cd5f9a0b");
                else if (result->options.scanStride == 1)
                    extra = slime::ui::t("ui.277ba15949a6");
                m_progressStream->appendRawLine(
                    slime::ui::t("ui.ring_progress_final")
                        .arg(stamp)
                        .arg(static_cast<int>(cands.size()))
                        .arg(elapsedSecs, 0, 'f', 1)
                        .arg(source)
                        .arg(extra));
                if (result->scatterUsed) {
                    m_progressStream->appendRawLine(
                        slime::ui::t("ui.ring_scatter_note")
                            .arg(result->scatterSamples)
                            .arg(static_cast<qulonglong>(result->scatterSeed)));
                }
                if (gpuAnyUsed) {
                    m_progressStream->appendRawLine(
                        slime::ui::t("ui.ring_gpu_stage_summary")
                            .arg(gpuPrescanUsed ? 1 : 0)
                            .arg(gpuCoverageUsed ? 1 : 0)
                            .arg(result->gpuActivity.coverageCalls.load(std::memory_order_relaxed))
                            .arg(gpuSampleUsed ? 1 : 0)
                            .arg(result->gpuActivity.sampleCalls.load(std::memory_order_relaxed)));
                }
            }
        }
    }
    if (result->cancelled || result->gpuFailed) {
        m_lastAfk.clear();
        m_lastOutcome = SearchOutcome{};
        m_hasLastOutcome = false;
        return;
    }
    if (result->version == Version::Bedrock && !m_bedrockRiverNoticeShown) {
        m_bedrockRiverNoticeShown = true;
        addFeedback(1, slime::ui::t("ui.bedrock_river_bug"));
        Logger::warning("基岩版 MCPE-161245：河流群系中的环形覆盖可能高估；本工具未自动排除河流群系");
    }
    if (result->outOfMemory)
        setStatus(slime::ui::tr(slime::ui::t("ui.a7216f4a8a80")));
    else if (result->emptyAfterFilter)
        setStatus(slime::ui::tr(slime::ui::t("ui.b3df7b1e43a6"))
                      .arg(o.minCoverage, 0, 'f', 3));
    const int stride = slime::AfkPlanner::coarseChunkStride((std::max)(result->spanX, result->spanZ));
    const double secs = result->computeSecs > 0.0
                            ? result->computeSecs
                            : std::chrono::duration<double>(std::chrono::steady_clock::now() - result->started)
                                  .count();
    // v3.15.x（耗时函数拟合）：成功的环形搜索记录一条本机样本。
    if (!result->cancelled && !result->gpuFailed && m_settings.timingFitEnabled && secs > 0.0) {
        slime::TimingSample sample;
        sample.timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
        sample.appVersion = kAppVersion;
        sample.ctx.kind = slime::TimingKind::Ring;
        sample.ctx.version = result->version;
        // v3.15.4（GPU 开关审计）：预筛来源 = 种子缓存/缓存位图 ⇒ 缓存样本（2）；
        //   只有确实由 GPU 会话完成预筛才算 GPU 样本（1）。
        // v3.19.0（strict-backend）：CPU 正方形预筛不是 GPU；GPU annulusCoverage/sampleRingScores
        //   也是实际 GPU 使用 ⇒ gpuUsed 覆盖全部真实 GPU 阶段（旧实现只认 prescanSeeds）。
        const bool ringCachePrescan = result->prescanCacheHit || result->cachePrescanUsed;
        sample.ctx.sourceClass = ringCachePrescan ? 2 : (gpuPrescanUsed ? 1 : 0);
        sample.ctx.variant = result->phaseAccelerated ? 4
                                            : result->k3Used ? 3
                                            : (result->autoPrescan ? 2
                                                                   : (result->options.scanStride == 1 ? 1 : 0));
        sample.ctx.gpuUsed = gpuAnyUsed;
        sample.ctx.cacheUsed = ringCachePrescan;
        sample.ctx.threads = 1;
        const int64_t areaChunks = static_cast<int64_t>(result->spanX) * result->spanZ;
        sample.ctx.workChunks = sample.ctx.sourceClass == 2
                                    ? 0
                                    : (sample.ctx.sourceClass == 1
                                           ? areaChunks
                                           : (std::min)(areaChunks,
                                                        static_cast<int64_t>(result->scatterSamples)));
        sample.ctx.targetCount = result->requestedTopN;
        sample.ctx.deviceKey = slime::TimingModel::currentDeviceKey(
            gpuAnyUsed && result->gpu ? result->gpu->deviceName() : std::string());
        sample.refineMs = result->heightRefineMs;
        sample.totalMs = secs * 1000.0;
        slime::TimingModel::instance().observe(sample);
        std::fprintf(stderr, "[耗时拟合] 记录样本（环形）：%.1f s（本机共 %d 条）\n", secs,
                     slime::TimingModel::instance().sampleCount());
    }
    m_lastAfk = cands;

    SearchOutcome out;
    out.ok = true;
    out.results.reserve(cands.size());
    for (const auto& cd : cands) {
        slime::MatchResult r;
        r.minX = r.maxX = (cd.x >= 0 ? cd.x / 16 : -((-cd.x + 15) / 16));
        r.minZ = r.maxZ = (cd.z >= 0 ? cd.z / 16 : -((-cd.z + 15) / 16));
        out.results.push_back(r);
    }
    out.totalFound = static_cast<int>(cands.size());
    // v3.10.12.11：环形「快速」在超大范围会等距抽样（约 40 万样本）。
    //   此前把整个范围面积当作已扫描区块，配合毫秒级耗时会出现「1595 万亿/秒」的假速度；
    //   这里按实际抽样点数报告。
    int64_t scannedStat = static_cast<int64_t>(result->spanX) * result->spanZ;
    // 自动正方形预筛成功时，实际扫的是整张正方形密度图；不能再按快速抽样的 40 万点报速度。
    if (!(result->autoPrescan && result->prescanUsed) && o.scanStride != 1 &&
        scannedStat > 20LL * 1000 * 1000) {
        int ss = 1;
        while ((static_cast<int64_t>(result->spanX) / ss) * (static_cast<int64_t>(result->spanZ) / ss) > 400000)
            ++ss;
        scannedStat = (static_cast<int64_t>(result->spanX) / ss) * (static_cast<int64_t>(result->spanZ) / ss);
    }
    out.stats.scannedChunks = scannedStat;
    out.stats.totalMs = secs * 1000.0;
    out.stats.scanMs = secs * 1000.0;
    RunInfo info;
    info.version = result->version;
    info.options.worldSeed = result->seed;
    info.options.version = result->version;
    info.options.startX = result->startX;
    info.options.startZ = result->startZ;
    info.startX = result->startX;
    info.startZ = result->startZ;
    info.region = result->region;
    info.targetCount = result->targetCount;
    m_lastOutcome = out;
    m_lastInfo = info;
    m_hasLastOutcome = true;
    if (m_telemetry) {
        const QString ringMode = result->autoPrescan ? QStringLiteral("auto")
                                                     : ((o.scanStride == 1) ? QStringLiteral("exact")
                                                                            : QStringLiteral("fast"));
        QJsonObject st;
        st.insert(QStringLiteral("radius"), o.radius);
        st.insert(QStringLiteral("inner_radius"), o.innerRadius);
        st.insert(QStringLiteral("target"), static_cast<double>(result->requestedTopN));
        st.insert(QStringLiteral("min_density"), o.minCoverage);
        st.insert(QStringLiteral("min_separation"), o.minSeparation);
        st.insert(QStringLiteral("sim_distance"), result->simDistance);
        // v3.19.0：遥测按“实际 GPU 阶段”上报（不是请求/注入），严格模式与 CPU 预筛不再冒充 GPU。
        st.insert(QStringLiteral("gpu_required"), result->gpuRequired);
        st.insert(QStringLiteral("gpu_prescan"), gpuPrescanUsed);
        st.insert(QStringLiteral("gpu_coverage"), gpuCoverageUsed);
        st.insert(QStringLiteral("gpu_coverage_calls"),
                  result->gpuActivity.coverageCalls.load(std::memory_order_relaxed));
        st.insert(QStringLiteral("gpu_sample"), gpuSampleUsed);
        st.insert(QStringLiteral("gpu_sample_calls"),
                  result->gpuActivity.sampleCalls.load(std::memory_order_relaxed));
        st.insert(QStringLiteral("gpu_stats_calls"),
                  result->gpuActivity.statsCalls.load(std::memory_order_relaxed));
        st.insert(QStringLiteral("gpu_height_calls"),
                  result->gpuActivity.heightCalls.load(std::memory_order_relaxed));
        st.insert(QStringLiteral("gpu_weight_grid_calls"),
                  result->gpuActivity.weightGridCalls.load(std::memory_order_relaxed));
        st.insert(QStringLiteral("cpu_prescan"), result->cpuPrescanUsed);
        st.insert(QStringLiteral("cache_prescan"), result->cachePrescanUsed);
        st.insert(QStringLiteral("seed_cache_hit"),
                  result->prescanCacheHit.load(std::memory_order_relaxed));
        const QString seedStr = result->bedrock ? QString()
                                                : QString::number(result->seed);
        const QJsonObject search = buildTelemetrySearch(
            seedStr, result->bedrock, QStringLiteral("ring"), ringMode,
            info.region, result->startX, result->startZ, st, out, gpuAnyUsed);
        m_telemetry->reportSearchDetailed(
            QString::fromLatin1(kAppVersion),
            result->gpu ? QString::fromStdString(result->gpu->deviceName()) : QString(), search);
    }
    populateResultText(out, info);
    if (m_map) {
        auto layer = m_map->layer();
        layer.afkRadius = result->ringOuter;
        layer.afkInnerRadius = result->ringInner;   // v3.5.8：地图上画双圆环带
        m_map->setLayer(layer);
        m_map->setResults(out.results);
    // v3.5.22（用户要求）：有结果时自动跳到地图对应位置并标注
    if (!out.results.empty() && m_map) {
        const auto& r0 = out.results.front();
        const int cx = (r0.minX + r0.maxX) / 2;
        const int cz = (r0.minZ + r0.maxZ) / 2;
        m_map->centerOnChunk(cx, cz);
        if (m_map && !m_map->isVisible()) toggleMapPanel();   // v3.6.2：按内容可见性判断
        setStatus(slime::ui::tr(slime::ui::t("ui.061e37177602")).arg(cx).arg(cz));
    }

        m_map->setAfkCandidates(cands);
        m_map->setFocusedAfk(-1);   // v3.5.10：搜索后默认不画任何环（避免多个环叠在一起）
        m_map->setAfkFocusHandler([this](int idx) {
            if (idx >= 0 && idx < static_cast<int>(m_lastAfk.size())) {
                const auto& cd = m_lastAfk[static_cast<size_t>(idx)];
                setStatus(slime::ui::tr(slime::ui::t("ui.46355f6279ae"))
                              .arg(idx + 1)
                              .arg(cd.x)
                              .arg(cd.z)
                              .arg(static_cast<qlonglong>(cd.coveredBlocks))
                              .arg(cd.coveredWeight, 0, 'f', 0));
            }
        });
        m_map->fitToContent();
        if (m_map && !m_map->isVisible()) toggleMapPanel();   // v3.6.2：按内容可见性判断
    }
    // v3.5.8：统计口径 —— 按「世界倒数第二层」的 y 统计可生成格数（洞穴更新前 y≥1，之后 y≥-63）
    const int spawnY = (result->version == slime::Version::Bedrock && !m_lastAfk.empty() &&
                        m_lastAfk.front().bedrockLayered)
                           ? m_lastAfk.front().bestHeight
                           : ((result->version == slime::Version::Java && m_mapJavaVersionId >= 5) ? -63 : 1);
    // v3.5.15：把「界面刷新」也计时 —— 用户感知的等待 = 计算 + 结果列表 + 地图图层重建
    const double uiMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - result->started).count() -
        secs * 1000.0;
    std::fprintf(stderr, "[环形] 界面刷新（列表+地图）：%.1f ms（地图图层最近一次 %.0f ms）\n", uiMs,
                 m_map ? m_map->lastLayerBuildMs() : 0.0);
    setStatus(slime::ui::tr(slime::ui::t("ui.1d9c4069d770"))
                  .arg(result->ringInner)
                  .arg(result->ringOuter)
                  .arg(spawnY)
                  .arg(cands.size())
                  .arg(cands.empty() ? 0 : static_cast<qlonglong>(cands.front().coveredBlocks))
                  .arg(cands.empty() ? 0 : cands.front().coveredChunks)
                  .arg(cands.empty() ? 0.0 : cands.front().coveragePercent, 0, 'f', 1)
                  .arg(secs, 0, 'f', 3)
                  .arg(stride > 1 ? slime::ui::tr(slime::ui::t("ui.c29ba5f06d05")).arg(stride) : QString()));
    std::fprintf(stderr, "[环形] 搜索完成：候选=%zu 最优=(%d,%d) 覆盖=%lld 格 用时=%.3fs\n", cands.size(),
                 cands.empty() ? 0 : cands.front().x, cands.empty() ? 0 : cands.front().z,
                 cands.empty() ? 0LL : static_cast<long long>(cands.front().coveredBlocks), secs);
    // v3.14.1：环形/密度等非图案搜索也应在完成时播放提示音。
    if (m_settings.soundOnComplete) {
        slime::SoundPlayer::playCompletionChime(m_settings.soundVolume);
    }
}

// v3.14.5：关闭窗口 / GUI 自检共用的环形任务停止路径（两阶段取消 + 有界等待）。
bool MainWindow::stopRingSearchForShutdown(int timeoutMs)
{
    if (!m_ringSearching && !m_ringJob.active()) return true;
    m_ringCancel->store(true, std::memory_order_relaxed);
    m_ringJob.requestCancel();
    if (!m_ringJob.waitFor(timeoutMs)) {
        // v3.15.x（flow-ring-cancel2）：规划器所有长循环都能及时取消，正常应在亚秒级退出；
        //   超时说明仍有未覆盖的盲区。这里不阻塞关闭（由 closeEvent 决定 ignore），只记录证据。
        Logger::warning("环形任务在 " + std::to_string(timeoutMs) + "ms 内未响应取消，放弃本次关闭");
        return false;
    }
    // 已到 Finished：完成回调可能仍在队列里。窗口即将关闭，置标志丢弃，
    // 保证它不会在窗口销毁后触碰 this 的控件。
    m_ringFinishDiscard = true;
    m_ringSearching = false;
    // v3.15.x（UX-4）：关闭/取消路径同样停掉环形进度定时器并清运行时状态。
    if (m_elapsedTimer) m_elapsedTimer->stop();
    if (m_streamTimer) m_streamTimer->stop();
    m_ringUiState.reset();
    // 关闭路径同样要留下“空闲态”（窗口可能被其它逻辑拦下而不真正关闭）。
    updateStartEnabled();
    if (m_w) {
        if (m_w->start) m_w->start->setEnabled(true);
        if (m_w->cancel) {
            m_w->cancel->setEnabled(false);
            m_w->cancel->setDown(false);
        }
        if (m_w->progress) {
            m_w->progress->setRange(0, 1000);
            m_w->progress->setValue(1000);
            if (m_w->progressPercent) m_w->progressPercent->setText(QStringLiteral("100%"));
        }
    }
    return true;
}

// v3.14.5：GUI 自检专用 —— 泵事件直到环形任务完成（或超时），返回是否已空闲。
bool MainWindow::waitForRingSearchIdle(int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (m_ringSearching && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (m_ringSearching) QThread::msleep(2);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return !m_ringSearching;
}

// v3.5.4：地图面板（搜索页右侧）—— 与信息栏联动
void MainWindow::updateMapFromForm(bool suppressStatus)
{
    if (!m_map || !m_w) return;
    MapPreviewWidget::Layer l = m_map->layer();
    const bool bedrock = m_w->bedrockRadio && m_w->bedrockRadio->isChecked();
    l.version = bedrock ? 1 : 0;
    int64_t parsedSeed = 0;
    const bool ok = m_w->seedEdit &&
                    parseSeedForVersion(m_w->seedEdit->text(), bedrock ? slime::Version::Bedrock : slime::Version::Java,
                                        &parsedSeed);
    if (ok) l.seed = parsedSeed;
    // v3.5.28（用户反馈）：没填种子时不要画「种子 0」的地图 —— 先提示填种子
    {
        const QString seedText = m_w->seedEdit ? m_w->seedEdit->text().trimmed() : QString();
        const bool needSeed = seedText.isEmpty() || !ok;   // v3.5.28：两版都要种子
        if (needSeed) {
            m_map->setPlaceholderText(slime::ui::tr(slime::ui::t("ui.0c9972317e16")));
            m_map->setLayer(l);
            if (!suppressStatus) setStatus(slime::ui::tr(slime::ui::t("ui.27c2c9373f1b")));
            return;
        }
        m_map->setPlaceholderText(QString());
    }
    l.autoDetail = true;
    l.afkRadius = 128;
    m_map->setLayer(l);
    // v3.5.21（用户要求）：基岩版群系上色 —— 官方 Wiki 明确「同一 64 位种子，Java 与基岩版
    //   的地形与群系一致（结构/洞穴/生物生成不同）」，所以基岩版直接用 Java 生成器跑同一份种子。
    //   1.18+ 才成立：更早版本两版群系算法不同，这里按所选 Java 版本判断。
    // 基岩版只用 1.18+ 的口径（更早两版群系算法不同）；默认取当前 Java 版本，若用户选过旧版本则回落到最新
    // v3.5.26：基岩版只在 1.18+ 与 Java 同种子一致 —— 选到更早的版本就回落到最新
    int biomeVersion = m_mapJavaVersionId;
    if (bedrock) {
        const auto& opts = slime::javaVersionOptions();
        int newest18 = slime::defaultJavaVersionId();
        for (const auto& v : opts) {
            if (QString::fromUtf8(v.label) == QLatin1String("1.18.2")) { newest18 = v.id; break; }
        }
        if (m_mapJavaVersionId > newest18) biomeVersion = slime::defaultJavaVersionId();
    }
    // Java-only world generation type (default/amplified, large biomes, single
    // biome). Bedrock ignores it and always uses the default biome source.
    slime::WorldGenOptions mapWorldGen = bedrock ? slime::WorldGenOptions{} : m_worldGen;
    if (!slime::isWorldGenSupportedForVersion(biomeVersion, mapWorldGen.type))
        mapWorldGen = slime::WorldGenOptions{};
    m_map->setBiomeSource(biomeVersion, l.seed, mapWorldGen);
    m_map->setBiomeParityNote(bedrock);

    // 视图：v3.5.16 不再随搜索范围自动移动地图中心（用户反馈「改范围会让地图中心莫名同步、位置错位」）。
    //   只有第一次显示地图面板、或用户点「定位/适配」类操作时才移动视图。
    if (m_w->minX && m_w->maxX && m_w->minZ && m_w->maxZ) {
        const int cx = m_w->minX->value() + (m_w->maxX->value() - m_w->minX->value()) / 2;
        const int cz = m_w->minZ->value() + (m_w->maxZ->value() - m_w->minZ->value()) / 2;
        if (!m_mapViewInitialised) {
            m_mapViewInitialised = true;
            m_mapFollowChunkX = cx;
            m_mapFollowChunkZ = cz;
            const double spanChunks = (std::max)(1, (std::max)(m_w->maxX->value() - m_w->minX->value() + 1,
                                                              m_w->maxZ->value() - m_w->minZ->value() + 1));
            const double scale = (std::max)(0.5, (std::min)(8.0, 700.0 / (spanChunks * 16.0)));
            m_map->setView(cx * 16.0, cz * 16.0, scale);
            m_map->refreshNow();
        }
    }
    std::fprintf(stderr, "[地图面板] 刷新：%s 种子=%lld 范围中心=(%d,%d) 群系=%s\n",
                 bedrock ? "基岩版" : "Java", static_cast<long long>(l.seed), m_mapFollowChunkX,
                 m_mapFollowChunkZ, m_map->layer().biomeAvailable ? "可用" : "不可用");
}

// v3.14.1：模拟距离只对 Bedrock 生效；Java 固定 24~128 环带。
void MainWindow::updateSimDistanceNote()
{
    if (!m_w || !m_w->simDistance || !m_w->simDistanceNote) return;
    const bool bedrock = m_w->bedrockRadio && m_w->bedrockRadio->isChecked();
    if (!bedrock) {
        m_w->simDistanceNote->setText(QString());
        return;
    }
    const int simChunks = std::clamp(m_w->simDistance->value(), 4, 12);
    const int outer = simChunks <= 4 ? 44 : 128;
    m_w->simDistanceNote->setText(slime::ui::t("ui.ring_sim_note").arg(simChunks).arg(24).arg(outer));
}

// v3.6.19（用户反馈）：把「开始新搜索时清空旧结果」抽成一处 ——
//   引擎路径与环形路径都要调用，否则环形搜索无果时会留下上一次的列表/地图标记，
//   切换搜索方式后看起来"还在用旧的搜索方式"。
void MainWindow::clearResultsForNewSearch()
{
    m_lastAfk.clear();
    m_lastOutcome = SearchOutcome{};
    m_hasLastOutcome = false;
    m_activeResultOriginal = -1;   // v3.14.1：新搜索清除常绿跳转标记
    if (m_w->resultTable) m_w->resultTable->setRowCount(0);
    if (m_resultCountLabel) m_resultCountLabel->setText(slime::ui::t("ui.a535edb5149b"));
    if (m_resultsNotice) {
        m_resultsNotice->setText(QString());
        m_resultsNotice->setVisible(false);
    }
    if (m_map) {
        m_map->setResults({});
        m_map->setAfkCandidates({});
        m_map->setFocusedAfk(-1);
        m_map->setMultiFarmOverlay(MapPreviewWidget::MultiFarmOverlay{});
    }
    if (m_w->infoStats) m_w->infoStats->setText(slime::ui::t("ui.bff5b3f4bbe4"));
    if (m_w->resultView) m_w->resultView->clear();
    // 单人/图案搜索恢复普通结果表；多人农场在完成时再切回文本报告。
    if (m_w->resultView) m_w->resultView->hide();
    if (m_w->resultTable) m_w->resultTable->show();
    m_multiPlans.clear();
    m_multiResultState = QStringLiteral("idle");
    m_multiResultElapsedMs = 0;
    m_multiResultCenterX = 0;
    m_multiResultCenterZ = 0;
    m_multiResultSearchHalf = 0;
    m_multiResultScatterHalf = 0;
    m_multiResultPortalCount = 0;
    m_multiResultSearchMode = 0;
    m_multiResultWorldGenType = 0;
    m_multiResultSingleBiomeId = 0;
    // v3.15.2（sim-upper）：新搜索/清场时清掉上一次的模拟上界面板，避免把旧模拟当成新结果。
    invalidateMultiFarmSimulation();
    // 结果文本区在 v3.5.x 起默认折叠：清空时保持折叠状态即可
}

void MainWindow::updateStartEnabled()
{
    if (!m_w || !m_w->start) return;
    if (m_multiFarmSearching) { m_w->start->setEnabled(false); return; }
    if (m_running) { m_w->start->setEnabled(false); return; }
    const bool bedrock = m_w->bedrockRadio && m_w->bedrockRadio->isChecked();
    const QString seedText = m_w->seedEdit ? m_w->seedEdit->text().trimmed() : QString();
    int64_t parsedSeed = 0;
    const bool seedOk = parseSeedForVersion(seedText, bedrock ? slime::Version::Bedrock : slime::Version::Java,
                                            &parsedSeed);
    const bool patternMode = isPatternSearch();
    const bool hasPattern = m_patternSet && m_pattern.activeCount() > 0;
    const bool buildMode = m_buildActive || buildModeActive();
    const bool multiFarm = isMultiFarmMode();

    QString why;
    if (buildMode) {
        // Local cache building is independent from search-page pattern/seed/platform choices.
        if (buildTotalChunks() <= 0) why = slime::ui::t("ui.build_range_required");
        const bool canBuild = why.isEmpty();
        m_w->start->setEnabled(canBuild);
        m_w->start->setToolTip(canBuild ? slime::ui::t("ui.8fdc065eda03") : why);
        if (m_cacheBuildBtn) {
            m_cacheBuildBtn->setEnabled(canBuild);
            m_cacheBuildBtn->setToolTip(canBuild ? slime::ui::t("ui.8fdc065eda03") : why);
        }
        return;
    }
    if (multiFarm) {
        if (m_w->bedrockRadio && m_w->bedrockRadio->isChecked()) {
            why = slime::ui::t("ui.multiFarm.onlyJava");
        } else if (!slime::isJavaVersion118OrLater(m_mapJavaVersionId)) {
            // v3.15.5（AFK 最小玩家数覆盖）：仅 Java 1.18+（世界最低层 -64）；
            // 更早版本在入口禁用开始按钮并说明原因（不启动线程、不消耗预算）。
            why = slime::ui::t("ui.multiFarm.onlyJava118")
                      .arg(QString::fromUtf8(
                          slime::BiomeMap::labelForVersionId(m_mapJavaVersionId)));
        } else if (seedText.isEmpty() || !seedOk) {
            why = slime::ui::t("ui.multiFarm.seedRequired");
        } else if (!m_w->multiSearchHalf || !m_w->multiScatterHalf ||
                   m_w->multiSearchHalf->value() <= 0 || m_w->multiScatterHalf->value() <= 0 ||
                   // v3.15.2：搜索范围单位=主世界区块（×16 方块），收集范围单位=地狱格（×8 方块）
                   m_w->multiScatterHalf->value() * 8LL > m_w->multiSearchHalf->value() * 16LL) {
            why = slime::ui::t("ui.multiFarm.badHalves");
        } else {
            const int k = m_w->multiPortalCount ? m_w->multiPortalCount->value() : 0;
            // 点阵位置数按核心内部单位（主世界方块 / 8 格步长）计算。
            // v3.15.2（审计修复）：收集范围很大时 lattice² 会超过 32 位（例如 25000 地狱格
            // = 200000 方块 → lattice=50001，平方 2.5e9），原 int 乘法溢出（有符号 UB，实测
            // 变成负数）会把合法输入误判为「K 过多」并禁用开始按钮。改用 64 位比较。
            const int64_t scatterHalfBlocks =
                static_cast<int64_t>(m_w->multiScatterHalf->value()) * 8;
            const int64_t lattice = (2 * scatterHalfBlocks) / 8 + 1;
            if (k <= 0 || static_cast<int64_t>(k) > lattice * lattice) {
                why = slime::ui::t("ui.multiFarm.tooManyPoints");
            } else if (m_w->multiInfiniteTime && !m_w->multiInfiniteTime->isChecked() &&
                       (!m_w->multiTimeHours || m_w->multiTimeHours->value() <= 0.0)) {
                why = slime::ui::t("ui.multiFarm.badBudget");
            }
        }
    } else if (!bedrock && (seedText.isEmpty() || !seedOk)) why = slime::ui::t("ui.5344ca1e9e8b");
    else if (bedrock && !seedText.isEmpty() && !seedOk) why = slime::ui::t("ui.seed_range_bedrock").arg(seedText);
    // v3.12.3：缓存构建页不需要种子；此前这里仍要求 seed，导致选好范围/预算后
    // 「开始构建」一直灰掉。构建模式只依赖范围和预算。
    else if (patternMode && !hasPattern && !buildMode) why = slime::ui::t("ui.779966e118d2");
    const bool can = why.isEmpty();
    m_w->start->setEnabled(can);
    m_w->start->setToolTip(can ? slime::ui::t("ui.8fdc065eda03") : why);
    if (m_cacheBuildBtn) {
        m_cacheBuildBtn->setEnabled(can);
        m_cacheBuildBtn->setToolTip(can ? slime::ui::t("ui.8fdc065eda03") : why);
    }
    // 提示只放在 tooltip 里（左栏已经有线程/GPU 提示，避免再占一行）
}

void MainWindow::toggleMapPanel()
{
    if (!m_mapPanel) return;
    // v3.6.2（用户要求）：折叠只收内容，标题行始终保留 —— 收起后就是 "> 地图"，点它展开
    const bool show = !(m_map && m_map->isVisible());   // v3.6.2：按内容可见性取反
    m_mapPanel->setVisible(true);
    if (m_map) m_map->setVisible(show);
    if (m_mapPlaceholder) m_mapPlaceholder->setVisible(!show);
    if (m_mapSpacer) m_mapSpacer->setVisible(!show);   // v3.6.9.1：折叠时由它吸收剩余空间
    if (m_mapToggle) m_mapToggle->setArrowType(show ? Qt::DownArrow : Qt::RightArrow);
    m_rightSplitUserMoved = false;   // 明确的折叠操作，允许重新自适应
    // v3.6.9（用户验收标准）：点击折叠按钮后，**按钮本身的位置必须和点击时完全一致**，
    //   再点一次恢复原样。QSplitter 在子控件隐藏时会立刻重分配像素（结果面板标题会跟着上下跳），
    //   所以这里在切换前后都把分隔条的像素尺寸「钉住」：折叠只是内容看不见，标题行原地不动。
    // v3.10.0：地图已是独立的中间列 ⇒ 折叠/展开钉住的是三纵列（hSplit）的宽度，
    //   标题行与折叠按钮因此原地不动（沿用 v3.6.9 的验收标准）。
    const QList<int> keepSizes = m_hSplit ? m_hSplit->sizes() : QList<int>();
    auto pinSizes = [this, keepSizes]() {
        if (keepSizes.size() >= 3) m_hSplit->setSizes(keepSizes);
    };
    pinSizes();
    m_mapPaneWidth = (keepSizes.size() >= 3) ? keepSizes[1] : m_mapPaneWidth;
    if (show) {
        updateMapFromForm();
        setStatus(slime::ui::tr(slime::ui::t("ui.1ff3e451eaf3")));
    } else {
        setStatus(slime::ui::tr(slime::ui::t("ui.9e8c9184ca74")));
    }
    pinSizes();
    QTimer::singleShot(0, this, pinSizes);
}

void MainWindow::focusMapOnChunk(int chunkX, int chunkZ)
{
    if (!m_map) return;
    if (m_map && !m_map->isVisible()) toggleMapPanel();   // v3.6.2：按内容可见性判断
    m_map->setView(chunkX * 16.0 + 8.0, chunkZ * 16.0 + 8.0, (std::max)(2.0, m_map->pxPerBlock()));
    m_map->refreshNow();
    setStatus(slime::ui::tr(slime::ui::t("ui.8700ac6906d4")).arg(chunkX).arg(chunkZ));
    std::fprintf(stderr, "[地图面板] 定位：区块(%d,%d) → 方块(%d,%d)\n", chunkX, chunkZ, chunkX * 16 + 8,
                 chunkZ * 16 + 8);
}

// v3.5.10：选中某个环形候选（点地图环心 / 点结果行）—— 地图只画这一条的地面覆盖范围，中心落在候选点
// v3.15.x（UX-4）：如果候选带建议挂机高度 H，则按三维球壳与基岩层的交集缩放（H≥内半径时为圆盘），
//   span 按有效外半径 sqrt(R²−H²) 计算；状态栏同时给出建议坐标 (x, y, z)。
void MainWindow::focusAfkCandidate(int index)
{
    if (!m_map || index < 0 || index >= static_cast<int>(m_lastAfk.size())) return;
    const auto& cd = m_lastAfk[static_cast<size_t>(index)];
    if (m_map && !m_map->isVisible()) toggleMapPanel();   // v3.6.2：按内容可见性判断
    const QSize sz = (m_map->width() > 80 && m_map->height() > 80) ? m_map->size() : QSize(720, 480);
    // 让「地面覆盖范围」整体落在视口内（留 18% 余量）；带高度时外半径 = sqrt(R² − H²)。
    const double outer = (std::max)(1, m_lastRingOuter > 0 ? m_lastRingOuter : 128);
    double groundOuter = outer;
    if (cd.hasHeight && !cd.bedrockLayered) {
        const double H = static_cast<double>(cd.bestHeight);
        groundOuter = std::sqrt((std::max)(0.0, outer * outer - H * H));
    }
    const double span = 2.0 * (std::max)(8.0, groundOuter) * 1.18;
    double zoom = (std::min)(sz.width(), sz.height()) / span;
    zoom = (std::max)(0.25, (std::min)(8.0, zoom));
    m_map->setView(static_cast<double>(cd.x) + 0.5, static_cast<double>(cd.z) + 0.5, zoom);
    m_map->setFocusedAfk(index);
    m_map->refreshNow();
    if (cd.hasHeight) {
        const int absY = cd.bedrockLayered ? cd.bestHeight : (cd.afkBaseY + cd.bestHeight);
        setStatus(slime::ui::tr(slime::ui::t("ui.afk_focus_status_y"))
                      .arg(index + 1)
                      .arg(cd.x)
                      .arg(absY)
                      .arg(cd.z)
                      .arg(static_cast<qlonglong>(cd.coveredBlocks))
                      .arg(cd.coveredWeight, 0, 'f', 0)
                      .arg(cd.coveredChunks));
        std::fprintf(stderr, "[地图面板] 选中候选 #%d：建议挂机坐标 (%d, %d, %d) H=%d 基准Y=%d\n", index,
                     cd.x, absY, cd.z, cd.bestHeight, cd.afkBaseY);
    } else {
        setStatus(slime::ui::tr(slime::ui::t("ui.be49a883050c"))
                      .arg(index + 1)
                      .arg(cd.x)
                      .arg(cd.z)
                      .arg(static_cast<qlonglong>(cd.coveredBlocks))
                      .arg(cd.coveredWeight, 0, 'f', 0)
                      .arg(cd.coveredChunks));
        std::fprintf(stderr, "[地图面板] 选中环心 #%d：(%d,%d) 有效格 %lld\n", index, cd.x, cd.z,
                     static_cast<long long>(cd.coveredBlocks));
    }
}

void MainWindow::computeAfkForMap()
{
    if (!m_map || !m_w) return;
    slime::AfkPlanOptions o;
    o.area = slime::Rect{ m_w->minX->value(), m_w->maxX->value(), m_w->minZ->value(), m_w->maxZ->value() };
    o.radius = 128;
    o.topN = 5;
    o.minSeparation = 24;
    o.coarseStep = 4;
    const bool bedrock = m_w->bedrockRadio && m_w->bedrockRadio->isChecked();
    const slime::Version v = bedrock ? slime::Version::Bedrock : slime::Version::Java;
    int64_t seed = 0;
    if (!m_w->seedEdit || !parseSeedForVersion(m_w->seedEdit->text(), v, &seed)) {
        setStatus(slime::ui::tr(slime::ui::t("ui.5344ca1e9e8b")));
        return;
    }
    o.version = v;
    o.worldSeed = seed;
    const auto pred = [v, seed](int cx, int cz) { return slime::SlimeEngine::isSlimeChunk(v, seed, cx, cz); };
    const auto res = slime::AfkPlanner::plan(o, pred);
    m_map->setAfkCandidates(res);
    if (!res.empty()) m_map->fitToContent();
    setStatus(slime::ui::tr(slime::ui::t("ui.00028abeba59")).arg(res.size()));
}

// v3.5.2（任务 2）：地图预览 —— 把史莱姆区块、搜索结果、挂机点画在一张可缩放/平移的地图上
void MainWindow::showMapDialog()
{
    MapDialog::Context ctx;
    ctx.version = (m_w->bedrockRadio && m_w->bedrockRadio->isChecked()) ? 1 : 0;
    const slime::Version mapVersion =
        ctx.version == 1 ? slime::Version::Bedrock : slime::Version::Java;
    int64_t parsedSeed = 0;
    const bool seedOk = m_w->seedEdit &&
                        parseSeedForVersion(m_w->seedEdit->text(), mapVersion, &parsedSeed);
    if (seedOk) ctx.seed = parsedSeed;
    if (!seedOk) {
        QMessageBox::information(this, slime::ui::t("ui.faea94c8b095"),
                                 ctx.version == 1
                                     ? slime::ui::t("ui.seed_range_bedrock").arg(m_w->seedEdit->text())
                                     : slime::ui::t("ui.64cd88da6b9d"));
        setStatus(slime::ui::tr(slime::ui::t("ui.6616d54947cf")));
        return;
    }
    if (!m_lastOutcome.results.empty()) {
        int minX = INT_MAX, maxX = INT_MIN, minZ = INT_MAX, maxZ = INT_MIN;
        for (const MatchResult& r : m_lastOutcome.results) {
            minX = (std::min)(minX, r.minX);
            maxX = (std::max)(maxX, r.maxX);
            minZ = (std::min)(minZ, r.minZ);
            maxZ = (std::max)(maxZ, r.maxZ);
        }
        ctx.minX = minX - 1; ctx.maxX = maxX + 1;
        ctx.minZ = minZ - 1; ctx.maxZ = maxZ + 1;
        ctx.source = slime::ui::t("ui.491bd822f8b8").arg(m_lastOutcome.results.size());
    } else if (m_w->minX && m_w->maxX && m_w->minZ && m_w->maxZ) {
        ctx.minX = m_w->minX->value(); ctx.maxX = m_w->maxX->value();
        ctx.minZ = m_w->minZ->value(); ctx.maxZ = m_w->maxZ->value();
        ctx.source = slime::ui::t("ui.bba2e2e3b721");
    } else {
        return;
    }

    MapDialog dlg(ctx, this);
    dlg.setResults(m_lastOutcome.results);
    dlg.computeAfk();
    dlg.exec();
}

void MainWindow::showAfkDialog()
{
    AfkDialog::Context ctx;
    ctx.version = (m_w->bedrockRadio && m_w->bedrockRadio->isChecked()) ? 1 : 0;
    ctx.worldGen = (ctx.version == 0) ? m_worldGen : slime::WorldGenOptions{};
    ctx.simDistance = m_w->simDistance ? std::clamp(m_w->simDistance->value(), 4, 12) : 8;
    ctx.bedrockVersionLabel = m_w->bedrockVersionCombo
                                  ? m_w->bedrockVersionCombo->currentData().toString()
                                  : QStringLiteral("26.60");
    const slime::Version afkVersion =
        ctx.version == 1 ? slime::Version::Bedrock : slime::Version::Java;
    int64_t parsedSeed = 0;
    const bool seedOk = m_w->seedEdit &&
                        parseSeedForVersion(m_w->seedEdit->text(), afkVersion, &parsedSeed);
    if (seedOk) ctx.seed = parsedSeed;
    if (!seedOk) {
        QMessageBox::information(this, slime::ui::t("ui.faea94c8b095"),
                                 ctx.version == 1
                                     ? slime::ui::t("ui.seed_range_bedrock").arg(m_w->seedEdit->text())
                                     : slime::ui::t("ui.64cd88da6b9d"));
        setStatus(slime::ui::tr(slime::ui::t("ui.447c26e890a5")));
        return;
    }

    if (!m_lastOutcome.results.empty()) {
        int minX = INT_MAX, maxX = INT_MIN, minZ = INT_MAX, maxZ = INT_MIN;
        for (const MatchResult& r : m_lastOutcome.results) {
            minX = (std::min)(minX, r.minX);
            maxX = (std::max)(maxX, r.maxX);
            minZ = (std::min)(minZ, r.minZ);
            maxZ = (std::max)(maxZ, r.maxZ);
        }
        ctx.minX = minX - 2; ctx.maxX = maxX + 2;
        ctx.minZ = minZ - 2; ctx.maxZ = maxZ + 2;
        ctx.source = slime::ui::t("ui.767c07630078").arg(m_lastOutcome.results.size());
    } else if (m_w->minX && m_w->maxX && m_w->minZ && m_w->maxZ) {
        ctx.minX = m_w->minX->value(); ctx.maxX = m_w->maxX->value();
        ctx.minZ = m_w->minZ->value(); ctx.maxZ = m_w->maxZ->value();
        ctx.source = slime::ui::t("ui.bba2e2e3b721");
    } else {
        return;
    }
    std::fprintf(stderr, "[挂机点] 打开对话框：版本=%s 种子=%lld 区域=[%d..%d]x[%d..%d] 来源=%s\n",
                 ctx.version == 1 ? "基岩版" : "Java", static_cast<long long>(ctx.seed),
                 ctx.minX, ctx.maxX, ctx.minZ, ctx.maxZ, ctx.source.toUtf8().constData());

    AfkDialog dlg(ctx, this);
    dlg.exec();
}

void MainWindow::showGpuStatus()
{
    // v3.15.4（GPU 开关审计）：主开关关闭时只报告「未启用」，不再为看一眼状态去初始化 OpenCL
    //   （关闭 = 不碰 GPU；需要检测时用户勾选即可，或执行命令 gpu on）。
    if (gpuAccelerationEnabled() && !m_gpuProbeDone) ensureGpuScanOnce(); // 与搜索路径相同的初始化
    const QString body = gpuStatusText();     // 对话框正文（自检直接断言同一函数）
    const bool Ok = gpuAccelerationEnabled() && m_gpuAvailable && m_gpuScan != nullptr;
    const QString text = Ok ? (QStringLiteral("✅ ") + body) : (QStringLiteral("❌ ") + body);
    updateGpuStatusUi(); // 同步左侧状态标签文字与主题色
    addFeedback(Ok ? 2 : 1, text);
    setStatus(Ok ? slime::ui::t("ui.0a94c990a118") : slime::ui::t("ui.3be003594bed"));
    slime::LogBus::info("GPU 状态查询：" + text.toStdString());
    if (!m_uiQuiet) {
        QMessageBox box(this);
        box.setWindowTitle(slime::ui::t("ui.e4d209f2e621"));
        box.setTextFormat(Qt::PlainText);
        box.setText(text);
        box.setIcon(Ok ? QMessageBox::Information : QMessageBox::Warning);
        box.exec();
    }
}

// ============================================================================
// v3.3.5（Bug 5）：日志开关 —— 菜单项在「启用日志…/关闭日志」之间动态切换
// ============================================================================
void MainWindow::updateLogMenuText()
{
    if (!m_actLogToggle) return;
    m_actLogToggle->setText(slime::LogBus::enabled() ? slime::ui::t("ui.0aa53272a236")
                                                     : slime::ui::t("ui.80005af43eec"));
}

void MainWindow::toggleLogging()
{
    if (slime::LogBus::enabled()) {
        // 关闭：停止记录、flush 并关闭文件；日志栏恢复默认提示
        slime::LogBus::setMode(slime::LogMode::Off);
        saveUiStateToConfig(); // 写回 config.json 的 log.mode = off
        if (m_logPanel) m_logPanel->refreshFromBus();
        updateLogMenuText();
        addFeedback(2, slime::ui::tr(slime::ui::t("ui.0035e24be638")));
        setStatus(slime::ui::tr(slime::ui::t("ui.564c665e22ef")));
        return;
    }
    showEnableLogDialog(); // 未启用：走原有的两级选项对话框
    updateLogMenuText();
}

// ============================================================================
// v3.3.5（Bug 6）：GPU 实测吞吐率基准（方案 A；v3.3.6 起只报吞吐率，不给交叉点结论）
//   * 后台线程测量 CPU 与 GPU 在两种规模下的端到端耗时（含预热、多次取最优）
//   * 拟合 t(n) = 固定开销 + n / 吞吐，解出两者相等处的区块数 → 交叉点区间
//   * 结果写入 config.json（含设备名与核心数，硬件变化时自动失效重测）
//   * 同时给出实测吞吐率（方案 B 的信息也一并显示）
// ============================================================================



// v3.15.x（渐进式结果）：消费 worker 在 GPU 全图预筛前放入的“快速抽样候选”，
//   立即显示到结果表/地图；全图预筛完成后的 finishRingSearch 会整体替换为最终结果。
void MainWindow::showRingInterimResults()
{
    if (!m_ringSearching || !m_ringUiState) return;
    std::vector<slime::AfkCandidate> interim;
    {
        std::lock_guard<std::mutex> lk(m_ringUiState->interimMu);
        if (!m_ringUiState->interimAvailable) return;
        interim.swap(m_ringUiState->interimCandidates);
        m_ringUiState->interimAvailable = false;
    }
    if (interim.empty()) return;
    m_lastAfk = interim;
    slime::SearchOutcome out;
    out.ok = true;
    out.results.reserve(interim.size());
    for (const auto& cd : interim) {
        slime::MatchResult r;
        r.minX = r.maxX = (cd.x >= 0 ? cd.x / 16 : -((-cd.x + 15) / 16));
        r.minZ = r.maxZ = (cd.z >= 0 ? cd.z / 16 : -((-cd.z + 15) / 16));
        out.results.push_back(r);
    }
    out.totalFound = static_cast<int>(interim.size());
    RunInfo info;
    info.version = m_ringUiState->version;
    info.options.worldSeed = m_ringUiState->seed;
    info.options.version = m_ringUiState->version;
    info.options.startX = m_ringUiState->startX;
    info.options.startZ = m_ringUiState->startZ;
    info.startX = m_ringUiState->startX;
    info.startZ = m_ringUiState->startZ;
    info.region = m_ringUiState->region;
    info.targetCount = m_ringUiState->targetCount;
    m_lastOutcome = out;
    m_lastInfo = info;
    m_hasLastOutcome = true;
    fillResultTable();
    if (m_map) {
        auto layer = m_map->layer();
        layer.afkRadius = m_ringUiState->ringOuter;
        layer.afkInnerRadius = m_ringUiState->ringInner;
        m_map->setLayer(layer);
        m_map->setResults(out.results);
        m_map->setAfkCandidates(interim);
    }
    if (m_w->progressStage) m_w->progressStage->setText(slime::ui::t("ui.ring_interim_stage"));
    setStatus(slime::ui::tr(slime::ui::t("ui.ring_interim_status")).arg(static_cast<int>(interim.size())));
    std::fprintf(stderr, "[环形] 渐进结果已显示：%zu 个候选（全图预筛继续，完成后自动替换）\n",
                 interim.size());
}
