// MultiFarmGpuWeights.cpp - tiled GPU chunk-weight grid for multi-farm planners.
#include "core/MultiFarmGpuWeights.h"

#include "core/GpuBiomeWeight.h"
#include "core/MultiFarmPlanner.h"

#include <algorithm>
#include <limits>

namespace slime {
namespace {
// ≤2M cells (16 MiB int64 output) per GPU call: keeps a single allocation modest
// on low-VRAM cards while still amortising kernel launch / table-cache overhead.
constexpr int64_t kGpuWeightMaxCellsPerCall = 2000000;
constexpr int kGpuWeightMaxTileWidth = 2048;
} // namespace

bool computeGpuChunkWeightGrid(const GpuScan& gpu, const MultiFarmOptions& opts,
                               int minCX, int minCZ, int w, int h,
                               std::vector<int64_t>& out, std::string* err,
                               int64_t* outCells)
{
    out.clear();
    if (outCells) *outCells = 0;
    auto fail = [&](const std::string& why) {
        if (err) *err = why;
        out.clear();
        return false;
    };
    if (w <= 0 || h <= 0) return fail("GPU chunk weight grid: empty range");
    if (opts.javaVersionId < 0)
        return fail("GPU chunk weights require MultiFarmOptions.javaVersionId (Java 1.18+)");
    const int64_t total = static_cast<int64_t>(w) * static_cast<int64_t>(h);
    if (total <= 0 || total > static_cast<int64_t>((std::numeric_limits<int>::max)()))
        return fail("GPU chunk weight grid: too large");
    {
        const int64_t lastCX = static_cast<int64_t>(minCX) + w - 1;
        const int64_t lastCZ = static_cast<int64_t>(minCZ) + h - 1;
        const int64_t lo = (std::numeric_limits<int>::min)();
        const int64_t hi = (std::numeric_limits<int>::max)();
        // Origin block = chunk*16+8 (same formula as the CPU callback).
        for (int64_t cx : {static_cast<int64_t>(minCX), lastCX}) {
            if (cx * 16 + 8 < lo || cx * 16 + 8 > hi || cx * 16 + 23 < lo || cx * 16 + 23 > hi)
                return fail("GPU chunk weight grid: chunk coordinates overflow int32");
        }
        for (int64_t cz : {static_cast<int64_t>(minCZ), lastCZ}) {
            if (cz * 16 + 8 < lo || cz * 16 + 8 > hi || cz * 16 + 23 < lo || cz * 16 + 23 > hi)
                return fail("GPU chunk weight grid: chunk coordinates overflow int32");
        }
    }

    const int tileW = (std::min)(w, kGpuWeightMaxTileWidth);
    int tileH = static_cast<int>((std::min)(int64_t{h}, kGpuWeightMaxCellsPerCall / tileW));
    if (tileH < 1) tileH = 1;

    try {
        out.assign(static_cast<size_t>(total), 0);
    } catch (const std::bad_alloc&) {
        return fail("GPU chunk weight grid: host output allocation failed");
    }

    int64_t cellsOnGpu = 0;
    for (int z0 = 0; z0 < h; z0 += tileH) {
        const int bh = (std::min)(tileH, h - z0);
        for (int x0 = 0; x0 < w; x0 += tileW) {
            const int bw = (std::min)(tileW, w - x0);
            ChunkWeightRequest req;
            req.javaVersionId = opts.javaVersionId;
            req.seed = opts.seed;
            req.worldGenType = opts.worldGenType;
            req.singleBiomeId = opts.singleBiomeId;
            req.weightY = opts.weightY;
            req.scale = 1; // multi-farm: scale 1 voronoi at chunk centre, Y=-63
            // CPU callback: biomeAtY(cx*16+8, weightY, cz*16+8, 1)
            req.originBlockX = (minCX + x0) * 16 + 8;
            req.originBlockZ = (minCZ + z0) * 16 + 8;
            req.w = bw;
            req.h = bh;
            req.stepX = 16;
            req.stepZ = 16;
            req.weightPlatform = 0; // multi-farm is Java-only (Java spawn-weight table)

            std::vector<int64_t> tile;
            std::string e;
            if (!gpu.chunkWeights(req, tile, &e)) {
                return fail("GPU chunkWeights failed at chunk tile (" + std::to_string(minCX + x0) +
                            "," + std::to_string(minCZ + z0) + ")+" + std::to_string(bw) + "x" +
                            std::to_string(bh) + (e.empty() ? "" : ": " + e));
            }
            if (tile.size() != static_cast<size_t>(bw) * static_cast<size_t>(bh)) {
                return fail("GPU chunkWeights returned a wrong tile size at chunk tile (" +
                            std::to_string(minCX + x0) + "," + std::to_string(minCZ + z0) + ")");
            }
            for (int iz = 0; iz < bh; ++iz) {
                std::copy(tile.begin() + static_cast<size_t>(iz) * bw,
                          tile.begin() + static_cast<size_t>(iz + 1) * bw,
                          out.begin() + static_cast<size_t>(z0 + iz) * w + x0);
            }
            cellsOnGpu += static_cast<int64_t>(bw) * bh;
        }
    }
    if (outCells) *outCells = cellsOnGpu;
    if (err) err->clear();
    return true;
}

} // namespace slime
