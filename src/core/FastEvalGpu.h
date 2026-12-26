// v3.19.x（strict-fast-eval）：多人农场快速全图档的 GPU 位置评估接口（候选池 + 局域交换 + 并集评分）。
//
// 设计/契约见 docs/planning/strict_fast_eval_gpu_notes.md。
// 本头只含 POD 描述符（Qt/OpenCL 无关），供 core（规划器）、SlimeEngine（GpuScan 接口）、
// gpu（GpuSession）与测试 mock 共用。
#pragma once

#include <cstdint>

namespace slime {

// 快速档 GPU 评估硬上限（与内核 local 内存/容斥规模一致）：
//   pick = portalCount（K）≤ 8、poolN ≤ 32。超出时调用方沿用既有 CPU evaluateFastPosition。
constexpr int kFastEvalMaxPick = 8;
constexpr int kFastEvalMaxPool = 32;

// 单个采样位置的 GPU 评估描述符（17 个 int32，布局与 slime_kernel.cl 的 meta 索引一致）。
//   nMinX/nMaxX/nMinZ/nMaxZ：候选 8 格点阵包围盒（含端点，n 单位；中心 block = n*8）。
//   stride/pick/poolN      ：抽样步长 / K / 候选池大小（宿主按 fastEvalGeom 计算，与 CPU 一致）。
//   scoreOff               ：该位置窗口得分表在 scores 中的起始偏移（int64 元素）。
//   scoreNxMin/NzMin/Count ：得分表原点（n 单位）与每行宽度。
//   prefOff                ：该位置子格前缀和在 prefix 中的起始偏移（int64 元素）。
//   prefBaseX/prefBaseZ    ：前缀格 (0,0) 的绝对子格坐标（= 2 * chunk 栅格原点）。
//   prefW/prefH            ：子格前缀尺寸（= 2 * chunk 栅格宽高）。
//   weightOff              ：chunk 权重网格（行主序 z*w+x，已按 slime 清零）在 chunkWeights 中的偏移。
//                            共享前缀模式下不使用（=0）。
struct FastEvalMeta {
    int32_t nMinX = 0, nMaxX = 0, nMinZ = 0, nMaxZ = 0;
    int32_t stride = 1, pick = 0, poolN = 0;
    int32_t scoreOff = 0;
    int32_t scoreNxMin = 0, scoreNzMin = 0, scoreNxCount = 0;
    int32_t prefOff = 0;
    int32_t prefBaseX = 0, prefBaseZ = 0;
    int32_t prefW = 0, prefH = 0;
    int32_t weightOff = 0;
};
static_assert(sizeof(FastEvalMeta) == 17 * sizeof(int32_t), "FastEvalMeta must be 17 int32 (kernel layout)");

// 一次批量 GPU 评估请求。
//   sharedPrefix=true：所有位置共享同一份子格前缀（全局栅格模式）；prefix 是单份
//     (2*sharedW+1)*(2*sharedH+1) 表，其原点为 (2*sharedMinCX, 2*sharedMinCZ)；meta 的
//     prefOff=0、prefBase/prefW/prefH 指向该共享表。
//   sharedPrefix=false：每个位置各自一份前缀（局部模式），按 meta.prefOff 连接。
//   scores：整批得分表拼接（shared 模式下可共用一张表，meta.scoreOff=0）。
//   prefix：整批 8 方块子格加权前缀和拼接（shared 模式下共用一份，meta.prefOff=0）。
//     前缀由宿主用「已按 slime 清零的 chunk 权重网格」（全局模式 = gridGpu.weights；
//     局部模式 = RasterStorage.weight）按 docs/planning/strict_fast_eval_gpu_notes.md 构建：
//       子格 (sx,sz) 权重 = 64 * w[floorDiv(sx,2), floorDiv(sz,2)]（每子格 64 方块、单 chunk）；
//       P[z*(prefW+1)+x] = Σ_{zz<z, xx<x} 子格权重（z 行主序，x 连续）。
//     后续可把前缀构建也搬进 GPU 内核（fast_weight_prefix）；当前先由宿主一次性完成。
struct FastEvalRequest {
    const FastEvalMeta* meta = nullptr;
    int32_t positionCount = 0;
    int32_t pickStride = 0;  // outPicks 每位置步长（PickedCenter 个数，>= pick）
    const int64_t* scores = nullptr;
    int64_t scoreCount = 0;
    const int64_t* prefix = nullptr;
    int64_t prefixCount = 0;
    bool sharedPrefix = false;  // 仅诊断：本批所有位置共享同一份前缀（全局栅格模式）
};

} // namespace slime
