#pragma once

// v3.15.x（基岩版精确提速）：基岩版的史莱姆区块判定与种子无关（bedrock_is_slime 只依赖 cx/cz），
//   因此全图方形预筛的种子集合也与种子无关 —— 可按「版本=Bedrock + 扫描参数 + 范围」缓存预筛种子，
//   之后同参数搜索直接复用，**跳过整图扫描且质量完全一致**。
#include "SlimeEngine.h"

#include <string>
#include <vector>

namespace slime {

// v3.18.1.1（预筛缓存质量门槛）：
//   - specVersion 区分“同一参数键但预筛算法/质量规则已变化”的旧缓存；
//   - appVersion/gameVersion 区分旧程序与旧游戏版本；
//   - 读取时同时校验候选数量、count 阈值、坐标范围和确定性排序；
//   - 缺少 .meta 的用户缓存一律拒绝（随包资产是唯一受信任的无 meta 来源）。
constexpr int kPrescanCacheSpecVersion = 3;

struct PrescanCacheMeta {
    bool present = false;
    int specVersion = 0;
    std::string key;
    std::string appVersion;
    std::string gameVersion;
    std::string source;   // gpu / bitmap：完整质量预筛；sampled-cpu 等一律拒绝
};

// 基岩参数键文本（与历史资产格式兼容；asset 里的 keyHash = fnv1a(该文本)）。
std::string prescanSeedCacheKey(const PrescanParams& p);

// Java 预筛种子缓存键文本（含 worldSeed；同种子/同范围/同参数的重复搜索直接复用）。
std::string javaPrescanSeedCacheKey(const PrescanParams& p);

// 参数键文本 → 安全文件名（16 位十六进制）。
std::string prescanCacheFileName(const std::string& key);

// 文件格式：magic/format/keyHash/count + 每条 (cx, cz, count)；key 由调用方给出并校验。
bool loadPrescanSeedCache(const std::string& path, const std::string& key,
                          std::vector<PrescanSeed>& out);
bool savePrescanSeedCache(const std::string& path, const std::string& key,
                          const std::vector<PrescanSeed>& seeds);

// 预筛缓存规范门槛：读取缓存后必须通过以下校验才允许跳过全图预筛：
//   1) 候选数 >= max(32, requestedTopN)（不超过 maxSeeds）；
//   2) 每个 count >= ceil(minCoverage * windowSize² - 1e-9) 且 <= windowSize²；
//   3) 中心坐标落在当前预筛范围；
//   4) count 降序、cx 升序、cz 升序，且无重复中心；
//   5) .meta 的 source 只能是 gpu/bitmap（完整预筛），sampled-cpu 等回退结果不得缓存。
bool validatePrescanSeedSet(const std::vector<PrescanSeed>& seeds,
                            const PrescanParams& p, int requestedTopN,
                            std::string* reason);

// 带规范门槛的缓存读取：二进制格式/key + .meta 的 spec/app/game/key + 内容门槛。
// allowMissingMeta 仅用于随包的可信资产（appDir/assets/prescan/bedrock_fullmap.seeds）。
bool loadPrescanSeedCacheChecked(const std::string& path, const std::string& key,
                                 const PrescanParams& p, int requestedTopN,
                                 const std::string& appVersion,
                                 const std::string& gameVersion,
                                 bool allowMissingMeta,
                                 std::vector<PrescanSeed>& out,
                                 std::string* reason);

// v3.16.2.x: human-readable prescan cache layout:
//   <cacheRoot>/prescan_cache/<platform>-<seed>/<keyHash>.bin
//   <same>.meta stores appVersion/gameVersion/key for management and auto-cleanup.
std::string prescanCachePath(const std::string& cacheRoot, bool bedrock, int64_t seed,
                             const std::string& key);
std::string prescanCacheMetaPath(const std::string& cachePath);
bool readPrescanCacheMeta(const std::string& cachePath, PrescanCacheMeta* out);
bool writePrescanCacheMeta(const std::string& cachePath, const std::string& key,
                           const std::string& appVersion, const std::string& gameVersion,
                           const std::string& source,
                           int specVersion = kPrescanCacheSpecVersion);
// Deletes caches produced by any app version other than currentVersion (and legacy files).
int cleanupPrescanCache(const std::string& cacheRoot, const std::string& currentVersion);
// Delete oldest prescan cache entries until total bytes are within maxBytes (<=0 disables).
int prunePrescanCache(const std::string& cacheRoot, uint64_t maxBytes);

} // namespace slime
