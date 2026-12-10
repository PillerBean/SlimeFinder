#include "cache/CachePack.h"
#include "cache/CacheStore.h"

#include "core/CacheManager.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

int main()
{
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "slime_cache_store_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "local", ec);
    fs::create_directories(root / "downloaded", ec);

    constexpr int kSide = 1024;
    const size_t chunks = static_cast<size_t>(kSide) * kSide;
    std::vector<uint8_t> bits((chunks + 7) / 8, 0);
    std::mt19937 rng(7);
    for (size_t i = 0; i < bits.size(); ++i) {
        uint8_t v = 0;
        for (int b = 0; b < 8; ++b) {
            if (rng() % 10 == 0) v |= static_cast<uint8_t>(1u << b);
        }
        bits[i] = v;
    }
    const slime::cache::PackRect rect{ 0, kSide - 1, 0, kSide - 1 };
    const slime::cache::PackRect downloadedRect{ 4096, 5119, 0, 1023 };
    const auto localPath = root / "local" / "pack-000001.slmz";
    const auto downloadedPath = root / "downloaded" / "pack-000002.slmz";
    std::string err;
    if (!slime::cache::writePack(localPath, rect, bits.data(), bits.size(), &err) ||
        !slime::cache::writePack(downloadedPath, downloadedRect, bits.data(), bits.size(), &err)) {
        std::printf("write pack failed: %s\n", err.c_str());
        return 1;
    }

    slime::cache::CacheStore store(root);
    if (!store.load(&err, true)) {
        std::printf("store load failed: %s\n", err.c_str());
        return 1;
    }
    // v3.12.3：load 会扫描未索引的 local/downloaded 文件，两个 pack 应自动入索引。
    if (store.packs().size() != 2) {
        std::printf("unindexed scan mismatch size=%zu\n", store.packs().size());
        return 1;
    }

    slime::cache::CacheStore reopened(root);
    if (!reopened.load(&err, true)) {
        std::printf("reload failed: %s\n", err.c_str());
        return 1;
    }
    if (reopened.packs().size() != 2 || reopened.totalCompressedBytes() <= 0) {
        std::printf("store index mismatch size=%zu bytes=%lld\n", reopened.packs().size(),
                    static_cast<long long>(reopened.totalCompressedBytes()));
        return 1;
    }
    if (!reopened.findContaining(100, 100) || reopened.findContaining(kSide + 1, 0)) {
        std::printf("findContaining mismatch\n");
        return 1;
    }
    if (!reopened.removePack("downloaded/pack-000002.slmz", &err) || reopened.packs().size() != 1) {
        std::printf("remove downloaded failed: %s\n", err.c_str());
        return 1;
    }
    reopened.load(&err, true);
    if (reopened.packs().size() != 1) {
        std::printf("index persistence mismatch\n");
        return 1;
    }
    slime::CacheManager cm;
    if (!reopened.fillCacheManager(cm, &err)) {
        std::printf("fillCacheManager failed: %s\n", err.c_str());
        return 1;
    }
    if (!cm.covers(slime::Rect{ 0, kSide - 1, 0, kSide - 1 })) {
        std::printf("CacheManager coverage mismatch\n");
        return 1;
    }
    // CacheManager -> v3 local packs
    slime::CacheManager srcCm;
    slime::Rect srcRect{ 0, 2047, 0, 2047 };
    std::vector<std::pair<int, int>> srcSlime;
    for (int z = 0; z < 2048; ++z) {
        for (int x = 0; x < 2048; ++x) {
            if ((x + z) % 10 == 0) srcSlime.emplace_back(x, z);
        }
    }
    srcCm.mergeRaw({ srcRect }, srcSlime);
    // v3.17.2: incremental band persistence used by cache builds.
    {
        const auto root3 = fs::temp_directory_path() / "slime_cache_store_test3";
        fs::remove_all(root3, ec);
        slime::cache::CacheStore bandStore(root3);
        std::string berr;
        const slime::Rect bandA{ 0, 2047, 0, 1023 };
        const slime::Rect bandB{ 0, 2047, 1024, 2047 };
        if (!bandStore.load(&berr, true) ||
            !bandStore.appendBandFromCacheManager(srcCm, bandA, &berr) ||
            !bandStore.appendBandFromCacheManager(srcCm, bandB, &berr)) {
            std::printf("appendBandFromCacheManager failed: %s\n", berr.c_str());
            return 1;
        }
        slime::cache::CacheStore bandReload(root3);
        slime::CacheManager bandCm;
        if (!bandReload.load(&berr, true) || !bandReload.fillCacheManager(bandCm, &berr) ||
            !bandCm.covers(slime::Rect{ 0, 2047, 0, 2047 })) {
            std::printf("incremental band reload failed: %s\n", berr.c_str());
            return 1;
        }
        for (int z = 0; z < 2048; z += 257) {
            for (int x = 0; x < 2048; x += 131) {
                if (bandCm.lookup(x, z) != srcCm.lookup(x, z)) {
                    std::printf("incremental band bitmap mismatch at %d,%d\n", x, z);
                    return 1;
                }
            }
        }
    }

    // v3.17.2: realistic full-width band (262145 x 1024) used by world builds.
    {
        constexpr int64_t kWide = 262145;
        constexpr int64_t kRows = 1024;
        constexpr int64_t kWpr = (kWide + 63) / 64;
        std::vector<uint64_t> wideWords(static_cast<size_t>(kWpr * kRows), 0);
        for (size_t i = 0; i < wideWords.size(); ++i) {
            wideWords[i] = (static_cast<uint64_t>(i) * 0x9E3779B97F4A7C15ULL) ^
                           (static_cast<uint64_t>(i) >> 7);
        }
        slime::CacheManager wideCm;
        const slime::Rect wideBand{ -131072, 131072, 0, 1023 };
        if (!wideCm.addPackedWords(wideBand, wideWords.data(), wideWords.size())) {
            std::printf("wide band addPackedWords failed\n");
            return 1;
        }
        const auto wideRoot = fs::temp_directory_path() / "slime_cache_store_test_wide";
        fs::remove_all(wideRoot, ec);
        slime::cache::CacheStore wideStore(wideRoot);
        const auto tw0 = std::chrono::steady_clock::now();
        if (!wideStore.load(&err, true) ||
            !wideStore.appendBandFromCacheManager(wideCm, wideBand, &err)) {
            std::printf("wide band append failed: %s\n", err.c_str());
            return 1;
        }
        const double wideMs = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - tw0).count();
        slime::cache::CacheStore wideReload(wideRoot);
        slime::CacheManager wideCheck;
        if (!wideReload.load(&err, true) || !wideReload.fillCacheManager(wideCheck, &err) ||
            !wideCheck.covers(wideBand)) {
            std::printf("wide band reload failed: %s\n", err.c_str());
            return 1;
        }
        for (int64_t z = 0; z < kRows; z += 337) {
            for (int64_t x = -131072; x <= 131072; x += 8191) {
                if (wideCheck.lookup(static_cast<int>(x), static_cast<int>(z)) !=
                    wideCm.lookup(static_cast<int>(x), static_cast<int>(z))) {
                    std::printf("wide band mismatch at %lld,%lld\n",
                                static_cast<long long>(x), static_cast<long long>(z));
                    return 1;
                }
            }
        }
        std::printf("wide band incremental save: %.1f ms, packs=%zu\n", wideMs,
                    wideReload.packs().size());
    }

    const auto root2 = fs::temp_directory_path() / "slime_cache_store_test2";
    fs::remove_all(root2, ec);
    slime::cache::CacheStore outStore(root2);
    if (!outStore.load(&err, true) || !outStore.writeFromCacheManager(srcCm, &err)) {
        std::printf("writeFromCacheManager failed: %s\n", err.c_str());
        return 1;
    }
    slime::cache::CacheStore reloadStore(root2);
    if (!reloadStore.load(&err, true) || reloadStore.packs().empty()) {
        std::printf("reload written store failed: %s\n", err.c_str());
        return 1;
    }
    slime::CacheManager checkCm;
    if (!reloadStore.fillCacheManager(checkCm, &err)) {
        std::printf("written pack fill failed: %s\n", err.c_str());
        return 1;
    }
    if (!checkCm.covers(srcRect) ||
        checkCm.lookup(0, 0) != 1 || checkCm.lookup(1, 0) != 0 ||
        checkCm.lookup(2040, 2040) != 1 || checkCm.lookup(2041, 2040) != 0) {
        std::printf("written pack bitmap mismatch\n");
        return 1;
    }
    const size_t beforeReplace = reloadStore.packs().size();
    int saveProgressCalls = 0;
    int64_t lastSaveDone = -1;
    if (!reloadStore.replaceLocalFromCacheManager(
            srcCm, &err,
            [&](int64_t done, int64_t) {
                ++saveProgressCalls;
                lastSaveDone = done;
            }) ||
        reloadStore.packs().size() != beforeReplace) {
        std::printf("replaceLocalFromCacheManager failed: %s\n", err.c_str());
        return 1;
    }
    if (saveProgressCalls <= 0 || lastSaveDone < 0) {
        std::printf("replaceLocalFromCacheManager progress callback not called\n");
        return 1;
    }
    // v3.12.3：同范围副本去重 + 手动放入 local 的包自动扫描入索引
    fs::create_directories(root / "local", ec);
    const auto duplicatePath = root / "local" / "pack-duplicate.slmz";
    fs::copy_file(localPath, duplicatePath, ec);
    const slime::cache::PackRect orphanRect{ 8192, 9215, 0, 1023 };
    const auto orphanPath = root / "local" / "pack-orphan.slmz";
    if (!slime::cache::writePack(orphanPath, orphanRect, bits.data(), bits.size(), &err)) {
        std::printf("write orphan failed: %s\n", err.c_str());
        return 1;
    }
    slime::cache::CacheStore dedupStore(root);
    if (!dedupStore.load(&err, true) || dedupStore.packs().size() != 2) {
        std::printf("dedup/scan mismatch size=%zu err=%s\n", dedupStore.packs().size(), err.c_str());
        return 1;
    }
    bool sawOrphan = false;
    for (const auto& pe : dedupStore.packs()) {
        if (pe.rect.minX == orphanRect.minX && pe.rect.minZ == orphanRect.minZ) sawOrphan = true;
    }
    if (!sawOrphan) {
        std::printf("orphan scan missing\n");
        return 1;
    }
    fs::remove_all(root2, ec);
    fs::remove_all(root, ec);
    std::printf("cache store test OK\n");
    return 0;
}
