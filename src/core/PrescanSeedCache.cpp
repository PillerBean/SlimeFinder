#include "core/PrescanSeedCache.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <unordered_set>
#include <cstdio>

namespace slime {
namespace {

constexpr uint32_t kMagic = 0x53465031u;   // "SFP1"
constexpr uint32_t kFormatVersion = 1u;

uint64_t fnv1a(const std::string& text)
{
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : text) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ull;
    }
    return h;
}

std::filesystem::path utf8Path(const std::string& utf8)
{
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

std::string paramKeyText(const PrescanParams& p)
{
    // 只包含影响预筛结果的字段；版本固定为 Bedrock（调用方保证）。
    // 键文本里的 grid=/density= 是历史拼写，保持逐字节一致以兼容既有预设种子资产。
    uint64_t coverageBits = 0;
    std::memcpy(&coverageBits, &p.minCoverage, sizeof(double));
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "bedrock|minX=%d|maxX=%d|minZ=%d|maxZ=%d|grid=%d|density=%016llx|band=%d|top=%d|"
                  "max=%d|sep=%d",
                  p.minX, p.maxX, p.minZ, p.maxZ, p.windowSize,
                  static_cast<unsigned long long>(coverageBits), p.bandRows, p.topPerBand, p.maxSeeds,
                  p.minSeparation);
    return std::string(buf);
}

} // namespace

std::string prescanSeedCacheKey(const PrescanParams& p)
{
    return paramKeyText(p);
}

std::string prescanCacheFileName(const std::string& key)
{
    const uint64_t h = fnv1a(key);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(h));
    return std::string(buf);
}

std::string javaPrescanSeedCacheKey(const PrescanParams& p)
{
    uint64_t coverageBits = 0;
    std::memcpy(&coverageBits, &p.minCoverage, sizeof(double));
    char buf[768];
    std::snprintf(buf, sizeof(buf),
                  "java|seed=%lld|minX=%d|maxX=%d|minZ=%d|maxZ=%d|grid=%d|density=%016llx|band=%d|"
                  "top=%d|max=%d|sep=%d",
                  static_cast<long long>(p.worldSeed), p.minX, p.maxX, p.minZ, p.maxZ,
                  p.windowSize, static_cast<unsigned long long>(coverageBits), p.bandRows,
                  p.topPerBand, p.maxSeeds, p.minSeparation);
    std::string key(buf);
    // Default world keeps the historical key byte-for-byte (old caches remain
    // reusable). Large biomes / single biome must never reuse default-weighted
    // prescan seed sets.
    if (!p.worldGenKey.empty()) key += "|worldgen=" + p.worldGenKey;
    return key;
}

bool loadPrescanSeedCache(const std::string& path, const std::string& key,
                          std::vector<PrescanSeed>& out)
{
    out.clear();
    std::ifstream f(utf8Path(path), std::ios::binary);
    if (!f) return false;
    uint32_t magic = 0, ver = 0, count = 0;
    uint64_t storedKey = 0;
    f.read(reinterpret_cast<char*>(&magic), sizeof(magic));
    f.read(reinterpret_cast<char*>(&ver), sizeof(ver));
    f.read(reinterpret_cast<char*>(&storedKey), sizeof(storedKey));
    f.read(reinterpret_cast<char*>(&count), sizeof(count));
    if (!f || magic != kMagic || ver != kFormatVersion) return false;
    if (storedKey != fnv1a(key)) return false;
    if (count == 0 || count > 1000000u) return false;
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        int32_t cx = 0, cz = 0, cnt = 0;
        f.read(reinterpret_cast<char*>(&cx), sizeof(cx));
        f.read(reinterpret_cast<char*>(&cz), sizeof(cz));
        f.read(reinterpret_cast<char*>(&cnt), sizeof(cnt));
        if (!f) {
            out.clear();
            return false;
        }
        out.push_back(PrescanSeed{ cx, cz, cnt });
    }
    return !out.empty();
}

