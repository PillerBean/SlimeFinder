// GpuScanAdapter.cpp - 引擎 GPU 扫描/图案匹配/环带预筛提供者实现
#include "gpu/GpuScanAdapter.h"
#include "gpu/GpuSession.h"

#include "core/SlimeEngine.h" // 仅接口声明（slime::GpuScan / slime::Version），无链接依赖

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <future>
#include <queue>

namespace slimegpu {

namespace {

class GpuScanAdapter final : public slime::GpuScan {
public:
    explicit GpuScanAdapter(std::unique_ptr<GpuSession> session)
        : m_session(std::move(session))
    {
    }

    bool available() const noexcept override
    {
        return m_session && m_session->available();
    }

    // v3.19.0（strict-backend）：真实设备身份 + 严格自检转发给 GpuSession。
    //   isGpuDevice() 只反映硬件类型（OpenCL CPU 设备在 init 阶段即被拒绝，恒为 false）；
    //   selfCheck() 执行设备类型/必需内核/数值 parity/分配回读，失败时 err 给出具体原因。
    //   available() 语义保持不变：自检失败后仍可能为 true（供诊断），由 GUI 依据自检结果决定
    //   是否注入；selfCheckPassed() 可在会话层查询。
    bool isGpuDevice() const noexcept override
    {
        return m_session && m_session->isGpuDevice();
    }

    bool selfCheck(std::string* report, std::string* err) const override
    {
        if (!m_session) {
            if (report) report->clear();
            if (err) *err = "GPU 会话不可用";
            return false;
        }
        return m_session->selfCheck(report, err);
    }

    bool scanRect(slime::Version version, int64_t worldSeed, int minX, int minZ, int w, int h,
                  std::vector<uint8_t>& out, std::string* err) const override
    {
        if (!m_session || !m_session->available()) {
            if (err) *err = "GPU 会话不可用";
            return false;
        }
        if (version == slime::Version::Java) {
            return m_session->scanJava(worldSeed, minX, minZ, w, h, out, err);
        }
        return m_session->scanBedrock(minX, minZ, w, h, out, err);
    }

    // v3.8.4：严格图案流式匹配（一个变体一次调用）
    bool matchPattern(const slime::PatternMatchParams& p, const std::atomic<bool>& cancel,
                      std::vector<slime::MatchResult>& out, std::string* err) const override
    {
        if (!m_session || !m_session->available()) return false;
        if (p.rows < 1 || p.rows > 32 || p.cols < 1 || p.cols > 32) return false;
        if (!p.enableMasks || !p.greenMasks) return false;
        if (!p.countOnly && p.maxResults <= 0) return false;
        const int w = static_cast<int>(p.axMax - p.axMin + p.cols);
        const int h = static_cast<int>(p.azMax - p.azMin + p.rows);
        if (w < p.cols || h < p.rows) return false;
        std::vector<slimegpu::GpuSession::WindowCountHit> hits;
        if (p.countOnly) {
            if (!p.outTotalHits) return false;
            if (!m_session->patternStream(p.worldSeed, p.version == slime::Version::Bedrock, p.rows, p.cols,
                                          w, h, static_cast<int>(p.axMin), static_cast<int>(p.axMax),
                                          static_cast<int>(p.azMin), static_cast<int>(p.azMax),
                                          p.enableMasks, p.greenMasks, 0, cancel, hits, err,
                                          p.outTruncated, p.outTotalHits)) {
                return false;
            }
            out.clear();
            return true;
        }
        if (!m_session->patternStream(p.worldSeed, p.version == slime::Version::Bedrock, p.rows, p.cols, w, h,
                                      static_cast<int>(p.axMin), static_cast<int>(p.axMax),
                                      static_cast<int>(p.azMin), static_cast<int>(p.azMax), p.enableMasks,
                                      p.greenMasks, static_cast<uint32_t>(p.maxResults), cancel, hits, err,
                                      p.outTruncated)) {
            return false;
        }
        if (cancel.load(std::memory_order_relaxed)) return false;
        out.clear();
        out.reserve(hits.size());
        for (const auto& h2 : hits) {
            slime::MatchResult m;
            m.minX = h2.x;
            m.maxX = h2.x + p.cols - 1;
            m.minZ = h2.z;
            m.maxZ = h2.z + p.rows - 1;
            out.push_back(m);
        }
        return true;
    }

