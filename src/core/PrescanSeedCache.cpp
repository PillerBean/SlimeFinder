#include "core/PrescanSeedCache.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>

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
    return std::string(buf);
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

} // namespace slime
