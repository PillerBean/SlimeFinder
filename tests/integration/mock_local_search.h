// mock_local_search.h - CPU reference used by the GpuScan test mocks to implement
// GpuScan::multiFarmLocalSearch (v3.19.y strict-mf-local).
//
// The mock must produce EXACTLY the same (score, selection) as the CPU planner path:
//   * K <= 8: 8-block microcell prefix + inclusion-exclusion (same function the
//     planner's CPU path uses: multifarm::unionScoreInclusionExclusion).
//   * K > 8:  chunk-mask OR + popcount * weight (the planner's CPU mask path).
//   * greedy exchange: initial selection 0..pick-1, two passes, si/ci ascending,
//     strict v > best only, first improving pair commits and ends the pass.
// This keeps planner tests independent of the real OpenCL kernel while exercising
// the full strict pipeline (topK -> local search -> prune/offer) bit-exactly.
#pragma once

#include "core/MultiFarmPrune.h"
#include "core/SlimeEngine.h"

#include <algorithm>
#include <bit>
#include <climits>
#include <cstdint>
#include <string>
#include <vector>

namespace slime_test {

inline int mockLocalFloorDiv(int a, int b)
{
    const int q = a / b;
    const int r = a % b;
    return (r != 0 && ((r < 0) != (b < 0))) ? q - 1 : q;
}

// Exact weighted union of K windows from raw grid data via chunk masks (the same
// mathematical value as multifarm::unionScoreInclusionExclusion and the GPU sweep).
inline int64_t mockLocalUnionMask(const slime::MultiFarmLocalSearchRequest& req,
                                  const int32_t* flats, int k)
{
    if (k <= 0) return 0;
    const int wpr = req.wpr;
    int minCX = INT_MAX, maxCX = INT_MIN, minCZ = INT_MAX, maxCZ = INT_MIN;
    for (int i = 0; i < k; ++i) {
        const int f = flats[i];
        const int nx = req.nxMin + f % req.nxCount;
        const int nz = req.nzMin + f / req.nxCount;
        const int minX = nx * 8 - 128, maxX = nx * 8 + 127;
        const int minZ = nz * 8 - 128, maxZ = nz * 8 + 127;
        minCX = (std::min)(minCX, mockLocalFloorDiv(minX, 16));
        maxCX = (std::max)(maxCX, mockLocalFloorDiv(maxX, 16));
        minCZ = (std::min)(minCZ, mockLocalFloorDiv(minZ, 16));
        maxCZ = (std::max)(maxCZ, mockLocalFloorDiv(maxZ, 16));
    }
    const int cw = maxCX - minCX + 1;
    const int ch = maxCZ - minCZ + 1;
    std::vector<uint64_t> masks(static_cast<size_t>(cw) * static_cast<size_t>(ch) * 4, 0ULL);
    for (int i = 0; i < k; ++i) {
        const int f = flats[i];
        const int nx = req.nxMin + f % req.nxCount;
        const int nz = req.nzMin + f / req.nxCount;
        const int minX = nx * 8 - 128, maxX = nx * 8 + 127;
        const int minZ = nz * 8 - 128, maxZ = nz * 8 + 127;
        for (int ccz = mockLocalFloorDiv(minZ, 16); ccz <= mockLocalFloorDiv(maxZ, 16); ++ccz) {
            for (int ccx = mockLocalFloorDiv(minX, 16); ccx <= mockLocalFloorDiv(maxX, 16);
                 ++ccx) {
                const int x0 = (std::max)(minX, ccx * 16);
                const int x1 = (std::min)(maxX, ccx * 16 + 15);
                const int z0 = (std::max)(minZ, ccz * 16);
                const int z1 = (std::min)(maxZ, ccz * 16 + 15);
                if (x1 < x0 || z1 < z0) continue;
                const size_t base =
                    (static_cast<size_t>(ccz - minCZ) * static_cast<size_t>(cw) +
                     static_cast<size_t>(ccx - minCX)) *
                    4;
                const int lx0 = x0 - ccx * 16;
                const int lx1 = x1 - ccx * 16;
                const uint64_t row = ((~0ULL) >> (63 - (lx1 - lx0))) << lx0;
                for (int z = z0; z <= z1; ++z) {
                    const int lz = z - ccz * 16;
                    masks[base + static_cast<size_t>(lz >> 2)] |= row << ((lz & 3) * 16);
                }
            }
        }
    }
    int64_t total = 0;
    for (int ccz = minCZ; ccz <= maxCZ; ++ccz) {
        for (int ccx = minCX; ccx <= maxCX; ++ccx) {
            const int lx = ccx - req.regionMinCX;
            const int lz = ccz - req.regionMinCZ;
            if (lx < 0 || lz < 0 || lx >= req.regionW || lz >= req.regionH) continue;
            const uint64_t word = req.slimeWords[static_cast<size_t>(lz) * wpr +
                                                 static_cast<size_t>(lx >> 6)];
            if (((word >> (lx & 63)) & 1ULL) == 0ULL) continue;
            const int64_t wt =
                req.chunkWeights[static_cast<size_t>(lz) * req.regionW + lx];
            if (wt <= 0) continue;
            const size_t base =
                (static_cast<size_t>(ccz - minCZ) * static_cast<size_t>(cw) +
                 static_cast<size_t>(ccx - minCX)) *
                4;
            int blocks = 0;
            for (int j = 0; j < 4; ++j) blocks += std::popcount(masks[base + static_cast<size_t>(j)]);
            total += static_cast<int64_t>(blocks) * wt;
        }
    }
    return total;
}

inline bool mockMultiFarmLocalSearch(const slime::MultiFarmLocalSearchRequest& req,
                                     std::vector<int64_t>& outScores,
                                     std::vector<int32_t>& outPicks, std::string* err)
{
    outScores.clear();
    outPicks.clear();
    auto fail = [&](const std::string& why) {
        if (err) *err = why;
        return false;
    };
    if (!req.slimeWords || !req.chunkWeights || !req.poolIndices || req.regionW <= 0 ||
        req.regionH <= 0 || req.wpr <= 0 || req.nxCount <= 0 || req.positionCount <= 0 ||
        req.pick < 1 || req.pick > 32 || req.poolN < req.pick || req.poolN > 64)
        return fail("mock local search: invalid request");

    std::vector<uint8_t> slime(static_cast<size_t>(req.regionW) * static_cast<size_t>(req.regionH),
                               0);
    for (int lz = 0; lz < req.regionH; ++lz) {
        for (int lx = 0; lx < req.regionW; ++lx) {
            const uint64_t word = req.slimeWords[static_cast<size_t>(lz) *
                                                     static_cast<size_t>(req.wpr) +
                                                 static_cast<size_t>(lx >> 6)];
            slime[static_cast<size_t>(lz) * static_cast<size_t>(req.regionW) +
                  static_cast<size_t>(lx)] =
                ((word >> (lx & 63)) & 1ULL) != 0ULL ? 1 : 0;
        }
    }
    slime::multifarm::GridView gv;
    gv.minCX = req.regionMinCX;
    gv.minCZ = req.regionMinCZ;
    gv.w = req.regionW;
    gv.h = req.regionH;
    gv.slime = slime.data();
    gv.weight = req.chunkWeights;
    slime::multifarm::MicrocellWeightPrefix micro;
    const bool microOk =
        req.pick <= 8 && slime::multifarm::buildMicrocellWeightPrefix(gv, micro);

    outScores.resize(static_cast<size_t>(req.positionCount));
    outPicks.resize(static_cast<size_t>(req.positionCount) * static_cast<size_t>(req.pick));
    for (int p = 0; p < req.positionCount; ++p) {
        const int32_t* pool =
            req.poolIndices + static_cast<size_t>(p) * static_cast<size_t>(req.poolN);
        int sel[32];
        int flats[32];
        for (int i = 0; i < req.pick; ++i) sel[i] = i;
        const auto eval = [&](const int* slots) -> int64_t {
            if (microOk) {
                int minXs[8], maxXs[8], minZs[8], maxZs[8];
                for (int i = 0; i < req.pick; ++i) {
                    const int32_t f = pool[slots[i]];
                    const int nx = req.nxMin + f % req.nxCount;
                    const int nz = req.nzMin + f / req.nxCount;
                    minXs[i] = nx * 8 - 128;
                    maxXs[i] = nx * 8 + 127;
                    minZs[i] = nz * 8 - 128;
                    maxZs[i] = nz * 8 + 127;
                }
                return slime::multifarm::unionScoreInclusionExclusion(
                    micro, minXs, maxXs, minZs, maxZs, req.pick);
            }
            for (int i = 0; i < req.pick; ++i) flats[i] = pool[slots[i]];
            return mockLocalUnionMask(req, flats, req.pick);
        };
        int64_t best = eval(sel);
        for (int pass = 0; pass < 2; ++pass) {
            int improved = 0;
            for (int si = 0; si < req.pick && !improved; ++si) {
                for (int ci = 0; ci < req.poolN; ++ci) {
                    int used = 0;
                    for (int j = 0; j < req.pick; ++j) {
                        if (sel[j] == ci) {
                            used = 1;
                            break;
                        }
                    }
                    if (used) continue;
                    const int old = sel[si];
                    sel[si] = ci;
                    const int64_t v = eval(sel);
                    if (v > best) {
                        best = v;
                        improved = 1;
                        break;
                    }
                    sel[si] = old;
                }
            }
            if (!improved) break;
        }
        outScores[static_cast<size_t>(p)] = best;
        for (int i = 0; i < req.pick; ++i)
            outPicks[static_cast<size_t>(p) * static_cast<size_t>(req.pick) +
                     static_cast<size_t>(i)] = sel[i];
    }
    return true;
}

} // namespace slime_test
