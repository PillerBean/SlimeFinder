// GpuBiome.cpp - pack cubiomes Java 1.18+ biome weights data for the GPU.
//
// This is the productionised version of tools/biome_gpu/biome_gpu_probe.cpp's
// flatten step (see docs/research/gpu_biome_weight_feasibility_2026-12-26.md).
// Only Java 1.18+ multi-noise is supported here; 1.0-1.17 layer stacks remain
// CPU-only (they are only needed by old-version weighted ring searches).
#include "gpu/GpuBiome.h"

#include "core/BiomeMap.h"
#include "core/SpawnWeights.h"

extern "C" {
#include "biomes.h"
#include "biomenoise.h"
#include "generator.h"
#include "layers.h"
}

#include "tables/btree18.h"
#include "tables/btree192.h"
#include "tables/btree19.h"
#include "tables/btree20.h"
#include "tables/btree21wd.h"
#include "tables/btree215.h"
#include "tables/btree262.h"
#include "tables/btree263.h"
#include "tables/btree264.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace slimegpu {
namespace {

struct BTab {
    const uint32_t* steps = nullptr;
    const int32_t* param = nullptr;
    const uint64_t* nodes = nullptr;
    int order = 0;
    int nParam = 0;
    int nNodes = 0;
};

#define MAKE_BTAB(NAME)                                                                  \
    do {                                                                                 \
        BTab t;                                                                          \
        t.steps = NAME##_steps;                                                          \
        t.param = &NAME##_param[0][0];                                                   \
        t.nodes = NAME##_nodes;                                                          \
        t.order = NAME##_order;                                                          \
        t.nParam = static_cast<int>(sizeof(NAME##_param) / sizeof(int32_t));             \
        t.nNodes = static_cast<int>(sizeof(NAME##_nodes) / sizeof(uint64_t));            \
        return t;                                                                        \
    } while (0)

// Must mirror cubiomes climateToBiome's biome-tree selection.
BTab pickBtree(int mc)
{
    if (mc >= MC_26_4) MAKE_BTAB(btree264);
    if (mc >= MC_26_3) MAKE_BTAB(btree263);
    if (mc >= MC_26_2) MAKE_BTAB(btree262);
    if (mc >= MC_1_21_5) MAKE_BTAB(btree215);
    if (mc >= MC_1_21_4) MAKE_BTAB(btree21wd);
    if (mc >= MC_1_20_6) MAKE_BTAB(btree20);
    if (mc >= MC_1_19_4) MAKE_BTAB(btree19);
    if (mc >= MC_1_19_2) MAKE_BTAB(btree192);
    MAKE_BTAB(btree18);
}

#undef MAKE_BTAB

} // namespace

bool buildBiomeGpuData(const slime::ChunkWeightRequest& req, BiomeGpuData& out, std::string* err)
{
    out = BiomeGpuData{};
    auto fail = [&](const std::string& why) {
        if (err) *err = why;
        return false;
    };

    if (req.worldGenType < 0 || req.worldGenType > 2)
        return fail("invalid worldGenType (expected 0=default/amplified, 1=large, 2=single)");
    if (req.weightPlatform != 0 && req.weightPlatform != 1)
        return fail("invalid weightPlatform (expected 0=Java, 1=Bedrock)");
    if (req.javaVersionId < 0) return fail("javaVersionId is required for GPU biome weights");

    const slime::JavaVersionOption* opt = nullptr;
    for (const auto& v : slime::javaVersionOptions())
        if (v.id == req.javaVersionId) opt = &v;
    if (!opt) return fail("unknown javaVersionId " + std::to_string(req.javaVersionId));
    if (opt->cubiomesVersion < MC_1_18)
        return fail(std::string("GPU biome weights support Java 1.18+ only (selected: ") + opt->label +
                    ")");

    // ---- spawn-weight LUT (same table the CPU callback uses) ------------------
    // CPU callback: spawnWeight(biomeId, platform) then planner llround(w*1e9)
    // with non-positive / non-finite values treated as 0. Bake exactly that into
    // the int64 LUT so the kernel output is bit-identical to the CPU weight grid.
    const slime::Platform platform =
        req.weightPlatform == 1 ? slime::Platform::Bedrock : slime::Platform::Java;
    out.weightLut.assign(256, 0);
    for (int id = 0; id < 256; ++id) {
        double w = slime::spawnWeight(id, platform);
        if (!(w > 0.0) || !std::isfinite(w)) w = 0.0;
        out.weightLut[static_cast<size_t>(id)] =
            static_cast<int64_t>(std::llround(w * 1000000000.0));
    }

    // ---- single-biome: constant weight, no biome sampling ---------------------
    if (req.worldGenType == 2) {
        if (req.singleBiomeId < 0 || req.singleBiomeId > 255)
            return fail("invalid singleBiomeId (expected 0..255)");
        out.singleBiomeId = req.singleBiomeId;
        return true;
    }
    out.singleBiomeId = -1;

    const uint32_t flags = req.worldGenType == 1 ? LARGE_BIOMES : 0u;
    Generator g;
    std::memset(&g, 0, sizeof(g));
    setupGenerator(&g, opt->cubiomesVersion, flags);
    applySeed(&g, DIM_OVERWORLD, static_cast<uint64_t>(req.seed));
    const BiomeNoise& bn = g.bn;

    // ---- perlin octaves -------------------------------------------------------
    int start[6][2] = {};
    int count[6][2] = {};
    int total = 0;
    for (int i = 0; i < 6; ++i) {
        for (int ab = 0; ab < 2; ++ab) {
            const OctaveNoise& on = ab == 0 ? bn.climate[i].octA : bn.climate[i].octB;
            start[i][ab] = on.octaves ? static_cast<int>(on.octaves - bn.oct) : 0;
            count[i][ab] = on.octcnt;
            total = (std::max)(total, start[i][ab] + count[i][ab]);
        }
    }
    if (total <= 0 || total > 46) return fail("unexpected cubiomes octave count");
    out.perm.assign(static_cast<size_t>(total) * 260, 0);
    out.permH2.assign(static_cast<size_t>(total), 0);
    out.octData.assign(static_cast<size_t>(total) * 8, 0.0);
    for (int k = 0; k < total; ++k) {
        const PerlinNoise& p = bn.oct[k];
        std::memcpy(out.perm.data() + static_cast<size_t>(k) * 260, p.d, 257);
        out.permH2[static_cast<size_t>(k)] = p.h2;
        double* od = out.octData.data() + static_cast<size_t>(k) * 8;
        od[0] = p.a;
        od[1] = p.b;
        od[2] = p.c;
        od[3] = p.d2;
        od[4] = p.t2;
        od[5] = p.amplitude;
        od[6] = p.lacunarity;
        od[7] = 0.0;
    }
    out.octStart.assign(12, 0);
    out.octCount.assign(12, 0);
    out.noiseAmp.assign(6, 1.0);
    for (int i = 0; i < 6; ++i) {
        out.octStart[2 * i + 0] = start[i][0];
        out.octStart[2 * i + 1] = start[i][1];
        out.octCount[2 * i + 0] = count[i][0];
        out.octCount[2 * i + 1] = count[i][1];
        out.noiseAmp[i] = bn.climate[i].amplitude;
    }

    // ---- continentalness spline tree (flattened) -------------------------------
    const SplineStack& ss = bn.ss;
    constexpr int NS = 42;
    constexpr int NF = 151;
    constexpr int NN = NS + NF;
    out.splLoc.assign(static_cast<size_t>(NN) * 12, 0.0f);
    out.splDer.assign(static_cast<size_t>(NN) * 12, 0.0f);
    out.splMeta.assign(static_cast<size_t>(NN) * 14, 0);

    const uintptr_t stk0 = reinterpret_cast<uintptr_t>(&ss.stack[0]);
    const uintptr_t stk1 = reinterpret_cast<uintptr_t>(&ss.stack[NS]);
    const uintptr_t fst0 = reinterpret_cast<uintptr_t>(&ss.fstack[0]);
    const uintptr_t fst1 = reinterpret_cast<uintptr_t>(&ss.fstack[NF]);
    auto mapPtr = [&](const Spline* p) -> int {
        if (!p) return -1;
        const uintptr_t u = reinterpret_cast<uintptr_t>(p);
        if (u >= stk0 && u < stk1) return static_cast<int>((u - stk0) / sizeof(Spline));
        if (u >= fst0 && u < fst1)
            return NS + static_cast<int>((u - fst0) / sizeof(FixSpline));
        return -1;
    };
    for (int i = 0; i < NS; ++i) {
        const Spline& s = ss.stack[i];
        const int base = i * 14;
        const int n = (std::max)(0, (std::min)(s.len, 12));
        out.splMeta[base] = s.len;
        out.splMeta[base + 1] = s.typ;
        for (int j = 0; j < 12; ++j) {
            out.splLoc[static_cast<size_t>(i) * 12 + j] = s.loc[j];
            out.splDer[static_cast<size_t>(i) * 12 + j] = s.der[j];
            out.splMeta[base + 2 + j] = j < n ? mapPtr(s.val[j]) : -1;
        }
    }
    for (int k = 0; k < NF; ++k) {
        const int i = NS + k;
        const FixSpline* f = reinterpret_cast<const FixSpline*>(&ss.fstack[k]);
        const int base = i * 14;
        out.splMeta[base] = 1;
        out.splMeta[base + 1] = 0;
        out.splLoc[static_cast<size_t>(i) * 12] = f->val;
        for (int j = 0; j < 12; ++j) out.splMeta[base + 2 + j] = -1;
    }
    out.splRoot = mapPtr(bn.sp);
    if (out.splRoot < 0) return fail("invalid spline root");

    // ---- biome tree ------------------------------------------------------------
    const BTab bt = pickBtree(opt->cubiomesVersion);
    out.btSteps.assign(8, 0);
    out.btLen = bt.nNodes;
    out.btOrder = bt.order;
    out.btPlus1 = opt->cubiomesVersion >= MC_26_4 ? 1 : 0;
    for (int i = 0; i < 8; ++i) {
        out.btSteps[static_cast<size_t>(i)] = bt.steps[i];
        if (bt.steps[i] == 0) break;
    }
    out.btParam.assign(bt.param, bt.param + bt.nParam);
    out.btNodes.assign(bt.nodes, bt.nodes + bt.nNodes);
    if (bt.nNodes > 65535) return fail("biome tree exceeds the uint16 inner-node assumption");
    out.voronoiSha = getVoronoiSHA(static_cast<uint64_t>(req.seed));
    if (err) err->clear();
    return true;
}

} // namespace slimegpu
