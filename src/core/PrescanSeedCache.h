#pragma once

// v3.15.x（基岩版精确提速）：基岩版的史莱姆区块判定与种子无关（bedrock_is_slime 只依赖 cx/cz），
//   因此全图方形预筛的种子集合也与种子无关 —— 可按「版本=Bedrock + 扫描参数 + 范围」缓存预筛种子，
//   之后同参数搜索直接复用，**跳过整图扫描且质量完全一致**。
#include "SlimeEngine.h"

#include <string>
#include <vector>

namespace slime {

// 基岩参数键文本（与历史资产格式兼容；asset 里的 keyHash = fnv1a(该文本)）。
std::string prescanSeedCacheKey(const DensityPrescanParams& p);

// Java 预筛种子缓存键文本（含 worldSeed；同种子/同范围/同参数的重复搜索直接复用）。
std::string javaPrescanSeedCacheKey(const DensityPrescanParams& p);

// 参数键文本 → 安全文件名（16 位十六进制）。
std::string prescanCacheFileName(const std::string& key);

// 文件格式：magic/format/keyHash/count + 每条 (cx, cz, count)；key 由调用方给出并校验。
bool loadPrescanSeedCache(const std::string& path, const std::string& key,
                          std::vector<DensitySeed>& out);
bool savePrescanSeedCache(const std::string& path, const std::string& key,
                          const std::vector<DensitySeed>& seeds);

} // namespace slime
