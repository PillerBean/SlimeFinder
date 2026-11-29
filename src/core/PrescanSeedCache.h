#pragma once

// v3.15.x（基岩版精确提速）：基岩版的史莱姆区块判定与种子无关（bedrock_is_slime 只依赖 cx/cz），
//   因此全图方形预筛的种子集合也与种子无关 —— 可按「版本=Bedrock + 扫描参数 + 范围」缓存预筛种子，
//   之后同参数搜索直接复用，**跳过整图扫描且质量完全一致**。
#include "SlimeEngine.h"

#include <string>
#include <vector>

namespace slime {

// 扫描参数指纹（Bedrock 专用；Java 因依赖种子不使用该缓存）。
std::string prescanSeedCacheKey(const DensityPrescanParams& p);

// 文件格式：magic/version/key/count + 每条 (cx, cz, count)。
bool loadPrescanSeedCache(const std::string& path, const DensityPrescanParams& p,
                          std::vector<DensitySeed>& out);
bool savePrescanSeedCache(const std::string& path, const DensityPrescanParams& p,
                          const std::vector<DensitySeed>& seeds);

} // namespace slime