bool validatePrescanSeedSet(const std::vector<PrescanSeed>& seeds,
                            const PrescanParams& p, int requestedTopN,
                            std::string* reason)
{
    if (reason) reason->clear();
    const int g = p.windowSize;
    if (g < 1 || g > 15) {
        if (reason) *reason = "windowSize 不在 1..15";
        return false;
    }
    if (p.maxSeeds < 1 || p.minX > p.maxX || p.minZ > p.maxZ) {
        if (reason) *reason = "预筛参数非法";
        return false;
    }
    if (seeds.empty()) {
        if (reason) *reason = "缓存为空";
        return false;
    }
    if (seeds.size() > static_cast<size_t>(p.maxSeeds)) {
        if (reason) *reason = "候选数超过 maxSeeds";
        return false;
    }

    double coverage = p.minCoverage;
    if (!(coverage >= 0.0)) coverage = 0.0; // NaN 防御
    coverage = std::clamp(coverage, 0.0, 1.0);
    const int threshold =
        (std::max)(1, static_cast<int>(std::ceil(coverage * static_cast<double>(g) * g - 1e-9)));
    const int maxCount = g * g;
    const int64_t minCx = static_cast<int64_t>(p.minX) + g / 2;
    const int64_t maxCx = static_cast<int64_t>(p.maxX) - g + 1 + g / 2;
    const int64_t minCz = static_cast<int64_t>(p.minZ) + g / 2;
    const int64_t maxCz = static_cast<int64_t>(p.maxZ) - g + 1 + g / 2;

    const int requested = (std::max)(1, requestedTopN);
    const int floor = (std::min)(p.maxSeeds, (std::max)(32, requested));
    if (static_cast<int>(seeds.size()) < floor) {
        if (reason)
            *reason = "候选数 " + std::to_string(seeds.size()) + " < 门槛 " +
                      std::to_string(floor);
        return false;
    }

    std::unordered_set<uint64_t> seen;
    seen.reserve(seeds.size() * 2);
    for (size_t i = 0; i < seeds.size(); ++i) {
        const PrescanSeed& s = seeds[i];
        if (s.count < threshold || s.count > maxCount) {
            if (reason)
                *reason = "候选 count=" + std::to_string(s.count) + " 不在阈值 [" +
                          std::to_string(threshold) + "," + std::to_string(maxCount) + "]";
            return false;
        }
        if (static_cast<int64_t>(s.cx) < minCx || static_cast<int64_t>(s.cx) > maxCx ||
            static_cast<int64_t>(s.cz) < minCz || static_cast<int64_t>(s.cz) > maxCz) {
            if (reason) *reason = "候选坐标越界";
            return false;
        }
        const uint64_t packed =
            (static_cast<uint64_t>(static_cast<uint32_t>(s.cx)) << 32) |
            static_cast<uint32_t>(s.cz);
        if (!seen.insert(packed).second) {
            if (reason) *reason = "候选中心重复";
            return false;
        }
        if (i > 0) {
            const PrescanSeed& prev = seeds[i - 1];
            const bool countOrdered = s.count <= prev.count;
            const bool tieOrdered =
                (s.count != prev.count) ||
                (s.cx > prev.cx) ||
                (s.cx == prev.cx && s.cz > prev.cz);
            if (!countOrdered || !tieOrdered) {
                if (reason) *reason = "候选未按 count/cx/cz 确定性排序";
                return false;
            }
        }
    }
    return true;
}

bool loadPrescanSeedCacheChecked(const std::string& path, const std::string& key,
                                 const PrescanParams& p, int requestedTopN,
                                 const std::string& appVersion,
                                 const std::string& gameVersion,
                                 bool allowMissingMeta,
                                 std::vector<PrescanSeed>& out,
                                 std::string* reason)
{
    out.clear();
    if (reason) reason->clear();
    if (!loadPrescanSeedCache(path, key, out)) {
        if (reason) *reason = "缓存文件不存在/格式或 key 不匹配";
        return false;
    }

    PrescanCacheMeta meta;
    const bool hasMeta = readPrescanCacheMeta(path, &meta);
    if (!hasMeta && !allowMissingMeta) {
        out.clear();
        if (reason) *reason = "缓存缺少 .meta 规范信息（旧版本/来源不明）";
        return false;
    }
    if (hasMeta) {
        if (meta.specVersion != kPrescanCacheSpecVersion) {
            out.clear();
            if (reason)
                *reason = "缓存 specVersion=" + std::to_string(meta.specVersion) +
                          " != " + std::to_string(kPrescanCacheSpecVersion);
            return false;
        }
        if (meta.key != key) {
            out.clear();
            if (reason) *reason = "缓存 .meta key 不匹配";
            return false;
        }
        if (meta.appVersion != appVersion) {
            out.clear();
            if (reason) *reason = "缓存由旧程序版本生成（appVersion 不匹配）";
            return false;
        }
        if (meta.gameVersion != gameVersion) {
            out.clear();
            if (reason) *reason = "缓存与当前游戏/群系版本不匹配";
            return false;
        }
        if (meta.source != "gpu" && meta.source != "bitmap") {
            out.clear();
            if (reason)
                *reason = "缓存来源不是完整预筛（source='" + meta.source + "'）";
            return false;
        }
    }

    std::string contentReason;
    if (!validatePrescanSeedSet(out, p, requestedTopN, &contentReason)) {
        out.clear();
        if (reason) *reason = "缓存内容不符合预筛规范：" + contentReason;
        return false;
    }
    return true;
}