    // v3.10.12.11：全图正方形窗口预筛（按窗口覆盖率取种子，供环形精修）
    // v3.15.1：多人农场窗口加权得分批量计算。
    bool windowScores(const slime::WindowScoreParams& p, std::vector<int64_t>& out,
                      std::string* err) const override
    {
        if (!m_session || !m_session->available()) {
            if (err) *err = "GPU 会话不可用";
            return false;
        }
        return m_session->windowScores(p.slimeWords, p.wpr, p.chunkWeights,
                                       p.regionMinCX, p.regionMinCZ, p.regionW, p.regionH,
                                       p.nxMin, p.nxMax, p.nzMin, p.nzMax, p.windowHalf, out, err);
    }

    // v3.18.5：多人农场穷举候选池 top-K 预计算（GPU）。
    bool multiFarmTopK(const slime::MultiFarmTopKRequest& req, std::vector<int64_t>& outScores,
                       std::vector<int32_t>& outIndices, std::string* err) const override
    {
        if (!m_session || !m_session->available()) {
            if (err) *err = "GPU 会话不可用";
            return false;
        }
        return m_session->multiFarmTopK(req.scores, req.nxMin, req.nzMin, req.nxCount, req.nzCount,
                                        req.bounds, req.positionCount, req.poolN,
                                        outScores, outIndices, err);
    }

    // v3.19.x（strict-biome）：Java 1.18+ 群系权重整网格（GPU multi-noise）。
    bool chunkWeights(const slime::ChunkWeightRequest& req, std::vector<int64_t>& out,
                      std::string* err) const override
    {
        if (!m_session || !m_session->available()) {
            if (err) *err = "GPU 会话不可用";
            return false;
        }
        return m_session->chunkWeights(req, out, err);
    }

    // v3.19.x（strict-ring-gpu）：单玩家环形严格 1 格统计 / 高度精修转发。
    bool ringStrictStats(const slime::RingStrictStatsRequest& req,
                         slime::RingStrictStatsResult& out, std::string* err) const override
    {
        if (!m_session || !m_session->available()) {
            if (err) *err = "GPU 会话不可用";
            return false;
        }
        return m_session->ringStrictStats(req, out, err);
    }
    bool refineRingHeight(const slime::RingHeightGpuRequest& req,
                          slime::RingHeightGpuResult& out, std::string* err) const override
    {
        if (!m_session || !m_session->available()) {
            if (err) *err = "GPU 会话不可用";
            return false;
        }
        return m_session->refineRingHeight(req, out, err);
    }
    bool refineRingHeights(const slime::RingHeightBatchRequest& req,
                           std::vector<slime::RingHeightGpuResult>& out,
                           std::string* err) const override
    {
        if (!m_session || !m_session->available()) {
            if (err) *err = "GPU 会话不可用";
            return false;
        }
        return m_session->refineRingHeights(req, out, err);
    }

