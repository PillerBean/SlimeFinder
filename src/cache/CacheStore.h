// CacheStore.h - v3.12.3 本地缓存目录与 index.json 管理（仅 Bedrock）
//
// 目录布局：
//   <root>/index.json
//   <root>/local/*.slmz
//   <root>/downloaded/*.slmz
//
// 本类只管理 pack 文件和索引，不负责搜索位图拼装；读取 pack 使用 CachePack。
// 索引是唯一可变文件；pack 本身不可修改（下载 pack 只读，本地 pack 也只在构建时新增）。
#pragma once

#include "cache/CachePack.h"

#include <cstdint>
#include <functional>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <string>
#include <vector>

namespace slime {
class CacheManager;
struct Rect;
}

namespace slime::cache {

struct CachePackEntry {
    std::string file;      // 相对 root，例如 local/pack-000001.slmz
    std::string source;    // "local" / "downloaded"
    PackRect rect;
    uint64_t rawBytes = 0;
    uint64_t compressedBytes = 0;
    int64_t createdAt = 0; // Unix seconds；0 = 未知
};

// v3.14.3: immutable metadata snapshot for one search session.
struct CacheSnapshot {
    std::vector<CachePackEntry> packs;
};

class CacheStore {
public:
    static constexpr const char* kLocalDir = "local";
    static constexpr const char* kDownloadedDir = "downloaded";
    static constexpr const char* kIndexFile = "index.json";

    explicit CacheStore(std::filesystem::path root = {});

    void setRoot(std::filesystem::path root);
    const std::filesystem::path& root() const noexcept { return m_root; }

    // 加载 index.json；目录不存在时创建，索引不存在时视为空。
    bool load(std::string* err = nullptr, bool scanOrphans = false);
    // 原子写 index.json。
    bool save(std::string* err = nullptr);

    const std::vector<CachePackEntry>& packs() const noexcept { return m_packs; }
    int64_t totalCompressedBytes() const noexcept;
    int64_t totalRawBytes() const noexcept;

    // 新增一个已经写出的 pack。source 必须为 local/downloaded；文件必须位于对应目录。
    bool addPack(const std::filesystem::path& path, const std::string& source,
                 std::string* err = nullptr, bool persist = true);

    // 删除一个 pack（本地或下载均允许；下载 pack 只能整包删除，不能修改内容）。
    bool removePack(const std::string& file, std::string* err = nullptr);

    // 删除全部本地/下载 pack 和索引（清空 v3 缓存）。
    bool clearAll(std::string* err = nullptr);

    // v3.14.1（机械硬盘磁盘占用）：按 cache.maxSizeMB 约束 pack 磁盘总量。
    //   按 createdAt 从旧到新淘汰 local/downloaded pack，直到总压缩字节 ≤ maxBytes；
    //   下载包与本地包都计入预算（用户可用「清空缓存」显式清空）。返回删除数量；失败返回 -1。
    int pruneToFit(int64_t maxBytes, std::string* err = nullptr);

    // 按覆盖范围查找包含该坐标的 pack；返回 nullptr 表示没有缓存覆盖。
    const CachePackEntry* findContaining(int32_t x, int32_t z) const noexcept;

    // 读取一个 pack 的完整位图（行主序，长度 ceil(area/8)）。
    bool readPackBitmap(const CachePackEntry& entry, std::vector<uint8_t>& out,
                        std::string* err = nullptr) const;

    // 把所有 pack 读入现有 CacheManager（供引擎复用；小样本阶段用）。
    bool fillCacheManager(CacheManager& target, std::string* err = nullptr) const;
    // 只把与 range 相交的 pack 读入 target；用于基岩搜索的分带缓存。
    bool fillCacheManagerRange(CacheManager& target, const slime::Rect& range, std::string* err = nullptr) const;
    bool fillCacheManagerRange(const CacheSnapshot& snapshot, CacheManager& target, const slime::Rect& range,
                               std::string* err = nullptr) const;
    // 元数据判断：所有 pack 是否完整覆盖指定矩形（不读位图）。
    bool coversRange(const slime::Rect& range) const;
    bool coversRange(const CacheSnapshot& snapshot, const slime::Rect& range) const;
    CacheSnapshot snapshot() const;
    // Host-RAM budget for decoded-pack LRU (0 = disabled). Applied immediately; evicts as needed.
    void setPackCacheLimitBytes(int64_t bytes);

    // 把现有 CacheManager 的完整 1024 对齐子区域写成 local packs。
    // 未对齐/不足一个 1024 块的边缘不会被写入（避免把未计算区域声明为已覆盖）。
    using SaveProgressFn = std::function<void(int64_t done, int64_t total)>;
    bool writeFromCacheManager(const CacheManager& source, std::string* err = nullptr,
                               SaveProgressFn progress = {});

    // 用当前 CacheManager 全量替换 local packs（下载包不动）。
    // 用于构建保存：避免每次保存都追加重复 pack。
    bool replaceLocalFromCacheManager(const CacheManager& source, std::string* err = nullptr,
                                      SaveProgressFn progress = {});

    // v3.17.2: incremental cache-build persistence. Write only the given scanned
    // band as new 1024-aligned packs, keeping all previously written packs.
    // The band bitmap is taken from `source`; coordinates outside the band are
    // padded with deterministic Bedrock values, matching full-cache saves.
    bool appendBandFromCacheManager(const CacheManager& source, const Rect& band,
                                    std::string* err = nullptr, SaveProgressFn progress = {});

private:
    bool ensureDirs(std::string* err);
    std::filesystem::path indexPath() const;
    std::string relativePath(const std::filesystem::path& p) const;

    std::filesystem::path m_root;
    mutable std::recursive_mutex m_mutex;
    std::vector<CachePackEntry> m_packs;

    // v3.14.1: decoded-pack LRU. Adjacent bands frequently intersect the same 8192 pack;
    // decompressing it again dominated banded cache preparation.
    void packCacheClearLocked() noexcept;
    void packCacheTouchLocked(const std::string& file) const;
    mutable std::list<std::string> m_packLru;
    mutable std::unordered_map<std::string, std::shared_ptr<std::vector<uint8_t>>> m_packCache;
    mutable int64_t m_packCacheBytes = 0;
    mutable int64_t m_packCacheLimit = -1;
};

} // namespace slime::cache