bool savePrescanSeedCache(const std::string& path, const std::string& key,
                          const std::vector<PrescanSeed>& seeds)
{
    if (key.empty() || seeds.empty()) return false;
    std::error_code ec;
    const std::filesystem::path fp = utf8Path(path);
    if (fp.has_parent_path()) std::filesystem::create_directories(fp.parent_path(), ec);
    std::ofstream f(fp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    const uint32_t magic = kMagic, ver = kFormatVersion;
    const uint64_t keyHash = fnv1a(key);
    const uint32_t count = static_cast<uint32_t>(seeds.size());
    f.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
    f.write(reinterpret_cast<const char*>(&ver), sizeof(ver));
    f.write(reinterpret_cast<const char*>(&keyHash), sizeof(keyHash));
    f.write(reinterpret_cast<const char*>(&count), sizeof(count));
    for (const auto& s : seeds) {
        const int32_t cx = s.cx, cz = s.cz, cnt = s.count;
        f.write(reinterpret_cast<const char*>(&cx), sizeof(cx));
        f.write(reinterpret_cast<const char*>(&cz), sizeof(cz));
        f.write(reinterpret_cast<const char*>(&cnt), sizeof(cnt));
    }
    return f.good();
}


std::string prescanCachePath(const std::string& cacheRoot, bool bedrock, int64_t seed,
                             const std::string& key)
{
    const std::string folder = bedrock ? std::string("bedrock-common")
                                       : std::string("java-") + std::to_string(seed);
    return cacheRoot + "/prescan_cache/" + folder + "/" + prescanCacheFileName(key) + ".bin";
}

std::string prescanCacheMetaPath(const std::string& cachePath)
{
    std::string p = cachePath;
    if (p.size() >= 4 && p.compare(p.size() - 4, 4, ".bin") == 0) p.resize(p.size() - 4);
    return p + ".meta";
}

bool writePrescanCacheMeta(const std::string& cachePath, const std::string& key,
                           const std::string& appVersion, const std::string& gameVersion,
                           const std::string& source,
                           int specVersion)
{
    const std::filesystem::path mp = utf8Path(prescanCacheMetaPath(cachePath));
    std::error_code ec;
    if (mp.has_parent_path()) std::filesystem::create_directories(mp.parent_path(), ec);
    std::ofstream f(mp, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << "format=3\nspecVersion=" << specVersion << "\nappVersion=" << appVersion
      << "\ngameVersion=" << gameVersion << "\nsource=" << source << "\nkey=" << key
      << "\n";
    return f.good();
}

namespace {
std::string metaValue(const std::filesystem::path& fp, const std::string& name)
{
#ifdef _WIN32
    std::FILE* f = _wfopen(fp.wstring().c_str(), L"rb");
#else
    std::FILE* f = std::fopen(fp.string().c_str(), "rb");
#endif
    if (!f) return {};
    std::string data;
    char buf[1024];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) data.append(buf, n);
    std::fclose(f);
    const std::string prefix = name + "=";
    size_t pos = 0;
    while (pos <= data.size()) {
        const size_t eol = data.find('\n', pos);
        std::string line = data.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.compare(0, prefix.size(), prefix) == 0) return line.substr(prefix.size());
        if (eol == std::string::npos) break;
        pos = eol + 1;
    }
    return {};
}
} // namespace