    bool prescanSeeds(const slime::PrescanParams& p, const std::atomic<bool>& cancel,
                             std::vector<slime::PrescanSeed>& out, std::string* err) const override
    {
        out.clear();
        if (!m_session || !m_session->available()) {
            if (err) *err = "GPU 会话不可用";
            return false;
        }
        if (p.windowSize < 1 || p.windowSize > 15) {
            if (err) *err = "正方形预筛窗口只支持 1..15 区块";
            return false;
        }
        const int g = p.windowSize;
        const int64_t axMin = p.minX;
        const int64_t axMax = static_cast<int64_t>(p.maxX) - g + 1;
        const int64_t azMin = p.minZ;
        const int64_t azMax = static_cast<int64_t>(p.maxZ) - g + 1;
        if (axMax < axMin || azMax < azMin) return false;
        const int w = static_cast<int>(axMax - axMin + g);
        if (w <= 0) return false;

        struct Cand {
            int count = 0;
            int cx = 0;
            int cz = 0;
        };
        std::vector<Cand> cands;
        cands.reserve(static_cast<size_t>((std::max)(1, p.topPerBand)) *
                      static_cast<size_t>((std::max)(1, (int)((azMax - azMin) / std::max(1, p.bandRows) + 1))));
        double thr = std::clamp(p.minCoverage, 0.0, 1.0);
        const uint32_t maxHits = 8000000u;
        const int bandRows = (std::max)(64, p.bandRows);
        // v3.16.x 相位路径（SLIME_RING_H1_PHASE=1，默认关闭）：Java/g=15 且 2P×15P group
        //   覆盖几何足够高效时，按 2P（x）× 15P（z）对齐的小区域分片扫描（避免全图一次
        //   回传命中超过 maxHits，也避免按 4096 行分带浪费），然后 host 侧按原 bandRows
        //   复现逐带 topPerBand 选择 —— 候选集合/次序与逐带循环完全一致。
        //   任一分片不可用/超上限则整体回退逐带旧 H1 循环。
        bool phaseDone = false;
        if (p.version == slime::Version::Java && g == 15 &&
            m_session->h1PhaseProductionEnabled()) {
            const double phaseEff = slimegpu::GpuSession::h1PhaseCoverageEfficiency(
                static_cast<int>(axMin), static_cast<int>(axMax), static_cast<int>(azMin),
                static_cast<int>(azMax));
            if (phaseEff >= slimegpu::GpuSession::h1PhaseMinEfficiency()) {
                // 每带只保留 topPerBand（及其 2 倍缓冲）；分片内命中数 = 2P×15P×阈值密度，
                // 生产阈值（0.20）约 2.7M < maxHits(8M)。
                const size_t top = static_cast<size_t>((std::max)(1, p.topPerBand));
                const int64_t bandCount = (azMax - azMin) / bandRows + 1;
                const auto bandCmp = [](const auto& a, const auto& b) {
                    if (a.count != b.count) return a.count > b.count;
                    if (a.x != b.x) return a.x < b.x;
                    return a.z < b.z;
                };
                // Keep the top-N hits per band with a heap whose root is the current
                // worst kept hit (bandCmp is the "better" relation, so the heap top
                // is the least preferred element).
                using BandHeap = std::priority_queue<slimegpu::GpuSession::WindowCountHit,
                                                     std::vector<slimegpu::GpuSession::WindowCountHit>,
                                                     decltype(bandCmp)>;
                std::vector<BandHeap> perBand;
                perBand.reserve(static_cast<size_t>(bandCount));
                for (int64_t i = 0; i < bandCount; ++i) perBand.emplace_back(bandCmp);
                const auto addBandHit = [&](int64_t bi, const slimegpu::GpuSession::WindowCountHit& hh) {
                    if (bi < 0 || bi >= bandCount) return;
                    auto& bv = perBand[static_cast<size_t>(bi)];
                    if (bv.size() < top) {
                        bv.push(hh);
                    } else if (bandCmp(hh, bv.top())) {
                        bv.pop();
                        bv.push(hh);
                    }
                };
                const int64_t xSlab = 2LL * 131072;        // 2P 个锚点（= 1024 tile）
                const int64_t zSlab = 15LL * 131072;       // 15P 个锚点（= 7680 tile）
                // Overlap host-side per-band top-K processing of slab i with the
                // GPU scan of slab i+1. Keep at most one outstanding job.
                std::future<void> processPending;
                const auto submitHits = [&](std::vector<slimegpu::GpuSession::WindowCountHit>&& hv) {
                    processPending = std::async(std::launch::async, [&, hv = std::move(hv)]() mutable {
                        for (const auto& hh : hv) {
                            addBandHit((static_cast<int64_t>(hh.z) - azMin) / bandRows, hh);
                        }
                    });
                };
                bool phaseFailed = false;
                for (int64_t z0 = azMin; z0 <= azMax && !phaseFailed; z0 += zSlab) {
                    const int64_t z1 = (std::min)(azMax, z0 + zSlab - 1);
                    for (int64_t x0 = axMin; x0 <= axMax && !phaseFailed; x0 += xSlab) {
                        if (cancel.load(std::memory_order_relaxed)) {
                            if (err) *err = "已取消";
                            return false;
                        }
                        const int64_t x1 = (std::min)(axMax, x0 + xSlab - 1);
                        const int64_t slabW = x1 - x0 + g;
                        const int64_t slabH = z1 - z0 + g;
                        if (slabW <= 0 || slabH <= 0 || slabW > 2147483647LL || slabH > 2147483647LL) {
                            phaseFailed = true;
                            break;
                        }
                        std::vector<slimegpu::GpuSession::WindowCountHit> hits;
                        std::string slabErr;
                        uint32_t total = 0;
                        bool truncated = false;
                        const int thrCount = (std::max)(
                            1, static_cast<int>(std::ceil(thr * static_cast<double>(g) * g - 1e-9)));
                        const bool ok = m_session->scanWindowCounts(
                            p.worldSeed, false, g, thrCount, static_cast<int>(slabW),
                            static_cast<int>(slabH), static_cast<int>(x0), static_cast<int>(x1),
                            static_cast<int>(z0), static_cast<int>(z1), maxHits, 0, 0, cancel, hits,
                            &slabErr, &total, false, 0, 0, &truncated);
                        if (cancel.load(std::memory_order_relaxed)) {
                            if (err) *err = "已取消";
                            return false;
                        }
                        if (!ok || truncated) {
                            phaseFailed = true;
                            break;
                        }
                        if (processPending.valid()) processPending.get();
                        submitHits(std::move(hits));
                    }
                }
                if (processPending.valid()) processPending.get();
                if (!phaseFailed) {
                    for (auto& bandHits : perBand) {
                        if (bandHits.empty()) continue;
                        while (!bandHits.empty()) {
                            const auto& hh = bandHits.top();
                            cands.push_back(Cand{ static_cast<int>(hh.count),
                                                  static_cast<int>(hh.x + g / 2),
                                                  static_cast<int>(hh.z + g / 2) });
                            bandHits.pop();
                        }
                    }
                    phaseDone = true;
                }
            }
        }
        if (!phaseDone) {
            for (int64_t az0 = azMin; az0 <= azMax; az0 += bandRows) {
                if (cancel.load(std::memory_order_relaxed)) {
                    if (err) *err = "已取消";
                    return false;
                }
                const int64_t az1 = (std::min)(azMax, az0 + bandRows - 1);
                const int h = static_cast<int>(az1 - az0 + g);
                std::vector<slimegpu::GpuSession::WindowCountHit> hits;
                bool ok = false;
                for (int attempt = 0; attempt < 4 && !ok; ++attempt) {
                    const int thrCount =
                        static_cast<int>(std::ceil(thr * static_cast<double>(g) * g - 1e-9));
                    std::string bandErr;
                    uint32_t total = 0;
                    ok = m_session->scanWindowCounts(p.worldSeed, p.version == slime::Version::Bedrock, g,
                                                     (std::max)(1, thrCount), w, h,
                                                     static_cast<int>(axMin), static_cast<int>(axMax),
                                                     static_cast<int>(az0), static_cast<int>(az1), maxHits,
                                                     0, 0, cancel, hits, &bandErr, &total,
                                                     false, 0, 0);
                    if (!ok && bandErr.find("上限") != std::string::npos) {
                        thr = (std::min)(0.60, thr + 0.02);
                        continue;
                    }
                    if (!ok) {
                        if (err) *err = bandErr.empty() ? "GPU 密度预筛失败" : bandErr;
                        return false;
                    }
                }
                if (!ok) {
                    if (err) *err = "GPU 密度预筛命中过多，已跳过该带";
                    continue;
                }
                if (hits.empty()) continue;
                const size_t keep =
                    (std::min)(hits.size(), static_cast<size_t>((std::max)(1, p.topPerBand)));
                // 与 CPU cachePrescanSeeds（count 降序、cx 升序、cz 升序）保持相同的确定性次序。
                // 仅比较 count 会在 topPerBand 边界出现平局时随机取舍，导致同一输入多次运行种子集不稳定。
                std::partial_sort(hits.begin(), hits.begin() + static_cast<long>(keep), hits.end(),
                                  [](const auto& a, const auto& b) {
                                      if (a.count != b.count) return a.count > b.count;
                                      if (a.x != b.x) return a.x < b.x;
                                      return a.z < b.z;
                                  });
                for (size_t i = 0; i < keep; ++i) {
                    cands.push_back(Cand{ static_cast<int>(hits[i].count),
                                          static_cast<int>(hits[i].x + g / 2),
                                          static_cast<int>(hits[i].z + g / 2) });
                }
            }
        }
        if (cands.empty()) {
            if (err) *err = "正方形预筛没有候选";
            return false;
        }
        std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
            if (a.count != b.count) return a.count > b.count;
            if (a.cx != b.cx) return a.cx < b.cx;
            return a.cz < b.cz;
        });
        const int sep = (std::max)(1, p.minSeparation);
        const int maxSeeds = (std::max)(1, p.maxSeeds);
        const long long cellSize = sep;
        std::unordered_map<int64_t, std::vector<int>> occupied;
        out.reserve(static_cast<size_t>(maxSeeds));
        for (const Cand& c : cands) {
            if (static_cast<int>(out.size()) >= maxSeeds) break;
            const int gx = static_cast<int>(std::floor(static_cast<double>(c.cx) / cellSize));
            const int gz = static_cast<int>(std::floor(static_cast<double>(c.cz) / cellSize));
            bool far = true;
            for (int dz = -1; dz <= 1 && far; ++dz) {
                for (int dx = -1; dx <= 1 && far; ++dx) {
                    const int64_t key = (static_cast<int64_t>(gx + dx) << 32) ^
                                        static_cast<uint32_t>(gz + dz);
                    auto it = occupied.find(key);
                    if (it == occupied.end()) continue;
                    for (int idx : it->second) {
                        const int ddx = out[static_cast<size_t>(idx)].cx - c.cx;
                        const int ddz = out[static_cast<size_t>(idx)].cz - c.cz;
                        if (ddx * ddx + ddz * ddz < sep * sep) { far = false; break; }
                    }
                }
            }
            if (!far) continue;
            out.push_back(slime::PrescanSeed{ c.cx, c.cz, c.count });
            const int64_t key = (static_cast<int64_t>(gx) << 32) ^ static_cast<uint32_t>(gz);
            occupied[key].push_back(static_cast<int>(out.size() - 1));
        }
        if (out.empty()) {
            if (err) *err = "正方形预筛没有分散种子";
            return false;
        }
        return true;
    }

