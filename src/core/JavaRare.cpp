#include "core/JavaRare.h"
#include <algorithm>
#include <thread>
#include <array>
#include <cstdint>
#include <mutex>
#include <vector>
namespace slime {
namespace {
constexpr uint64_t kMask48 = (1ULL << 48) - 1ULL;
constexpr uint64_t kMul = 0x5DEECE66DULL;
constexpr uint64_t kAdd = 0xBULL;
constexpr uint32_t kXor = 987234911u;
constexpr uint64_t kSeedXor = static_cast<uint64_t>(kXor) ^ kMul;
constexpr uint32_t kReject = 2147483640u;

inline int32_t mul32(int32_t a, int32_t b) noexcept
{
    return static_cast<int32_t>(static_cast<uint32_t>(a) * static_cast<uint32_t>(b));
}
inline uint64_t termX(int32_t x) noexcept
{
    const int32_t t1 = mul32(mul32(x, x), 4987142);
    const int32_t t2 = mul32(x, 5947611);
    return static_cast<uint64_t>(static_cast<int64_t>(t1)) +
           static_cast<uint64_t>(static_cast<int64_t>(t2));
}
inline uint64_t rowBase(int64_t seed, int32_t z) noexcept
{
    const int32_t zz = mul32(z, z);
    const int64_t t3 = static_cast<int64_t>(zz) * 4392871LL;
    const int32_t t4 = mul32(z, 389711);
    return static_cast<uint64_t>(seed) + static_cast<uint64_t>(t3) +
           static_cast<uint64_t>(static_cast<int64_t>(t4));
}
inline uint64_t invOdd48(uint64_t a) noexcept
{
    uint64_t inv = 1;
    for (int i = 0; i < 6; ++i) inv *= 2ULL - a * inv;
    return inv & kMask48;
}
inline uint32_t invOdd32(uint32_t a) noexcept
{
    uint32_t inv = 1;
    for (int i = 0; i < 5; ++i) inv *= 2u - a * inv;
    return inv;
}
struct Root { uint16_t entry; bool ok; };
std::array<Root, 256> makeRoots() noexcept
{
    std::array<Root, 256> r{};
    for (uint32_t x = 0; x < 256; ++x) {
        const uint8_t b = static_cast<uint8_t>(termX(static_cast<int32_t>(x)));
        const uint32_t deriv = (2u * 4987142u * x + 5947611u) & 0xFFu;
        r[b] = Root{ static_cast<uint16_t>((static_cast<uint32_t>(invOdd32(deriv)) & 0xFFu) << 8 |
                                          (x & 0xFFu)), true };
    }
    return r;
}
bool solveX(uint64_t target48, int32_t& outX) noexcept
{
    static const std::array<Root, 256> roots = makeRoots();
    const uint8_t b = static_cast<uint8_t>(target48 & 0xFFu);
    if (!roots[b].ok) return false;
    uint32_t x = roots[b].entry & 0xFFu;
    uint32_t inv = roots[b].entry >> 8;
    for (uint32_t mask : { 0xFF00u, 0xFFFF0000u }) {
        const uint32_t deriv = 2u * 4987142u * x + 5947611u;
        inv = inv * (2u - deriv * inv);
        const uint64_t diff = (target48 - termX(static_cast<int32_t>(x))) & kMask48;
        x += static_cast<uint32_t>((diff * inv) & mask);
    }
    if ((termX(static_cast<int32_t>(x)) & kMask48) != target48) return false;
    outX = static_cast<int32_t>(x);
    return true;
}

struct Targets {
    std::vector<uint64_t> byBucket; // u values sorted by high16 bucket
    std::array<uint32_t, 65537> bucket{};
    Targets()
    {
        const uint64_t minv = invOdd48(kMul);
        std::vector<std::pair<uint32_t, uint64_t>> vals;
        vals.reserve(140000);
        for (uint32_t high = 0; high < 8; ++high) {
            const uint64_t nextBase = (static_cast<uint64_t>(kReject + high) << 17);
            for (uint64_t lo = 0; lo < (1ULL << 17); ++lo) {
                const uint64_t firstNext = nextBase + lo;
                const uint64_t p = ((firstNext - kAdd) * minv) & kMask48;
                uint64_t state = firstNext;
                for (;;) {
                    const uint32_t bits = static_cast<uint32_t>(state >> 17);
                    const uint32_t val = bits % 10u;
                    if (bits - val + 9u < 0x80000000u) {
                        if (val == 0) {
                            const uint64_t u = (p ^ kSeedXor) & kMask48;
                            vals.emplace_back(static_cast<uint32_t>(u >> 32), u);
                        }
                        break;
                    }
                    state = (state * kMul + kAdd) & kMask48;
                }
            }
        }
        std::sort(vals.begin(), vals.end());
        byBucket.reserve(vals.size());
        uint32_t pos = 0;
        for (uint32_t i = 0; i < bucket.size(); ++i) {
            while (pos < vals.size() && (vals[pos].first & 0xFFFFu) < i) ++pos;
            bucket[i] = pos;
        }
        for (const auto& v : vals) byBucket.push_back(v.second);
    }
};
const Targets& targets() { static const Targets t; return t; }
} // namespace

std::vector<JavaRareHit> findJavaRareHits(int64_t worldSeed, int32_t minX, int32_t maxX,
                                          int32_t minZ, int32_t maxZ)
{
    std::vector<JavaRareHit> out;
    const Targets& t = targets();
    if (minX > maxX || minZ > maxZ) return out;
    const int64_t rows = static_cast<int64_t>(maxZ) - minZ + 1;
    // The scan is row-independent and deterministic; split large ranges across CPUs.
    // Row order is irrelevant: callers sort/filter the resulting rare hits.
    unsigned threadsWanted = std::thread::hardware_concurrency();
    if (threadsWanted == 0) threadsWanted = 4;
    const int chunks = static_cast<int>((std::min)(static_cast<int64_t>(8),
                                                  (std::max)(static_cast<int64_t>(1), rows / 65536)));
    if (rows < 65536 || chunks <= 1) {
        for (int32_t z = minZ;; ++z) {
            const uint64_t base = rowBase(worldSeed, z) & kMask48;
            const uint32_t hi = static_cast<uint32_t>(base >> 32);
            for (int d = -2; d <= 2; ++d) {
                const uint32_t b = (hi + static_cast<uint32_t>(d)) & 0xFFFFu;
                for (uint32_t i = t.bucket[b]; i < t.bucket[b + 1]; ++i) {
                    const uint64_t target = (t.byBucket[i] - base) & kMask48;
                    int32_t x = 0;
                    if (solveX(target, x) && x >= minX && x <= maxX) out.push_back({x, z});
                }
            }
            if (z == maxZ) break;
        }
        return out;
    }
    std::vector<std::vector<JavaRareHit>> parts(static_cast<size_t>(chunks));
    std::vector<std::thread> workers;
    workers.reserve(static_cast<size_t>(chunks));
    const int64_t step = rows / chunks;
    for (int c = 0; c < chunks; ++c) {
        const int64_t z0 = minZ + static_cast<int64_t>(c) * step;
        const int64_t z1 = (c + 1 == chunks) ? maxZ : (minZ + static_cast<int64_t>(c + 1) * step - 1);
        workers.emplace_back([&, c, z0, z1]() {
            auto& dst = parts[static_cast<size_t>(c)];
            for (int64_t z = z0; z <= z1; ++z) {
                const uint64_t base = rowBase(worldSeed, z) & kMask48;
                const uint32_t hi = static_cast<uint32_t>(base >> 32);
                for (int d = -2; d <= 2; ++d) {
                    const uint32_t b = (hi + static_cast<uint32_t>(d)) & 0xFFFFu;
                    for (uint32_t i = t.bucket[b]; i < t.bucket[b + 1]; ++i) {
                        const uint64_t target = (t.byBucket[i] - base) & kMask48;
                        int32_t x = 0;
                        if (solveX(target, x) && x >= minX && x <= maxX)
                            dst.push_back({x, static_cast<int32_t>(z)});
                    }
                }
            }
        });
    }
    for (auto& w : workers) w.join();
    size_t total = 0;
    for (const auto& v : parts) total += v.size();
    out.reserve(total);
    for (const auto& v : parts) out.insert(out.end(), v.begin(), v.end());
    return out;
}
} // namespace slime