bool readPrescanCacheMeta(const std::string& cachePath, PrescanCacheMeta* out)
{
    if (!out) return false;
    *out = PrescanCacheMeta{};
    const std::filesystem::path mp = utf8Path(prescanCacheMetaPath(cachePath));
    std::error_code ec;
    if (!std::filesystem::exists(mp, ec)) return false;

    out->key = metaValue(mp, "key");
    out->appVersion = metaValue(mp, "appVersion");
    out->gameVersion = metaValue(mp, "gameVersion");
    out->source = metaValue(mp, "source");
    const std::string spec = metaValue(mp, "specVersion");
    if (!spec.empty()) {
        try {
            out->specVersion = std::stoi(spec);
        } catch (...) {
            out->specVersion = 0;
        }
    }
    out->present = true;
    return true;
}

int prunePrescanCache(const std::string& cacheRoot, uint64_t maxBytes)
{
    if (cacheRoot.empty() || maxBytes == 0) return 0;
    const std::filesystem::path root = utf8Path(cacheRoot + "/prescan_cache");
    std::error_code ec;
    if (!std::filesystem::exists(root, ec)) return 0;
    struct Entry { std::filesystem::path bin; std::filesystem::file_time_type time; uint64_t bytes; };
    std::vector<Entry> bins;
    std::vector<std::filesystem::path> dirs;
    uint64_t total = 0;
    for (auto it = std::filesystem::recursive_directory_iterator(root, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); ++it) {
        if (it->is_directory(ec)) {
            dirs.push_back(it->path());
        } else if (it->is_regular_file(ec) && it->path().extension() == ".bin") {
            std::error_code se;
            const uint64_t bytes = static_cast<uint64_t>(std::filesystem::file_size(it->path(), se));
            if (se) continue;
            const auto mt = std::filesystem::last_write_time(it->path(), se);
            bins.push_back({it->path(), se ? std::filesystem::file_time_type{} : mt, bytes});
            total += bytes;
        }
    }
    if (total <= maxBytes) return 0;
    std::sort(bins.begin(), bins.end(), [](const Entry& a, const Entry& b) { return a.time < b.time; });
    int removed = 0;
    for (const auto& e : bins) {
        if (total <= maxBytes) break;
        const std::filesystem::path meta = e.bin.parent_path() / (e.bin.stem().string() + ".meta");
        std::error_code re;
        std::filesystem::remove(e.bin, re);
        std::filesystem::remove(meta, re);
        total = (total > e.bytes) ? total - e.bytes : 0;
        ++removed;
    }
    std::sort(dirs.begin(), dirs.end(), [](const auto& a, const auto& b) {
        return a.string().size() > b.string().size();
    });
    for (const auto& d : dirs) {
        if (std::filesystem::is_empty(d, ec)) std::filesystem::remove(d, ec);
    }
    return removed;
}

int cleanupPrescanCache(const std::string& cacheRoot, const std::string& currentVersion)
{
    if (cacheRoot.empty()) return 0;
    const std::filesystem::path root = utf8Path(cacheRoot + "/prescan_cache");
    std::error_code ec;
    if (!std::filesystem::exists(root, ec)) return 0;
    std::vector<std::filesystem::path> bins;
    std::vector<std::filesystem::path> dirs;
    for (auto it = std::filesystem::recursive_directory_iterator(root, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); ++it) {
        if (it->is_directory(ec)) {
            dirs.push_back(it->path());
        } else if (it->is_regular_file(ec) && it->path().extension() == ".bin") {
            bins.push_back(it->path());
        }
    }
    int removed = 0;
    for (const auto& bin : bins) {
        const std::filesystem::path meta = bin.parent_path() / (bin.stem().string() + ".meta");
        const std::string app = metaValue(meta, "appVersion");
        if (app != currentVersion) {
            std::filesystem::remove(bin, ec);
            std::filesystem::remove(meta, ec);
            ++removed;
        }
    }
    std::sort(dirs.begin(), dirs.end(), [](const auto& a, const auto& b) {
        return a.string().size() > b.string().size();
    });
    for (const auto& d : dirs) {
        if (std::filesystem::is_empty(d, ec)) std::filesystem::remove(d, ec);
    }
    return removed;
}

} // namespace slime