    // H2 research: return every threshold hit (no topPerBand/seed separation cap).
    // This is used only by the H2 certification probe.
    bool prescanHits(const slime::PrescanParams& p, const std::atomic<bool>& cancel,
                            std::vector<slime::PrescanSeed>& out, std::string* err) const override
    {
        out.clear();
        if (!m_session || !m_session->available()) {
            if (err) *err = "GPU 会话不可用";
            return false;
        }
        if (p.windowSize < 1 || p.windowSize > 15) {
            if (err) *err = "正方形预筛窗口只支持 1..15 区块";
            return false;
        }
        const int g = p.windowSize;
        const int64_t axMin = p.minX;
        const int64_t axMax = static_cast<int64_t>(p.maxX) - g + 1;
        const int64_t azMin = p.minZ;
        const int64_t azMax = static_cast<int64_t>(p.maxZ) - g + 1;
        if (axMax < axMin || azMax < azMin) return false;
        const int w = static_cast<int>(axMax - axMin + g);
        if (w <= 0) return false;
        const int thrCount = static_cast<int>(std::ceil(
            std::clamp(p.minCoverage, 0.0, 1.0) * static_cast<double>(g) * g - 1e-9));
        if (thrCount <= 0) {
            if (err) *err = "H2 阈值必须为正";
            return false;
        }
        const uint32_t maxHits = 8000000u;
        const int bandRows = (std::max)(64, p.bandRows);
        for (int64_t az0 = azMin; az0 <= azMax; az0 += bandRows) {
            if (cancel.load(std::memory_order_relaxed)) {
                if (err) *err = "已取消";
                return false;
            }
            const int64_t az1 = (std::min)(azMax, az0 + bandRows - 1);
            const int h = static_cast<int>(az1 - az0 + g);
            std::vector<slimegpu::GpuSession::WindowCountHit> hits;
            std::string bandErr;
            uint32_t total = 0;
            if (!m_session->scanWindowCounts(p.worldSeed, p.version == slime::Version::Bedrock, g,
                                               (std::max)(1, thrCount), w, h,
                                               static_cast<int>(axMin), static_cast<int>(axMax),
                                               static_cast<int>(az0), static_cast<int>(az1), maxHits,
                                               0, 0, cancel, hits, &bandErr, &total,
                                               false, 0, 0)) {
                if (err) *err = bandErr.empty() ? "H2 GPU 密度预筛失败" : bandErr;
                return false;
            }
            out.reserve(out.size() + hits.size());
            for (const auto& h2 : hits) {
                out.push_back(slime::PrescanSeed{ static_cast<int>(h2.x + g / 2),
                                                  static_cast<int>(h2.z + g / 2),
                                                  static_cast<int>(h2.count) });
            }
        }
        if (out.empty()) {
            if (err) *err = "H2 预筛没有命中";
            return false;
        }
        return true;
    }

