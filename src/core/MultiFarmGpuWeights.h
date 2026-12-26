// MultiFarmGpuWeights.h - tiled GPU chunk-weight grid helper for multi-farm.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace slime {

struct MultiFarmOptions;
class GpuScan;

// v3.19.x（strict-biome）：fills out[r,z] with the 1e9 fixed-point chunk weights
// for chunks [minCX, minCX+w) x [minCZ, minCZ+h), entirely on the GPU:
//   out[iz*w+ix] == llround(spawnWeight(biomeAtY((minCX+ix)*16+8, weightY,
//                                             (minCZ+iz)*16+8, 1), Java) * 1e9)
// The grid is tiled (≤2M cells per GpuScan::chunkWeights call) so low-VRAM
// devices do not need one huge allocation; the per-seed GPU tables are cached
// inside the session across calls.  Returns false with *err on any GPU failure;
// callers in strict mode must fail the plan (no CPU weight fallback).
// outCells (optional) receives the total number of weight cells computed on GPU.
bool computeGpuChunkWeightGrid(const GpuScan& gpu, const MultiFarmOptions& opts,
                               int minCX, int minCZ, int w, int h,
                               std::vector<int64_t>& out, std::string* err,
                               int64_t* outCells = nullptr);

} // namespace slime