    bool annulusCoverage(const slime::AnnulusCoverageRequest& req, std::vector<int>& out,
                         std::string* err) const override
    {
        if (!m_session || !m_session->available()) return false;
        return m_session->annulusCoverage(req.pref2d, req.w, req.h, req.originX, req.originZ, req.step,
                                          req.nx, req.nz, req.firstX, req.firstZ, req.innerRadius,
                                          req.outerRadius, out, err);
    }

    bool sampleRingScores(const slime::SampleRingRequest& req, std::vector<int32_t>& out,
                          std::string* err) const override
    {
        if (!m_session || !m_session->available()) {
            if (err) *err = "GPU 会话不可用";
            return false;
        }
        return m_session->sampleRingScores(req.version == slime::Version::Bedrock, req.worldSeed,
                                           req.centers, req.count, req.k, req.kk, req.kernel, out, err);
    }

    // v3.19.0（strict-ring-weighted）：加权环形采样（内核 × 逐区块/粗网格权重）。
    bool sampleRingScoresWeighted(const slime::WeightedSampleRingRequest& req,
                                  std::vector<int32_t>& outBlocks, std::vector<int32_t>& outWsum,
                                  std::string* err) const override
    {
        if (!m_session || !m_session->available()) {
            if (err) *err = "GPU 会话不可用";
            return false;
        }
        return m_session->sampleRingScoresWeighted(
            req.version == slime::Version::Bedrock, req.worldSeed, req.centers, req.count, req.k, req.kk,
            req.kernel, req.weightMilli, req.weightStepBlocks, req.weightOriginGX, req.weightOriginGZ,
            req.weightW, req.weightH, req.defaultWeightMilli, outBlocks, outWsum, err);
    }

    bool scanRectWords(slime::Version version, int64_t worldSeed, int minX, int minZ, int w, int h,
                       std::vector<uint64_t>& out, std::string* err) const override
    {
        if (!m_session || !m_session->available()) return false;
        if (version == slime::Version::Java) {
            return m_session->scanJavaWords(worldSeed, minX, minZ, w, h, out, err);
        }
        return m_session->scanBedrockWords(minX, minZ, w, h, out, err);
    }

    // v3.15.0：方形密度匹配已从引擎删除（GpuScan::matchDensity 接口一并移除），
    // 本适配器只提供「区块判定扫描 / 严格图案流式匹配 / 环形预筛」三件事。

    // v3.3.3（任务书 3.1）：向 GUI 暴露设备信息，用于「GPU 加速临界值」静态预判
    std::string deviceName() const override
    {
        if (!m_session) return {};
        const GpuDeviceInfo& d = m_session->device();
        // 用户界面展示实际板卡型号（如 "AMD Radeon RX 6750 GRE 10GB"）；
        // 不再拼接 "gfx1031 (Advanced Micro Devices, Inc.)" 这类架构/厂商代号。
        return d.name;
    }

    uint64_t globalMemBytes() const noexcept override
    {
        return m_session ? m_session->device().globalMemBytes : 0;
    }

    uint32_t computeUnits() const noexcept override
    {
        return m_session ? static_cast<uint32_t>(m_session->device().maxComputeUnits) : 0;
    }

private:
    mutable std::unique_ptr<GpuSession> m_session;
};

} // namespace

std::unique_ptr<slime::GpuScan> createGpuScanAdapter(std::string* err)
{
    auto session = std::make_unique<GpuSession>();
    if (!session->init(err)) return nullptr;
    return std::unique_ptr<slime::GpuScan>(new GpuScanAdapter(std::move(session)));
}

void setH1PhaseThreadOverride(int mode)
{
    GpuSession::setH1PhaseThreadOverride(mode);
}

} // namespace slimegpu
