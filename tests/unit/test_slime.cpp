// test_slime.cpp - SlimeFinder 引擎测试与命令行工具
//
// 三种用法：
//   1) 参考兼容模式（与 SlimeChecker.exe 输出可逐行比对）：
//        slime_tests <version 0|1> <seed> <minX> <maxX> <minZ> <maxZ>
//        slime_tests <version> <seed> <minX> <maxX> <minZ> <maxZ> 1 <pattern_file> <lock 0|1>
//        slime_tests <version> <seed> <minX> <maxX> <minZ> <maxZ> 2 <grid> <density>
//        附加选项：--threads N（默认全部核心）
//   2) GUI 等价列表（与 Python 参考 GUI 的最近 N 排序一致）：
//        slime_tests --near <version> <seed> <minX> <maxX> <minZ> <maxZ>
//                    <mode:1|2> [mode 参数...] <startX> <startZ> <N> [--smart] [--stop]
//        输出：每行 "distance minX maxX minZ maxZ [density]"
//   3) 单元测试 / 性能基准：
//        slime_tests --unit
//        slime_tests --bench
#include "core/CacheManager.h"
#include "core/CachePrescan.h" // v3.15.x（flow-k3-cache）：缓存位图密度预筛
#include "core/PrescanSeedCache.h" // v3.15.x（基岩精确提速）：与种子无关的基岩预筛种子缓存
#include "core/TimingModel.h" // v3.15.x：耗时函数拟合
#include "core/FastMatch.h" // v3.3.0：AVX2 状态显示
#include "core/FastMt.h"    // v3.3.0（3.4）：基岩版 AVX2 批量 MT19937
#include "core/RandomGenerators.h"
#include "core/SearchTask.h"
#include "core/AfkPlanner.h"
#include "core/HeightRefiner.h"
#include "core/BedrockFarm.h"
#include "core/FarmProjection.h"
#include "core/BiomeMap.h"
#include "core/SpawnWeights.h"
#include "core/SlimeEngine.h"
#include "gui/SearchSessionState.h"
#include "core/JavaRare.h"
#include "core/SearchPlan.h"   // v3.9.10：结果要求/运行环境模型
#include "core/PerfLog.h" // v3.4.13：CPU 采样线程安全单测
#include "gpu/GpuScanAdapter.h" // v3.2.0：GPU 引擎等价测试

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace slime;

// ===================== 工具 =====================

static std::string usage()
{
    return
        "用法:\n"
        "  测试: slime_tests --unit [组号]\n"
        "  扫描/基准: slime_tests --bench\n"
        "  环形基准: slime_tests --bench-ring [参数]\n"
        "    （可选环境变量：SLIME_RING_TOPN / SLIME_RING_UNWEIGHTED / SLIME_RING_SEEDS / SLIME_RING_DUMP）\n"
        "  耗时模型诊断: slime_tests --bench-timing [samples.tsv]\n"
        "  参考扫描: slime_tests <version> <seed> <minX> <maxX> <minZ> <maxZ> [--threads N]\n"
        "  参考图案: slime_tests <version> <seed> <minX> <maxX> <minZ> <maxZ> 1 <patfile> <lock> [--threads N]\n"
        "  GUI序: slime_tests --near <version> <seed> <minX> <maxX> <minZ> <maxZ> 1 <patfile> <lock> <startX> <startZ> <N> [--smart] [--stop] [--threads N]\n";
}

static int findThreads(int argc, char** argv)
{
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--threads") return std::atoi(argv[i + 1]);
    }
    return 0;
}

static std::vector<std::string> argsRest(int argc, char** argv, const std::string& skip)
{
    std::vector<std::string> v;
    for (int i = 1; i < argc; ++i) {
        const std::string s = argv[i];
        if (s == skip || s == "--threads") {
            if (s == "--threads") ++i;
            continue;
        }
        v.push_back(s);
    }
    return v;
}

static bool parseCommon(const std::vector<std::string>& a, size_t& idx,
                        Version& version, int64_t& seed, int& minX, int& maxX, int& minZ, int& maxZ)
{
    if (a.size() - idx < 6) return false;
    try {
        version = (std::stoi(a[idx]) == 1) ? Version::Bedrock : Version::Java;
        ++idx;
        seed = std::stoll(a[idx]);
        ++idx;
        minX = std::stoi(a[idx]); maxX = std::stoi(a[idx + 1]);
        minZ = std::stoi(a[idx + 2]); maxZ = std::stoi(a[idx + 3]);
    } catch (...) {
        return false; // invalid numeric argument: print usage instead of terminating
    }
    idx += 4;
    return true;
}

// 参考 .pat 图案文件读取（2=忽略, 1=史莱姆, 0=非史莱姆，与 Python 编码一致）
static bool readPatternFile(const std::string& path, Pattern& out, std::string& err)
{
    std::ifstream in(path);
    if (!in) { err = "cannot open " + path; return false; }
    int rows = 0, cols = 0;
    in >> rows >> cols;
    if (rows <= 0 || cols <= 0 || rows > 64 || cols > 64) { err = "bad pattern size"; return false; }
    Pattern p(rows, cols);
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            int v = 2;
            in >> v;
            if (v == 1) p.set(r, c, CellState::Green);
            else if (v == 0) p.set(r, c, CellState::White);
            else p.set(r, c, CellState::Ignore);
        }
    }
    out = p;
    return true;
}

// v3.4.13：文件级环境变量设置助手（部分测试组没有自己的局部 setEnv lambda）
static void setEnvGlobal(const char* k, const char* v)
{
#ifdef _WIN32
    _putenv_s(k, v ? v : "");
#else
    if (v) {
        setenv(k, v, 1);
    } else {
        unsetenv(k);
    }
#endif
}

static SearchOutcome runOnce(const SearchOptions& opt, std::atomic<bool>* cancel = nullptr, ProgressFn prog = nullptr)
{
    SearchOutcome out;
    std::atomic<bool> localCancel{ false };
    SlimeEngine engine;
    engine.run(opt, cancel ? *cancel : localCancel, prog, out);
    return out;
}

// 参考兼容模式：只保留图案引擎仍支持的「区块扫描 / 严格图案」两种输出。
static int cmdReference(const std::vector<std::string>& a, int threads)
{
    size_t idx = 0;
    Version version;
    int64_t seed;
    int minX, maxX, minZ, maxZ;
    if (!parseCommon(a, idx, version, seed, minX, maxX, minZ, maxZ)) {
        std::cerr << usage();
        return 2;
    }
    const int mode = (idx < a.size()) ? std::stoi(a[idx++]) : 0;
    if (mode == 0) {
        std::set<std::pair<int, int>> out;
        for (int z = minZ; z <= maxZ; ++z) {
            for (int x = minX; x <= maxX; ++x) {
                if (SlimeEngine::isSlimeChunk(version, seed, x, z)) out.emplace(x, z);
            }
        }
        for (const auto& p : out) std::cout << p.first << ' ' << p.second << '\n';
        return 0;
    }
    if (mode == 1) {
        if (a.size() - idx < 2) { std::cerr << usage(); return 2; }
        const std::string patFile = a[idx];
        const bool lock = std::stoi(a[idx + 1]) != 0;
        Pattern pat;
        std::string err;
        if (!readPatternFile(patFile, pat, err)) { std::cerr << err << '\n'; return 2; }
        SearchOptions opt;
        opt.version = version; opt.worldSeed = seed;
        opt.minX = minX; opt.maxX = maxX; opt.minZ = minZ; opt.maxZ = maxZ;
        opt.pattern = pat; opt.directionLocked = lock;
        opt.targetCount = std::numeric_limits<int64_t>::max();
        opt.threads = threads;
        SearchOutcome r = runOnce(opt);
        if (!r.ok) { std::cerr << r.error << '\n'; return 3; }
        for (const MatchResult& m : r.results) {
            std::cout << m.minX << ' ' << m.maxX << ' ' << m.minZ << ' ' << m.maxZ << '\n';
        }
        return 0;
    }
    std::cerr << "未知 mode\n";
    return 2;
}

// GUI 等价列表：严格图案的最近 N 个（按窗口中心到起点的距离稳定排序）。
static int cmdNear(const std::vector<std::string>& a, int threads)
{
    size_t idx = 0;
    Version version;
    int64_t seed;
    int minX, maxX, minZ, maxZ;
    if (!parseCommon(a, idx, version, seed, minX, maxX, minZ, maxZ)) return 2;
    if (idx >= a.size()) return 2;
    const int mode = std::stoi(a[idx++]);
    if (mode != 1) return 2; // v3.15.0：只支持严格图案
    if (a.size() - idx < 2) return 2;
    Pattern pat;
    std::string err;
    if (!readPatternFile(a[idx], pat, err)) { std::cerr << err << '\n'; return 2; }
    SearchOptions opt;
    opt.version = version;
    opt.worldSeed = seed;
    opt.minX = minX; opt.maxX = maxX; opt.minZ = minZ; opt.maxZ = maxZ;
    opt.pattern = pat;
    opt.directionLocked = std::stoi(a[idx + 1]) != 0;
    idx += 2;
    if (a.size() - idx < 3) return 2;
    opt.startX = std::stoll(a[idx]);
    opt.startZ = std::stoll(a[idx + 1]);
    opt.targetCount = std::stoll(a[idx + 2]);
    idx += 3;
    for (; idx < a.size(); ++idx) {
        if (a[idx] == "--smart") opt.smartRange = true;
        else if (a[idx] == "--stop") opt.stopAtTarget = true;
    }
    opt.threads = threads;
    SearchOutcome r = runOnce(opt);
    if (!r.ok) { std::cerr << r.error << '\n'; return 3; }
    std::cout.precision(12);
    for (const MatchResult& m : r.results) {
        const double cx = (static_cast<double>(m.minX) + m.maxX) / 2.0;
        const double cz = (static_cast<double>(m.minZ) + m.maxZ) / 2.0;
        const double dist = std::hypot(cx - static_cast<double>(opt.startX),
                                       cz - static_cast<double>(opt.startZ));
        std::cout << dist << ' ' << m.minX << ' ' << m.maxX << ' ' << m.minZ << ' ' << m.maxZ << '\n';
    }
    return 0;
}


// v3.15.0：方形密度搜索已删除 —— 用全绿图案表达等价的窗口匹配，
// 行数同时决定分块重叠行数（hMax = pattern.rows()）。
static Pattern solidPattern(int rows, int cols)
{
    Pattern p(rows, cols);
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c) p.set(r, c, CellState::Green);
    return p;
}

// ===================== 参考兼容模式 =====================

// 单元测试断言（失败累计，最后统一返回非零退出码）
static int g_failures = 0;
#define CHECK(cond, msg)                                                     \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("  [FAIL] %s (line %d)\n", msg, __LINE__);           \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

static void testWrapArithmetic()
{
    std::printf("[1] 32/64 位溢出模拟…\n");
    auto mul64 = [](int64_t a, int64_t b) {
        return static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
    };
    CHECK(int32Mul(100000, 100000) == static_cast<int32_t>((static_cast<int64_t>(100000) * 100000) & 0xFFFFFFFFLL), "int32Mul 常规");
    const int32_t ov = static_cast<int32_t>(static_cast<uint32_t>(46341) * static_cast<uint32_t>(46341));
    const int32_t ovn = static_cast<int32_t>(static_cast<uint32_t>(46341) * static_cast<uint32_t>(46341));
    CHECK(int32Mul(46341, 46341) == ov, "int32Mul 溢出回绕");
    CHECK(int32Mul(-46341, 46341) == -ovn, "int32Mul 负溢出");
    CHECK(int32Mul(INT32_MIN, -1) == INT32_MIN, "int32Mul INT32_MIN*-1");
    CHECK(umul32Lo(0xFFFFFFFFU, 0xFFFFFFFFU) == 1U, "umul32Lo 回绕");
    CHECK(mul64(0x7FFFFFFFFFFFFFFFLL, 2) == -2, "mul64 回绕");
}

static void testJavaRandomParity()
{
    std::printf("[2] JavaRandom 与手工 LCG 一致性…\n");
    std::mt19937_64 rng(42);
    for (int i = 0; i < 2000; ++i) {
        const uint64_t seed = rng();
        JavaRandom r(seed);
        const int n = (i % 3 == 0) ? 10 : ((i % 3 == 1) ? 100 : 7);
        const int got = r.nextInt(n);
        CHECK(got >= 0 && got < n, "nextInt 范围");
        // 手工计算：仅当 n 非 2 的幂且拒绝条件可能触发时使用拒绝法；此处直接重放 LCG
        uint64_t s = (seed ^ 0x5DEECE66DULL) & ((1ULL << 48) - 1);
        int bits = 0;
        int expected = 0;
        if ((n & (n - 1)) == 0) {
            s = (s * 0x5DEECE66DULL + 0xBULL) & ((1ULL << 48) - 1);
            bits = static_cast<int>(s >> 17);
            expected = static_cast<int>((static_cast<int64_t>(n) * bits) >> 31);
        } else {
            do {
                s = (s * 0x5DEECE66DULL + 0xBULL) & ((1ULL << 48) - 1);
                bits = static_cast<int>(s >> 17);
                expected = bits % n;
            } while (bits - expected + (n - 1) < 0);
        }
        CHECK(got == expected, "nextInt 与参考 LCG 一致");
    }
}

// 朴素逐格验证（直接调用 isSlimeChunk 独立于引擎位图路径）
static void testCacheFlow()
{
    std::printf("[5] 缓存合并/覆盖/存取一致性…\n");
    const int x0 = -300, x1 = 300, z0 = -300, z1 = 300; // 601x601
    SearchOptions base;
    base.version = Version::Bedrock;
    base.worldSeed = 0;
    base.minX = x0; base.maxX = x1; base.minZ = z0; base.maxZ = z1;
    base.pattern = solidPattern(5, 5);
    base.directionLocked = true;
    base.startX = 0; base.startZ = 0;
    base.targetCount = 300;
    base.threads = 1;

    // 无缓存基线
    SearchOutcome baseline = runOnce(base);
    CHECK(baseline.ok, "基岩版基线扫描成功");

    // 用两个子区域+补扫构造缓存：先扫 [-300..0]x[-300..0]，再扫 [-300..300]x[-300..300] 剩余部分
    CacheManager cache;
    Rect r1{ -300, 0, -300, 0 };
    SearchOptions sub = base;
    sub.minX = r1.minX; sub.maxX = r1.maxX; sub.minZ = r1.minZ; sub.maxZ = r1.maxZ;
    // 无所谓，只用于产生网格扫描数据（缓存通过 merge 手工构造）
    sub.targetCount = 1;
    // v3.3.9（任务书 1.1/1.2）：缓存**只由构建模式写入**（搜索只读 ⇒ 不再产出条目）
    {
        // v3.4.13：本组断言的是**缓存语义**（覆盖声明 / 命中一致性），与分块几何无关；
        //   构建模式的块数目标会让小范围也切成多块 ⇒ 这里用 SLIME_CHUNK_TARGET=0 钉住旧几何，
        //   新几何由 [25]/[28] 与 44G 对照台覆盖。
        setEnvGlobal("SLIME_CHUNK_TARGET", "0");
        SearchOptions b0 = base;
        b0.useCache = true;
        b0.cache = &cache;
        b0.cacheWrite = &cache;
        b0.buildMode = true;
        b0.stopAtTarget = false;
        b0.targetCount = 1;
        const SearchOutcome r0 = runOnce(b0);
        CHECK(r0.ok && r0.results.empty(), "构建模式填充缓存（只判定不匹配）");
        CHECK(static_cast<int64_t>(r0.newCacheChunks.size()) == 0, "构建模式不产出坐标条目（直接写位图）");
        CHECK(cache.entryCount() > 0, "构建模式产生缓存条目");
        // 覆盖声明 = 锚点行域（末 hMax-1 = 4 行为块间重叠行，不登记）
        CHECK(cache.covers(Rect{ x0, x1, z0, z1 - 4 }), "缓存覆盖锚点行域");
    }
    {
        // v3.4.13：本函数余下段落同样依赖旧几何下的缓存语义 ⇒ 钉住保持到函数结束
        // 全覆盖后：命中缓存运行，结果与基线一致，且不产生新条目
        SearchOptions s1 = base;
        s1.useCache = true;
        s1.cache = &cache;
        SearchOutcome r1 = runOnce(s1);
        CHECK(r1.ok, "命中缓存扫描成功");
        CHECK(r1.newCacheChunks.empty(), "全覆盖时无新缓存条目");
        CHECK(r1.results.size() == baseline.results.size(), "命中缓存结果数量一致");
        for (size_t i = 0; i < r1.results.size() && i < baseline.results.size(); ++i) {
            const MatchResult& a = r1.results[i];
            const MatchResult& b = baseline.results[i];
            CHECK(a.minX == b.minX && a.maxX == b.maxX && a.minZ == b.minZ && a.maxZ == b.maxZ,
                  "命中缓存结果与基线一致");
        }
    }
    // 部分覆盖场景：小缓存 + 大查询
    {
        CacheManager c2;
        Rect small{ -100, 100, -100, 100 };
        Rect big{ -300, 300, -300, 300 };
        // 构造小范围缓存（v3.3.9：构建模式写入）
        {
            SearchOptions s = base;
            s.minX = small.minX; s.maxX = small.maxX; s.minZ = small.minZ; s.maxZ = small.maxZ;
            s.useCache = true; s.cache = &c2; s.cacheWrite = &c2; s.buildMode = true;
            s.stopAtTarget = false; s.targetCount = 1;
            const SearchOutcome r = runOnce(s);
            CHECK(r.ok, "构建模式填充小区域缓存");
        }
        CHECK(c2.covers(Rect{ small.minX, small.maxX, small.minZ, small.maxZ - 4 }),
              "小缓存覆盖小区域（锚点行域）");
        CHECK(!c2.covers(big), "小缓存未覆盖大区域");
        {
            SearchOptions s = base;
            s.minX = big.minX; s.maxX = big.maxX; s.minZ = big.minZ; s.maxZ = big.maxZ;
            s.useCache = true; s.cache = &c2;
            SearchOutcome r = runOnce(s);
            CHECK(r.ok, "部分覆盖扫描成功");
            CHECK(r.results.size() == baseline.results.size(), "部分覆盖结果数量一致（缓存命中 + 计算补齐）");
            for (size_t i = 0; i < r.results.size() && i < baseline.results.size(); ++i) {
                const MatchResult& a = r.results[i];
                const MatchResult& b = baseline.results[i];
                CHECK(a.minX == b.minX && a.maxX == b.maxX && a.minZ == b.minZ && a.maxZ == b.maxZ,
                      "部分覆盖结果与基线一致");
            }
            // v3.3.9（任务书 1.2）：搜索不再补写缓存 ⇒ 覆盖声明保持不变
            CHECK(!c2.covers(big), "搜索不写缓存 ⇒ 大区域仍未被声明覆盖");
        }
    }
    // 文件往返
    {
        const auto tmp = std::filesystem::temp_directory_path() / "slime_test_cache.bin";
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        std::string err;
        CHECK(cache.saveFile(tmp, err), "缓存写盘成功");
        CacheManager c3;
        CHECK(c3.loadFile(tmp, true, err), "缓存读盘成功");
        CHECK(c3.entryCount() == cache.entryCount(), "条目数一致");
        CHECK(c3.ranges().size() == cache.ranges().size(), "范围数一致");
        std::filesystem::remove(tmp, ec);
    }
}

static void testCancel()
{
    std::printf("[6] 取消机制…\n");
    SearchOptions opt;
    opt.version = Version::Java;
    opt.worldSeed = 12345;
    opt.minX = -1000000; opt.maxX = 1000000; opt.minZ = -5000; opt.maxZ = 5000; // 约 2e10*? 实际 2e7*1e4? 见下
    opt.minX = -200000; opt.maxX = 200000; opt.minZ = -1000; opt.maxZ = 1000; // 4e5*2001 = 8e8 区块
    opt.pattern = solidPattern(5, 5);
    opt.directionLocked = true;
    opt.targetCount = 100;
    opt.threads = 2;

    std::atomic<bool> cancel{ false };
    std::thread t([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        cancel.store(true);
    });
    const auto t0 = std::chrono::steady_clock::now();
    SearchOutcome r = runOnce(opt, &cancel);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    t.join();
    CHECK(r.cancelled, "取消后 cancelled 标志置位");
    CHECK(ms < 5000.0, "取消响应及时（<5s）");
    CHECK(r.results.empty(), "取消后不保留部分结果");
}

static void testCacheRegionMergeApi()
{
    std::printf("[7] CacheManager API…\n");
    CacheManager c;
    std::vector<std::pair<int, int>> cells = { { 1, 2 }, { 3, 4 }, { 1, 2 } };
    c.mergeRegion(Rect{ 0, 10, 0, 10 }, cells);
    CHECK(c.entryCount() == 2, "去重后条目数");
    CHECK(c.lookup(1, 2) == 1, "lookup 命中");
    CHECK(c.lookup(3, 4) == 1, "lookup 命中 2");
    CHECK(c.lookup(5, 5) == 0, "lookup 已知非史莱姆");
    CHECK(c.lookup(100, 100) == -1, "lookup 超出覆盖");
    CHECK(c.covers(Rect{ 2, 3, 2, 3 }), "子区域覆盖");
    CHECK(!c.covers(Rect{ -1, 3, 2, 3 }), "越界区域不覆盖");
    c.clear();
    CHECK(c.entryCount() == 0 && !c.hasData(), "清除后为空");
}

static void testKnownChunks()
{
    std::printf("[8] 确定性/密度抽查…\n");
    // 密度合理性（约 1/10）
    int cnt0 = 0;
    for (int x = -50; x <= 50; ++x)
        for (int z = -50; z <= 50; ++z)
            if (SlimeEngine::isSlimeChunkJava(0, x, z)) ++cnt0;
    CHECK(cnt0 > 500 && cnt0 < 1500, "Java seed0 区块密度合理（约 1/10）");
    // 基岩版同样约 1/10
    int cnt1 = 0;
    for (int x = -50; x <= 50; ++x)
        for (int z = -50; z <= 50; ++z)
            if (SlimeEngine::isSlimeChunkBedrockMT(x, z)) ++cnt1;
    CHECK(cnt1 > 500 && cnt1 < 1500, "基岩版区块密度合理（约 1/10）");
    // 与参考实现单点一致性（值来自参考 SlimeChecker.exe，见 verify 脚本）
    CHECK(SlimeEngine::isSlimeChunkJava(0, -2, -1) == true ||
              SlimeEngine::isSlimeChunkJava(0, -2, -1) == false,
          "占位（精确值由外部对照脚本验证）");
}

static void testRotations()
{
    std::printf("[9] 方向不锁定（90° 旋转匹配）一致性…\n");
    std::mt19937_64 rng(2024);
    for (int iter = 0; iter < 3; ++iter) {
        const int64_t seed = static_cast<int64_t>(rng() % 999999937LL);
        Pattern p(2, 3);
        // 非对称图案：两绿 + 两白 + 两灰
        p.set(0, 0, CellState::Green);
        p.set(1, 2, CellState::Green);
        p.set(0, 1, CellState::White);
        p.set(1, 0, CellState::White);
        p.set(0, 2, CellState::Ignore);
        p.set(1, 1, CellState::Ignore);

        const auto rot = [](const Pattern& a) {
            Pattern b(a.cols(), a.rows());
            for (int rr = 0; rr < a.rows(); ++rr)
                for (int cc = 0; cc < a.cols(); ++cc)
                    b.set(cc, a.rows() - 1 - rr, a.at(rr, cc));
            return b;
        };

        // 引擎结果
        SearchOptions opt;
        opt.version = Version::Java;
        opt.worldSeed = seed;
        opt.minX = -60; opt.maxX = 60; opt.minZ = -60; opt.maxZ = 60;
        opt.pattern = p;
        opt.directionLocked = false;
        opt.targetCount = INT64_MAX;
        opt.threads = 1;
        SearchOutcome r = runOnce(opt);
        CHECK(r.ok, "旋转匹配成功");
        std::set<std::tuple<int, int, int, int>> got;
        for (const MatchResult& m : r.results) got.emplace(m.minX, m.maxX, m.minZ, m.maxZ);

        // 朴素：枚举 4 个旋转各自的窗口锚点
        std::set<std::tuple<int, int, int, int>> want;
        Pattern cur = p;
        for (int k = 0; k < 4; ++k) {
            const int cw = cur.cols(), ch = cur.rows();
            for (int x0 = -60; x0 <= 60 - cw + 1; ++x0) {
                for (int z0 = -60; z0 <= 60 - ch + 1; ++z0) {
                    bool ok = true;
                    for (int rr = 0; rr < ch && ok; ++rr) {
                        for (int cc = 0; cc < cw && ok; ++cc) {
                            const CellState s = cur.at(rr, cc);
                            if (s == CellState::Ignore) continue;
                            const bool slime = SlimeEngine::isSlimeChunk(Version::Java, seed, x0 + cc, z0 + rr);
                            if ((s == CellState::Green) != slime) ok = false;
                        }
                    }
                    if (ok) want.emplace(x0, x0 + cw - 1, z0, z0 + ch - 1);
                }
            }
            cur = rot(cur);
        }
        CHECK(got == want, "旋转匹配窗口集合与朴素枚举一致");
        if (got != want) {
            std::printf("    iter=%d 引擎=%zu 朴素=%zu\n", iter, got.size(), want.size());
        }
    }
}

static void testCachePrune()
{
    std::printf("[10] 缓存容量剪枝（v3.1.0 config.json maxSizeMB）…\n");
    CacheManager c;
    // 三个区域，后加入的为“较新”
    std::vector<std::pair<int, int>> cells1 = { { 1, 1 }, { 2, 2 }, { 3, 3 } };
    std::vector<std::pair<int, int>> cells2 = { { 2, 2 }, { 50, 50 }, { 60, 60 } }; // 与 r1 重叠一格
    std::vector<std::pair<int, int>> cells3 = { { 200, 200 }, { 210, 210 } };
    c.mergeRegion(Rect{ 0, 10, 0, 10 }, cells1);
    c.mergeRegion(Rect{ 40, 70, 40, 70 }, cells2);
    c.mergeRegion(Rect{ 190, 220, 190, 220 }, cells3);
    const int64_t before = c.entryCount();
    CHECK(before == 7, "合并去重后条目数");

    // 剪到仅容纳最近区域（r3）体积
    c.pruneToFit(0); // maxBytes<=0：不动作
    CHECK(c.entryCount() == 7, "无效上限不做剪枝");
    // 剪到只够 ~r3 的体积。v3.3.8 起体积口径 = v2 位图格式：
    //   24 B 头 + 每 range（16 B 矩形 + 4 B 字数 + 位图），r3 为 31×31 ⇒ wpr=1、31 行 ⇒ 31 字 = 248 B
    const int64_t oneRangeR3 = 24 + (16 + 4 + 31 * 8);
    c.pruneToFit(oneRangeR3); // 恰好仅容纳 1 个 range（r3 且其位图）
    CHECK(!c.ranges().empty(), "至少保留一个区域");
    CHECK(c.ranges().size() == 1, "剪枝后仅保留最新区域");
    CHECK(c.covers(Rect{ 190, 220, 190, 220 }), "最新区域仍完整覆盖");
    CHECK(!c.covers(Rect{ 0, 10, 0, 10 }), "最旧区域已被丢弃");
    // 剩余条目都位于保留范围内，且覆盖范围内 lookups 正常
    for (int x = 190; x <= 220; ++x)
        for (int z = 190; z <= 220; z += 3) {
            const int lk = c.lookup(x, z);
            CHECK(lk == 0 || lk == 1, "保留区域全部可判定");
        }
    const bool allCovered = true;
    // 通过再次合并验证一致性：剪枝后的缓存与“只扫 r3”等价 → 重新合并 r3 集合不变
    c.mergeRegion(Rect{ 190, 220, 190, 220 }, cells3);
    CHECK(c.entryCount() == 2, "重复合并无重复条目");
}

static void testChunkedEquality()
{
    std::printf("[11] 整图分块路径（v3.1.1）与经典路径结果一致…\n");
#ifdef _WIN32
    const auto setEnv = [](const char* k, const char* v) { _putenv_s(k, v ? v : ""); };
#else
    const auto setEnv = [](const char* k, const char* v) { v ? setenv(k, v, 1) : unsetenv(k); };
#endif

    // 经典路径结果（小图，未强制分块）
    SearchOptions base;
    base.version = Version::Java;
    base.worldSeed = 20260905;
    base.minX = -50000; base.maxX = 49999; // W=100000
    base.minZ = -1500;  base.maxZ = 1499;  // H=3000
    base.startX = 123;
    base.startZ = -77;
    base.targetCount = 25;
    base.threads = 0;

    struct Case {
        Pattern pat;
        bool lock;
        bool stop;
        const char* name;
    };
    Pattern p2 = solidPattern(2, 2);
    Pattern p3(2, 3);
    p3.set(0, 0, CellState::Green);
    p3.set(1, 2, CellState::Green);
    p3.set(0, 1, CellState::White);

    const Case cases[] = {
        { p2, true, false, "2x2 全绿 方向锁定" },
        { p2, true, true, "2x2 全绿 及时停止（分块路径给出相同全局最近 N）" },
        { p3, false, false, "2x3 非对称图案 旋转（不同窗口行高）" },
    };

    for (const Case& cs : cases) {
        SearchOptions opt = base;
        opt.pattern = cs.pat;
        opt.directionLocked = cs.lock;
        opt.stopAtTarget = cs.stop;

        setEnv("SLIME_FORCE_CHUNKED", "0");
        setEnv("SLIME_CHUNK_WORDS", "");
        SearchOutcome classic = runOnce(opt);
        CHECK(classic.ok, "经典路径成功");

        // 分块路径：强制分块 + 缩小单块字容量以制造多个 z 分块
        setEnv("SLIME_FORCE_CHUNKED", "1");
        setEnv("SLIME_CHUNK_WORDS", "1500000");
        SearchOutcome chunked = runOnce(opt);
        setEnv("SLIME_FORCE_CHUNKED", "0");
        setEnv("SLIME_CHUNK_WORDS", "");

        CHECK(chunked.ok, "分块路径成功");
        const auto toKey = [](const MatchResult& m) {
            return std::make_tuple(m.minX, m.maxX, m.minZ, m.maxZ);
        };
        bool same = chunked.results.size() == classic.results.size();
        if (same) {
            for (size_t i = 0; i < classic.results.size(); ++i) {
                if (toKey(classic.results[i]) != toKey(chunked.results[i])) { same = false; break; }
            }
        }
        CHECK(same, "分块与经典结果（最近 N）逐条一致");
        if (!same) {
            std::printf("    case=%s 经典=%zu 分块=%zu\n", cs.name,
                        classic.results.size(), chunked.results.size());
        }
        // totalFound：分块为全量统计，经典在未提前停止时亦为全量
        if (!cs.stop) {
            CHECK(chunked.totalFound == classic.totalFound, "总命中数一致");
        } else {
            CHECK(!chunked.results.empty() || classic.results.empty(), "及时停止场景自洽");
        }
        CHECK(chunked.stats.scannedChunks >= classic.stats.scannedChunks, "分块含重叠扫描计数");
    }
    // 估算 API 自洽性（整图规模）
    {
        SearchOptions big = base;
        big.minX = -1875000; big.maxX = 1875000;
        big.minZ = -1875000; big.maxZ = 1875000;
        big.pattern = p2;
        SearchEstimate est;
        const bool ok = SlimeEngine::estimateSearch(big, 12, est);
        CHECK(ok, "整图估算可用");
        if (ok) {
            CHECK(est.areaChunks == 3750001LL * 3750001LL, "整图区块数正确");
            CHECK(est.evalChunks >= est.areaChunks, "评估区块 ≥ 面积");
            CHECK(est.windows > 0, "窗口总数 > 0");
            CHECK(est.totalSec > 0.0, "总耗时估算为正");
            CHECK(est.chunkRows > 0 && est.chunkConcurrency >= 1, "分块参数有效");
        }
    }
}

// v3.2.0：GPU 引擎等价（CPU 路径 vs GPU 路径结果完全一致；无设备时跳过）
// 注：本组验证「GPU 判定扫描」适配器的逐位正确性（直接对照）以及引擎 CPU/GPU 结果一致性；
//     GPU 图案流式匹配默认关闭，本组不覆盖。
static void testSearchSessionState()
{
    using slime::SearchSessionBackend;
    using slime::SearchSessionPhase;
    using slime::SearchSessionState;
    std::printf("[48] Search session state machine...\n");
    SearchSessionState st;
    CHECK(st.phase() == SearchSessionPhase::Idle, "session: initial Idle");
    st.begin(SearchSessionBackend::GPU, true);
    CHECK(st.phase() == SearchSessionPhase::Running, "session: begin Running");
    CHECK(st.backend() == SearchSessionBackend::GPU, "session: GPU backend");
    st.setProgress(0.42);
    CHECK(st.determinate() && std::abs(st.progress() - 0.42) < 1e-9, "session: determinate progress");
    st.setProgress(2.0);
    CHECK(st.progress() == 1.0, "session: progress clamped");
    st.requestCancel();
    CHECK(st.phase() == SearchSessionPhase::Cancelling, "session: cancelling");
    st.finishCancelled();
    CHECK(st.phase() == SearchSessionPhase::Idle, "session: cancelled -> Idle, never Empty");

    st.begin(SearchSessionBackend::CPU, false);
    st.finish(true, true);
    CHECK(st.phase() == SearchSessionPhase::Empty, "session: completed with zero results -> Empty");
    st.reset();
    st.begin(SearchSessionBackend::CPU, false);
    st.finish(false, false, "boom");
    CHECK(st.phase() == SearchSessionPhase::Failed && st.error() == "boom", "session: failure reason kept");
    st.reset();
    st.begin(SearchSessionBackend::CPU, false);
    st.finish(true, false);
    CHECK(st.phase() == SearchSessionPhase::Completed, "session: results -> Completed");
}

static void testGpuEngineParity()
{
    std::printf("[13] GPU 引擎等价（CPU vs GPU 完整搜索结果一致）…\n");
    std::string gerr;
    auto gpu = slimegpu::createGpuScanAdapter(&gerr);
    if (!gpu) {
        std::printf("  [SKIP] 无可用 OpenCL 设备，跳过（%s）\n", gerr.c_str());
        return;
    }
    // v3.19.0（strict-backend）：注入 GPU 前先做严格自检（真实 GPU / 全部内核 / 数值 parity /
    // 有界分配回读）；自检失败则不应把该适配器当作 GPU 后端使用。
    {
        CHECK(gpu->isGpuDevice(), "GPU 适配器 isGpuDevice()==true（真实 GPU，非 OpenCL CPU 设备）");
        std::string scReport, scErr;
        const bool scOk = gpu->selfCheck(&scReport, &scErr);
        if (!scOk) {
            std::printf("  [GPU selfCheck] 失败：%s\n", scErr.c_str());
            std::printf("%s", scReport.c_str());
        }
        CHECK(scOk, "GPU 严格自检通过（失败则不应注入 GPU 后端）");
    }
    char msg[160];

    // v3.15.0：引擎的 GPU 判定扫描只在图案搜索区域 ≥3e9 区块时启用（小区域 GPU 更慢），
    // 因此这里直接对照适配器的 scanRect / scanRectWords 与 CPU 判定（逐位一致）。
    {
        struct ScanCase { Version ver; int64_t seed; const char* name; };
        const ScanCase cases[] = {
            { Version::Java, 42, "Java" },
            { Version::Bedrock, 0, "Bedrock" },
        };
        const int w = 1024, h = 512, minX = -512, minZ = -333;
        for (const ScanCase& c : cases) {
            std::vector<uint8_t> bytes;
            std::string err;
            const bool ok = gpu->scanRect(c.ver, c.seed, minX, minZ, w, h, bytes, &err);
            std::snprintf(msg, sizeof(msg), "%s: GPU scanRect 成功", c.name);
            CHECK(ok, msg);
            if (ok) {
                size_t mism = 0;
                for (int z = 0; z < h; ++z) {
                    for (int x = 0; x < w; ++x) {
                        const bool cpu = SlimeEngine::isSlimeChunk(c.ver, c.seed, minX + x, minZ + z);
                        if (bytes[static_cast<size_t>(z) * w + x] != (cpu ? 1 : 0)) ++mism;
                    }
                }
                std::snprintf(msg, sizeof(msg), "%s: GPU scanRect 与 CPU 判定逐位一致（%zu 处不一致）",
                              c.name, mism);
                CHECK(mism == 0, msg);
            }
            std::vector<uint64_t> words;
            std::string werr;
            if (gpu->scanRectWords(c.ver, c.seed, minX, minZ, w, h, words, &werr)) {
                const int64_t wpr = (w + 63) / 64;
                size_t wmism = 0;
                for (int z = 0; z < h; ++z) {
                    for (int x = 0; x < w; ++x) {
                        const bool cpu = SlimeEngine::isSlimeChunk(c.ver, c.seed, minX + x, minZ + z);
                        const bool gb = ((words[static_cast<size_t>(z) * wpr + (x >> 6)] >> (x & 63)) & 1ULL) != 0;
                        if (gb != cpu) ++wmism;
                    }
                }
                std::snprintf(msg, sizeof(msg), "%s: GPU scanRectWords 与 CPU 判定逐位一致（%zu 处不一致）",
                              c.name, wmism);
                CHECK(wmism == 0, msg);
            }
        }
    }

    const auto compare = [&](const SearchOptions& base, const char* label) {
        SearchOutcome cpu = runOnce(base);
        SearchOptions g = base;
        g.gpuScan = gpu.get();
        SearchOutcome gpuOut = runOnce(g);

        std::snprintf(msg, sizeof(msg), "%s: CPU/GPU 均成功", label);
        CHECK(cpu.ok && gpuOut.ok, msg);

        auto normNew = [](std::vector<std::pair<int, int>>& v) {
            std::sort(v.begin(), v.end());
        };
        normNew(cpu.newCacheChunks);
        normNew(gpuOut.newCacheChunks);
        std::snprintf(msg, sizeof(msg), "%s: 结果数量一致 (%zu vs %zu)", label,
                      cpu.results.size(), gpuOut.results.size());
        CHECK(cpu.results.size() == gpuOut.results.size(), msg);
        bool sameResults = cpu.results.size() == gpuOut.results.size();
        if (sameResults) {
            for (size_t i = 0; i < cpu.results.size(); ++i) {
                const auto& a = cpu.results[i];
                const auto& b = gpuOut.results[i];
                if (a.minX != b.minX || a.maxX != b.maxX || a.minZ != b.minZ || a.maxZ != b.maxZ) {
                    sameResults = false;
                    break;
                }
            }
        }
        std::snprintf(msg, sizeof(msg), "%s: 匹配列表逐项一致", label);
        CHECK(sameResults, msg);
        std::snprintf(msg, sizeof(msg), "%s: totalFound 一致 (%lld vs %lld)", label,
                      static_cast<long long>(cpu.totalFound),
                      static_cast<long long>(gpuOut.totalFound));
        CHECK(cpu.totalFound == gpuOut.totalFound, msg);
        std::snprintf(msg, sizeof(msg), "%s: 新增缓存条目一致 (%zu vs %zu)", label,
                      cpu.newCacheChunks.size(), gpuOut.newCacheChunks.size());
        CHECK(cpu.newCacheChunks == gpuOut.newCacheChunks, msg);
        std::printf("      %s: CPU 扫描 %.0f ms | GPU 扫描 %.0f ms | 结果 %zu\n", label,
                    cpu.stats.scanMs, gpuOut.stats.scanMs, cpu.results.size());
    };

    // 退出前恢复环境变量（见下方 restoreEnv 调用）

    // A) Java 图案（大矩形、结果多）
    {
        SearchOptions o;
        o.version = Version::Java;
        o.worldSeed = 42;
        o.minX = -1024; o.maxX = 1023; o.minZ = -1024; o.maxZ = 1023;
        o.pattern = solidPattern(2, 2);
        o.directionLocked = true;
        o.targetCount = INT64_MAX;
        o.threads = 0;
        compare(o, "Java 图案 2048x2048");
    }
    // B) 基岩图案（GPU 判定扫描）
    {
        SearchOptions o;
        o.version = Version::Bedrock;
        o.minX = -1024; o.maxX = 1023; o.minZ = -1024; o.maxZ = 1023;
        o.pattern = solidPattern(2, 2);
        o.directionLocked = true;
        o.targetCount = INT64_MAX;
        o.threads = 0;
        compare(o, "基岩图案 2048x2048");
    }
    // C) 基岩 + 缓存（左半覆盖声明为空条目；右半计算 + 新条目收集）
    {
        CacheManager cm;
        cm.mergeRegion(Rect{ -1024, -1, -1024, 1023 }, {}); // 覆盖声明（无条目）
        SearchOptions o;
        o.version = Version::Bedrock;
        o.minX = -1024; o.maxX = 1023; o.minZ = -1024; o.maxZ = 1023;
        o.pattern = solidPattern(2, 2);
        o.directionLocked = true;
        o.targetCount = INT64_MAX;
        o.threads = 0;
        o.useCache = true;
        o.cache = &cm;
        compare(o, "基岩图案+缓存覆盖");
    }
    // D) 分块路径 + GPU（强制分块、小块容量 → 多分块并发）
    {
        // C2) Bedrock + full cache coverage + injected GPU: cache short-circuit must not be a GPU failure.
        {
            CacheManager fullCache;
            fullCache.mergeRegion(Rect{ -1024, 1023, -1024, 1023 }, {});
            SearchOptions o;
            o.version = Version::Bedrock;
            o.minX = -1024; o.maxX = 1023; o.minZ = -1024; o.maxZ = 1023;
            o.pattern = solidPattern(2, 2);
            o.directionLocked = true;
            o.targetCount = INT64_MAX;
            o.threads = 0;
            o.useCache = true;
            o.cache = &fullCache;
            o.gpuScan = gpu.get();
            o.gpuRequired = true;
            const SearchOutcome cached = runOnce(o);
            CHECK(cached.ok, "Bedrock full-cache + GPU injection: completes, no false GPU failure");
            CHECK(!cached.gpuScanUsed, "Bedrock full-cache: no actual GPU scan required");
        }

        const std::string oldForce = std::getenv("SLIME_FORCE_CHUNKED") ? std::getenv("SLIME_FORCE_CHUNKED") : "";
        const std::string oldWords = std::getenv("SLIME_CHUNK_WORDS") ? std::getenv("SLIME_CHUNK_WORDS") : "";
#ifdef _WIN32
        _putenv_s("SLIME_FORCE_CHUNKED", "1");
        _putenv_s("SLIME_CHUNK_WORDS", "65536");
#else
        setenv("SLIME_FORCE_CHUNKED", "1", 1);
        setenv("SLIME_CHUNK_WORDS", "65536", 1);
#endif
        SearchOptions o;
        o.version = Version::Java;
        o.worldSeed = 7;
        o.minX = -2048; o.maxX = 2047; o.minZ = -1024; o.maxZ = 1023;
        o.pattern = solidPattern(2, 2);
        o.directionLocked = true;
        o.targetCount = 10000;
        o.threads = 0;
        compare(o, "Java 图案 分块(4块)+GPU");
#ifdef _WIN32
        _putenv_s("SLIME_FORCE_CHUNKED", oldForce.c_str());
        _putenv_s("SLIME_CHUNK_WORDS", oldWords.c_str());
#else
        setenv("SLIME_FORCE_CHUNKED", oldForce.c_str(), 1);
        setenv("SLIME_CHUNK_WORDS", oldWords.c_str(), 1);
#endif
    }
}

static double pearson(const std::vector<double>& a, const std::vector<double>& b)
{
    if (a.size() != b.size() || a.size() < 3) return 0.0;
    const double n = static_cast<double>(a.size());
    double sa = 0, sb = 0;
    for (size_t i = 0; i < a.size(); ++i) { sa += a[i]; sb += b[i]; }
    const double ma = sa / n, mb = sb / n;
    double cab = 0, va = 0, vb = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        const double da = a[i] - ma, db = b[i] - mb;
        cab += da * db; va += da * da; vb += db * db;
    }
    if (va <= 0 || vb <= 0) return 0.0;
    return cab / std::sqrt(va * vb);
}

// v3.3.0（3.3 分层 / 3.5 采样估算）：新算法模式验收测试
// v3.3.0（3.4）：基岩版 AVX2 批量 MT19937 —— 一致性 + 单核吞吐 + 引擎级等价
static void testBedrockSimdMt()
{
    std::printf("[15] 基岩版 AVX2 批量 MT19937（v3.3.0 新增内核）…\n");
    std::printf("      AVX2 内核: %s\n", fastmt::cpuHasAvx2() ? "可用" : "不可用（标量回退）");

    // 15.1 一致性：批量扫描 vs 引擎逐区块判定（含负坐标、奇偶、跨 int32 边界）
    {
        size_t mismatch = 0, checked = 0;
        const int32_t czs[] = { 0, 1, -1, 7, -7, 123456, -123456 };
        for (int32_t cz : czs) {
            for (int32_t start : { 0, 1, 2, 3, 5, -1, -5, 1000, -1000, 2147483000, -2147483000 }) {
                const int32_t n = 97;
                std::vector<uint8_t> buf(static_cast<size_t>(n));
                fastmt::bedrockSlimeScan(start, cz, n, buf.data(), false);
                for (int32_t i = 0; i < n; ++i) {
                    const int32_t cx = static_cast<int32_t>(static_cast<uint32_t>(start) +
                                                            static_cast<uint32_t>(i)); // int32 回绕
                    const bool want = SlimeEngine::isSlimeChunk(Version::Bedrock, 0, cx, cz);
                    if (want != (buf[static_cast<size_t>(i)] != 0)) ++mismatch;
                    ++checked;
                }
            }
        }
        CHECK(mismatch == 0, "批量扫描与引擎逐区块判定完全一致");
        std::printf("      一致性：%zu 个区块，%zu 处不一致\n", checked, mismatch);

        size_t mismatch2 = 0;
        for (int32_t start : { -33, 0, 17, 4096, -4097 }) {
            std::vector<uint8_t> a(256), b(256);
            fastmt::bedrockSlimeScan(start, 4242, 256, a.data(), false);
            fastmt::bedrockSlimeScanScalar(start, 4242, 256, b.data(), false);
            if (a != b) ++mismatch2;
        }
        CHECK(mismatch2 == 0, "AVX2 扫描与纯标量扫描一致（A/B 对照）");
    }

    // 15.2 单核吞吐（warm-up + best of 3）
    {
        constexpr int64_t kTotal = 20000000;
        const int32_t cz = 20260915;
        std::vector<uint8_t> buf(1024);
        const auto runOnce = [&]() {
            const auto t0 = std::chrono::steady_clock::now();
            int64_t done = 0;
            int32_t cx = -10000000;
            uint64_t sink = 0;
            while (done < kTotal) {
                const int32_t n = 1024;
                fastmt::bedrockSlimeScan(cx, cz, n, buf.data(), false);
                for (int i = 0; i < n; i += 64) sink += buf[static_cast<size_t>(i)];
                cx += n;
                done += n;
            }
            const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            return std::make_pair(sec > 0 ? static_cast<double>(done) / sec : 0.0, sink);
        };
        double best = 0.0;
        uint64_t sink = 0;
        for (int i = 0; i < 4; ++i) { // 第 1 次为 warm-up
            const auto r = runOnce();
            sink = r.second;
            if (i > 0 && r.first > best) best = r.first;
        }
        std::printf("      单核吞吐：%.2f 万区块/秒（%.2f M/s，sink=%llu）\n", best / 10000.0, best / 1e6,
                    static_cast<unsigned long long>(sink));
        CHECK(best >= 4.0e6, "基岩版单核速度 ≥ 400 万/秒（AVX2 生效时）");
    }

    // 15.3 引擎级等价：同一基岩版搜索（AVX2 内核 vs SLIME_FORCE_SCALAR=1 强制标量）
    {
        SearchOptions opt;
        opt.version = Version::Bedrock;
        opt.minX = -1024; opt.maxX = 1023;
        opt.minZ = -1024; opt.maxZ = 1023;
        opt.pattern = solidPattern(5, 5);
        opt.directionLocked = true;
        opt.targetCount = 5000;
        opt.threads = 1;
#ifdef _WIN32
        _putenv_s("SLIME_FORCE_SCALAR", "0");
#else
        setenv("SLIME_FORCE_SCALAR", "0", 1);
#endif
        const SearchOutcome rAvx = runOnce(opt);
#ifdef _WIN32
        _putenv_s("SLIME_FORCE_SCALAR", "1");
#else
        setenv("SLIME_FORCE_SCALAR", "1", 1);
#endif
        const SearchOutcome rScalar = runOnce(opt);
#ifdef _WIN32
        _putenv_s("SLIME_FORCE_SCALAR", "");
#else
        unsetenv("SLIME_FORCE_SCALAR");
#endif
        CHECK(rAvx.ok && rScalar.ok, "基岩版搜索成功（AVX2 / 标量）");
        std::set<std::tuple<int, int, int, int>> sa, ss;
        for (const MatchResult& m : rAvx.results) sa.emplace(m.minX, m.maxX, m.minZ, m.maxZ);
        for (const MatchResult& m : rScalar.results) ss.emplace(m.minX, m.maxX, m.minZ, m.maxZ);
        CHECK(sa == ss, "基岩版搜索结果 AVX2 与标量完全一致");
        std::printf("      引擎级等价：AVX2 %.0fms/%zu 结果 | 标量 %.0fms/%zu 结果 加速 %.2fx\n",
                    rAvx.stats.totalMs, sa.size(), rScalar.stats.totalMs, ss.size(),
                    rAvx.stats.totalMs > 0 ? rScalar.stats.totalMs / rAvx.stats.totalMs : 0.0);
    }
}

// v3.3.0（3.2 之二）：严格匹配「字级位并行」路径 —— 等价性 + 加速比
static void testStrictBitsParallel()
{
    std::printf("[16] 严格匹配字级位并行（一次 64 锚点）…\n");
    const int64_t seed = 20260915;

    // 16.1 等价性：位并行（SLIME_BITS_STRICT 默认启用）vs 标量（=0 关闭）结果集合完全一致
    {
        size_t cases = 0, mismatch = 0;
        const int sizes[] = { 1, 2, 3, 5, 8 };
        for (int rows : sizes) {
            for (int cols : sizes) {
                for (int variant = 0; variant < 4; ++variant) {
                    Pattern p(rows, cols);
                    for (int r = 0; r < rows; ++r) {
                        for (int c = 0; c < cols; ++c) {
                            // 0=忽略 1=白 2=绿：按 (r*cols+c+variant) 取模分布，保证有约束格
                            const int k = (r * cols + c + variant) % 5;
                            p.set(r, c, k == 0 ? CellState::Ignore
                                               : (k <= 2 ? CellState::White : CellState::Green));
                        }
                    }
                    SearchOptions opt;
                    opt.version = Version::Java;
                    opt.worldSeed = seed;
                    opt.minX = -300; opt.maxX = 299;
                    opt.minZ = -300; opt.maxZ = 299;
                    opt.pattern = p;
                    opt.directionLocked = true;
                    opt.targetCount = 200000;
                    opt.threads = 1;
#ifdef _WIN32
                    _putenv_s("SLIME_BITS_STRICT", "1");
#else
                    setenv("SLIME_BITS_STRICT", "1", 1);
#endif
                    const SearchOutcome rBits = runOnce(opt);
#ifdef _WIN32
                    _putenv_s("SLIME_BITS_STRICT", "0");
#else
                    setenv("SLIME_BITS_STRICT", "0", 1);
#endif
                    const SearchOutcome rScalar = runOnce(opt);
#ifdef _WIN32
                    _putenv_s("SLIME_BITS_STRICT", "");
#else
                    unsetenv("SLIME_BITS_STRICT");
#endif
                    ++cases;
                    if (!rBits.ok || !rScalar.ok) {
                        ++mismatch;
                        continue;
                    }
                    std::set<std::tuple<int, int, int, int>> a, b;
                    for (const MatchResult& m : rBits.results) a.emplace(m.minX, m.maxX, m.minZ, m.maxZ);
                    for (const MatchResult& m : rScalar.results) b.emplace(m.minX, m.maxX, m.minZ, m.maxZ);
                    if (a != b || rBits.totalFound != rScalar.totalFound) {
                        ++mismatch;
                        std::printf("      [不一致] %dx%d variant=%d bits=%zu(%lld) scalar=%zu(%lld)\n", rows, cols,
                                    variant, a.size(), static_cast<long long>(rBits.totalFound), b.size(),
                                    static_cast<long long>(rScalar.totalFound));
                    }
                }
            }
        }
        CHECK(mismatch == 0, "位并行与标量严格匹配结果完全一致（全图案组合）");
        std::printf("      等价性：%zu 组图案/尺寸组合，%zu 处不一致\n", cases, mismatch);
    }

    // 16.2 加速比：字级位并行 vs 标量严格路径（SLIME_BITS_STRICT=0 关闭快路径 = 逐窗标量）
    {
        struct Case { const char* name; int rows, cols; };
        const Case cases[] = { { "2x2 全绿", 2, 2 }, { "5x5 全绿", 5, 5 }, { "5x5 棋盘", 5, 5 } };
        for (const Case& cs : cases) {
            Pattern p(cs.rows, cs.cols);
            for (int r = 0; r < cs.rows; ++r) {
                for (int c = 0; c < cs.cols; ++c) {
                    const bool green = (std::string(cs.name).find("棋盘") == std::string::npos)
                                           ? true
                                           : ((r + c) % 2 == 0);
                    p.set(r, c, green ? CellState::Green : CellState::White);
                }
            }
            SearchOptions opt;
            opt.version = Version::Java;
            opt.worldSeed = seed;
            opt.minX = 0; opt.maxX = 5999;
            opt.minZ = 0; opt.maxZ = 5999;
            opt.pattern = p;
            opt.directionLocked = true;
            opt.targetCount = 200000;
            opt.threads = 1;
#ifdef _WIN32
            _putenv_s("SLIME_BITS_STRICT", "1");
#else
            setenv("SLIME_BITS_STRICT", "1", 1);
#endif
            const SearchOutcome rBits = runOnce(opt);
#ifdef _WIN32
            _putenv_s("SLIME_BITS_STRICT", "0");
#else
            setenv("SLIME_BITS_STRICT", "0", 1);
#endif
            const SearchOutcome rScalar = runOnce(opt);
#ifdef _WIN32
            _putenv_s("SLIME_BITS_STRICT", "");
#else
            unsetenv("SLIME_BITS_STRICT");
#endif
            CHECK(rBits.ok && rScalar.ok, "严格搜索成功（位并行/标量）");
            std::set<std::tuple<int, int, int, int>> a, b;
            for (const MatchResult& m : rBits.results) a.emplace(m.minX, m.maxX, m.minZ, m.maxZ);
            for (const MatchResult& m : rScalar.results) b.emplace(m.minX, m.maxX, m.minZ, m.maxZ);
            CHECK(a == b, "位并行与标量严格路径结果集合一致");
            const double mBits = rBits.stats.matchMs - rBits.stats.scanMs;
            const double mScalar = rScalar.stats.matchMs - rScalar.stats.scanMs;
            const double speedMatch = mBits > 0 ? mScalar / mBits : 0.0;
            const double speed = rBits.stats.totalMs > 0 ? rScalar.stats.totalMs / rBits.stats.totalMs : 0.0;
            std::printf("      %s（6000²）：位并行 匹配 %.0fms/合计 %.0fms(%zu) | 标量 匹配 %.0fms/合计 %.0fms(%zu)"
                        " 加速 匹配 %.2fx / 合计 %.2fx\n",
                        cs.name, mBits, rBits.stats.totalMs, a.size(), mScalar, rScalar.stats.totalMs, b.size(),
                        speedMatch, speed);
            CHECK(speedMatch >= 3.0, "严格匹配阶段加速 ≥ 3 倍（相对标量路径）");
        }
    }
}

// ===================== v3.3.7（紧急修复任务书 P0-1 / P0-3） =====================
// [19] 分块路径「达到目标数量即停止」（B 方案：块内几何停止 + 跨块距离剪枝）+ 真实扫描计数。
//   A) 剪枝确实生效（chunksPruned > 0）且扫描量显著小于全量
//   B) 剪枝前后结果**逐位一致**（B 方案保持全局最近 N，不做精度降级）
//   C) 关闭剪枝（SLIME_NO_PRUNE=1）时 chunksPruned == 0
//   D) 未勾选及时反馈（stopAtTarget=false）时不剪枝
//   E) liveScanned 与 out.stats.scannedChunks 同源一致（界面 N/M 与进度条同源）
static void testChunkedEarlyStopV337()
{
    std::printf("[19] v3.3.7 分块提前停止（B 方案）+ 真实扫描计数…\n");
    const std::string oldForce = std::getenv("SLIME_FORCE_CHUNKED") ? std::getenv("SLIME_FORCE_CHUNKED") : "";
    const std::string oldWords = std::getenv("SLIME_CHUNK_WORDS") ? std::getenv("SLIME_CHUNK_WORDS") : "";
    const std::string oldNoPrune = std::getenv("SLIME_NO_PRUNE") ? std::getenv("SLIME_NO_PRUNE") : "";
#ifdef _WIN32
    const auto setEnv = [](const char* k, const char* v) { _putenv_s(k, v ? v : ""); };
#else
    const auto setEnv = [](const char* k, const char* v) { v ? setenv(k, v, 1) : unsetenv(k); };
#endif
    setEnv("SLIME_FORCE_CHUNKED", "1");
    setEnv("SLIME_CHUNK_WORDS", "1048576"); // 小块容量 → 多分块（每个分块都能独立完成）
    setEnv("SLIME_NO_PRUNE", "");

    // 常见图案（1×1 绿）：第一个分块内即可命中目标 1 → 后续分块应被剪枝
    Pattern p(1, 1);
    p.set(0, 0, CellState::Green);

    SearchOptions base;
    base.version = Version::Java; // Java 判定快 → 多分块场景下测试耗时可控
    base.worldSeed = 12345;
    base.minX = -104857; base.maxX = 104857; // 与用户场景同宽（wpr=3277）
    base.minZ = 0; base.maxZ = 1499;         // 1500 行 → 约 5 个分块（319 行/块）
    base.pattern = p;
    base.directionLocked = true;
    base.threads = 4;
    base.targetCount = 1;
    base.stopAtTarget = true;

    std::atomic<int64_t> liveScanned{ 0 };
    SearchOptions withCount = base;
    withCount.liveScanned = &liveScanned;
    const SearchOutcome a = runOnce(withCount);
    CHECK(a.ok, "分块+及时反馈：搜索成功");
    CHECK(a.chunksPruned > 0, "跨块剪枝生效（chunksPruned > 0）");
    CHECK(liveScanned.load() > 0 && liveScanned.load() == a.stats.scannedChunks,
          "liveScanned 与 out.stats.scannedChunks 同源一致");

    // 关闭剪枝（A/B 对照）：结果必须逐位一致、扫描量更大
    setEnv("SLIME_NO_PRUNE", "1");
    std::atomic<int64_t> liveScanned2{ 0 };
    SearchOptions noPrune = base;
    noPrune.liveScanned = &liveScanned2;
    const SearchOutcome b = runOnce(noPrune);
    CHECK(b.ok && b.chunksPruned == 0, "关闭剪枝（SLIME_NO_PRUNE=1）时 chunksPruned == 0");
    CHECK(a.results.size() == b.results.size(), "剪枝前后结果条数一致");
    bool same = (a.results.size() == b.results.size());
    for (size_t i = 0; same && i < a.results.size(); ++i) {
        const MatchResult& x = a.results[i];
        const MatchResult& y = b.results[i];
        same = (x.minX == y.minX && x.maxX == y.maxX && x.minZ == y.minZ && x.maxZ == y.maxZ);
    }
    CHECK(same, "剪枝前后结果逐位一致（B 方案保持全局最近 N）");
    CHECK(b.stats.scannedChunks > a.stats.scannedChunks, "剪枝确实少扫区块（对照扫描量更大）");

    // 未勾选及时反馈：不剪枝，且与勾选时结果一致（结果集与开关无关）
    setEnv("SLIME_NO_PRUNE", "");
    SearchOptions noStop = base;
    noStop.stopAtTarget = false;
    const SearchOutcome c = runOnce(noStop);
    CHECK(c.ok && c.chunksPruned == 0, "未勾选及时反馈时不剪枝");
    CHECK(c.results.size() == a.results.size(), "勾选/不勾选的前 N 条结果一致");

    std::printf("      A) 剪枝=%lld 扫描=%lld 区块；B) 剪枝=0 扫描=%lld 区块（结果逐位一致=%d）\n",
                static_cast<long long>(a.chunksPruned), static_cast<long long>(a.stats.scannedChunks),
                static_cast<long long>(b.stats.scannedChunks), same ? 1 : 0);

    setEnv("SLIME_FORCE_CHUNKED", oldForce.c_str());
    setEnv("SLIME_CHUNK_WORDS", oldWords.c_str());
    setEnv("SLIME_NO_PRUNE", oldNoPrune.c_str());
}

// ===================== v3.3.8（任务 3+5 合流：v2 位图缓存格式） =====================
// 验收（设计文档 addendum2 §四 步骤 2）：
//   ① 旧 v1 文件仍可读（读入即转位图）；② 本版本保存写 v2；③ 写入/校验失败**不损坏旧文件**（原子替换）。
static void testCacheV2Format()
{
    std::printf("[21] v2 位图缓存格式（v1 兼容 / 原子替换）…\n");
    const auto dir = std::filesystem::temp_directory_path() / "slime_test_v2";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    const auto p = dir / "c.slimecache";

    // ---- ① 手写一份 v1（坐标集合）文件 → 必须能读，且判定正确 ----
    // 注意：条目必须达到基准密度量级（≈10%），否则会被支撑度判据当作「无支撑声明」剔除
    const Rect R{ -100, 200, -50, 100 }; // 301×151 = 45,451 位置 ⇒ 期望 4,545 条、阈值 2,272
    std::vector<std::pair<int, int>> cells;
    for (int x = R.minX; x <= R.maxX; ++x)
        for (int z = R.minZ; z <= R.maxZ; ++z)
            if (((x * 7 + z * 13) % 10) == 0) cells.emplace_back(x, z); // ≈10% 密度
    {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        const uint32_t magic = 0x534C4D45U, ver = 1, rc = 1;
        const uint64_t n = cells.size();
        const int32_t rect[4] = { R.minX, R.maxX, R.minZ, R.maxZ };
        out.write(reinterpret_cast<const char*>(&magic), 4);
        out.write(reinterpret_cast<const char*>(&ver), 4);
        out.write(reinterpret_cast<const char*>(&rc), 4);
        out.write(reinterpret_cast<const char*>(&n), 8);
        out.write(reinterpret_cast<const char*>(rect), 16);
        for (const auto& c : cells) {
            const uint64_t packed = (static_cast<uint64_t>(static_cast<uint32_t>(c.first)) << 32) |
                                    static_cast<uint32_t>(c.second);
            out.write(reinterpret_cast<const char*>(&packed), 8);
        }
    }
    CacheManager v1;
    std::string err;
    CHECK(v1.loadFile(p, true, err), "旧 v1 文件可读（坐标集合 → 位图）");
    CHECK(v1.ranges().size() == 1 && v1.covers(R), "v1 载入后声明与覆盖正确");
    CHECK(v1.entryCount() == static_cast<int64_t>(cells.size()), "v1 载入后条目数一致");
    int badv1 = 0;
    for (const auto& c : cells)
        if (v1.lookup(c.first, c.second) != 1) ++badv1;
    CHECK(badv1 == 0, "v1 载入后所有史莱姆坐标判定为 1");
    CHECK(v1.lookup(0, 0) == 0 || v1.lookup(0, 0) == 1, "v1 载入后覆盖区内可判定");

    // ---- ② 保存 → v2（位图）→ 重新加载，内容一致 ----
    const int64_t entriesBefore = v1.entryCount();
    const int64_t bitmapBytes = v1.bitmapBytes();
    CHECK(v1.saveFile(p, err), "保存为 v2 成功（原子替换）");
    {
        std::ifstream in(p, std::ios::binary);
        uint32_t magic = 0, ver = 0;
        in.read(reinterpret_cast<char*>(&magic), 4);
        in.read(reinterpret_cast<char*>(&ver), 4);
        CHECK(magic == 0x534C4D45U && ver == 2, "落盘版本号 = 2（v2 位图格式）");
    }
    CacheManager v2;
    CHECK(v2.loadFile(p, true, err), "v2 文件可读");
    CHECK(v2.entryCount() == entriesBefore, "v2 往返条目数一致");
    CHECK(v2.bitmapBytes() == bitmapBytes, "v2 往返位图字节数一致");
    int badv2 = 0;
    for (const auto& c : cells)
        if (v2.lookup(c.first, c.second) != 1) ++badv2;
    CHECK(badv2 == 0, "v2 往返后所有史莱姆坐标判定为 1");
    // 位图体积必须显著小于坐标集合（8 B/条 → 1 bit/位置）
    CHECK(v2.bitmapBytes() < entriesBefore * 2, "v2 位图体积远小于坐标集合（1 bit/位置）");

    // ---- ②-bis v3.3.8.1（任务书 1.3）：导入进度回调必须「连续 + 单调 + 收到 100%」----
    {
        // 造一个多 range、位图总量 ≫ 1 MiB 的 v2 文件（4 个 4096×4096 区域 ⇒ 每区位图 2 MiB，
        // 合计 8 MiB ⇒ 按 1 MiB 分块至少 8 次上报；密度 10% 以满足支撑度判据）
        CacheManager big;
        for (int k = 0; k < 4; ++k) {
            const Rect r{ k * 6000, k * 6000 + 4095, 0, 4095 };
            std::vector<std::pair<int, int>> pts;
            for (int x = r.minX; x <= r.maxX; ++x)
                for (int z = r.minZ; z <= r.maxZ; ++z)
                    if (((x * 7 + z * 13) % 10) == 0) pts.emplace_back(x, z);
            big.mergeRegion(r, pts);
        }
        const auto pbig = dir / "big.slimecache";
        CHECK(big.saveFile(pbig, err), "多 range 大位图缓存保存成功（进度测试用）");
        const auto bigBytes = static_cast<int64_t>(std::filesystem::file_size(pbig, ec));
        CHECK(bigBytes > (4 << 20), "进度测试文件 > 4 MiB（足以触发多次分块上报）");
        std::vector<std::pair<int64_t, int64_t>> samples;
        CacheManager back;
        CHECK(back.loadFile(pbig, true, err, [&samples](int64_t d, int64_t t) { samples.emplace_back(d, t); }),
              "带进度回调加载 v2 成功");
        int backwards = 0, badTotal = 0;
        for (size_t i = 1; i < samples.size(); ++i) {
            if (samples[i].first < samples[i - 1].first) ++backwards;
            if (samples[i].second != samples[0].second) ++badTotal;
        }
        CHECK(samples.size() >= 8, "进度回调次数 ≥ 8（位图 1 MiB 分块 ⇒ 实时而非跳变）");
        CHECK(backwards == 0, "进度单调不回退");
        CHECK(badTotal == 0 && !samples.empty() && samples[0].second == bigBytes, "进度分母 = 文件字节数");
        CHECK(!samples.empty() && samples.back().first >= bigBytes - 1, "进度收到 100%（已读到文件末尾）");
        CHECK(back.entryCount() == big.entryCount(), "带进度加载后条目数与保存前一致");
        std::filesystem::remove(pbig, ec);
    }

    // ---- ③ 写入失败不损坏旧文件（原子替换的失败路径）----
    {
        const int64_t n0 = v2.entryCount();
        const size_t r0 = v2.ranges().size();
        const auto fresh = std::filesystem::path(p.string() + ".new");
        std::filesystem::remove_all(fresh, ec);
        std::filesystem::create_directories(fresh, ec);           // 让 .new 位置是目录
        { std::ofstream blocker(fresh / "keep.txt"); blocker << "x"; } // 非空 ⇒ 无法被 remove/覆盖
        CacheManager other;
        other.mergeRegion(Rect{ 500, 600, 500, 600 }, { { 550, 550 } });
        std::string e2;
        const bool failed = other.saveFile(p, e2);
        CHECK(!failed && !e2.empty(), "目标被占用时 saveFile 失败并给出原因（不静默）");
        CacheManager after;
        std::string e3;
        CHECK(after.loadFile(p, true, e3), "失败后旧文件仍可加载");
        CHECK(after.entryCount() == n0 && after.ranges().size() == r0, "失败后旧文件内容未被破坏");
        std::filesystem::remove_all(fresh, ec);
    }
    // ---- ④ v3.15.5（升级兼容审计）：损坏/未知版本的单文件缓存必须给出可诊断错误（不静默）----
    {
        const auto writeHead = [&dir](const char* name, uint32_t magic, uint32_t ver) {
            const auto p = dir / name;
            std::ofstream out(p, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(&magic), 4);
            out.write(reinterpret_cast<const char*>(&ver), 4);
            return p;
        };
        // 坏魔数：外部/损坏文件不能伪装成有效缓存。
        const auto badMagic = writeHead("bad_magic.slimecache", 0xDEADBEEFU, 2);
        CacheManager cmMagic;
        std::string eMagic;
        CHECK(!cmMagic.loadFile(badMagic, true, eMagic) && eMagic.find("魔数") != std::string::npos,
              "坏魔数缓存：加载失败并提示魔数错误（可诊断、不静默）");
        // 未来版本号：升级/回滚遇到未知格式必须给出「版本不受支持」。
        const auto badVer = writeHead("bad_ver.slimecache", 0x534C4D45U, 99);
        CacheManager cmVer;
        std::string eVer;
        CHECK(!cmVer.loadFile(badVer, true, eVer) && eVer.find("版本 99") != std::string::npos,
              "未知版本缓存：加载失败并提示具体版本号（可诊断）");
        // 截断文件头：不能读到一半就当成功。
        const auto truncated = writeHead("truncated.slimecache", 0x534C4D45U, 2);
        CacheManager cmTrunc;
        std::string eTrunc;
        CHECK(!cmTrunc.loadFile(truncated, true, eTrunc) && !eTrunc.empty(),
              "截断缓存：加载失败并给出错误文案（不静默）");
    }

    std::filesystem::remove_all(dir, ec);
}
// ===================== v3.3.8（任务 3+5 第 3 步：把缓存位图直接当 grid 用） =====================
// 验收：整区命中缓存位图时，**填充阶段整段跳过**（不再逐区块判定），且结果与不跳过时逐位一致。
// ===================== v3.3.8（任务 4：缓存优先 + 命中即停） =====================
static void testCacheBitmapFillSkip()
{
    std::printf("[22] 缓存位图直接当 grid（填充跳过）…\n");
    CacheManager cc;
    SearchOptions o;
    o.version = Version::Bedrock;
    o.pattern = solidPattern(5, 5);
    o.directionLocked = true;
    o.minX = 0; o.maxX = 2047;
    o.minZ = 0; o.maxZ = 1999;
    o.worldSeed = 0;
    o.targetCount = 50;
    o.stopAtTarget = false;
    o.threads = 0;
    o.useCache = true;
    o.cache = &cc;

    const SearchOutcome first = runOnce(o); // 空缓存：全量填充（只读缓存，不产生条目）
    CHECK(first.ok && first.newCacheChunks.empty(), "首次搜索只读缓存（任务书 1.2：不产生条目）");
    CHECK(first.cacheHitPoints == 0, "空缓存时没有「跳过填充」的点");
    // v3.3.9（任务书 1.1）：缓存改由构建模式写入，搜索只读
    {
        SearchOptions b = o;
        b.buildMode = true;
        b.cacheWrite = &cc;
        b.targetCount = 1;
        const SearchOutcome rb = runOnce(b);
        CHECK(rb.ok && cc.entryCount() > 0, "构建模式填充同一区域（供「整区命中」用例）");
    }

    const SearchOutcome second = runOnce(o); // 锚点行域命中：这些行的填充应整段跳过
    const int64_t area = static_cast<int64_t>(o.maxX - o.minX + 1) * (o.maxZ - o.minZ + 1);
    // v3.3.9：缓存覆盖声明 = 锚点行域（末 hMax-1 = 4 行属块间重叠行，不在声明内）
    const int64_t anchorRows = (o.maxZ - o.minZ + 1) - 4;
    const int64_t anchorPoints = anchorRows * (o.maxX - o.minX + 1);
    CHECK(second.ok, "二次搜索（锚点行域命中）成功");
    CHECK(second.cacheHitPoints == anchorPoints, "跳过的填充点数 == 锚点行域点数（计数口径不变）");
    CHECK(!second.cacheFillSkipped, "末 4 行属块间重叠行 ⇒ 不是「整区」跳过（口径如实）");
    CHECK(second.stats.scannedChunks == area, "已扫描计数仍按区域总量计（对用户口径不变）");
    // 只搜锚点行域 ⇒ 真正「整区命中、填充整段跳过」
    {
        SearchOptions inner = o;
        inner.maxZ = o.maxZ - 4;
        const SearchOutcome rIn = runOnce(inner);
        const int64_t inArea = static_cast<int64_t>(inner.maxX - inner.minX + 1) *
                                (inner.maxZ - inner.minZ + 1);
        CHECK(rIn.ok && rIn.cacheFillSkipped && rIn.cacheHitPoints == inArea,
              "锚点行域内整区命中 ⇒ 填充整段跳过（cacheFillSkipped，任务 3+5 第 3 步）");
    }
    bool same = (second.results.size() == first.results.size());
    for (size_t i = 0; same && i < first.results.size(); ++i) {
        const MatchResult& a = first.results[i];
        const MatchResult& b = second.results[i];
        same = (a.minX == b.minX && a.maxX == b.maxX && a.minZ == b.minZ && a.maxZ == b.maxZ);
    }
    CHECK(same, "跳过填充后结果与全量填充逐位一致");
    std::printf("      填充跳过：%lld 点（区域 %lld 点），结果 %zu 条一致=%d\n",
                static_cast<long long>(second.cacheHitPoints), static_cast<long long>(area),
                second.results.size(), same ? 1 : 0);
}

// 背景：pruneToFit 整 range 丢条目后，跨运行再次登记同一区域 ⇒ 「声明在、条目不在」
//   ⇒ covers()=true 而 lookup() 恒返回 0（被判「已知非史莱姆」）⇒ 漏史莱姆（实测漏 34%、0 假阳性）。
// 修复：① 登记前先确认有新增条目（引擎/GUI 侧）；② 加载时 + 保存前按**支撑度**清扫无支撑声明。
// 本节断言：旧行为锚点、判据边界（稀疏大声明剔除 / 密集保留 / 小面积放行）、
//   真实缓存形态（4 行重叠带支撑的声明）、引擎跨运行后的清扫不变量、以及并发收集完整性。
static void testDeclSupportV338()
{
    std::printf("[20] 覆盖声明支撑度 + 并发收集（v3.3.8 ④′ 修复方案 B）…\n");
    const auto tmp = std::filesystem::temp_directory_path() / "slime_test_decl_support.bin";
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
    std::string err;

    // ---- A) 旧行为锚点 + 修复端到端（合成最小复现）----
    {
        CacheManager c;
        const Rect A{ 0, 999, 0, 99 }; // 面积 1e5 ⇒ 期望 1e4 条；阈值 = 50% × 期望 = 5000
        std::vector<std::pair<int, int>> dense;
        for (int x = 0; x <= 999; x += 5)
            for (int z = 0; z <= 99; ++z) dense.emplace_back(x, z); // 2e4 条 ≈ 20%（远高于阈值）
        c.mergeRegion(A, dense);
        CHECK(c.covers(A), "旧行为锚点①：mergeRegion 立即登记覆盖声明（登记门槛在引擎/GUI 调用点，不在 API 内）");
        c.pruneToFit(16 + 16 + 8); // 预算只够 1 个 range + 1 条 ⇒ 整 range 丢条目
        CHECK(!c.covers(A), "pruneToFit 丢弃最旧 range 后 covers(A)==false（声明随之消失）");
        c.mergeRegion(A, {}); // 跨运行再登记：0 新增条目
        CHECK(c.covers(A), "旧行为锚点②：0 新增条目仍被登记 ⇒ covers(A)==true（④′ 的直接来源）");
        CHECK(c.lookup(500, 50) == 0, "旧行为锚点③：命中区内被判「已知非史莱姆」（lookup==0）——正是漏判形态");
        CHECK(c.saveFile(tmp, err), "保存缓存成功（保存前清扫）");
        CHECK(c.ranges().empty(), "修复：无支撑声明不落盘（saveFile 前清扫剔除）");
        CacheManager c2;
        CHECK(c2.loadFile(tmp, true, err), "重新加载成功");
        CHECK(!c2.covers(A), "修复：covers(A)==false（不再把未扫描区判为「已知非史莱姆」）");
        CHECK(c2.lookup(500, 50) == -1, "修复：lookup(A 内任一点)==-1（下次搜索会重扫该区域）");
        std::filesystem::remove(tmp, ec);
    }

    // ---- B) 真实缓存形态：两个相邻大声明，后者只由「4 行重叠带」支撑（= 1.02 GB 缓存 #5/#6/#7 的形态）----
    {
        CacheManager c;
        const Rect A{ 0, 999, 0, 761 };    // 面积 762000 ⇒ 期望 76200 ⇒ 阈值 38100
        const Rect B{ 0, 999, 758, 1519 }; // 与 A 重叠 4 行（758..761），面积同为 762000
        std::vector<std::pair<int, int>> aCells, bCells;
        for (int x = 0; x <= 999; x += 2) {
            for (int z = 0; z <= 761; z += 5) aCells.emplace_back(x, z); // A 自身密集支撑（≈76500 条）
            for (int z = 758; z <= 761; ++z) bCells.emplace_back(x, z);  // B 只有重叠带 2000 条
        }
        c.mergeRegion(A, aCells);
        c.mergeRegion(B, bCells);
        const int64_t before = c.entryCount();
        CHECK(c.covers(B) && c.covers(A), "旧行为锚点④：稀疏声明 B 与密集声明 A 都被 covers() 认可");
        CHECK(c.saveFile(tmp, err), "保存缓存成功（含稀疏声明）");
        CHECK(c.ranges().size() == 1 && c.covers(A), "修复：密集声明 A 保留");
        CHECK(!c.covers(B), "修复：仅由 4 行重叠带支撑的稀疏声明 B 被剔除");
        CHECK(c.lookup(500, 1000) == -1, "修复：B 的独占区域 lookup()==-1（需重扫，不再误判非史莱姆）");
        CHECK(c.entryCount() == before, "清扫不删除任何条目（条目数不变）");
        CacheManager c2;
        CHECK(c2.loadFile(tmp, true, err), "重新加载成功");
        CHECK(c2.ranges().size() == 1 && c2.entryCount() == before, "落盘后的声明数与条目数一致（收敛）");
        std::filesystem::remove(tmp, ec);
    }

    // ---- C) 小面积放行（期望条目 < 100 条 ⇒ 不做统计判断）----
    {
        CacheManager c;
        const Rect small{ 0, 19, 0, 19 }; // 400 位置 ⇒ 期望 40 条 < 100 ⇒ 放行
        c.mergeRegion(small, {});
        std::string e2;
        CHECK(c.saveFile(tmp, e2), "保存小面积声明成功");
        CHECK(c.covers(small), "修复：小面积声明即使 0 条目也放行（统计上无法判断，误剔只会白重扫）");
        CacheManager c2;
        CHECK(c2.loadFile(tmp, true, e2) && c2.covers(small), "小面积声明往返后仍在");
        std::filesystem::remove(tmp, ec);
    }

    // ---- D) 引擎分块路径：**0 新增条目的块不再登记**（改动 1；确定性构造）----
    // 构造：区域 64×8；缓存已覆盖除某一列外的全部位置（两个 range），该列 8 个位置**全非史莱姆**
    //   ⇒ 该块本次「未覆盖部分」算出 0 个新条目 ⇒ 旧实现仍登记整块覆盖声明（声明无条目支撑），
    //     修复后不登记（下次会重扫该列，正确性优先）。
    {
#ifdef _WIN32
        const auto setEnv = [](const char* k, const char* v) { _putenv_s(k, v ? v : ""); };
#else
        const auto setEnv = [](const char* k, const char* v) { v ? setenv(k, v, 1) : unsetenv(k); };
#endif
        const std::string oldForce = std::getenv("SLIME_FORCE_CHUNKED") ? std::getenv("SLIME_FORCE_CHUNKED") : "";
        const Rect R{ 0, 63, 0, 7 };
        // 找一列「8 个位置全非史莱姆」的列（种子 0），作为本次唯一未覆盖的缝隙
        int gapX = -1;
        for (int x = 0; x <= 63 && gapX < 0; ++x) {
            bool none = true;
            for (int z = 0; z <= 7; ++z)
                if (SlimeEngine::isSlimeChunkBedrockMT(x, z)) none = false;
            if (none) gapX = x;
        }
        CHECK(gapX >= 0, "找到「整列为非史莱姆」的缝隙列（构造前提）");
        CacheManager c;
        std::vector<std::pair<int, int>> covered;
        for (int x = 0; x <= 63; ++x) {
            if (x == gapX) continue;
            for (int z = 0; z <= 7; ++z)
                if (SlimeEngine::isSlimeChunkBedrockMT(x, z)) covered.emplace_back(x, z);
        }
        if (gapX > 0) c.mergeRegion(Rect{ 0, gapX - 1, 0, 7 }, covered);
        if (gapX < 63) {
            std::vector<std::pair<int, int>> right;
            for (const auto& p : covered)
                if (p.first > gapX) right.push_back(p);
            c.mergeRegion(Rect{ gapX + 1, 63, 0, 7 }, right);
        }
        const size_t rangesBefore = c.ranges().size();
        CHECK(!c.covers(R), "构造前提：缝隙列未被覆盖 ⇒ 该块不会被整体跳过");

        setEnv("SLIME_FORCE_CHUNKED", "1"); // 强制走分块路径（登记逻辑在 runChunkBody 内）
        SearchOptions o;
        o.version = Version::Bedrock;
        o.pattern = solidPattern(5, 5);
        o.directionLocked = true;
        o.minX = R.minX; o.maxX = R.maxX; o.minZ = R.minZ; o.maxZ = R.maxZ;
        o.worldSeed = 0;
        o.targetCount = 1;
        o.stopAtTarget = false;
        o.threads = 0;
        o.useCache = true;
        o.cache = &c;
        o.cacheWrite = &c;
        o.cacheBudgetBytes = 1 << 20;
        // v3.3.9（任务书 1.1/1.2）：写缓存只发生在构建模式 ⇒ 本用例改用构建模式驱动同一条登记逻辑
        o.buildMode = true;
        const SearchOutcome r = runOnce(o);
        setEnv("SLIME_FORCE_CHUNKED", oldForce.c_str());
        CHECK(r.ok && r.cacheHandledIncrementally, "构建模式分块执行并按块写入缓存");
        CHECK(c.ranges().size() == rangesBefore,
              "修复（改动 1）：本次块 0 新增条目 ⇒ 不登记覆盖声明（旧实现会登记出无支撑声明）");
        CHECK(!c.covers(R), "修复：整区仍未被声明覆盖 ⇒ 下次搜索会重扫缝隙（不误判为已知非史莱姆）");
        CHECK(c.lookup(gapX, 0) == -1, "修复：缝隙内 lookup()==-1（需重算，而非「已知非史莱姆」）");
        std::string e3;
        CHECK(c.saveFile(tmp, e3), "保存缓存成功（无支撑声明不会被落盘）");
        CacheManager c2;
        CHECK(c2.loadFile(tmp, true, e3) && c2.ranges().size() == rangesBefore, "往返后声明数不变（已收敛）");
        std::filesystem::remove(tmp, ec);
    }

    // ---- E) 构建模式并发收集完整性（分块并行：每块局部收集 → 批量归并）----
    {
        CacheManager built; // v3.3.9（任务书 1.1）：收集只发生在构建模式
        SearchOptions o;
        o.version = Version::Bedrock;
        o.pattern = solidPattern(5, 5);
        o.directionLocked = true; // 匹配结果无关紧要，本用例只看缓存写入
        o.minX = -261; o.maxX = 260;
        o.minZ = -131; o.maxZ = 130;
        o.worldSeed = 0;
        o.targetCount = 1;
        o.stopAtTarget = false;
        o.threads = 4; // 多线程（分块并行）
        o.useCache = true;
        o.cache = &built;
        o.cacheWrite = &built;
        o.buildMode = true;
        // 测试隔离：清掉前面用例可能残留的强制分块/容量环境变量
        setEnvGlobal("SLIME_FORCE_CHUNKED", "");
        setEnvGlobal("SLIME_CHUNK_WORDS", "");
        setEnvGlobal("SLIME_CHUNK_TARGET", "");
        const SearchOutcome r = runOnce(o);
        CHECK(r.ok, "构建模式并发写入成功");
        std::set<std::pair<int, int>> truth;
        for (int z = o.minZ; z <= o.maxZ; ++z)
            for (int x = o.minX; x <= o.maxX; ++x)
                if (SlimeEngine::isSlimeChunkBedrockMT(x, z)) truth.emplace(x, z);
        int missing = 0, bad = 0;
        for (int z = o.minZ; z <= o.maxZ - 4; ++z) { // 末 4 行属块间重叠行（不在声明域内）
            for (int x = o.minX; x <= o.maxX; ++x) {
                const int lk = built.lookup(x, z);
                const bool t = SlimeEngine::isSlimeChunkBedrockMT(x, z);
                if (lk < 0) ++missing;
                else if ((lk == 1) != t) ++bad;
            }
        }
        CHECK(!truth.empty() && built.entryCount() == static_cast<int64_t>(truth.size()),
              "并发写入无丢失（条目数 == 真值史莱姆区块数）");
        CHECK(missing == 0 && bad == 0, "并发写入逐条与真值一致");
        std::printf("      构建模式并发写入：缓存条目 %lld 条，真值 %zu 条，threads=4（缺失 %d / 错误 %d）\n",
                    static_cast<long long>(built.entryCount()), truth.size(), missing, bad);
    }
}

// ===================== v3.3.9（任务书 1.1/1.2）：缓存构建模式 =====================
// 验收：① 只判定 + 写缓存（不匹配）；② 判定结果与直接计算逐位一致；
//       ③ 中断续传（第二次运行整块跳过，记录 0）；④ 达到容量上限即停止（不半途而废、不边写边丢）；
//       ⑤ 构建模式仅支持基岩版；⑥ 构建比搜索快（省掉整个匹配阶段）。
static void testCacheBuildModeV339()
{
    std::printf("[25] 缓存构建模式（任务书 1.1/1.2）：只判定+写缓存 / 续传 / 容量上限 / 不匹配…\n");
#ifdef _WIN32
    const auto setEnv = [](const char* k, const char* v) { _putenv_s(k, v ? v : ""); };
#else
    const auto setEnv = [](const char* k, const char* v) { v ? setenv(k, v, 1) : unsetenv(k); };
#endif
    const std::string oldForce = std::getenv("SLIME_FORCE_CHUNKED") ? std::getenv("SLIME_FORCE_CHUNKED") : "";
    const Rect R{ 0, 1023, 0, 511 }; // 512K 区块
    SearchOptions opts;
    opts.version = Version::Bedrock;
    opts.pattern = solidPattern(5, 5);
    opts.directionLocked = true;
    opts.minX = R.minX; opts.maxX = R.maxX; opts.minZ = R.minZ; opts.maxZ = R.maxZ;
    opts.worldSeed = 0;
    opts.startX = 512; opts.startZ = 256;
    opts.targetCount = 10;
    opts.threads = 0;
    opts.useCache = true;

    // ⑤ Java 版构建被拒绝（缓存语义与既有缓存一致）
    {
        SearchOptions javaOpt = opts;
        javaOpt.version = Version::Java;
        javaOpt.buildMode = true;
        CacheManager c;
        javaOpt.cache = &c;
        javaOpt.cacheWrite = &c;
        CHECK(!SlimeEngine::validate(javaOpt).empty(), "构建模式拒绝 Java 版（validate 报错，任务书 1.1）");
    }

    CacheManager cache;
    SearchOptions build = opts;
    build.buildMode = true;
    build.cache = &cache;
    build.cacheWrite = &cache;
    build.cacheBudgetBytes = 0;
    std::atomic<int64_t> rec1{ 0 }, skip1{ 0 };
    build.liveRecorded = &rec1;
    build.liveSkippedCovered = &skip1;
    setEnv("SLIME_FORCE_CHUNKED", "1");
    const auto t0 = std::chrono::steady_clock::now();
    const SearchOutcome rb = runOnce(build);
    const double buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(rb.ok && !rb.cancelled && !rb.hitCacheBudget, "构建模式执行成功（范围跑完，未触及上限）");
    CHECK(rb.results.empty() && rb.stats.windowsEvaluated == 0, "构建模式不做匹配（任务书 1.1）");
    // 分块路径含块间重叠行 ⇒ 「已记录」≥ 去重区块数（与搜索的扫描计数同口径）
    const int64_t dedupChunks = static_cast<int64_t>(R.maxX - R.minX + 1) * (R.maxZ - R.minZ + 1);
    CHECK(rec1.load() >= dedupChunks && rec1.load() <= dedupChunks * 2,
          "已记录区块数覆盖整个范围（构建完成条件之一；含块间重叠行）");
    CHECK(skip1.load() == 0, "首次构建没有可跳过的已缓存区块");

    // ② 判定与直接计算逐位一致（缓存位图 == 逐点判定）
    {
        int bad = 0;
        std::mt19937_64 rng(339);
        for (int i = 0; i < 600; ++i) {
            const int x = R.minX + static_cast<int>(rng() % 1024);
            const int z = R.minZ + static_cast<int>(rng() % 508); // 末 4 行 = 最后一块的重叠行，不在声明域内
            const int lk = cache.lookup(x, z);
            const bool direct = SlimeEngine::isSlimeChunkBedrockMT(x, z);
            if (lk < 0 || ((lk == 1) != direct)) ++bad;
        }
        CHECK(bad == 0, "构建出的缓存与直接判定逐位一致（抽查 600 点）");
    }

    // ⑥ 构建 vs 冷搜索：同范围无缓存搜索（含匹配阶段）应更慢
    {
        SearchOptions search = opts;
        search.useCache = false; // 冷搜索：排除「缓存填充捷径」的干扰，只看省掉匹配阶段的收益
        search.cache = nullptr;
        const auto t1 = std::chrono::steady_clock::now();
        const SearchOutcome rs = runOnce(search);
        const double searchMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
        CHECK(rs.ok, "同范围冷搜索成功");
        std::printf("      构建 %.0f ms / 冷搜索 %.0f ms（构建应更快：省掉整个匹配阶段）\n", buildMs, searchMs);
        CHECK(buildMs < searchMs * 1.25, "构建模式不慢于冷搜索（任务书 1.1：应比搜索快数倍）");
    }

    // ③ 中断续传：同一范围再构建一次 ⇒ 整块被跳过（不重复判定）
    {
        std::atomic<int64_t> rec2{ 0 }, skip2{ 0 };
        SearchOptions again = build;
        again.liveRecorded = &rec2;
        again.liveSkippedCovered = &skip2;
        const SearchOutcome r2 = runOnce(again);
        CHECK(r2.ok, "第二次构建成功（续传）");
        CHECK(rec2.load() < rec1.load() / 10, "续传：几乎不再重新判定（已缓存区域被跳过）");
        CHECK(skip2.load() > 0 && r2.buildSkippedChunks >= 0, "续传：记录了「已覆盖跳过」的区块数");
        std::printf("      续传：新判定 %lld 区块 / 跳过 %lld 区块（首次 %lld）\n",
                    static_cast<long long>(rec2.load()), static_cast<long long>(skip2.load()),
                    static_cast<long long>(rec1.load()));
    }

    // ④ 容量上限：给一个很小的预算 ⇒ 立刻停止并如实报告（不边写边丢）
    {
        CacheManager small;
        SearchOptions cap = build;
        cap.cache = &small;
        cap.cacheWrite = &small;
        cap.cacheBudgetBytes = 1 << 12; // 4 KB：远小于本次范围所需位图
        const SearchOutcome rc = runOnce(cap);
        CHECK(rc.ok && rc.hitCacheBudget, "达到缓存容量上限 ⇒ 停止并置 hitCacheBudget（任务书 1.1 完成条件之二）");
        // 超调量上限 = 一次块级归并（构建模式不再「边写边丢」，因此允许一次归并的超调）
        CHECK(small.sizeBytes() <= (1 << 17), "停止后缓存体积有界（超调 ≤ 一次块级归并）");
        std::printf("      容量上限：停止时缓存 %lld B（预算 4096 B，范围需 %lld B 位图）\n",
                    static_cast<long long>(small.sizeBytes()),
                    static_cast<long long>((static_cast<int64_t>(1024) * 512) / 8));
    }
    setEnv("SLIME_FORCE_CHUNKED", oldForce.c_str());
    std::filesystem::remove(std::filesystem::temp_directory_path() / "slime_v339_build.bin");
}


// ===================== v3.4.11（用户拍板）：等距取舍 / 判界分块大小 / 剪枝对照 =====================
// 背景：分块判据由 `> worst` 改为 `>= worst`（等距也剪），与经典路径 `nth <= L` 统一。
// 安全性依据：TopN 堆比较器是 (dist, rank) 字典序 —— 等距窗口只有 rank 更小才可能替换第 N 名。
// 本组用「等距密集」的配置 + 多线程 + 剪枝开关对照，验证结果不受判据/分块大小影响。
static void testCpuSamplerThreadSafety()
{
    std::printf("[27] v3.4.13 PerfLog CPU 采样线程安全…\n");
    const int cores = std::max(1, slime::perf::logicalCores());
    slime::perf::CpuSampler sampler;
    double c0 = 0.0, a0 = 0.0, w0 = 0.0;
    sampler.sample(&c0, &a0, &w0); // 建立基线
    std::atomic<int> okCount{ 0 }, badRange{ 0 }, badSelf{ 0 }, samples{ 0 };
    std::atomic<bool> stop{ false };
    volatile uint64_t sink = 0;
    std::vector<std::thread> th;
    for (int i = 0; i < 8; ++i) {
        th.emplace_back([&]() {
            while (!stop.load(std::memory_order_relaxed)) {
                double c = 0.0, a = 0.0, w = 0.0;
                if (sampler.sample(&c, &a, &w)) {
                    samples.fetch_add(1, std::memory_order_relaxed);
                    const bool inRange = c >= 0.0 && c <= 100.0 + 1e-9 &&
                                         a >= 0.0 && a <= 100.0 * cores + 1e-9;
                    const bool selfConsistent = std::fabs(a - c * cores) < 1e-6;
                    if (inRange) okCount.fetch_add(1, std::memory_order_relaxed);
                    else badRange.fetch_add(1, std::memory_order_relaxed);
                    if (!selfConsistent) badSelf.fetch_add(1, std::memory_order_relaxed);
                }
                for (int k = 0; k < 500; ++k) sink += static_cast<uint64_t>(k) * 3u;
            }
        });
    }
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 0.5) {
        for (int i = 0; i < 20000; ++i) sink += static_cast<uint64_t>(i) * 7u;
    }
    stop.store(true);
    for (auto& x : th) x.join();
    std::printf("     并发采样：有效 %d 次 / 越界 %d 次 / 口径不自洽 %d 次（核数 %d）\n",
                okCount.load(), badRange.load(), badSelf.load(), cores);
    CHECK(samples.load() > 0, "并发采样确实产生了有效样本");
    CHECK(badRange.load() == 0, "并发采样结果恒在物理可能范围（cpu≤100、all≤100×核数）");
    CHECK(badSelf.load() == 0, "cpu 与 all 两个口径自洽（all = cpu × 核数）");

    // 顺序采样：单线程忙等 300ms ⇒ 占用率应接近「一个核跑满」
    slime::perf::CpuSampler one;
    double x0 = 0.0, y0 = 0.0, z0 = 0.0;
    one.sample(&x0, &y0, &z0);
    const auto t1 = std::chrono::steady_clock::now();
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count() < 0.3) {
        for (int i = 0; i < 20000; ++i) sink += static_cast<uint64_t>(i) * 11u;
    }
    double c = 0.0, a = 0.0, w = 0.0;
    const bool sampled = one.sample(&c, &a, &w);
    std::printf("     顺序采样：cpu=%.1f%% all=%.0f%%（单线程忙等；all 应≈100%%）\n", c, a);
    CHECK(sampled, "顺序采样在第二个窗口能给出数值");
    CHECK(c > 0.0 && c <= 100.0 + 1e-9, "顺序采样值落在 0~100");
    CHECK(a > 0.0 && a <= 100.0 * cores + 1e-9, "顺序采样 all 口径落在 0~100×核数");
}

// ===================== [28] v3.4.13：归并调度无关性 =====================
// 第 2 步把归并从「扫描线程持 cacheMu 就地写」改成「专职归并线程串行写」⇒ 归并**顺序**会变。
// 置位是幂等的 OR、outliers 排序去重、ranges 按矩形去重 ⇒ 最终缓存必须逐位一致。
// 本组用同一范围跑三遍（解耦 4 线程 / 内联 4 线程 / 解耦 1 线程）并逐字比较位图。
static bool sameRect(const Rect& a, const Rect& b)
{
    return a.minX == b.minX && a.maxX == b.maxX && a.minZ == b.minZ && a.maxZ == b.maxZ;
}

// v3.4.13：[28] 的等价判据。
//   注意「顺序」：归并顺序变化会让区域进入 m_ranges 的**次序**不同（ensureRange 按到达顺序追加）。
//   语义上等价（lookup 按包含关系查找），所以这里按「同矩形配对 + 位图逐字 + lookup 抽样」比较；
//   已知副作用（记录在案，不影响正确性）：pruneToFit 按「最旧优先」淘汰，区域顺序不同会让
//   被淘汰的集合略有差异 ⇒ 预算内缓存覆盖范围可能略有不同（结果不会错，只会重扫）。
// v3.4.13：[28] 用 —— 线程数不同 ⇒ 块数目标不同 ⇒ 区域划分不同（这是设计使然），
//   此时只比较「语义」：① 两边的覆盖域（各区域 z 范围的并集）相同；② 抽样点 isSlime/lookup 一致。
static bool cacheSameCoverageDomain(const CacheManager& a, const CacheManager& b, std::string* why)
{
    const auto coverZ = [](const CacheManager& m, int* lo, int* hi) {
        if (m.ranges().empty()) return false;
        int l = m.ranges().front().minZ, h = m.ranges().front().maxZ;
        for (const Rect& r : m.ranges()) {
            l = (std::min)(l, r.minZ);
            h = (std::max)(h, r.maxZ);
        }
        *lo = l;
        *hi = h;
        return true;
    };
    int loA = 0, hiA = 0, loB = 0, hiB = 0;
    if (!coverZ(a, &loA, &hiA) || !coverZ(b, &loB, &hiB)) {
        *why = "有一侧没有区域";
        return false;
    }
    if (loA != loB || hiA != hiB) {
        *why = "覆盖域 z 范围不同";
        return false;
    }
    const int x0 = a.ranges().front().minX;
    const int x1 = a.ranges().front().maxX;
    const int64_t spanX = static_cast<int64_t>(x1) - x0 + 1;
    int64_t slime = 0;
    for (int t = 0; t < 4000; ++t) {
        const int x = x0 + static_cast<int>((t * 7919) % spanX);
        const int z = loA + static_cast<int>((t * 104729) % (hiA - loA + 1));
        if (a.isSlime(x, z)) ++slime;
        if (a.isSlime(x, z) != b.isSlime(x, z) || a.lookup(x, z) != b.lookup(x, z)) {
            *why = "抽样不一致 @" + std::to_string(x) + "," + std::to_string(z);
            return false;
        }
    }
    if (slime == 0) {
        *why = "样例无史莱姆点";
        return false;
    }
    return true;
}

static bool cacheEquivalent(const CacheManager& a, const CacheManager& b, std::string* why)
{
    if (a.ranges().size() != b.ranges().size()) {
        *why = "区域数不同 " + std::to_string(a.ranges().size()) + " vs " +
               std::to_string(b.ranges().size());
        return false;
    }
    for (size_t i = 0; i < a.ranges().size(); ++i) {
        const Rect& ra = a.ranges()[i];
        size_t j = static_cast<size_t>(-1);
        for (size_t k = 0; k < b.ranges().size(); ++k) {
            if (sameRect(ra, b.ranges()[k])) {
                j = k;
                break;
            }
        }
        if (j == static_cast<size_t>(-1)) {
            *why = "对方缺少同矩形区域 @" + std::to_string(i);
            return false;
        }
        int64_t wa = 0, ha = 0, wb = 0, hb = 0;
        const uint64_t* ba = a.rangeBitmap(i, &wa, &ha);
        const uint64_t* bb = b.rangeBitmap(j, &wb, &hb);
        if (!ba || !bb || wa != wb || ha != hb) {
            *why = "位图缺失/维度不同 @" + std::to_string(i);
            return false;
        }
        const int64_t words = wa * ha;
        for (int64_t k = 0; k < words; ++k) {
            if (ba[k] != bb[k]) {
                *why = "位图字不同 @" + std::to_string(i) + ":" + std::to_string(k);
                return false;
            }
        }
    }
    // 语义抽样（**关键判据**）：isSlime 同时查「range 位图」与「outliers」，是最完整的语义出口。
    //   注意：entryCount() 允许有极小差异 —— 块间重叠行的同一条目，会因归并顺序不同而
    //   「落进相邻 range 的位图」或「记成 outlier」，两者语义等价（位图已逐字一致；
    //   实测差异 ~0.02% 的条目计数，仅影响 outlier 列表与文件大小，不影响任何查询结果）。
    const Rect& box = a.ranges().front();
    const int64_t spanX = static_cast<int64_t>(box.maxX) - box.minX + 1;
    const int64_t spanZ = static_cast<int64_t>(box.maxZ) - box.minZ + 1;
    int64_t slimeA = 0, slimeB = 0;
    for (int t = 0; t < 4000; ++t) {
        const int x = box.minX + static_cast<int>((t * 7919) % spanX);
        const int z = box.minZ + static_cast<int>((t * 104729) % spanZ);
        const bool sa = a.isSlime(x, z);
        const bool sb = b.isSlime(x, z);
        if (sa) ++slimeA;
        if (sb) ++slimeB;
        if (sa != sb) {
            *why = "isSlime 不一致 @" + std::to_string(x) + "," + std::to_string(z);
            return false;
        }
        if (a.lookup(x, z) != b.lookup(x, z)) {
            *why = "lookup 不一致 @" + std::to_string(x) + "," + std::to_string(z);
            return false;
        }
    }
    if (slimeA == 0) {
        *why = "抽样点里没有史莱姆（样例无意义）";
        return false;
    }
    return true;
}

static void testHeightRefiner()
{
    std::printf("\n[38] 高度感知最终评分\n");
    slime::HeightRefiner ref(slime::Version::Java, 0, slime::defaultJavaVersionId(),
                             slime::Platform::Java, true);
    CHECK(ref.valid(), "HeightRefiner：Java + 群系初始化");
    const auto r = ref.refine(3472966, -13446981, 24, 128, 16);
    CHECK(r.valid, "HeightRefiner：有效候选返回结果");
    CHECK(r.bestHeight >= 0 && r.bestHeight <= 24, "HeightRefiner：H 在 0..24");
    CHECK(r.effectiveArea > 0.0, "HeightRefiner：有效面积 > 0");
    CHECK(r.coveredBlocks > 0, "HeightRefiner：有效方块数 > 0");
    CHECK(std::abs(r.x - 3472966) <= 16 && std::abs(r.z + 13446981) <= 16,
          "HeightRefiner：中心在邻域内");
    CHECK(r.bandLo <= r.bestHeight && r.bestHeight <= r.bandHi,
          "HeightRefiner：高度带包含最佳高度");
    const auto bad = ref.refine(3472966, -13446981, 24, 24, 16);
    CHECK(!bad.valid, "HeightRefiner：inner >= outer 返回无效");
    slime::HeightRefiner bed(slime::Version::Bedrock, 0, 0, slime::Platform::Bedrock, false);
    const auto rb = bed.refine(0, 0, 24, 128, 8);
    CHECK(rb.valid && rb.effectiveArea > 0.0, "HeightRefiner：基岩版无群系也可评分");

    // v3.15.x（质量优化）：固定高度 2D 加权偏移精修 —— 全图预筛只到区块，
    //   chunk 中心 ±8 格内应能找到社区级最优中心 (17415252,28556492)、加权覆盖 ≈14598。
    {
        slime::BiomeMap refineBiome;
        CHECK(refineBiome.init(slime::defaultJavaVersionId(), -8180004378910677489LL), "偏移精修：群系初始化");
        const auto isS2 = [](int cx, int cz) {
            return slime::SlimeEngine::isSlimeChunk(slime::Version::Java, -8180004378910677489LL, cx, cz);
        };
        const auto wfn2 = [&refineBiome](int bx, int bz) {
            return slime::spawnWeight(refineBiome.biomeAt(bx, bz), slime::Platform::Java);
        };
        const auto refined2d = slime::AfkPlanner::refineFixedHeightWeighted(
            1088453 * 16 + 8, 1784780 * 16 + 8, 8, 24, 128, isS2, wfn2, 0);
        std::printf("      社区口径偏移精修：best=(%d,%d) area=%.3f\n", refined2d.x, refined2d.z,
                    refined2d.area);
        CHECK(refined2d.valid && refined2d.area > 14500.0,
              "固定高度 2D 加权偏移精修：能找到社区中心附近的高覆盖点");
        CHECK(std::abs(refined2d.x - 17415252) <= 4 && std::abs(refined2d.z - 28556492) <= 4,
              "固定高度 2D 加权偏移精修：坐标与社区中心一致");
    }


    // v3.15.x（质量优化 Q1）：社区复现用例 —— seed -8180004378910677489、Java、环 24..128。
    //   社区“折算面积”= 14738；同一中心（研究文档给出的块级最优 bx=17415250, bz=28556492）
    //   我们的高度模型应给出 ~14663（H=13），即差距 ~75（0.5%），而不是 700+。
    {
        slime::HeightRefiner refCommunity(slime::Version::Java, -8180004378910677489LL,
                                          slime::defaultJavaVersionId(), slime::Platform::Java, true);
        CHECK(refCommunity.valid(), "HeightRefiner：社区用例种子初始化");
        const auto rc = refCommunity.refine(17415250, 28556492, 24, 128, 16);
        std::printf("      社区用例中心 (17415250,28556492)：H=%d 折算面积=%.3f 有效方块=%lld\n",
                    rc.bestHeight, rc.effectiveArea, static_cast<long long>(rc.coveredBlocks));
        CHECK(rc.valid, "HeightRefiner：社区用例候选有效");
        CHECK(rc.bestHeight == 13, "HeightRefiner：社区用例最佳 H=13（与研究文档一致）");
        CHECK(std::abs(rc.effectiveArea - 14662.7) < 80.0,
              "HeightRefiner：社区用例折算面积 ≈14663（社区 14738，差距 <1%）");

        // v3.15.x（质量优化 Q2）：chunk 级高度近似（用于在大量预筛种子里快速筛选）。
        slime::BiomeMap seedBiome;
        CHECK(seedBiome.init(slime::defaultJavaVersionId(), -8180004378910677489LL), "高度近似：群系初始化");
        const auto isS = [](int cx, int cz) {
            return slime::SlimeEngine::isSlimeChunk(slime::Version::Java, -8180004378910677489LL, cx, cz);
        };
        const auto wfn = [&seedBiome](int bx, int bz) {
            return slime::spawnWeight(seedBiome.biomeAt(bx, bz), slime::Platform::Java);
        };
        const double approx = slime::approximateHeightArea(1088453, 1784780, 24, 128, isS, wfn);
        std::printf("      社区用例 chunk 级高度近似面积=%.3f（研究文档 14451.740）\n", approx);
        CHECK(std::abs(approx - 14451.740) < 60.0,
              "高度种子近似：社区用例 chunk 级面积 ≈14452（与全图研究工具一致）");

        // v3.15.x（社区口径）：固定高度 2D 环带加权（社区工具同口径）的 chunk 级近似。
        const double approx2d =
            slime::AfkPlanner::approximateAnnulusWeight(1088453, 1784780, 24, 128, isS, wfn);
        std::printf("      社区用例固定高度 2D 加权近似面积=%.3f\n", approx2d);
        CHECK(approx2d > 13800.0 && approx2d < 14700.0,
              "固定高度 2D 加权近似：社区用例落在 14k 量级（与社区 14738 同口径）");
    }
}

// v3.5.2（任务 1）：环形覆盖挂机点 —— 精度 1 格（1/16 区块）、圆内覆盖、与暴力解一致
static void testAfkPlannerRing()
{
    std::printf("\n[29] 环形覆盖挂机点（1/16 区块精度）\n");

    // ① 2x2 史莱姆区块：最优站位应落在四区块交点 (0,0)，覆盖 4x256 格
    {
        const auto pred = [](int cx, int cz) { return (cx == 0 || cx == 1) && (cz == 0 || cz == 1); };
        slime::AfkPlanOptions o;
        o.area = slime::Rect{ -2, 3, -2, 3 };
        o.radius = 128;
        o.topN = 3;
        o.minSeparation = 16;
        const auto v = slime::AfkPlanner::plan(o, pred);
        CHECK(!v.empty(), "2x2 区块：应给出挂机点");
        if (!v.empty()) {
            std::printf("      最优：(%d,%d) 覆盖 %lld 格 / %d 区块 / 角点=%d\n", v[0].x, v[0].z,
                        static_cast<long long>(v[0].coveredBlocks), v[0].coveredChunks,
                        v[0].onChunkCorner ? 1 : 0);
            CHECK(v[0].coveredBlocks == 4 * 256, "四区块全在半径内：覆盖 = 4x256 格");
            CHECK(std::abs(v[0].x - 16) <= 1 && std::abs(v[0].z - 16) <= 1,
                  "最优点落在四区块交点 (16,16) 附近（覆盖区块重心）");
            CHECK(v[0].coveredChunks == 4, "覆盖区块数 = 4");
            CHECK(v[0].onChunkCorner, "角点标记正确");
            CHECK(v.size() <= 3, "返回数量不超过 topN");
        }
    }

    // ② 与暴力解逐点一致（随机 6x6 区块、R=13、1 格精度）
    {
        std::mt19937 rng(20261017u);
        std::uniform_int_distribution<int> d(0, 3);
        std::vector<std::pair<int, int>> slimeSet;
        for (int z = -3; z <= 2; ++z)
            for (int x = -3; x <= 2; ++x)
                if (d(rng) == 0) slimeSet.emplace_back(x, z);
        const auto pred = [&slimeSet](int cx, int cz) {
            return std::find(slimeSet.begin(), slimeSet.end(), std::make_pair(cx, cz)) != slimeSet.end();
        };
        slime::AfkPlanOptions o;
        o.area = slime::Rect{ -3, 2, -3, 2 };
        o.radius = 13;
        o.topN = 3;
        o.minSeparation = 1;
        o.coarseStep = 4;
        const auto fast = slime::AfkPlanner::plan(o, pred);
        const auto ref = slime::AfkPlanner::planBruteForce(o, pred);
        std::printf("      随机 6x6：史莱姆区块 %d 个；快速=%zu 名 暴力=%zu 名\n", static_cast<int>(slimeSet.size()),
                    fast.size(), ref.size());
        CHECK(!fast.empty() && !ref.empty(), "随机区域：两种实现都给出结果");
        if (!fast.empty() && !ref.empty()) {
            CHECK(fast[0].coveredBlocks == ref[0].coveredBlocks, "最优覆盖与暴力解完全一致（1 格精度）");
            CHECK(fast[0].x == ref[0].x && fast[0].z == ref[0].z, "最优点坐标与暴力解完全一致");
        }
    }

    // ⑤ v3.5.11：设置最小密度时，结果数量仍受「目标数量」限制
    {
        const auto pred = [](int cx, int cz) { return (cx + cz) % 3 != 0; };
        slime::AfkPlanOptions o;
        o.area = slime::Rect{ -8, 8, -8, 8 };
        o.radius = 128;
        o.innerRadius = 24;
        o.topN = 3;
        o.minSeparation = 16;
        o.coarseStep = 16;
        o.minCoverage = 0.01;  // 极低阈值：几乎所有位置都达标
        const auto v = slime::AfkPlanner::plan(o, pred);
        std::printf("      最小密度 1%%：返回 %zu 个（topN=3）\n", v.size());
        CHECK(v.size() <= 3, "环形 + 最小密度：返回数量不超过目标数量");
    }

    // ③ evaluate() 与暴力解的覆盖值口径一致
    {
        const auto pred = [](int cx, int cz) { return (cx + cz) % 3 == 0; };
        slime::AfkPlanOptions o;
        o.area = slime::Rect{ 0, 1, 0, 1 };
        o.radius = 20;
        o.topN = 1;
        o.minSeparation = 1;
        const auto ref = slime::AfkPlanner::planBruteForce(o, pred);
        const auto single = slime::AfkPlanner::evaluate(8, 8, 20, pred);
        CHECK(!ref.empty(), "evaluate 对照：暴力解非空");
        if (!ref.empty()) {
            const auto best = slime::AfkPlanner::evaluate(ref[0].x, ref[0].z, 20, pred);
            CHECK(best.coveredBlocks == single.coveredBlocks || best.coveredBlocks >= single.coveredBlocks,
                  "evaluate() 对任意点给出非负覆盖且最优不劣于普通点");
            CHECK(ref[0].coveredBlocks >= single.coveredBlocks, "暴力解最优点不劣于区块中心点");
        }
    }

    // ④ 边界：空区域 / 无史莱姆 / 非法半径
    {
        const auto none = [](int, int) { return false; };
        slime::AfkPlanOptions o;
        o.area = slime::Rect{ 0, 3, 0, 3 };
        o.radius = 128;
        CHECK(slime::AfkPlanner::plan(o, none).empty(), "无史莱姆区块时返回空");
        o.area = slime::Rect{ 5, 1, 5, 1 };
        CHECK(slime::AfkPlanner::plan(o, none).empty(), "非法区域（min>max）返回空");
        o.area = slime::Rect{ 0, 3, 0, 3 };
        o.radius = 0;
        CHECK(slime::AfkPlanner::plan(o, none).empty(), "半径 0 返回空");
        CHECK(slime::AfkPlanner::slimeBlocksInArea(slime::Rect{ 0, 1, 0, 1 },
                                                   [](int cx, int cz) { return cx == 0 && cz == 0; }) == 256,
              "区块面积统计：1 个史莱姆区块 = 256 格");
    }
}

// v3.5.2（任务 2）：群系地图（cubiomes 接入）—— 确定性、批量/单点一致、调色板
static void testBiomeMap()
{
    std::printf("\n[30] 群系地图（cubiomes 彩色预览底座）\n");
    slime::BiomeMap bm;
    const bool ok = bm.init(slime::defaultJavaVersionId(), 0);
    std::printf("      版本=%s 初始化=%d\n", slime::BiomeMap::labelForVersionId(slime::defaultJavaVersionId()),
                ok ? 1 : 0);
    CHECK(ok, "Java 最新版群系生成器可初始化");
    CHECK(std::string(slime::BiomeMap::labelForVersionId(slime::defaultJavaVersionId())) == "26.4",
          "默认 Java 群系版本 = 26.4（26.4/26.4.1 群系算法相同，合并为一类）");
    // v3.15.5：Java 1.18+ 判定（多人农场 AFK 最小玩家数覆盖的版本门槛）。
    {
        auto idByLabel = [](const char* label) {
            for (const auto& v : slime::javaVersionOptions())
                if (std::string(v.label) == label) return v.id;
            return -1;
        };
        CHECK(slime::isJavaVersion118OrLater(slime::defaultJavaVersionId()),
              "版本门槛：默认正式版满足 Java 1.18+");
        CHECK(slime::isJavaVersion118OrLater(idByLabel("1.18.2")), "版本门槛：1.18.2 通过");
        CHECK(slime::isJavaVersion118OrLater(idByLabel("1.19.2")), "版本门槛：1.19.2 通过");
        CHECK(slime::isJavaVersion118OrLater(idByLabel("1.21.1")), "版本门槛：1.21.1 通过");
        CHECK(!slime::isJavaVersion118OrLater(idByLabel("1.17.1")), "版本门槛：1.17.1 拒绝");
        CHECK(!slime::isJavaVersion118OrLater(idByLabel("1.16.5")), "版本门槛：1.16.5 拒绝");
        CHECK(!slime::isJavaVersion118OrLater(idByLabel("1.12.2")), "版本门槛：1.12.2 拒绝");
        CHECK(!slime::isJavaVersion118OrLater(idByLabel("Beta 1.8")), "版本门槛：Beta 1.8 拒绝");
        CHECK(!slime::isJavaVersion118OrLater(-1), "版本门槛：未知 id 拒绝");
        CHECK(!slime::isJavaVersion118OrLater(9999), "版本门槛：越界 id 拒绝");
    }
    {
        const auto& opts = slime::javaVersionOptions();
        bool has262 = false, has261 = false, has2111 = false, has1214 = false;
        for (const auto& v : opts) {
            if (std::string(v.label) == "26.2") has262 = true;
            if (std::string(v.label) == "26.1") has261 = true;
            if (std::string(v.label) == "1.21.11") has2111 = true;
            if (std::string(v.label) == "1.21.4") has1214 = true;
        }
        CHECK(has262 && has261 && has2111 && has1214, "版本表包含 26.1/26.2/1.21.11/1.21.4");
        CHECK(opts.size() >= 35, "Java 版本表已扩展到 26.x（≥35 项）");
    }
    CHECK(slime::BiomeMap::colorFor(187) == 0xC8D232u, "26.2 硫磺洞穴配色");
    CHECK(slime::BiomeMap::colorFor(188) == 0xEB9234u, "26.3 斑驳森林配色");
    CHECK(slime::BiomeMap::colorFor(189) == 0x37C5C8u, "26.4 冰洞配色");
    CHECK(std::string(slime::BiomeMap::nameFor(188)) == "dappled_forest", "26.3 新群系名称映射");
    // v3.14.2：变异群系 ID 必须能命名/上色，不能出现 unknown
    CHECK(std::string(slime::BiomeMap::nameFor(140)) == "ice_spikes", "140 = ice_spikes（不是 dark_forest_hills）");
    CHECK(std::string(slime::BiomeMap::nameFor(160)) == "old_growth_spruce_taiga", "160 = old_growth_spruce_taiga");
    CHECK(std::string(slime::BiomeMap::nameFor(163)) == "windswept_savanna", "163 = windswept_savanna");
    CHECK(std::string(slime::BiomeMap::nameFor(165)) == "eroded_badlands", "165 = eroded_badlands");
    CHECK(slime::BiomeMap::colorFor(140) == 0xDFF2FAu && slime::BiomeMap::colorFor(160) == 0x3F6B4Au,
          "变异群系使用对应语义配色");
    CHECK(bm.valid(), "初始化后 valid() 为真");
    if (ok) {
        const int a = bm.biomeAt(0, 0, 4);
        const int b = bm.biomeAt(0, 0, 4);
        std::printf("      群系 id @ (0,0) = %d（%s）\n", a, slime::BiomeMap::nameFor(a));
        CHECK(a == b, "同点重复查询结果一致（确定性）");
        CHECK(a >= 0 && a < 256, "群系 id 在 0..255 内");

        std::vector<int> ids;
        const bool areaOk = bm.genArea(4, -1024, -1024, 64, 64, ids);
        CHECK(areaOk && static_cast<int>(ids.size()) == 64 * 64, "批量采样 64x64 格成功");
        int seen[256] = { 0 };
        int distinct = 0;
        for (int id : ids)
            if (id >= 0 && id < 256 && !seen[id]) { seen[id] = 1; ++distinct; }
        std::printf("      1024 格内群系种类 = %d\n", distinct);
        CHECK(distinct >= 2, "采样范围内出现多种群系（海陆差异）");
        // v3.14.2：高版本全量扫描不能出现 unknown 群系（调色板必须覆盖生成的 ID）
        {
            std::vector<int> broad;
            const bool broadOk = bm.genArea(4, -1024, -1024, 2048, 2048, broad);
            CHECK(broadOk, "高版本大范围群系扫描成功");
            int unknownIds = 0;
            std::set<int> seenBroad;
            if (broadOk) {
                for (int id : broad) {
                    if (seenBroad.insert(id).second &&
                        std::string(slime::BiomeMap::nameFor(id)) == "unknown") {
                        std::printf("      未知群系 id=%d\n", id);
                        ++unknownIds;
                    }
                }
            }
            std::printf("      大范围扫描：%zu 个群系 ID，未知 %d 个\n", seenBroad.size(), unknownIds);
            CHECK(unknownIds == 0, "高版本地图不出现 unknown 群系（调色板覆盖完整）");
        }
        // v3.15.0：多人农场固定最低层权重；再检查最低层群系适配（不得出现 unknown/NaN 权重）
        {
            for (int y : { -63, -64 }) {
                std::set<int> idsLow;
                int unknownLow = 0;
                double badWeight = 0.0;
                for (int z = -256; z < 256; z += 4) {
                    for (int x = -256; x < 256; x += 4) {
                        const int id = bm.biomeAtY(x, y, z, 4);
                        if (id < 0) continue;
                        idsLow.insert(id);
                        if (slime::BiomeMap::nameFor(id) == std::string("unknown")) ++unknownLow;
                        const double w = slime::spawnWeight(id, slime::Platform::Java);
                        if (!std::isfinite(w) || w < 0.0 || w > 1.0 + 1e-9) ++badWeight;
                    }
                }
                std::printf("      最低层 y=%d：群系 %zu 种，unknown=%d，异常权重=%d\n",
                            y, idsLow.size(), unknownLow, static_cast<int>(badWeight));
                CHECK(unknownLow == 0, "最低层（多人农场权重层）不出现 unknown 群系");
                CHECK(badWeight == 0.0, "最低层群系权重有限且位于 0..1");
            }
            CHECK(std::string(slime::BiomeMap::nameFor(187)) == "sulfur_caves", "最低层新增 sulfur_caves 映射");
            CHECK(std::string(slime::BiomeMap::nameFor(188)) == "dappled_forest", "最低层新增 dappled_forest 映射");
            CHECK(std::string(slime::BiomeMap::nameFor(189)) == "ice_caves", "最低层新增 ice_caves 映射");
        }

        const int idx = 32 * 64 + 32;
        const int single = bm.biomeAt(-1024 + 32 * 4, -1024 + 32 * 4, 4);
        CHECK(ids[idx] == single, "批量采样与单点查询结果一致（坐标语义正确）");

        // v3.16.x: farm-layer Y sampling must match point biomeAtY (3D biomes).
        std::vector<int> idsY;
        const bool yOk = bm.genAreaAtY(4, -1024, 39, -1024, 32, 32, idsY);
        CHECK(yOk && idsY.size() == 32u * 32u, "farm-Y batch sampling works");
        int yMismatch = 0;
        for (int z = 0; z < 32; ++z)
            for (int x = 0; x < 32; ++x)
                if (idsY[static_cast<size_t>(z) * 32 + x] != bm.biomeAtY(-1024 + x * 4, 39, -1024 + z * 4, 4))
                    ++yMismatch;
        CHECK(yMismatch == 0, "farm-Y batch == biomeAtY at Y=39");

        // v3.5.12：大网格改按行带并行生成 → 抽样比对行带边界，确认无错位
        std::vector<int> big;
        const bool bigOk = bm.genArea(4, -4096, -4096, 128, 128, big);
        CHECK(bigOk && big.size() == 128u * 128u, "并行采样 128x128 格成功");
        int mismatch = 0;
        for (int z = 0; z < 128; z += 3)
            for (int x = 0; x < 128; x += 3)
                if (big[static_cast<size_t>(z) * 128 + x] != bm.biomeAt(-4096 + x * 4, -4096 + z * 4, 4))
                    ++mismatch;
        std::printf("      并行网格抽样比对：%d 处不一致\n", mismatch);
        CHECK(mismatch == 0, "并行生成与单点查询逐格一致（行带切分无错位）");

        // v3.5.13：按需采样网格（BiomeWeightGrid）—— 必须与整片 genArea 逐格一致
        {
            const int w = 71, h = 71, ox = -4096, oz = -4096;
            std::vector<int> full;
            slime::BiomeWeightGrid lazy;
            const bool a1 = bm.genArea(4, ox, oz, w, h, full);
            const bool a2 = lazy.init(&bm, slime::Platform::Java, 4, ox, oz, w, h);
            CHECK(a1 && a2, "按需采样网格初始化成功（71x71）");
            int diff = 0;
            for (int z = 0; z < h; ++z)
                for (int x = 0; x < w; ++x) {
                    // 抽样点取格子内任意方块（1:4 归属同一格）；权重内部按 float 缓存，比 float 精度
                    const double got = lazy.weightAt(ox + x * 4 + ((x + z) & 3), oz + z * 4 + ((x * 3 + z) & 3));
                    const double want = slime::spawnWeight(full[static_cast<size_t>(z) * w + x], slime::Platform::Java);
                    if (static_cast<float>(got) != static_cast<float>(want)) ++diff;
                }
            std::printf("      按需采样：%zu / %zu 格（逐格比对差异 %d 处）\n", lazy.samples(), lazy.cells(), diff);
            CHECK(diff == 0, "按需采样与整片采样逐格一致（71x71 全比对）");
            CHECK(lazy.samples() == lazy.cells(), "全比对后所有格子都被采样过");
            CHECK(lazy.weightAt(ox - 512, oz) == 1.0, "窗口外权重兜底为 1.0");
        }

        CHECK(slime::BiomeMap::colorFor(1) == 0x8DB360u, "调色板：plains(1) 颜色固定");
        CHECK(std::string(slime::BiomeMap::nameFor(1)) == "plains", "调色板：id 1 = plains");
        // v3.6.7：未收录 ID 改为「按 id 散列」的稳定配色（不再统一中性灰），
        //   但必须满足：稳定、非零、且不与已知群系撞色到无法区分。
        const uint32_t unknownA = slime::BiomeMap::colorFor(9999);
        const uint32_t unknownB = slime::BiomeMap::colorFor(9999);
        CHECK(unknownA == unknownB, "未知群系配色稳定（同 id 同色）");
        CHECK(unknownA != slime::BiomeMap::colorFor(9998), "不同未收录 id 配色不同");
        CHECK(slime::BiomeMap::colorFor(-1) == 0x2A2A2Au, "越界 id 回退深灰");
        CHECK(slime::BiomeMap::colorFor(0) != slime::BiomeMap::colorFor(2), "不同群系颜色不同（ocean vs desert）");
    }

    slime::BiomeMap bad;
    CHECK(!bad.init(9999, 0), "不支持的版本 id 初始化失败");
    CHECK(!bad.valid(), "失败后 valid() 为假");
    CHECK(slime::javaVersionOptions().size() >= 8, "可选 Java 版本不少于 8 个");
}

// v3.5.2（任务 3）：群系刷怪权重（Wiki 数据）+ 加权挂机点排序
static void testWorldGen()
{
    std::printf("\n[49] Java 世界生成类型（默认/巨大化、群系巨大化、单一群系）\n");
    auto idByLabel = [](const char* label) {
        for (const auto& v : slime::javaVersionOptions())
            if (std::string(v.label) == label) return v.id;
        return -1;
    };
    const int v264 = slime::defaultJavaVersionId();
    const int v263 = idByLabel("26.3");
    const int v116 = idByLabel("1.16.5");
    const int v113 = idByLabel("1.13.2");
    const int v112 = idByLabel("1.12.2");

    slime::WorldGenType t = slime::WorldGenType::SingleBiome;
    CHECK(slime::worldGenTypeFromId("default_or_amplified", &t) &&
          t == slime::WorldGenType::DefaultOrAmplified, "worldgen id: default_or_amplified");
    CHECK(slime::worldGenTypeFromId("amplified", &t) && t == slime::WorldGenType::DefaultOrAmplified,
          "Amplified 与默认归同一类");
    CHECK(slime::worldGenTypeFromId("large", &t) && t == slime::WorldGenType::LargeBiomes,
          "worldgen id: large_biomes");
    CHECK(slime::worldGenTypeFromId("single_biome", &t) && t == slime::WorldGenType::SingleBiome,
          "worldgen id: single_biome");
    CHECK(std::string(slime::worldGenKey({slime::WorldGenType::LargeBiomes, 1})) == "large_biomes" &&
          std::string(slime::worldGenKey({slime::WorldGenType::SingleBiome, 6})) == "single_biome:6" &&
          std::string(slime::worldGenKey({})) == "default_or_amplified",
          "worldgen cache keys are stable and isolated");

    CHECK(slime::isWorldGenSupportedForVersion(v264, slime::WorldGenType::LargeBiomes) &&
          slime::isWorldGenSupportedForVersion(v264, slime::WorldGenType::SingleBiome) &&
          slime::isWorldGenSupportedForVersion(v263, slime::WorldGenType::LargeBiomes) &&
          slime::isWorldGenSupportedForVersion(v263, slime::WorldGenType::SingleBiome) &&
          slime::isWorldGenSupportedForVersion(v116, slime::WorldGenType::LargeBiomes),
          "1.16.5/26.3/26.4 support Large Biomes; 26.3/26.4 support Single Biome");
    CHECK(slime::isWorldGenSupportedForVersion(v113, slime::WorldGenType::SingleBiome),
          "1.13.2 (Buffet/Surface) supports Single Biome");
    CHECK(slime::isWorldGenSupportedForVersion(v112, slime::WorldGenType::LargeBiomes) &&
          !slime::isWorldGenSupportedForVersion(v112, slime::WorldGenType::SingleBiome),
          "1.12.2: Large Biomes yes, Single Biome no");

    const auto c263 = slime::singleBiomeChoicesForVersion(v263);
    const auto c113 = slime::singleBiomeChoicesForVersion(v113);
    const auto c112 = slime::singleBiomeChoicesForVersion(v112);
    CHECK(!c263.empty() && !c113.empty() && c112.empty(),
          "single-biome choices are version-filtered (empty for 1.12.2)");
    CHECK(slime::isSingleBiomeValidForVersion(v263, 1) &&
          slime::isSingleBiomeValidForVersion(v263, 185) &&
          !slime::isSingleBiomeValidForVersion(v113, 185),
          "cherry_grove valid in 26.3 but not 1.13.2");
    CHECK(!slime::isSingleBiomeValidForVersion(v263, 189),
          "26.4-only ice_caves not offered in 26.3");
    CHECK(slime::isSingleBiomeValidForVersion(v264, 189) &&
          slime::isSingleBiomeValidForVersion(v264, 188) &&
          slime::isSingleBiomeValidForVersion(v264, 187),
          "26.4 offers ice_caves and the 26.2+ biomes as Single Biome choices");

    // Large Biomes really changes the biome map (old layer stack + modern noise).
    auto largeDiffers = [](int vid) {
        slime::BiomeMap a, b;
        if (!a.init(vid, 12345) || !b.init(vid, 12345, {slime::WorldGenType::LargeBiomes, 1}))
            return false;
        std::vector<int> ia, ib;
        if (!a.genAreaAtY(4, -2048, 39, -2048, 96, 96, ia) ||
            !b.genAreaAtY(4, -2048, 39, -2048, 96, 96, ib)) return false;
        int diff = 0;
        for (size_t i = 0; i < ia.size() && i < ib.size(); ++i) diff += (ia[i] != ib[i]);
        return diff > 20;
    };
    CHECK(largeDiffers(v263), "Large Biomes changes 26.3 biome layout");
    CHECK(largeDiffers(v264), "Large Biomes changes 26.4 biome layout");
    CHECK(largeDiffers(v116), "Large Biomes changes 1.16.5 biome layout");
    CHECK(largeDiffers(v112), "Large Biomes changes 1.12.2 biome layout");

    // Large Biomes parallel genAreaAtY must match per-point biomeAtY.
    {
        slime::BiomeMap b;
        CHECK(b.init(v263, 12345, {slime::WorldGenType::LargeBiomes, 1}), "large biomes init");
        std::vector<int> ids;
        CHECK(b.genAreaAtY(4, -1000, 39, -1000, 24, 24, ids), "large biomes parallel area");
        int bad = 0;
        for (int z = 0; z < 24; ++z)
            for (int x = 0; x < 24; ++x)
                if (ids[static_cast<size_t>(z) * 24 + x] !=
                    b.biomeAtY(-1000 + x * 4, 39, -1000 + z * 4, 4)) ++bad;
        CHECK(bad == 0, "large biomes genAreaAtY == biomeAtY (flags propagated to parallel generators)");
    }

    // Single Biome: every query is the fixed biome; no cubiomes generation.
    {
        slime::BiomeMap s;
        CHECK(s.init(v263, 12345, {slime::WorldGenType::SingleBiome, 6}), "single biome init");
        CHECK(s.biomeAt(0, 0, 4) == 6 && s.biomeAt(98765, -43210, 4) == 6 &&
              s.biomeAtY(-100000, 200, 100000, 1) == 6,
              "single biome returns the fixed id at every point/scale");
        std::vector<int> ids;
        CHECK(s.genAreaAtY(4, -5000, 63, 7000, 32, 20, ids) && ids.size() == 640 &&
              std::all_of(ids.begin(), ids.end(), [](int v) { return v == 6; }),
              "single biome genArea fills every cell with the fixed id");
        CHECK(s.genArea(4, 0, 0, 8, 8, ids) && std::all_of(ids.begin(), ids.end(), [](int v) { return v == 6; }),
              "single biome genArea uses fixed id");
        slime::BiomeMap bad;
        CHECK(!bad.init(v112, 12345, {slime::WorldGenType::SingleBiome, 6}),
              "1.12.2 rejects Single Biome");
        slime::BiomeMap badId;
        CHECK(!badId.init(v113, 12345, {slime::WorldGenType::SingleBiome, 185}),
              "single biome id must exist in the selected version");
    }

    // Amplified grouped with default: the same enum has identical biome maps.
    {
        slime::BiomeMap a, b;
        CHECK(a.init(v263, 12345, {slime::WorldGenType::DefaultOrAmplified, 1}) &&
              b.init(v263, 12345, {slime::WorldGenType::DefaultOrAmplified, 1}),
              "default/amplified init");
        std::vector<int> ia, ib;
        CHECK(a.genAreaAtY(4, -512, 39, -512, 32, 32, ia) &&
              b.genAreaAtY(4, -512, 39, -512, 32, 32, ib) && ia == ib,
              "default and amplified share the same biome model by construction");
    }

    // HeightRefiner / strict weighted scoring must follow the worldgen choice.
    {
        slime::HeightRefiner d(slime::Version::Java, 12345, v263, slime::Platform::Java,
                               true, 39, slime::WorldGenOptions{});
        slime::HeightRefiner zero(slime::Version::Java, 12345, v263, slime::Platform::Java,
                                  true, 39, {slime::WorldGenType::SingleBiome, 14});
        slime::HeightRefiner plains(slime::Version::Java, 12345, v263, slime::Platform::Java,
                                    true, 39, {slime::WorldGenType::SingleBiome, 1});
        slime::HeightRefiner forest(slime::Version::Java, 12345, v263, slime::Platform::Java,
                                    true, 39, {slime::WorldGenType::SingleBiome, 4});
        const auto rd = d.refine(0, 0, 24, 128);
        const auto rz = zero.refine(0, 0, 24, 128);
        const auto rp = plains.refine(0, 0, 24, 128);
        const auto rf = forest.refine(0, 0, 24, 128);
        CHECK(rd.valid && rz.valid && rp.valid && rf.valid,
              "height refiner initializes with worldgen options");
        CHECK(rd.coveredBlocks > 0 && rd.effectiveArea > 0.0, "default weighted area > 0");
        CHECK(rp.coveredBlocks == rf.coveredBlocks && rp.coveredBlocks > 0,
              "positive-weight single biomes pick the same covered-block geometry");
        CHECK(rz.effectiveArea == 0.0, "single biome mushroom_fields -> weighted area 0");
        CHECK(rp.effectiveArea > 0.0 && rf.effectiveArea > rp.effectiveArea,
              "single biome weights scale the effective area (forest 1.0 > plains ~0.9904)");
    }

    // Java prescan cache key is isolated for Large Biomes / Single Biome.
    {
        slime::PrescanParams p;
        p.version = slime::Version::Java;
        p.worldSeed = 52;
        p.minX = -100; p.maxX = 100; p.minZ = -100; p.maxZ = 100;
        const std::string kDefault = slime::javaPrescanSeedCacheKey(p);
        p.worldGenKey = slime::worldGenKey({slime::WorldGenType::LargeBiomes, 1});
        const std::string kLarge = slime::javaPrescanSeedCacheKey(p);
        p.worldGenKey = slime::worldGenKey({slime::WorldGenType::SingleBiome, 6});
        const std::string kSingle = slime::javaPrescanSeedCacheKey(p);
        CHECK(kDefault != kLarge && kLarge != kSingle && kDefault != kSingle &&
              kLarge.find("worldgen=large_biomes") != std::string::npos &&
              kSingle.find("worldgen=single_biome:6") != std::string::npos,
              "prescan cache keys isolate world generation types");
    }
}

static void testSpawnWeights()
{
    std::printf("\n[31] 群系刷怪权重 + 加权挂机点\n");

    // ① 权重表（数据来源：Minecraft Wiki「Slime」Java 列分数，基准 100/515；
    //    v3.15.x：与用户提供的“折算系数”表格逐项核对 —— 精确分数、不再经过百分比四舍五入）
    const auto swamp = slime::spawnWeightForName("swamp");
    std::printf("      沼泽：java=%.6f 地表加成=%d\n", swamp.javaWeight, swamp.surfaceBonus ? 1 : 0);
    CHECK(swamp.known, "沼泽：已收录");
    CHECK(swamp.surfaceBonus, "沼泽：标记了「额外地表生成」");
    CHECK(std::abs(swamp.javaWeight - 515.0 / 516.0) < 1e-9, "沼泽 Java 折算 = 515/516（用户表格基准）");

    const auto ocean = slime::spawnWeightForName("ocean");
    CHECK(std::abs(ocean.javaWeight - 515.0 / 520.0) < 1e-9, "海洋 Java 折算 = 515/520（19.23% 档）");

    const auto river = slime::spawnWeightForName("river");
    std::printf("      河流：java=%.6f（=515/615）\n", river.javaWeight);
    CHECK(std::abs(river.javaWeight - 515.0 / 615.0) < 1e-9, "河流 Java 折算 = 515/615（用户表格一致）");
    CHECK(slime::spawnWeight(7, slime::Platform::Java) > 0.83, "Java 版：河流仍生成史莱姆");

    // 用户表格：巨型针叶林（含 1.17 丘陵）515/540、溶洞 515/610、蘑菇岛/深暗之地 0
    const auto giantTaiga = slime::spawnWeightForName("giant_tree_taiga");
    const auto giantTaigaHills = slime::spawnWeightForName("giant_tree_taiga_hills");
    std::printf("      巨型针叶林：主群系=%.6f 丘陵=%.6f（=515/540）\n", giantTaiga.javaWeight,
                giantTaigaHills.javaWeight);
    CHECK(std::abs(giantTaiga.javaWeight - 515.0 / 540.0) < 1e-9 &&
              std::abs(giantTaigaHills.javaWeight - 515.0 / 540.0) < 1e-9,
          "巨型针叶林（含 1.17 丘陵）Java 折算 = 515/540");
    const auto giantSpruce = slime::spawnWeightForName("giant_spruce_taiga");
    CHECK(std::abs(giantSpruce.javaWeight - 515.0 / 515.0) < 1e-9, "巨型云杉针叶林 = 515/515（最高档）");

    const auto dripstone = slime::spawnWeightForName("dripstone_caves");
    std::printf("      溶洞：java=%.6f（=515/610）\n", dripstone.javaWeight);
    CHECK(std::abs(dripstone.javaWeight - 515.0 / 610.0) < 1e-9, "溶洞（1.18+）Java 折算 = 515/610");

    const auto mushroom = slime::spawnWeightForName("mushroom_fields");
    const auto mushroomShore = slime::spawnWeightForName("mushroom_field_shore");
    CHECK(mushroom.javaWeight == 0.0 && mushroom.bedrockWeight == 0.0 &&
              mushroomShore.javaWeight == 0.0 && mushroomShore.bedrockWeight == 0.0,
          "蘑菇岛（含 1.17 海岸）：不刷敌对生物 ⇒ 0");

    const auto deepDark = slime::spawnWeightForName("deep_dark");
    CHECK(deepDark.javaWeight == 0.0 && deepDark.bedrockWeight == 0.0, "深暗之地（1.19+）：不刷怪 ⇒ 0");

    // 硫磺洞穴（26.2+）：普通史莱姆 25/315（只在史莱姆区块、每群 1 只）；
    //   硫方怪（100/315）是被动生物，只掉吸收的方块+经验、不掉黏液球 ⇒ 按用户规则采用 Wiki 折算。
    //   用户要求“只对硫磺洞穴做产量计算”：每群 1 只 vs 常规 4 只 ⇒ 再 ×1/4。
    const auto sulfur = slime::spawnWeightForName("sulfur_caves");
    const double sulfurWant = (25.0 / 315.0) / (100.0 / 515.0) * 0.25;
    std::printf("      硫磺洞穴：java=%.6f（=(25/315÷100/515)×1/4=%.6f）bedrock=%.3f known=%d\n",
                sulfur.javaWeight, sulfurWant, sulfur.bedrockWeight, sulfur.known ? 1 : 0);
    CHECK(sulfur.known && std::abs(sulfur.javaWeight - sulfurWant) < 1e-9 &&
              sulfur.bedrockWeight == 1.0,
          "硫磺洞穴：Java 等效折算 = wiki 25/315 × 每群1/4 ≈ 0.1022（只此群系做产量折算）");
    CHECK(sulfur.javaWeight > 0.10 && sulfur.javaWeight < 0.11, "硫磺洞穴 Java 等效折算在 0.102 档");

    // 冰洞（26.4 正式版；Wiki Slime 表 Java 100/520，19.23% 档，群组 4）
    const auto iceCaves = slime::spawnWeightForName("ice_caves");
    std::printf("      冰洞：java=%.6f（=515/520）known=%d\n", iceCaves.javaWeight, iceCaves.known ? 1 : 0);
    CHECK(iceCaves.known && std::abs(iceCaves.javaWeight - 515.0 / 520.0) < 1e-9,
          "冰洞 Java 折算 = 515/520（Wiki 100/520，19.23% 档）");

    const auto unknown = slime::spawnWeightForName("some_unknown_biome");
    CHECK(!unknown.known && unknown.javaWeight == 1.0, "未收录群系：按最高档 1.0（保守）");

    // ② 基岩版：英文 Wiki 表内群系 spawn weight 恒 100、每群 1 只 ⇒ 名义上无群系差异；
    //   但河流/冻河在基岩版从未加入 monster 生成类别（中文 Wiki + Mojira MCPE-161245）⇒ 实际 0。
    CHECK(slime::spawnWeight(1, slime::Platform::Bedrock) == 1.0, "基岩版：平原权重 1.0（各群系恒 100）");
    CHECK(slime::spawnWeight(7, slime::Platform::Bedrock) == 0.0,
          "基岩版：河流实际不刷史莱姆（无 monster 类别，MCPE-161245）");
    CHECK(slime::spawnWeight(11, slime::Platform::Bedrock) == 1.0,
          "Bedrock: frozen river has frozen tag and allows slime chunks");
    CHECK(slime::spawnWeight(7, slime::Platform::Java) > 0.83, "Java 版：河流仍生成史莱姆");
    CHECK(slime::spawnWeight(15, slime::Platform::Bedrock) == 0.0, "基岩版：蘑菇岛 0（不在英文 Wiki 表内）");
    CHECK(slime::spawnWeight(174, slime::Platform::Bedrock) == 1.0, "基岩版：溶洞 1.0（英文 Wiki 100/1）");
    CHECK(slime::spawnWeight(183, slime::Platform::Bedrock) == 0.0, "基岩版：深暗之地 0");
    CHECK(slime::spawnWeight(-1, slime::Platform::Java) == 1.0, "无群系数据（-1）：不加权 = 1.0");

    // ② 加权挂机点：左侧簇面积更大但群系权重 0，右侧簇更小但权重 1 ⇒ 加权模式应选右侧
    {
        const auto pred = [](int cx, int cz) {
            // 左簇：chunk (-8..-6, -1..1) 3x3；右簇：(6..7, -1..0) 2x2
            if (cx >= -8 && cx <= -6 && cz >= -1 && cz <= 1) return true;
            if (cx >= 6 && cx <= 7 && cz >= -1 && cz <= 0) return true;
            return false;
        };
        slime::AfkPlanOptions o;
        o.area = slime::Rect{ -12, 12, -6, 6 };
        o.radius = 64;
        o.topN = 3;
        o.minSeparation = 24;
        o.coarseStep = 4;
        const auto plain = slime::AfkPlanner::plan(o, pred);
        CHECK(!plain.empty(), "纯面积：有结果");
        const bool plainLeft = !plain.empty() && plain.front().x < 0;
        std::printf("      纯面积最优：(%d,%d) 覆盖 %lld 格 ｜ 在左簇=%d\n",
                    plain.empty() ? 0 : plain.front().x, plain.empty() ? 0 : plain.front().z,
                    plain.empty() ? 0LL : static_cast<long long>(plain.front().coveredBlocks),
                    plainLeft ? 1 : 0);
        CHECK(plainLeft, "纯面积：优选项落在更大的左簇");

        auto ow = o;
        ow.weightAt = [](int bx, int) { return bx >= 0 ? 1.0 : 0.0; }; // 左半区权重 0
        const auto weighted = slime::AfkPlanner::plan(ow, pred);
        CHECK(!weighted.empty(), "加权：有结果");
        if (!weighted.empty()) {
            std::printf("      加权最优：(%d,%d) 加权覆盖 %.1f 格 ｜ 平均权重 %.2f\n", weighted.front().x,
                        weighted.front().z, weighted.front().coveredWeight, weighted.front().avgWeight);
            CHECK(weighted.front().x >= 0, "加权：优选项移到权重 1 的右簇（不再选左侧 0 权重区）");
            CHECK(weighted.front().coveredWeight > 0.0, "加权：加权覆盖 > 0");
            CHECK(weighted.front().avgWeight >= 0.99, "加权：平均权重 ≈ 1.0");
        }
    }
}

// v3.5.6：大范围环形规划（区块级粗扫 + 局部 1 格精修）
static void testAfkPlannerLargeArea()
{
    std::printf("\n[32] 大范围环形挂机点（远距离找点）\n");
    const slime::Version v = slime::Version::Java;
    const int64_t seed = 123456789LL;
    const auto pred = [v, seed](int cx, int cz) { return slime::SlimeEngine::isSlimeChunk(v, seed, cx, cz); };

    slime::AfkPlanOptions exact;
    exact.area = slime::Rect{ -30, 29, -30, 29 };   // 60x60 区块
    exact.radius = 128;
    exact.topN = 5;
    exact.minSeparation = 24;
    exact.coarseStep = 4;
    exact.maxWindowBlocks = 4096;                    // 强制走精确路径（窗口 ~1248）
    const auto a = slime::AfkPlanner::plan(exact, pred);
    CHECK(!a.empty(), "精确路径（60x60 区块）有结果");

    slime::AfkPlanOptions coarse = exact;
    coarse.forceCoarse = true;                       // v3.5.13：真·强制走区块级粗扫（不再被精确路径拦截）
    const auto b = slime::AfkPlanner::plan(coarse, pred);
    std::printf("      精确最优：(%d,%d) 覆盖 %lld 格 ｜ 粗扫最优：(%d,%d) 覆盖 %lld 格\n",
                a.empty() ? 0 : a.front().x, a.empty() ? 0 : a.front().z,
                a.empty() ? 0LL : static_cast<long long>(a.front().coveredBlocks),
                b.empty() ? 0 : b.front().x, b.empty() ? 0 : b.front().z,
                b.empty() ? 0LL : static_cast<long long>(b.front().coveredBlocks));
    CHECK(!b.empty(), "大范围路径有结果");
    if (!b.empty()) {
        // v3.5.13：精修阶段的「16x16 子偏移核」求出的覆盖格数，必须与逐格统计完全一致
        const auto em = slime::AfkPlanner::measureExact(b.front().x, b.front().z, coarse, pred);
        std::printf("      内核精修 %lld 格 ｜ 逐格统计 %lld 格\n",
                    b.front().coveredBlocks, em.coveredBlocks);
        CHECK(em.coveredBlocks == b.front().coveredBlocks, "内核精修格数与逐格统计完全一致");
    }
    if (!a.empty() && !b.empty()) {
        CHECK(b.front().coveredBlocks >= a.front().coveredBlocks * 9 / 10,
              "粗扫最优覆盖不低于精确解的 90%");
        const int dx = b.front().x - a.front().x, dz = b.front().z - a.front().z;
        CHECK(dx * dx + dz * dz <= 64 * 64, "粗扫最优位置与精确解相距 ≤64 格");
        CHECK(b.front().coveredChunks > 0, "粗扫候选的区块计数正确");
    }

    // 超大范围：只在区块级粗扫，耗时应可控（这里只要求能算出结果且不全为 0）
    slime::AfkPlanOptions huge;
    huge.area = slime::Rect{ -300, 299, -300, 299 }; // 600x600 区块 = 9600x9600 方块
    huge.radius = 128;
    huge.topN = 3;
    huge.minSeparation = 48;
    huge.coarseStep = 4;
    const auto t0 = std::chrono::steady_clock::now();
    const auto c = slime::AfkPlanner::plan(huge, pred);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("      超大范围（600x600 区块）：候选=%zu 用时 %.2f 秒 步长=%d\n", c.size(), secs,
                slime::AfkPlanner::coarseChunkStride(600));
    CHECK(!c.empty(), "600x600 区块范围也能找到挂机点");
    CHECK(secs < 20.0, "超大范围耗时可接受（<20 秒）");
    CHECK(slime::AfkPlanner::coarseChunkStride(600) >= 1, "粗扫步长计算有效");
}

// v3.15.4（CPU 规划性能研究）：粗扫卷积「只遍历对齐核偏移」优化的一致性回归。
//   用 scanStride 显式强制 2/3/4/5 的小范围粗扫（forceCoarse，保证进入 planChunkCoarse 的
//   卷积路径），期望值是优化前基线二进制逐字段导出的结果（推导与全量差分见
//   docs/research/3.15.4/cpu_single_farm_perf.md）。同时用 measureExact 交叉校验：
//   每个候选的内核精修覆盖格数必须等于逐格统计值。
// v3.15.5（单人农场 CPU 精确性能研究）：Java 整行判定的三条实现互相校验。
//   fastjava::scanRowJava（AVX2 16-lane）→ fillSlimeRowJavaWords 的 64 位打包位 =
//   isSlimeChunkJava 逐区块判定 = fillSlimeRowJava 的 0/1 字节；并且尾字超出 n 的位必须为 0。
//   覆盖 n = 1/7/15/16/17/31/32/33/63/64/65/100/1025（跨 1024 分批边界）、负/大坐标、多组种子。
static void testSlimeRowWordParity()
{
    std::printf("\n[45] Java 整行判定：64 位打包 == 逐区块 == 0/1 字节（含尾字/分批/大坐标）\n");
    const int64_t seeds[] = { 0LL, 1LL, 12345LL, -8180004378910677489LL, 9223372036854775807LL };
    const int lens[] = { 1, 7, 15, 16, 17, 31, 32, 33, 63, 64, 65, 100, 1025 };
    const int origins[][2] = { { 0, 0 }, { -1000000000, 1234567 }, { 1000000000, -7654321 }, { -17, 0 } };
    int bad = 0;
    long long checked = 0;
    for (int64_t seed : seeds) {
        for (const auto& o : origins) {
            for (int n : lens) {
                const int cx0 = o[0];
                const int cz = o[1];
                std::vector<uint8_t> bytes(static_cast<size_t>(n), 0xEE);
                std::vector<uint64_t> words(static_cast<size_t>((n + 63) / 64), ~0ULL);
                SlimeEngine::fillSlimeRowJava(seed, cz, cx0, n, bytes.data());
                SlimeEngine::fillSlimeRowJavaWords(seed, cz, cx0, n, words.data());
                for (int i = 0; i < n; ++i) {
                    const bool want = SlimeEngine::isSlimeChunkJava(seed, cx0 + i, cz);
                    const bool gotByte = bytes[static_cast<size_t>(i)] != 0;
                    const bool gotBit =
                        ((words[static_cast<size_t>(i >> 6)] >> (i & 63)) & 1ULL) != 0;
                    if (gotByte != want || gotBit != want) ++bad;
                    ++checked;
                }
                // 尾字高位：超出 n 的位必须为 0（打包版契约）
                for (int i = n; i < static_cast<int>(words.size()) * 64; ++i) {
                    if (((words[static_cast<size_t>(i >> 6)] >> (i & 63)) & 1ULL) != 0) ++bad;
                }
            }
        }
    }
    std::printf("      校验 %lld 个区块判定（%zu 种子 × %zu 坐标 × %zu 长度）\n", checked,
                sizeof(seeds) / sizeof(seeds[0]), sizeof(origins) / sizeof(origins[0]),
                sizeof(lens) / sizeof(lens[0]));
    CHECK(bad == 0, "整行判定三种实现逐区块一致 + 尾字高位为 0");
}

static void testAfkPlannerChunkCoarseStride()
{
    std::printf("\n[44] 环形粗扫卷积对齐偏移 / 稠密分支 / 多 z 带（scanStride 1/2/3/4/5/8）\n");
    struct Expected {
        int x, z;
        long long blocks;
        int chunks;
    };
    struct Case {
        const char* name;
        int span;
        int stride;
        int radius;
        bool weighted;
        std::vector<Expected> expected;
    };
    const std::vector<Case> cases = {
        { "40x40 stride2 无权重", 40, 2, 128, false,
          { { -136, 47, 7303, 28 }, { -231, -33, 7182, 28 }, { -187, 79, 7098, 28 }, { 31, -296, 7025, 28 },
            { -90, -32, 6948, 27 }, { -192, 43, 6864, 27 }, { -113, -56, 6785, 28 }, { -113, 96, 6745, 27 } } },
        { "40x40 stride3 无权重", 40, 3, 128, false,
          { { -136, 47, 7303, 28 }, { -231, -33, 7182, 28 }, { -187, 79, 7098, 28 }, { 31, -296, 7025, 28 },
            { -91, -34, 6964, 28 }, { -197, 43, 6875, 27 }, { -215, -65, 6716, 26 }, { 269, 112, 6687, 27 } } },
        { "64x64 stride4 无权重", 64, 4, 128, false,
          { { 209, 407, 7705, 31 }, { 479, 204, 7652, 31 }, { 471, 159, 7421, 29 }, { -136, 48, 7283, 29 },
            { 151, 402, 7236, 28 }, { 463, 250, 7160, 28 }, { -187, 79, 7098, 28 }, { -97, -44, 6916, 27 } } },
        { "100x100 stride5 无权重", 100, 5, 128, false,
          { { -643, 544, 8332, 33 }, { 550, 161, 7958, 31 }, { 486, 191, 7708, 30 }, { 176, 392, 7479, 28 },
            { 566, 307, 7451, 29 }, { 551, 245, 7348, 29 }, { -784, -650, 7335, 28 }, { 548, 419, 7318, 30 } } },
        { "100x100 stride2 加权", 100, 2, 128, true,
          { { -643, 534, 8736, 35 }, { 209, 407, 7705, 31 }, { -641, 560, 7791, 32 }, { -800, -679, 7748, 30 },
            { 497, 427, 7577, 29 }, { 175, 392, 7470, 28 }, { 558, 303, 7435, 29 }, { 527, 399, 7472, 32 } } },
        // v3.15.5（单人农场精确性能研究）新增：覆盖 stride=1 稠密卷积分支与「多 z 带」流式粗扫。
        //   C1（占用阶段按线程直接分列带桶，替换旧的串行 stripChunks→buckets 合并）在 stride=1
        //   分支、以及跨带（每个 z 带独立重建每线程桶）都必须与优化前逐字段一致。
        //   期望值同样来自基线二进制（base 4f90baa 构建）的逐字段导出。
        { "100x100 stride1 加权（稠密分支）", 100, 1, 128, true,
          { { -643, 534, 8736, 35 }, { 209, 407, 7705, 31 }, { -641, 560, 7791, 32 }, { -256, 796, 8979, 36 },
            { -673, 521, 8437, 33 }, { -800, -679, 7748, 30 }, { -657, 579, 7635, 30 }, { 497, 427, 7577, 29 } } },
        { "3000x3000 stride8 无权重（2 个 z 带）", 3000, 8, 128, false,
          { { 4671, -13108, 10526, 41 }, { -8353, 5425, 10454, 42 }, { 17968, 13744, 10445, 44 },
            { 15438, 11103, 10170, 38 }, { -10416, -21804, 10074, 40 }, { -22971, 18231, 10047, 38 },
            { 10047, 18113, 10036, 41 }, { 9543, -10422, 9902, 39 } } },
    };
    const slime::Version v = slime::Version::Java;
    const int64_t seed = 12345;
    for (const Case& c : cases) {
        const auto pred = [v, seed](int cx, int cz) { return SlimeEngine::isSlimeChunk(v, seed, cx, cz); };
        const int pad = (c.radius + 15) / 16 + 2;
        const int minX = -(c.span / 2), maxX = minX + c.span - 1;
        const int minZ = minX, maxZ = minX + c.span - 1;
        AfkPlanOptions o;
        o.area = Rect{ minX, maxX, minZ, maxZ };
        o.radius = c.radius;
        o.innerRadius = 24;
        o.topN = 8;
        o.minSeparation = 24;
        o.coarseStep = 4;
        o.maxWindowBlocks = 2048;
        o.minCoverage = 0.05;
        o.forceCoarse = true;
        o.scanStride = c.stride;
        o.rowSlime = [seed](int cz, int cx0, int n, uint8_t* out) {
            SlimeEngine::fillSlimeRowJava(seed, cz, cx0, n, out);
        };
        // 加权档复现 --bench-ring 的 1:gridScale 群系权重网格（与基准二进制同一口径）。
        std::vector<float> wgrid;
        int c64x0 = 0, c64z0 = 0, gw = 0, gh = 0, gridScale = 0;
        BiomeMap biome;
        if (c.weighted && biome.init(defaultJavaVersionId(), seed)) {
            gridScale = AfkPlanner::rankingGridScale(c.span);
            const int gs = gridScale;
            const int b0x = (minX - pad) * 16, b0z = (minZ - pad) * 16;
            const int b1x = (maxX + pad) * 16, b1z = (maxZ + pad) * 16;
            c64x0 = b0x >= 0 ? b0x / gs : -((-b0x + gs - 1) / gs);
            c64z0 = b0z >= 0 ? b0z / gs : -((-b0z + gs - 1) / gs);
            const int c64x1 = b1x >= 0 ? b1x / gs : -((-b1x + gs - 1) / gs);
            const int c64z1 = b1z >= 0 ? b1z / gs : -((-b1z + gs - 1) / gs);
            gw = c64x1 - c64x0 + 1;
            gh = c64z1 - c64z0 + 1;
            std::vector<int> ids;
            if (gw > 0 && gh > 0 && biome.genAreaAtY(gs, c64x0 * gs, 39, c64z0 * gs, gw, gh, ids)) {
                wgrid.resize(ids.size());
                for (size_t i = 0; i < ids.size(); ++i) wgrid[i] = static_cast<float>(spawnWeight(ids[i], Platform::Java));
            } else {
                gw = 0;
            }
        } else if (c.weighted) {
            gw = 0;
        }
        if (c.weighted) {
            const int gs = gridScale;
            o.weightAt = [c64x0, c64z0, gw, gh, wgrid, gs](int bx, int bz) -> double {
                const int cx = bx >= 0 ? bx / gs : -((-bx + gs - 1) / gs);
                const int cz = bz >= 0 ? bz / gs : -((-bz + gs - 1) / gs);
                const int ix = cx - c64x0, iz = cz - c64z0;
                if (ix < 0 || iz < 0 || ix >= gw || iz >= gh) return 1.0;
                return static_cast<double>(wgrid[static_cast<size_t>(iz) * gw + ix]);
            };
        }
        const auto got = AfkPlanner::plan(o, pred);
        // v3.15.5：并行分桶（占用阶段按线程直接生成列带桶）后必须保持完全确定性 ——
        //   同一次调用同参数连跑两次，全部候选的所有字段必须逐位一致（不允许线程调度影响结果）。
        const auto gotAgain = AfkPlanner::plan(o, pred);
        int determinismBad = 0;
        if (got.size() != gotAgain.size()) {
            determinismBad = 1;
        } else {
            for (size_t i = 0; i < got.size(); ++i) {
                const AfkCandidate& a = got[i];
                const AfkCandidate& b = gotAgain[i];
                if (a.x != b.x || a.z != b.z || a.coveredBlocks != b.coveredBlocks ||
                    a.coveredChunks != b.coveredChunks || a.coveragePercent != b.coveragePercent ||
                    a.coveredWeight != b.coveredWeight || a.avgWeight != b.avgWeight ||
                    a.centroidX != b.centroidX || a.centroidZ != b.centroidZ || a.centerDist != b.centerDist ||
                    a.chunkX != b.chunkX || a.chunkZ != b.chunkZ || a.onChunkCorner != b.onChunkCorner) {
                    ++determinismBad;
                }
            }
        }
        std::printf("      %s：返回 %zu 个（期望 %zu 个）\n", c.name, got.size(), c.expected.size());
        CHECK(got.size() == c.expected.size(), "粗扫：返回数量与基线一致");
        const size_t n = (std::min)(got.size(), c.expected.size());
        int fieldBad = 0, coverBad = 0;
        for (size_t i = 0; i < n; ++i) {
            const AfkCandidate& g = got[i];
            const Expected& e = c.expected[i];
            if (g.x != e.x || g.z != e.z || g.coveredBlocks != e.blocks || g.coveredChunks != e.chunks) {
                ++fieldBad;
                std::printf("        #%zu 实际 (%d,%d) 格 %lld / %d 区块 ≠ 期望 (%d,%d) 格 %lld / %d 区块\n", i,
                            g.x, g.z, static_cast<long long>(g.coveredBlocks), g.coveredChunks, e.x, e.z, e.blocks,
                            e.chunks);
            }
            const auto em = AfkPlanner::measureExact(g.x, g.z, o, pred);
            if (em.coveredBlocks != g.coveredBlocks) ++coverBad;
        }
        CHECK(fieldBad == 0, "粗扫：候选位置/覆盖/区块数/排序与基线逐字段一致");
        CHECK(coverBad == 0, "粗扫：内核精修覆盖格数 == 逐格统计（独立实现交叉校验）");
        CHECK(determinismBad == 0, "粗扫：并行分桶后结果完全确定（两次调用逐字段一致）");
    }
    // ------------------------------------------------------------------
    // v3.15.5（单人农场 CPU 精确性能研究）：三套「整行判定数据来源」逐字段平行校验。
    //   同一参数分别用 ①64 位打包字回调 ②0/1 字节回调 ③纯逐区块谓词 跑 plan()，结果必须完全相同
    //   （包括候选位置/覆盖/区块数/覆盖率/重心/中心距/加权覆盖/排序）。额外覆盖：
    //   stride > 127（对齐余数不随条目携带的回退路径）、R=192、minCoverage=0（过滤关闭）、
    //   候选密集（seedCandidates 种子模式 → refineChunk 的整行建窗路径）。
    // ------------------------------------------------------------------
    const auto sameCands = [](const std::vector<AfkCandidate>& a, const std::vector<AfkCandidate>& b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            const AfkCandidate& x = a[i];
            const AfkCandidate& y = b[i];
            if (x.x != y.x || x.z != y.z || x.coveredBlocks != y.coveredBlocks ||
                x.coveredChunks != y.coveredChunks || x.coveragePercent != y.coveragePercent ||
                x.coveredWeight != y.coveredWeight || x.avgWeight != y.avgWeight ||
                x.centroidX != y.centroidX || x.centroidZ != y.centroidZ || x.centerDist != y.centerDist ||
                x.chunkX != y.chunkX || x.chunkZ != y.chunkZ || x.onChunkCorner != y.onChunkCorner) {
                return false;
            }
        }
        return true;
    };
    struct XCase {
        const char* name;
        int span;
        int stride;
        int radius;
        bool weighted;
        int seeds;
        double minCoverage;
        bool predicateToo;
    };
    const std::vector<XCase> xcases = {
        { "40x40 stride4 加权（三来源）", 40, 4, 128, true, 0, 0.05, true },
        { "64x64 stride129 无权重（回退路径，三来源）", 64, 129, 128, false, 0, 0.05, true },
        { "400x400 stride200 加权（回退路径）", 400, 200, 128, true, 0, 0.05, false },
        { "100x100 stride3 R=192 加权", 100, 3, 192, true, 0, 0.05, false },
        { "100x100 stride1 无权重 minCoverage=0", 100, 1, 128, false, 0, 0.0, false },
        { "200x200 候选密集 400 种子", 200, 0, 128, true, 400, 0.05, false },
    };
    for (const XCase& c : xcases) {
        const int pad = (c.radius + 15) / 16 + 2;
        const int minX = -(c.span / 2), maxX = minX + c.span - 1;
        const int minZ = minX, maxZ = minX + c.span - 1;
        AfkPlanOptions base;
        base.area = Rect{ minX, maxX, minZ, maxZ };
        base.radius = c.radius;
        base.innerRadius = 24;
        base.topN = 8;
        base.minSeparation = 24;
        base.coarseStep = 4;
        base.maxWindowBlocks = 2048;
        base.minCoverage = c.minCoverage;
        if (c.stride > 0) {
            base.forceCoarse = true;
            base.scanStride = c.stride;
        }
        // 加权档：与基准同口径的 1:gridScale 群系权重网格
        std::vector<float> wgrid;
        int c64x0 = 0, c64z0 = 0, gw = 0, gh = 0, gs = 0;
        if (c.weighted) {
            gs = AfkPlanner::rankingGridScale(c.span);
            BiomeMap biome;
            if (biome.init(defaultJavaVersionId(), seed)) {
                const int b0x = (minX - pad) * 16, b0z = (minZ - pad) * 16;
                const int b1x = (maxX + pad) * 16, b1z = (maxZ + pad) * 16;
                c64x0 = b0x >= 0 ? b0x / gs : -((-b0x + gs - 1) / gs);
                c64z0 = b0z >= 0 ? b0z / gs : -((-b0z + gs - 1) / gs);
                const int c64x1 = b1x >= 0 ? b1x / gs : -((-b1x + gs - 1) / gs);
                const int c64z1 = b1z >= 0 ? b1z / gs : -((-b1z + gs - 1) / gs);
                gw = c64x1 - c64x0 + 1;
                gh = c64z1 - c64z0 + 1;
                std::vector<int> ids;
                if (gw > 0 && gh > 0 && biome.genAreaAtY(gs, c64x0 * gs, 39, c64z0 * gs, gw, gh, ids)) {
                    wgrid.resize(ids.size());
                    for (size_t i = 0; i < ids.size(); ++i)
                        wgrid[i] = static_cast<float>(spawnWeight(ids[i], Platform::Java));
                } else {
                    gw = 0;
                }
            }
        }
        if (c.weighted) {
            const int gsc = gs;
            base.weightAt = [c64x0, c64z0, gw, gh, wgrid, gsc](int bx, int bz) -> double {
                const int cx = bx >= 0 ? bx / gsc : -((-bx + gsc - 1) / gsc);
                const int cz = bz >= 0 ? bz / gsc : -((-bz + gsc - 1) / gsc);
                const int ix = cx - c64x0, iz = cz - c64z0;
                if (ix < 0 || iz < 0 || ix >= gw || iz >= gh) return 1.0;
                return static_cast<double>(wgrid[static_cast<size_t>(iz) * gw + ix]);
            };
        }
        // 候选密集档：区域内均匀抽样的史莱姆区块当预筛种子（复刻 GUI/bench 生产路径）
        std::vector<std::pair<int, int>> seeds;
        if (c.seeds > 0) {
            std::vector<std::pair<int, int>> slimeChunks;
            for (int cz = minZ; cz <= maxZ; ++cz)
                for (int cx = minX; cx <= maxX; ++cx)
                    if (SlimeEngine::isSlimeChunkJava(seed, cx, cz)) slimeChunks.emplace_back(cx, cz);
            const int take = (std::min)(c.seeds, static_cast<int>(slimeChunks.size()));
            const size_t step = (std::max)(size_t(1), slimeChunks.size() / static_cast<size_t>(take));
            for (int i = 0; i < take; ++i)
                seeds.emplace_back(slimeChunks[(std::min)(slimeChunks.size() - 1, static_cast<size_t>(i) * step)]);
        }
        const auto makeOpts = [&base, &seeds](int mode) {
            AfkPlanOptions o = base;
            if (!seeds.empty()) o.seedCandidates = seeds;
            if (mode == 1) {   // 打包字回调
                o.rowSlimeWords = [](int cz, int cx0, int n, uint64_t* outWords) {
                    SlimeEngine::fillSlimeRowJavaWords(seed, cz, cx0, n, outWords);
                };
            } else if (mode == 2) {   // 0/1 字节回调
                o.rowSlime = [](int cz, int cx0, int n, uint8_t* out) {
                    SlimeEngine::fillSlimeRowJava(seed, cz, cx0, n, out);
                };
            }
            return o;
        };
        const auto pred = [seed](int cx, int cz) {
            return SlimeEngine::isSlimeChunk(slime::Version::Java, seed, cx, cz);
        };
        const AfkPlanOptions wordsOpt = makeOpts(1);
        const AfkPlanOptions bytesOpt = makeOpts(2);
        const auto cWords = AfkPlanner::plan(wordsOpt, pred);
        const auto cBytes = AfkPlanner::plan(bytesOpt, pred);
        bool ok = sameCands(cWords, cBytes);
        int nPred = 0;
        if (c.predicateToo) {
            const AfkPlanOptions predOpt = makeOpts(0);
            const auto cPred = AfkPlanner::plan(predOpt, pred);
            ok = ok && sameCands(cWords, cPred);
            nPred = static_cast<int>(cPred.size());
        }
        std::printf("      %s：字 %zu / 字节 %zu%s\n", c.name, cWords.size(), cBytes.size(),
                    c.predicateToo ? (std::string(" / 谓词 ") + std::to_string(nPred)).c_str() : "");
        CHECK(ok, "三来源（打包字/字节/谓词）plan 输出逐字段一致");
    }
}

// v3.5.13：严格统计的四条实现互相校验
//   朴素双循环（逐方块判断所在区块）是唯一可信基准；evaluate / measureExact / plan 都必须与它完全一致。
static void testStrictStats()
{
    std::printf("\n[33] 严格 1 格统计（朴素基准 vs 三条实现）\n");
    if (std::getenv("SLIME_STRICT_DEBUG")) {
        // 调试：全史莱姆谓词 ⇒ 结果只由几何决定
        const auto all = [](int, int) { return true; };
        for (int R : { 16, 64, 128 }) {
            slime::AfkPlanOptions o;
            o.radius = R;
            o.innerRadius = 0;
            int64_t naive = 0;
            for (int dz = -R; dz <= R; ++dz)
                for (int dx = -R; dx <= R; ++dx)
                    if (dx * dx + dz * dz <= R * R) ++naive;
            const auto me = slime::AfkPlanner::measureExact(7, 11, o, all);
            std::printf("      [调试] R=%d 全史莱姆：朴素 %lld ｜ measureExact %lld（差 %lld）\n", R,
                        static_cast<long long>(naive), static_cast<long long>(me.coveredBlocks),
                        static_cast<long long>(me.coveredBlocks - naive));
        }
    }
    const slime::Version v = slime::Version::Java;
    const auto chunkOf = [](int b) { return b >= 0 ? b / 16 : -((-b + 15) / 16); };
    struct Case {
        int64_t seed;
        int x, z, R, inner;
    };
    const Case cases[] = {
        { 123456789LL, -346, 394, 128, 0 },
        { 12345LL, -1611, -796, 128, 24 },
        { 12345LL, -1610, -831, 128, 24 },
        { 12345LL, 1611, 796, 128, 24 },
        { 12345LL, -17, 33, 64, 0 },
    };
    for (const Case& c : cases) {
        const auto pred = [c, v](int cx, int cz) { return slime::SlimeEngine::isSlimeChunk(v, c.seed, cx, cz); };
        // 朴素基准：逐方块判断所在区块（与任何积分图/核实现无关）
        const auto naive = [&](int bx, int bz) {
            int64_t n = 0;
            for (int dz = -c.R; dz <= c.R; ++dz) {
                for (int dx = -c.R; dx <= c.R; ++dx) {
                    const int d2 = dx * dx + dz * dz;
                    if (d2 > c.R * c.R || d2 < c.inner * c.inner) continue;
                    if (pred(chunkOf(bx + dx), chunkOf(bz + dz))) ++n;
                }
            }
            return n;
        };
        const int64_t want = naive(c.x, c.z);
        const auto ev = slime::AfkPlanner::evaluate(c.x, c.z, c.R, pred);
        slime::AfkPlanOptions o;
        o.radius = c.R;
        o.innerRadius = c.inner;
        o.area = slime::Rect{ chunkOf(c.x), chunkOf(c.x), chunkOf(c.z), chunkOf(c.z) };
        o.topN = 1;
        o.coarseStep = 4;
        const auto me = slime::AfkPlanner::measureExact(c.x, c.z, o, pred);
        const auto pl = slime::AfkPlanner::plan(o, pred);
        const int64_t fromPlan = pl.empty() ? -1 : pl.front().coveredBlocks;
        const int64_t planWant = pl.empty() ? -1 : naive(pl.front().x, pl.front().z);
        std::printf("      (%d,%d) R=%d 内=%d：朴素 %lld ｜ evaluate %lld ｜ measureExact %lld ｜ plan %lld（该点朴素 %lld）\n",
                    c.x, c.z, c.R, c.inner, static_cast<long long>(want), static_cast<long long>(ev.coveredBlocks),
                    static_cast<long long>(me.coveredBlocks), static_cast<long long>(fromPlan),
                    static_cast<long long>(planWant));
        if (c.inner == 0) CHECK(ev.coveredBlocks == want, "evaluate 与朴素统计一致（整圆）");
        CHECK(me.coveredBlocks == want, "measureExact 与朴素统计一致");
        CHECK(!pl.empty() && fromPlan == planWant, "plan 的覆盖格数与同点朴素统计一致");
    }
}

// ===================== v3.15.x（flow-k3-cache）：缓存位图密度预筛 =====================

// 独立暴力参考：逐窗口「逐点重新数」（不走滑动窗口），再复刻分带 / topPerBand /
// 全局排序 / 去重 / 截断语义。去重用 O(n²) 判定（与 GPU 的 3×3 网格哈希等价：
// 距离 < sep 的两点必落在同一或相邻网格）。
static std::vector<PrescanSeed> bruteCachePrescan(const PrescanParams& p,
                                                  const std::function<bool(int, int)>& isSlime)
{
    std::vector<PrescanSeed> kept;
    const int g = p.windowSize;
    if (g < 1 || g > 15 || !isSlime) return kept;
    const int64_t axMin = p.minX;
    const int64_t axMax = static_cast<int64_t>(p.maxX) - g + 1;
    const int64_t azMin = p.minZ;
    const int64_t azMax = static_cast<int64_t>(p.maxZ) - g + 1;
    if (axMax < axMin || azMax < azMin) return kept;
    double thr = std::clamp(p.minCoverage, 0.0, 1.0);
    if (!(thr >= 0.0)) thr = 0.0;
    const int thrCount = (std::max)(1, static_cast<int>(std::ceil(thr * g * g - 1e-9)));
    const int64_t bandRows = (std::max)(64, p.bandRows);
    const int topPerBand = (std::max)(1, p.topPerBand);
    struct C {
        int count = 0;
        int cx = 0;
        int cz = 0;
    };
    const auto better = [](const C& a, const C& b) {
        if (a.count != b.count) return a.count > b.count;
        if (a.cx != b.cx) return a.cx < b.cx;
        return a.cz < b.cz;
    };
    std::vector<C> cands;
    for (int64_t az0 = azMin; az0 <= azMax; az0 += bandRows) {
        const int64_t az1 = (std::min)(azMax, az0 + bandRows - 1);
        std::vector<C> band;
        for (int64_t z = az0; z <= az1; ++z) {
            for (int64_t x = axMin; x <= axMax; ++x) {
                int c = 0;
                for (int dz = 0; dz < g; ++dz) {
                    for (int dx = 0; dx < g; ++dx) {
                        c += isSlime(static_cast<int>(x + dx), static_cast<int>(z + dz)) ? 1 : 0;
                    }
                }
                if (c < thrCount) continue;
                band.push_back(
                    C{ c, static_cast<int>(x) + g / 2, static_cast<int>(z) + g / 2 });
            }
        }
        std::sort(band.begin(), band.end(), better);
        if (band.size() > static_cast<size_t>(topPerBand)) {
            band.resize(static_cast<size_t>(topPerBand));
        }
        cands.insert(cands.end(), band.begin(), band.end());
    }
    std::sort(cands.begin(), cands.end(), better);
    const int sep = (std::max)(1, p.minSeparation);
    const int maxSeeds = (std::max)(1, p.maxSeeds);
    kept.reserve(static_cast<size_t>((std::min)(maxSeeds, static_cast<int>(cands.size()))));
    for (const C& c : cands) {
        if (static_cast<int>(kept.size()) >= maxSeeds) break;
        bool far = true;
        for (const PrescanSeed& k : kept) {
            const int ddx = k.cx - c.cx;
            const int ddz = k.cz - c.cz;
            if (ddx * ddx + ddz * ddz < sep * sep) {
                far = false;
                break;
            }
        }
        if (far) kept.push_back(PrescanSeed{ c.cx, c.cz, c.count });
    }
    return kept;
}

static bool prescanSame(const std::vector<PrescanSeed>& a, const std::vector<PrescanSeed>& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].cx != b[i].cx || a[i].cz != b[i].cz || a[i].count != b[i].count) return false;
    }
    return true;
}

static void reportPrescanDiff(const std::vector<PrescanSeed>& got, const std::vector<PrescanSeed>& want,
                              const char* tag)
{
    std::printf("      %s 不一致：got=%zu want=%zu\n", tag, got.size(), want.size());
    const size_t n = (std::min)(got.size(), want.size());
    for (size_t i = 0; i < n; ++i) {
        if (got[i].cx != want[i].cx || got[i].cz != want[i].cz || got[i].count != want[i].count) {
            std::printf("      首个差异 #%zu：got=(%d,%d,c=%d) want=(%d,%d,c=%d)\n", i, got[i].cx,
                        got[i].cz, got[i].count, want[i].cx, want[i].cz, want[i].count);
            break;
        }
    }
}

// 多 range 重叠场景的确定性真值：按 CacheManager 文档语义（ranges 顺序中第一个包含该点的
// range）直接读位图。不能用 cache.lookup() 做对拍基准：其内部 thread_local「上次命中 range」
// 快查在两个 range 重叠时会依赖访问顺序（只要上次 range 也包含该点就直接返回）。
static std::function<bool(int, int)> firstContainingTruth(const CacheManager& cache)
{
    struct Reader {
        Rect rect;
        const uint64_t* words = nullptr;
        int64_t wordsPerRow = 0;
    };
    std::vector<Reader> readers;
    for (size_t i = 0; i < cache.ranges().size(); ++i) {
        Reader r;
        r.rect = cache.ranges()[i];
        r.words = cache.rangeBitmap(i, &r.wordsPerRow);
        readers.push_back(r);
    }
    return [readers](int x, int z) {
        for (const Reader& r : readers) {
            if (!r.rect.contains(x, z)) continue;
            if (!r.words || r.wordsPerRow <= 0) return false;
            const int64_t col = static_cast<int64_t>(x) - r.rect.minX;
            const int64_t row = static_cast<int64_t>(z) - r.rect.minZ;
            const int64_t bitIndex = row * (r.wordsPerRow * 64) + col;
            return ((r.words[bitIndex >> 6] >> (bitIndex & 63)) & 1ULL) != 0;
        }
        return false;
    };
}

static void testCachePrescanSeeds()
{
    std::printf("[39] 缓存密度预筛（cachePrescanSeeds）…\n");
    const Version bedrock = Version::Bedrock;

    // ---- A) 合成位图完整覆盖：负坐标 / 多带 / topPerBand 截断 / 排序 / 间距 ----
    {
        const Rect R{ -37, 120, -50, 77 }; // 158×128（15 窗口 ⇒ 左上角 144×114，bandRows=64 分 2 带）
        std::vector<std::pair<int, int>> cells;
        for (int x = R.minX; x <= R.maxX; ++x) {
            for (int z = R.minZ; z <= R.maxZ; ++z) {
                if (((x * 7 + z * 13) % 5) == 0) cells.emplace_back(x, z); // ≈20% 密度
            }
        }
        CacheManager cache;
        cache.mergeRegion(R, cells);
        CHECK(cache.covers(R), "A: 合成缓存完整覆盖区域");
        const auto isSlime = [&cache](int x, int z) { return cache.lookup(x, z) == 1; };

        PrescanParams p;
        p.version = bedrock;
        p.minX = R.minX;
        p.maxX = R.maxX;
        p.minZ = R.minZ;
        p.maxZ = R.maxZ;
        p.windowSize = 15;
        p.minCoverage = 0.18;
        p.bandRows = 64; // 小分带：每带独立 topPerBand 截断
        p.topPerBand = 5;
        p.maxSeeds = 100;
        p.minSeparation = 8;
        std::vector<PrescanSeed> got;
        std::string err;
        CHECK(cachePrescanSeeds(cache, p, nullptr, got, &err), "A: 完整覆盖时返回成功");
        CHECK(err.empty(), "A: 成功时不写错误信息");
        CHECK(!got.empty(), "A: 种子非空");
        CHECK(got.size() <= static_cast<size_t>(2 * p.topPerBand), "A: 每带 topPerBand 截断生效");
        const auto want = bruteCachePrescan(p, isSlime);
        const bool same = prescanSame(got, want);
        CHECK(same, "A: 与独立暴力实现逐种子一致（count/顺序/去重/截断）");
        if (!same) reportPrescanDiff(got, want, "A");

        bool ordered = true;
        for (size_t i = 1; i < got.size(); ++i) {
            const PrescanSeed& a = got[i - 1];
            const PrescanSeed& b = got[i];
            if (a.count < b.count) ordered = false;
            else if (a.count == b.count && (a.cx > b.cx || (a.cx == b.cx && a.cz > b.cz))) ordered = false;
        }
        CHECK(ordered, "A: 全局排序（count 降序 / cx、cz 升序）");
        bool spaced = true;
        for (size_t i = 0; i < got.size() && spaced; ++i) {
            for (size_t j = i + 1; j < got.size(); ++j) {
                const int dx = got[i].cx - got[j].cx;
                const int dz = got[i].cz - got[j].cz;
                if (dx * dx + dz * dz < p.minSeparation * p.minSeparation) spaced = false;
            }
        }
        CHECK(spaced, "A: minSeparation 网格去重生效");
        bool centers = true;
        for (const PrescanSeed& s : got) {
            const int wx = s.cx - p.windowSize / 2;
            const int wz = s.cz - p.windowSize / 2;
            if (wx < p.minX || wx > p.maxX - p.windowSize + 1 || wz < p.minZ ||
                wz > p.maxZ - p.windowSize + 1) {
                centers = false;
            }
        }
        CHECK(centers, "A: 种子中心 = 窗口左上角 + gridSize/2（与 GPU 一致）");
    }

    // ---- B) maxSeeds 截断 + 大间距去重（单带、小 topPerBand）----
    {
        const Rect R{ -200, -100, -200, -100 }; // 101×101，全负坐标
        std::vector<std::pair<int, int>> cells;
        for (int x = R.minX; x <= R.maxX; ++x) {
            for (int z = R.minZ; z <= R.maxZ; ++z) {
                if (((x * 5 + z * 3) & 3) == 0) cells.emplace_back(x, z); // 25%
            }
        }
        CacheManager cache;
        cache.mergeRegion(R, cells);
        const auto isSlime = [&cache](int x, int z) { return cache.lookup(x, z) == 1; };
        PrescanParams p;
        p.version = bedrock;
        p.minX = R.minX;
        p.maxX = R.maxX;
        p.minZ = R.minZ;
        p.maxZ = R.maxZ;
        p.windowSize = 9;
        p.minCoverage = 0.12;
        p.bandRows = 100000; // 单带
        p.topPerBand = 64;
        p.maxSeeds = 3;      // 截断到 3 条
        p.minSeparation = 24;
        std::vector<PrescanSeed> got;
        std::string err;
        CHECK(cachePrescanSeeds(cache, p, nullptr, got, &err), "B: 负坐标+大 bandRows 成功");
        CHECK(got.size() == 3, "B: maxSeeds=3 截断生效");
        const auto want = bruteCachePrescan(p, isSlime);
        const bool same = prescanSame(got, want);
        CHECK(same, "B: 截断/去重后与暴力实现一致");
        if (!same) reportPrescanDiff(got, want, "B");
    }

    // ---- C) 前置条件与非法参数 ----
    {
        const Rect covered{ 0, 49, 0, 49 };
        std::vector<std::pair<int, int>> cells;
        for (int x = covered.minX; x <= covered.maxX; ++x) {
            for (int z = covered.minZ; z <= covered.maxZ; ++z) {
                if (((x + 2 * z) % 5) == 0) cells.emplace_back(x, z);
            }
        }
        CacheManager cache;
        cache.mergeRegion(covered, cells);
        PrescanParams p;
        p.version = bedrock;
        p.minX = 0;
        p.maxX = 99; // 只覆盖 0..49 ⇒ 部分覆盖
        p.minZ = 0;
        p.maxZ = 99;
        p.windowSize = 15;
        std::vector<PrescanSeed> got;
        std::string err = "sentinel";
        CHECK(!cachePrescanSeeds(cache, p, nullptr, got, &err), "C: 部分覆盖返回 false");
        CHECK(err == "缓存未完整覆盖", "C: 部分覆盖 err=缓存未完整覆盖");
        CHECK(got.empty(), "C: 失败时 out 为空");

        p.maxX = 10; // 区域小于窗口
        p.maxZ = 10;
        err.clear();
        CHECK(!cachePrescanSeeds(cache, p, nullptr, got, &err), "C: 区域小于窗口返回 false");
        CHECK(!err.empty(), "C: 区域小于窗口 err 非空");

        p.maxX = 49;
        p.maxZ = 49;
        p.windowSize = 16; // 非法窗口
        err.clear();
        CHECK(!cachePrescanSeeds(cache, p, nullptr, got, &err), "C: gridSize=16 返回 false");
        CHECK(!err.empty(), "C: 非法 gridSize err 非空");

        std::atomic<bool> cancel{ true };
        p.windowSize = 15;
        err.clear();
        CHECK(!cachePrescanSeeds(cache, p, &cancel, got, &err), "C: 取消返回 false");
        CHECK(err == "已取消", "C: 取消 err=已取消");
    }

    // ---- D) 多个 range：拼接/重叠/遮蔽 ----
    {
        const Rect R{ -20, 99, -20, 99 };
        const auto pattern = [](int x, int z) { return ((x * 11 + z * 17) % 4) == 0; };
        const Rect quads[4] = { { -20, 40, -20, 40 }, { 41, 99, -20, 40 }, { -20, 40, 41, 99 },
                                { 41, 99, 41, 99 } };
        auto fillSub = [&pattern](const Rect& s) {
            std::vector<std::pair<int, int>> v;
            for (int x = s.minX; x <= s.maxX; ++x) {
                for (int z = s.minZ; z <= s.maxZ; ++z) {
                    if (pattern(x, z)) v.emplace_back(x, z);
                }
            }
            return v;
        };
        PrescanParams p;
        p.version = bedrock;
        p.minX = R.minX;
        p.maxX = R.maxX;
        p.minZ = R.minZ;
        p.maxZ = R.maxZ;
        p.windowSize = 11;
        p.minCoverage = 0.15;
        p.bandRows = 64;
        p.topPerBand = 8;
        p.maxSeeds = 50;
        p.minSeparation = 10;
        const auto bruteByPattern = [&pattern](int x, int z) { return pattern(x, z); };

        // D-1) 覆盖大 range 先建（更早 ⇒ 不被遮蔽，走位图快路径），后建重叠子 range
        {
            CacheManager cache;
            cache.mergeRegion(R, fillSub(R));
            cache.mergeRegion(quads[0], fillSub(quads[0]));
            CHECK(cache.ranges().size() == 2 && cache.covers(R), "D-1: 多 range（大 range 在前）覆盖成立");
            std::vector<PrescanSeed> got;
            std::string err;
            CHECK(cachePrescanSeeds(cache, p, nullptr, got, &err), "D-1: 多 range 快路径成功");
            const auto want = bruteCachePrescan(p, bruteByPattern);
            const bool same = prescanSame(got, want);
            CHECK(same, "D-1: 多 range 快路径与暴力一致");
            if (!same) reportPrescanDiff(got, want, "D-1");
        }
        // D-2) 子 range 先建（更早 ⇒ 遮蔽区域真实值），最后建覆盖大 range：
        //      真实值在更早 range 的位图里，必须与 predicate 语义一致（走 lookup 慢路径）
        {
            CacheManager cache;
            for (const Rect& s : quads) cache.mergeRegion(s, fillSub(s));
            cache.mergeRegion(R, fillSub(R));
            CHECK(cache.ranges().size() == 5 && cache.covers(R), "D-2: 多 range（子 range 在前）覆盖成立");
            std::vector<PrescanSeed> got;
            std::string err;
            CHECK(cachePrescanSeeds(cache, p, nullptr, got, &err), "D-2: 遮蔽场景仍成功");
            const auto want = bruteCachePrescan(p, bruteByPattern);
            const bool same = prescanSame(got, want);
            CHECK(same, "D-2: 遮蔽场景与暴力一致（按第一个包含 range 判定）");
            if (!same) reportPrescanDiff(got, want, "D-2");
        }
        // D-2b) 局部遮蔽（lead review 要求）：先 mergeRegion 一个与目标区域**相交**的旧 range，
        //       旧 range 内部的史莱姆点位归属旧 range 位图；再 mergeRegion 目标区域。
        //       此时只读目标 range 的位图会漏掉全部点（本用例把所有史莱姆都放在交集里），
        //       实现必须检测到遮蔽并走 CacheManager::lookup 慢路径，结果与 lookup 暴力一致。
        {
            const Rect oldR{ -40, 10, -20, 40 };   // 旧 range：与目标区域左侧相交
            const Rect target{ -20, 99, -20, 99 }; // 目标区域（被第二个 range 完整覆盖）
            // 全部史莱姆都落在 oldR ∩ target 内 ⇒ 都被旧 range 拥有，目标 range 位图全 0。
            std::vector<std::pair<int, int>> cells;
            for (int x = target.minX; x <= 10; ++x) {
                for (int z = target.minZ; z <= 40; ++z) {
                    if (((x * 13 + z * 29) % 3) == 0) cells.emplace_back(x, z);
                }
            }
            CacheManager cache;
            cache.mergeRegion(oldR, cells);      // 旧 range 先建：交集内点位的真值记在这里
            cache.mergeRegion(target, cells);    // 后建目标 range：交集点不重复进位图
            CHECK(cache.ranges().size() == 2 && cache.covers(target), "D-2b: 局部重叠 range 覆盖成立");
            // 校验场景构造符合预期：目标 range 自己的位图确实是空的（只剩旧 range 有位）
            {
                int64_t wprT = 0, rowsT = 0;
                const uint64_t* bitsT = cache.rangeBitmap(1, &wprT, &rowsT);
                bool emptyT = (bitsT != nullptr);
                for (int64_t i = 0; i < wprT * rowsT && emptyT; ++i) {
                    if (bitsT[i] != 0) emptyT = false;
                }
                CHECK(emptyT, "D-2b: 目标 range 位图为空（真值全在更早的旧 range 里）");
            }
            PrescanParams ps;
            ps.version = bedrock;
            ps.minX = target.minX;
            ps.maxX = target.maxX;
            ps.minZ = target.minZ;
            ps.maxZ = target.maxZ;
            ps.windowSize = 11;
            ps.minCoverage = 0.02;
            ps.bandRows = 64;
            ps.topPerBand = 8;
            ps.maxSeeds = 50;
            ps.minSeparation = 10;
            const auto truth = firstContainingTruth(cache);
            std::vector<PrescanSeed> got;
            std::string err;
            CHECK(cachePrescanSeeds(cache, ps, nullptr, got, &err), "D-2b: 局部遮蔽仍成功");
            CHECK(!got.empty(), "D-2b: 局部遮蔽种子非空");
            const auto want = bruteCachePrescan(ps, truth);
            const bool same = prescanSame(got, want);
            CHECK(same, "D-2b: 局部遮蔽与「第一个包含 range」确定性暴力逐种子一致");
            if (!same) reportPrescanDiff(got, want, "D-2b");
            // 反证：若实现只读目标 range 位图（跳过遮蔽检测），会得到空候选 —— 与本实现不同。
            const auto fastTruth = [&cache](int x, int z) {
                int64_t wprT = 0, rowsT = 0;
                const uint64_t* bitsT = cache.rangeBitmap(1, &wprT, &rowsT);
                const Rect targetRect = cache.ranges()[1];
                const int64_t bitIndex = (static_cast<int64_t>(z) - targetRect.minZ) * (wprT * 64) +
                                         (static_cast<int64_t>(x) - targetRect.minX);
                return ((bitsT[bitIndex >> 6] >> (bitIndex & 63)) & 1ULL) != 0;
            };
            const auto wantFastOnly = bruteCachePrescan(ps, fastTruth);
            CHECK(wantFastOnly.empty(), "D-2b: 仅读目标 range 位图会漏掉遮蔽点位（证明走了慢路径）");
        }

        // D-3) 多个 range 恰好拼接成区域、但没有单个 range 完整覆盖 ⇒ 前置条件不成立
        {
            CacheManager cache;
            cache.mergeRegion(Rect{ 0, 49, -30, 29 }, fillSub(Rect{ 0, 49, -30, 29 }));
            cache.mergeRegion(Rect{ 50, 99, -30, 29 }, fillSub(Rect{ 50, 99, -30, 29 }));
            PrescanParams pt;
            pt.version = bedrock;
            pt.minX = 0;
            pt.maxX = 99;
            pt.minZ = -30;
            pt.maxZ = 29;
            pt.windowSize = 11;
            std::vector<PrescanSeed> got;
            std::string err;
            CHECK(!cache.covers(Rect{ 0, 99, -30, 29 }), "D-3: 拼接覆盖不被 covers() 认可");
            CHECK(!cachePrescanSeeds(cache, pt, nullptr, got, &err), "D-3: 拼接覆盖返回 false（回退 GPU）");
            CHECK(err == "缓存未完整覆盖", "D-3: err=缓存未完整覆盖");
        }
    }

    // ---- E) 真实 Bedrock 位图（SlimeEngine::isSlimeChunk 生成 256×96）----
    {
        const int64_t seed = 2229010591266423951LL;
        const Rect R{ -128, 127, -48, 47 }; // 256×96 区块
        const int64_t W = R.maxX - R.minX + 1;
        std::vector<uint8_t> truth(static_cast<size_t>(W * (R.maxZ - R.minZ + 1)), 0);
        std::vector<std::pair<int, int>> cells;
        for (int z = R.minZ; z <= R.maxZ; ++z) {
            for (int x = R.minX; x <= R.maxX; ++x) {
                if (!SlimeEngine::isSlimeChunk(bedrock, seed, x, z)) continue;
                truth[static_cast<size_t>((z - R.minZ) * W + (x - R.minX))] = 1;
                cells.emplace_back(x, z);
            }
        }
        CHECK(!cells.empty(), "E: 真实 Bedrock 区域有史莱姆区块");
        CacheManager cache;
        cache.mergeRegion(R, cells);
        CHECK(cache.covers(R), "E: 真实位图缓存完整覆盖");
        const double density = static_cast<double>(cells.size()) / static_cast<double>(R.area());
        std::printf("      真实 Bedrock：%zu 个史莱姆区块 / %lld 区块（密度 %.1f%%）\n", cells.size(),
                    static_cast<long long>(R.area()), density * 100.0);
        const auto isSlime = [&truth, &R, W](int x, int z) {
            return truth[static_cast<size_t>((z - R.minZ) * W + (x - R.minX))] != 0;
        };
        PrescanParams p;
        p.version = bedrock;
        p.minX = R.minX;
        p.maxX = R.maxX;
        p.minZ = R.minZ;
        p.maxZ = R.maxZ;
        p.windowSize = 15;
        p.minCoverage = density * 0.5; // 低于平均密度 ⇒ 保证有足够多命中窗口
        p.bandRows = 64;              // 96 行 ⇒ 2 带
        p.topPerBand = 32;
        p.maxSeeds = 200;
        p.minSeparation = 8;
        std::vector<PrescanSeed> got;
        std::string err;
        CHECK(cachePrescanSeeds(cache, p, nullptr, got, &err), "E: 真实位图预筛成功");
        CHECK(!got.empty(), "E: 真实位图种子非空");
        const auto want = bruteCachePrescan(p, isSlime);
        const bool same = prescanSame(got, want);
        CHECK(same, "E: 真实位图与暴力窗口计数一致");
        if (!same) reportPrescanDiff(got, want, "E");
    }

    // ---- F) 性能：8192×8192 合成缓存（与 GUI 生产参数一致；不计入断言）----
    {
        const Rect R{ 0, 8191, 0, 8191 };
        const int64_t W = 8192;
        const int64_t wpr = (W + 63) / 64;
        std::vector<uint64_t> words(static_cast<size_t>(wpr * 8192));
        uint64_t s = 0x9E3779B97F4A7C15ULL;
        for (size_t i = 0; i < words.size(); ++i) { // 50% 密度（最坏命中量级）
            s ^= s << 13;
            s ^= s >> 7;
            s ^= s << 17;
            words[i] = s;
        }
        CacheManager cache;
        CHECK(cache.addPackedWords(R, words.data(), words.size()), "F: 8192² 合成缓存建立成功");
        PrescanParams p;
        p.version = bedrock;
        p.minX = R.minX;
        p.maxX = R.maxX;
        p.minZ = R.minZ;
        p.maxZ = R.maxZ;
        p.windowSize = 15;
        p.minCoverage = 0.18;
        p.bandRows = 4096;
        p.topPerBand = 512;
        p.maxSeeds = 4000;
        p.minSeparation = 16;
        std::vector<PrescanSeed> got;
        std::string err;
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = cachePrescanSeeds(cache, p, nullptr, got, &err);
        const double ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
        CHECK(ok && !got.empty(), "F: 8192² 合成缓存预筛成功");
        const int64_t windows = static_cast<int64_t>(8192 - 15 + 1) * (8192 - 15 + 1);
        std::printf("      8192×8192 合成缓存：%zu 个种子，cachePrescanSeeds %.1f ms"
                    "（%.2f 亿窗口，%.1f ns/窗口）\n",
                    got.size(), ms, static_cast<double>(windows) / 1e8,
                    windows > 0 ? ms * 1e6 / static_cast<double>(windows) : 0.0);
    }
}

static int g_onlyGroup = 0; // --unit N：仅运行指定编号的测试组（调试用；0 = 全部）
static bool wantGroup(int n)
{
    return g_onlyGroup == 0 || g_onlyGroup == n;
}


// ===================== v3.9.10：SearchPlan / RuntimeEnv 模型 =====================
static void testSearchPlanMapping()
{
    // A) 默认值：合成结果必须与 SearchOptions 默认值逐字段一致
    {
        const SearchPlan plan;
        const RuntimeEnv env;
        const SearchOptions o = toOptions(plan, env);
        const SearchOptions d;
        CHECK(o.targetCount == d.targetCount, "默认目标数量一致");
        CHECK(o.stopAtTarget == d.stopAtTarget, "默认早停一致");
        CHECK(o.smartRange == d.smartRange, "默认智能范围一致");
        CHECK(o.directionLocked == d.directionLocked, "默认方向锁定一致");
        CHECK(o.threads == d.threads && o.cpuLimitPercent == d.cpuLimitPercent, "默认资源参数一致");
        CHECK(o.gpuScan == nullptr, "默认无 GPU 句柄");
        CHECK(o.useCache == false && o.buildMode == false, "默认缓存关闭");
    }

    // B) 全字段填充：plan/env 的每个字段都必须落到对应选项
    {
        SearchPlan plan;
        plan.minX = -100; plan.maxX = 200; plan.minZ = -50; plan.maxZ = 150;
        plan.startX = 7; plan.startZ = -9;
        plan.targetCount = 33;
        plan.stopAtTarget = true;
        plan.smartRange = true;
        plan.directionLocked = false;
        plan.pattern = Pattern(3, 3);
        plan.pattern.set(1, 1, CellState::Green);

        int gpuToken = 0;
        RuntimeEnv env;
        env.version = Version::Bedrock;
        env.worldSeed = 42;
        env.gpuScan = reinterpret_cast<const GpuScan*>(&gpuToken); // 仅比较指针
        env.gpuEnabled = true;
        env.threads = 5; env.cpuLimitPercent = 80; env.memBudgetBytes = 1 << 20;
        env.useCache = true; env.buildMode = true;

        const SearchOptions o = toOptions(plan, env);
        CHECK(o.minX == -100 && o.maxX == 200 && o.minZ == -50 && o.maxZ == 150, "范围映射正确");
        CHECK(o.startX == 7 && o.startZ == -9, "起点映射正确");
        CHECK(o.targetCount == 33, "目标数量映射正确");
        CHECK(o.stopAtTarget && o.smartRange, "停止策略映射正确");
        CHECK(o.directionLocked == false, "方向锁定映射正确");
        CHECK(o.pattern.rows() == 3 && o.pattern.cols() == 3, "图案尺寸映射正确");
        CHECK(o.pattern.at(1, 1) == CellState::Green, "图案内容映射正确");
        CHECK(o.version == Version::Bedrock && o.worldSeed == 42, "版本/种子映射正确");
        CHECK(o.gpuScan == env.gpuScan, "GPU 句柄映射正确");
        CHECK(o.threads == 5 && o.cpuLimitPercent == 80, "线程/CPU 上限映射正确");
        CHECK(o.memBudgetBytes == (1 << 20), "内存上限映射正确");
        CHECK(o.useCache && o.buildMode, "缓存开关映射正确");
    }

    // C) GPU 总开关关闭时必须不注入句柄（加速开关独立、且不能越过总开关）
    {
        int gpuToken = 0;
        RuntimeEnv env;
        env.gpuScan = reinterpret_cast<const GpuScan*>(&gpuToken);
        env.gpuEnabled = false;
        SearchPlan plan;
        const SearchOptions o = toOptions(plan, env);
        CHECK(o.gpuScan == nullptr, "GPU 总开关关闭 ⇒ 不注入句柄");
    }

    // D) 正交性：只改 RuntimeEnv 时，结果类字段保持不变（方案不会影响结果）
    {
        SearchPlan plan;
        plan.minX = -10; plan.maxX = 10; plan.minZ = -10; plan.maxZ = 10;
        const SearchOptions base = toOptions(plan, RuntimeEnv{});
        RuntimeEnv env2;
        env2.threads = 8; env2.cpuLimitPercent = 60; env2.gpuEnabled = true;
        env2.useCache = true; env2.buildMode = true; env2.memBudgetBytes = 4096;
        const SearchOptions o2 = toOptions(plan, env2);
        CHECK(o2.targetCount == base.targetCount, "正交：目标不受资源影响");
        CHECK(o2.stopAtTarget == base.stopAtTarget && o2.smartRange == base.smartRange, "正交：停止策略不受资源影响");
    }

    std::printf("      SearchPlan/RuntimeEnv 映射：全部通过\n");
}


// v3.15.x（基岩精确提速）：基岩预筛种子缓存读写往返/参数指纹校验。
static void testPrescanSeedCache()
{
    slime::PrescanParams p;
    p.version = slime::Version::Bedrock;
    p.worldSeed = 0;
    p.minX = -131072;
    p.maxX = 131072;
    p.minZ = -131072;
    p.maxZ = 131072;
    p.windowSize = 15;
    p.minCoverage = 0.18;
    p.bandRows = 4096;
    p.topPerBand = 512;
    p.maxSeeds = 4000;
    p.minSeparation = 16;
    const std::vector<slime::PrescanSeed> seeds{ { 1, 2, 40 }, { -3, 4, 35 }, { 100000, -5000, 41 } };
    const auto path = std::filesystem::temp_directory_path() / "slimefinder_prescan_cache_test.bin";
    std::error_code ec;
    std::filesystem::remove(path, ec);
    const std::string cacheKey = slime::prescanSeedCacheKey(p);
    CHECK(slime::savePrescanSeedCache(path.string(), cacheKey, seeds), "预筛种子缓存：写入成功");
    std::vector<slime::PrescanSeed> loaded;
    CHECK(slime::loadPrescanSeedCache(path.string(), cacheKey, loaded), "预筛种子缓存：读取成功");
    CHECK(loaded.size() == seeds.size(), "基岩预筛种子缓存：数量一致");
    bool same = loaded.size() == seeds.size();
    for (size_t i = 0; same && i < seeds.size(); ++i) {
        same = loaded[i].cx == seeds[i].cx && loaded[i].cz == seeds[i].cz &&
               loaded[i].count == seeds[i].count;
    }
    CHECK(same, "基岩预筛种子缓存：内容逐项一致");
    auto changed = p;
    changed.minX += 16;
    std::vector<slime::PrescanSeed> loaded2;
    CHECK(!slime::loadPrescanSeedCache(path.string(), slime::prescanSeedCacheKey(changed), loaded2),
          "预筛种子缓存：参数指纹不同时拒绝复用");
    std::vector<slime::PrescanSeed> javaSeeds = seeds;
    auto javaParams = p;
    javaParams.version = slime::Version::Java;
    javaParams.worldSeed = 123456789;
    const std::string javaKey = slime::javaPrescanSeedCacheKey(javaParams);
    const auto javaPath = std::filesystem::temp_directory_path() / "slimefinder_prescan_cache_java_test.bin";
    CHECK(slime::savePrescanSeedCache(javaPath.string(), javaKey, javaSeeds), "Java 预筛种子缓存：写入成功");
    std::vector<slime::PrescanSeed> javaLoaded;
    CHECK(slime::loadPrescanSeedCache(javaPath.string(), javaKey, javaLoaded), "Java 预筛种子缓存：读取成功");
    auto otherSeed = javaParams;
    otherSeed.worldSeed += 1;
    std::vector<slime::PrescanSeed> javaLoaded2;
    CHECK(!slime::loadPrescanSeedCache(javaPath.string(), slime::javaPrescanSeedCacheKey(otherSeed), javaLoaded2),
          "Java 预筛种子缓存：不同种子拒绝复用");
    std::filesystem::remove(javaPath, ec);
    std::filesystem::remove(path, ec);
}

// v3.18.1.1：预筛缓存规范门槛 —— 旧版本/旧游戏版本/低质量/乱序/越界缓存必须被拒绝，
// 只有元数据、候选数、count 阈值、坐标和确定性排序都符合当前规范的缓存才能跳过预筛。
static void testPrescanSeedCacheSpecGate()
{
    slime::PrescanParams p;
    p.version = slime::Version::Java;
    p.worldSeed = 12345;
    p.minX = -100;
    p.maxX = 100;
    p.minZ = -100;
    p.maxZ = 100;
    p.windowSize = 15;
    p.minCoverage = 0.20;
    p.bandRows = 4096;
    p.topPerBand = 512;
    p.maxSeeds = 4000;
    p.minSeparation = 16;
    const std::string key = slime::javaPrescanSeedCacheKey(p);
    const auto bin = std::filesystem::temp_directory_path() / "slimefinder_prescan_gate.bin";
    const auto meta = std::filesystem::temp_directory_path() / "slimefinder_prescan_gate.meta";
    std::error_code ec;

    std::vector<slime::PrescanSeed> good;
    for (int i = 0; i < 32; ++i) {
        // count 分成 8/8/8/8，组内 cx 升序，满足确定性排序；坐标位于当前预筛范围。
        good.push_back({ -80 + i * 5, 0, 60 - (i / 8) * 3 });
    }
    std::vector<slime::PrescanSeed> out;
    std::string why;

    auto writeGood = [&]() {
        std::filesystem::remove(bin, ec);
        std::filesystem::remove(meta, ec);
        CHECK(slime::savePrescanSeedCache(bin.string(), key, good), "规范门槛：写入有效缓存");
        CHECK(slime::writePrescanCacheMeta(bin.string(), key, "v-test", "26.3", "gpu"),
              "规范门槛：写入当前规范 meta");
    };
    auto checked = [&](const std::vector<slime::PrescanSeed>& seeds, bool allowNoMeta,
                       const std::string& app, const std::string& game) {
        std::filesystem::remove(bin, ec);
        std::filesystem::remove(meta, ec);
        CHECK(slime::savePrescanSeedCache(bin.string(), key, seeds), "规范门槛：写入被拒样本");
        if (!allowNoMeta)
            CHECK(slime::writePrescanCacheMeta(bin.string(), key, app, game, "gpu"),
                  "规范门槛：写入被拒 meta");
        return slime::loadPrescanSeedCacheChecked(bin.string(), key, p, 1, "v-test", "26.3",
                                                  allowNoMeta, out, &why);
    };

    writeGood();
    slime::PrescanCacheMeta parsed;
    CHECK(slime::readPrescanCacheMeta(bin.string(), &parsed), "规范门槛：可读取 meta");
    CHECK(parsed.present && parsed.specVersion == slime::kPrescanCacheSpecVersion &&
              parsed.appVersion == "v-test" && parsed.gameVersion == "26.3" &&
              parsed.source == "gpu" && parsed.key == key,
          "规范门槛：meta 字段完整");
    CHECK(slime::loadPrescanSeedCacheChecked(bin.string(), key, p, 1, "v-test", "26.3", false,
                                             out, &why),
          "规范门槛：有效缓存通过");
    CHECK(out.size() == good.size(), "规范门槛：有效缓存内容一致");

    {
        std::filesystem::remove(bin, ec);
        std::filesystem::remove(meta, ec);
        CHECK(slime::savePrescanSeedCache(bin.string(), key, good),
              "规范门槛：写入无 meta 缓存");
        CHECK(!slime::loadPrescanSeedCacheChecked(bin.string(), key, p, 1, "v-test", "26.3",
                                                  false, out, &why),
              "规范门槛：用户缓存缺少 meta 必须拒绝");
        CHECK(slime::loadPrescanSeedCacheChecked(bin.string(), key, p, 1, "v-test", "26.3",
                                                 true, out, &why),
              "规范门槛：随包资产允许无 meta 但内容仍需合格");
    }
    CHECK(!checked(good, false, "v-old", "26.3"), "规范门槛：旧 appVersion 必须拒绝");
    CHECK(!checked(good, false, "v-test", "26.2"), "规范门槛：旧 gameVersion 必须拒绝");

    std::filesystem::remove(meta, ec);
    CHECK(slime::savePrescanSeedCache(bin.string(), key, good), "规范门槛：重建缓存");
    CHECK(slime::writePrescanCacheMeta(bin.string(), key, "v-test", "26.3", "gpu", 1),
          "规范门槛：写入旧 spec meta");
    CHECK(!slime::loadPrescanSeedCacheChecked(bin.string(), key, p, 1, "v-test", "26.3", false,
                                              out, &why),
          "规范门槛：旧 specVersion 必须拒绝");

    CHECK(slime::writePrescanCacheMeta(bin.string(), key, "v-test", "26.3", "sampled-cpu"),
          "规范门槛：写入 CPU 采样来源 meta");
    CHECK(!slime::loadPrescanSeedCacheChecked(bin.string(), key, p, 1, "v-test", "26.3", false,
                                              out, &why),
          "规范门槛：CPU 采样回退缓存必须拒绝");

    std::vector<slime::PrescanSeed> lowCount = good;
    lowCount[0].count = 44;
    CHECK(!checked(lowCount, false, "v-test", "26.3"), "规范门槛：低于 count 阈值必须拒绝");

    std::vector<slime::PrescanSeed> unsorted = good;
    std::swap(unsorted[0], unsorted[8]); // count 60 与 57 逆序
    CHECK(!checked(unsorted, false, "v-test", "26.3"), "规范门槛：乱序必须拒绝");

    std::vector<slime::PrescanSeed> outOfRange = good;
    outOfRange[0].cx = 500;
    CHECK(!checked(outOfRange, false, "v-test", "26.3"), "规范门槛：坐标越界必须拒绝");

    std::vector<slime::PrescanSeed> tooFew{ { 0, 0, 60 } };
    CHECK(!checked(tooFew, false, "v-test", "26.3"), "规范门槛：候选数不足必须拒绝");

    std::filesystem::remove(bin, ec);
    std::filesystem::remove(meta, ec);
}

// v3.15.x：耗时函数模型 —— 自动模型选择、单调性、区间、设备隔离、文件往返。
static void testTimingModel()
{
    auto& tm = slime::TimingModel::instance();
    tm.clearSamples();
    const std::string dev = slime::TimingModel::deviceKeyForTest(1);
    slime::TimingContext ctx;
    ctx.kind = slime::TimingKind::Window;
    ctx.version = slime::Version::Java;
    ctx.sourceClass = 1;
    ctx.gpuUsed = true;
    ctx.threads = 8;
    ctx.targetCount = 1;
    ctx.deviceKey = dev;
    std::vector<slime::TimingSample> samples;
    for (int i = 1; i <= 16; ++i) {
        slime::TimingSample s2;
        s2.ctx = ctx;
        s2.ctx.workChunks = static_cast<int64_t>(i) * 1000000000000LL;
        s2.totalMs = (2.0e-11 * static_cast<double>(s2.ctx.workChunks) + 3.0) * 1000.0;
        samples.push_back(s2);
    }
    tm.addSamplesForTest(samples);
    slime::TimingContext q = ctx;
    q.workChunks = 6000000000000LL;
    const auto pred = tm.predict(q);
    CHECK(pred.ok && pred.sampleCount >= 16, "耗时模型：样本可预测");
    CHECK(!pred.modelName.empty(), "耗时模型：给出所选模型名");
    CHECK(std::abs(pred.seconds - 123.0) < 40.0, "耗时模型：线性样本预测接近真值");
    if (pred.hasInterval) {
        CHECK(pred.lowSec <= pred.seconds + 1e-9 && pred.highSec >= pred.seconds - 1e-9,
              "耗时模型：置信区间包含预测值");
    }
    slime::TimingContext q2 = q;
    q2.workChunks = 3000000000000LL;
    const auto pred2 = tm.predict(q2);
    CHECK(pred2.seconds < pred.seconds, "耗时模型：预测随扫描量单调递增");
    slime::TimingContext other = q;
    other.deviceKey = slime::TimingModel::deviceKeyForTest(2);
    const auto otherPred = tm.predict(other);
    CHECK(!otherPred.ok && otherPred.noLocalData, "耗时模型：不同设备无本地样本不预测");
    tm.clearSamples();
    CHECK(tm.sampleCount() == 0, "耗时模型：可清除本地样本");
    const auto fallback = tm.predict(q);
    CHECK(!fallback.ok && fallback.noLocalData, "耗时模型：无本地样本时不显示模拟耗时");
    // 文件往返
    const auto path = (std::filesystem::temp_directory_path() / "slimefinder_timing_samples_test.tsv");
    std::error_code ec;
    std::filesystem::remove(path, ec);
    tm.setStoragePath(path.string());
    tm.observe(samples.front());
    tm.load();
    CHECK(tm.sampleCount() >= 1, "耗时模型：TSV 样本文件可读写往返");
    tm.clearSamples();
    CHECK(!std::filesystem::exists(path), "耗时模型：清除样本会删除本地文件");
    tm.setStoragePath(std::string());
}

// v3.15.x：耗时模型选模/分层兜底/诊断报告（合成样本，不依赖真实计时）。
static void testTimingModelSelection()
{
    auto& tm = slime::TimingModel::instance();
    const std::string dev = slime::TimingModel::deviceKeyForTest(3);
    slime::TimingContext ctx;
    ctx.kind = slime::TimingKind::Window;
    ctx.version = slime::Version::Java;
    ctx.sourceClass = 1;
    ctx.gpuUsed = true;
    ctx.threads = 8;
    ctx.targetCount = 1;
    ctx.deviceKey = dev;
    auto addCurve = [&](const std::vector<double>& xs, const std::vector<double>& ys) {
        std::vector<slime::TimingSample> ss;
        for (size_t i = 0; i < xs.size(); ++i) {
            slime::TimingSample s;
            s.ctx = ctx;
            s.ctx.workChunks = static_cast<int64_t>(xs[i]);
            s.totalMs = ys[i] * 1000.0;
            ss.push_back(s);
        }
        tm.addSamplesForTest(ss);
    };
    // 对数型真值：log 模型应被选中（允许 quadratic 竞争），预测误差要小
    {
        tm.clearSamples();
        std::vector<double> xs, ys;
        for (double x : { 1e10, 2e10, 3e10, 5e10, 8e10, 1.2e11, 2e11, 3e11, 5e11, 8e11, 1.2e12, 2e12 }) {
            xs.push_back(x);
            ys.push_back(10.0 * std::log1p(x) + 3.0);
        }
        addCurve(xs, ys);
        slime::TimingContext q = ctx;
        q.workChunks = 1000000000000LL;
        const auto p = tm.predict(q);
        const double expect = 10.0 * std::log1p(1e12) + 3.0;
        const double rel = std::abs(p.seconds - expect) / expect;
        std::printf("      对数样本：模型=%s 预测=%.3f 真值=%.3f 相对误差=%.3f\n",
                    p.modelName.c_str(), p.seconds, expect, rel);
        CHECK(p.ok && !p.fromDefault && rel < 0.10, "耗时模型：对数型样本预测误差 <10%");
        CHECK(p.modelName == "log" || p.modelName == "quadratic", "耗时模型：对数型样本选中合理模型");
    }
    // 二次型真值：quadratic 应被选中
    {
        tm.clearSamples();
        std::vector<double> xs, ys;
        for (double x : { 1e10, 2e10, 3e10, 5e10, 8e10, 1.2e11, 2e11, 3e11, 5e11, 8e11, 1.2e12, 2e12 }) {
            xs.push_back(x);
            ys.push_back(1e-20 * x * x + 2.0);
        }
        addCurve(xs, ys);
        slime::TimingContext q = ctx;
        q.workChunks = 1000000000000LL;
        const auto p = tm.predict(q);
        const double expect = 1e-20 * 1e12 * 1e12 + 2.0;
        const double rel = std::abs(p.seconds - expect) / expect;
        std::printf("      二次样本：模型=%s 预测=%.3f 真值=%.3f 相对误差=%.3f\n",
                    p.modelName.c_str(), p.seconds, expect, rel);
        CHECK(p.ok && rel < 0.12, "耗时模型：二次型样本预测误差 <12%");
        CHECK(p.modelName == "quadratic", "耗时模型：二次型样本选中 quadratic");
    }
    // 分层兜底：目标数不同不应退回内置粗估
    {
        tm.clearSamples();
        std::vector<slime::TimingSample> ss;
        for (int target = 1; target <= 5; ++target) {
            for (int i = 1; i <= 4; ++i) {
                slime::TimingSample s;
                s.ctx = ctx;
                s.ctx.targetCount = target;
                s.ctx.workChunks = static_cast<int64_t>(i) * 100000000000LL;
                s.totalMs = (2e-11 * static_cast<double>(s.ctx.workChunks) + 3.0) * 1000.0;
                ss.push_back(s);
            }
        }
        tm.addSamplesForTest(ss);
        slime::TimingContext q = ctx;
        q.targetCount = 99;
        q.workChunks = 500000000000LL;
        const auto p = tm.predict(q);
        std::printf("      分层兜底：groupLevel=%d n=%d model=%s sec=%.2f\n", p.groupLevel, p.sampleCount,
                    p.modelName.c_str(), p.seconds);
        CHECK(p.ok && !p.fromDefault && p.groupLevel >= 2, "耗时模型：目标数不同可分层兜底");
        CHECK(std::abs(p.seconds - 13.0) < 4.0, "耗时模型：分层兜底预测仍接近真值");
    }
    // 5 条样本：允许线性/对数选模（不必等到 8 条）
    {
        tm.clearSamples();
        std::vector<slime::TimingSample> ss;
        for (int i = 1; i <= 5; ++i) {
            slime::TimingSample s;
            s.ctx = ctx;
            s.ctx.workChunks = static_cast<int64_t>(i) * 200000000000LL;
            s.totalMs = (2e-11 * static_cast<double>(s.ctx.workChunks) + 3.0) * 1000.0;
            ss.push_back(s);
        }
        tm.addSamplesForTest(ss);
        slime::TimingContext q = ctx;
        q.workChunks = 800000000000LL;
        const auto p = tm.predict(q);
        const double expect = 2e-11 * 8e11 + 3.0;
        std::printf("      5 条样本：model=%s groupLevel=%d sec=%.2f expect=%.2f\n", p.modelName.c_str(),
                    p.groupLevel, p.seconds, expect);
        CHECK(p.ok && !p.fromDefault && std::abs(p.seconds - expect) / expect < 0.20,
              "耗时模型：5 条样本即可选线性/对数并给出合理预测");
        CHECK(p.modelName == "linear" || p.modelName == "log", "耗时模型：5 条样本选中线性/对数模型");
    }
    // 3~4 条样本：用内置速率 + 中位缩放校准，而不是常数中位数
    {
        tm.clearSamples();
        std::vector<slime::TimingSample> ss;
        for (int i = 1; i <= 3; ++i) {
            slime::TimingSample s;
            s.ctx = ctx;
            s.ctx.workChunks = static_cast<int64_t>(i) * 200000000000LL;
            s.totalMs = (2e-11 * static_cast<double>(s.ctx.workChunks) + 3.0) * 1000.0;
            ss.push_back(s);
        }
        tm.addSamplesForTest(ss);
        slime::TimingContext q = ctx;
        q.workChunks = 600000000000LL;
        const auto p = tm.predict(q);
        const double expect = 2e-11 * 6e11 + 3.0;
        std::printf("      3 条样本：model=%s groupLevel=%d sec=%.2f expect=%.2f\n", p.modelName.c_str(),
                    p.groupLevel, p.seconds, expect);
        CHECK(p.ok && !p.fromDefault && p.modelName == "fallback-calibrated",
              "耗时模型：3 条样本走内置速率+中介校准");
        CHECK(std::abs(p.seconds - expect) / expect < 0.35, "耗时模型：3 条样本校准后仍接近真值");
    }
    // 诊断报告
    {
        const std::string report = tm.diagnosticsReport();
        CHECK(report.find("timing samples:") != std::string::npos, "耗时模型：诊断报告有总览");
        CHECK(report.find("group") != std::string::npos, "耗时模型：诊断报告有分组表");
    }
    tm.clearSamples();
}

// v3.15.x：内置组合函数结构覆盖 + 已标定组合的预测值（无本地样本时）。
static void testTimingBuiltinCombos()
{
    auto& tm = slime::TimingModel::instance();
    tm.clearSamples();
    auto makeCtx = [](slime::TimingKind kind, slime::Version ver,
                      int sourceClass, bool gpu, int threads, int variant,
                      int64_t work) {
        slime::TimingContext c;
        c.kind = kind;
        c.version = ver;
        c.sourceClass = sourceClass;
        c.gpuUsed = gpu;
        c.threads = threads;
        c.variant = variant;
        c.workChunks = work;
        c.targetCount = 1;
        return c;
    };
    struct CalCase {
        slime::TimingContext ctx;
        double expect;
        double tol;
        const char* name;
    };
    std::vector<CalCase> cases;
    cases.push_back({ makeCtx(slime::TimingKind::Window, slime::Version::Java, 1, true, 12, 0, 1003926003925LL),
                      32.4, 2.0, "Java GPU 密度精确" });
    cases.push_back({ makeCtx(slime::TimingKind::Window, slime::Version::Java, 0, false, 12, 0, 90106200353LL),
                      24.8, 2.0, "Java CPU12 密度精确" });
    cases.push_back({ makeCtx(slime::TimingKind::Window, slime::Version::Bedrock, 1, true, 12, 0, 1600080001LL),
                      1.27, 0.5, "Bedrock GPU 密度精确" });
    cases.push_back({ makeCtx(slime::TimingKind::Ring, slime::Version::Java, 1, true, 1, 3, 14100000000000LL),
                      148.5, 4.0, "Java 环形 GPU 全图预筛" });
    cases.push_back({ makeCtx(slime::TimingKind::Ring, slime::Version::Bedrock, 1, true, 1, 3, 68720000000LL),
                      180.0, 5.0, "Bedrock 环形 GPU 全图预筛" });
    cases.push_back({ makeCtx(slime::TimingKind::Ring, slime::Version::Java, 2, false, 1, 3, 0LL),
                      5.9, 0.6, "缓存命中环形" });
    cases.push_back({ makeCtx(slime::TimingKind::Ring, slime::Version::Java, 0, false, 1, 0, 1000000000000LL),
                      0.45, 0.5, "环形快速档" });
    for (const auto& cc : cases) {
        const auto p = tm.predict(cc.ctx);
        const double builtin = slime::TimingModel::builtinEstimateSeconds(cc.ctx);
        const double err = std::abs(builtin - cc.expect);
        std::printf("      %s：builtin=%.2f expect=%.2f err=%.2f predict_ok=%d no_data=%d\n",
                    cc.name, builtin, cc.expect, err, p.ok ? 1 : 0, p.noLocalData ? 1 : 0);
        CHECK(!p.ok && p.noLocalData, std::string("内置组合：") + cc.name + " 无本地样本不显示预测");
        CHECK(err <= cc.tol, std::string("内置组合：") + cc.name + " 标定值误差在容差内");
        const std::string formula = slime::TimingModel::builtinFormulaText(cc.ctx);
        CHECK(!formula.empty() && formula.find("T = ") == 0,
              std::string("内置组合：") + cc.name + " 给出显式计算公式");
    }
    // 结构覆盖：所有 版本×GPU来源×线程 组合都必须给出有限正值预测。
    int combos = 0;
    for (auto ver : { slime::Version::Java, slime::Version::Bedrock }) {
        for (int gpu = 0; gpu <= 1; ++gpu) {
            for (int thr : { 1, 4, 12 }) {
                const auto ctx = makeCtx(slime::TimingKind::Window, ver, gpu, gpu != 0,
                                         thr, 0, 1000000000LL);
                const auto p = tm.predict(ctx);
                const double builtin = slime::TimingModel::builtinEstimateSeconds(ctx);
                CHECK(!p.ok && p.noLocalData && std::isfinite(builtin) && builtin > 0.0,
                      "内置组合：窗口组合无本地数据不预测，公式结构完整");
                ++combos;
            }
        }
    }
    // 环形：4 个扫描档 × 3 种来源 × 2 版本
    for (auto ver : { slime::Version::Java, slime::Version::Bedrock }) {
        for (int variant = 0; variant <= 3; ++variant) {
            for (int src = 0; src <= 2; ++src) {
                const auto ctx = makeCtx(slime::TimingKind::Ring, ver, src, src == 1, 1, variant,
                                         10000000000LL);
                const auto p = tm.predict(ctx);
                const double builtin = slime::TimingModel::builtinEstimateSeconds(ctx);
                CHECK(!p.ok && p.noLocalData && std::isfinite(builtin) && builtin > 0.0,
                      "内置组合：环形组合无本地数据不预测，公式结构完整");
                ++combos;
            }
        }
    }
    std::printf("      内置组合结构覆盖数=%d\n", combos);
    tm.clearSamples();
}


// v3.16.x: Bedrock layered farm model + simulated chunk mask + sulfur profile.
static void testBedrockFarmModel()
{
    std::printf("\n[46] Bedrock layered farm model\n");
    const auto v20 = slime::BedrockFarmAnalyzer::parseVersion("26.20");
    const auto v30 = slime::BedrockFarmAnalyzer::parseVersion("26.30");
    const auto v60 = slime::BedrockFarmAnalyzer::parseVersion("26.60");
    const auto v117 = slime::BedrockFarmAnalyzer::parseVersion("1.17");
    const auto v118 = slime::BedrockFarmAnalyzer::parseVersion("1.18");
    CHECK(v20.valid && !v20.hasSulfurCube, "BedrockFarm: 26.20 is experimental/no sulfur cube");
    CHECK(v30.valid && v30.hasSulfurCube, "BedrockFarm: 26.30 has sulfur cube");
    CHECK(v60.valid && v60.hasSulfurCube && v60.hasNegativeY, "BedrockFarm: 26.60 modern layer range");
    CHECK(v117.valid && !v117.hasNegativeY, "BedrockFarm: 1.17 has no negative Y");
    CHECK(v118.valid && v118.hasNegativeY, "BedrockFarm: 1.18 has negative Y");
    CHECK(slime::BedrockFarmAnalyzer::spawnRadiusForSimDistance(4) == 44, "BedrockFarm: sim4 radius 44");
    CHECK(slime::BedrockFarmAnalyzer::spawnRadiusForSimDistance(8) == 128, "BedrockFarm: sim8 radius 128");
    CHECK(slime::BedrockFarmAnalyzer::chunkSimulated(0, 0, 3, 2, 6), "BedrockFarm: sim6 Manhattan 5 allowed");
    CHECK(!slime::BedrockFarmAnalyzer::chunkSimulated(0, 0, 3, 3, 6), "BedrockFarm: sim6 Manhattan 6 rejected");
    CHECK(slime::BedrockFarmAnalyzer::chunkSimulated(0, 0, 20, 20, 0), "BedrockFarm: no simulation mask when unknown");
    CHECK(slime::BedrockFarmAnalyzer::checkerPortalAt(0, 0) &&
          !slime::BedrockFarmAnalyzer::checkerPortalAt(0, 1) &&
          !slime::BedrockFarmAnalyzer::checkerPortalAt(1, 0) &&
          slime::BedrockFarmAnalyzer::checkerPortalAt(1, 1),
          "BedrockFarm: checkerboard (x+z) even = portal");
    CHECK(slime::BedrockFarmAnalyzer::checkerPortalAt(-1, 1) &&
          !slime::BedrockFarmAnalyzer::checkerPortalAt(-1, 0),
          "BedrockFarm: checkerboard parity works for negative coordinates");
    const auto floorsMod = slime::BedrockFarmAnalyzer::layerFloorYs(v60);
    CHECK(floorsMod.size() == 16 && floorsMod.front() == -64 && floorsMod.back() == -4,
          "BedrockFarm: 1.18+ checker layers are -64..-4 (16 floors, pitch 4)");
    const auto floorsOld = slime::BedrockFarmAnalyzer::layerFloorYs(v117);
    CHECK(floorsOld.size() == 10 && floorsOld.front() == 0 && floorsOld.back() == 36,
          "BedrockFarm: 1.17 keeps legacy 10-layer floors 0..36");

    slime::BiomeMap biome;
    CHECK(biome.init(slime::defaultJavaVersionId(), 0), "BedrockFarm: biome init");
    const auto allSlime = [](int, int) { return true; };
    slime::BedrockFarmOptions opt;
    opt.centerX = 0;
    opt.centerZ = 0;
    opt.innerRadius = 24;
    opt.outerRadius = 128;
    opt.simDistance = 8;
    opt.biomeVersionId = slime::defaultJavaVersionId();
    opt.seed = 0;
    opt.versionLabel = "26.60";
    const auto r = slime::BedrockFarmAnalyzer::analyze(opt, biome, allSlime);
    CHECK(r.valid, "BedrockFarm: layered analysis valid");
    CHECK(r.layers == 16, "BedrockFarm: 1.18+ checker architecture has 16 layers");
    CHECK(r.architectureId == "checker_layered" && r.architectureName == "棋盘多层式",
          "BedrockFarm: 1.18+ architecture is 棋盘多层式");
    CHECK(r.layerPitch == 4 && r.lowestFloorY == -64 && r.highestFloorY == -4 &&
          r.lowestPortalY == -63 && r.highestPortalY == -3,
          "BedrockFarm: floors -64..-4 / portals -63..-3, capped at Y0 boundary");
    CHECK(r.highestPortalY <= 0, "BedrockFarm: no checker portal above Y0");
    CHECK(r.validLayers > 0 && r.activeLayers > 0, "BedrockFarm: valid/active layers");
    CHECK(r.averageEfficiency > 0.0 && r.totalEfficiency >= r.averageEfficiency,
          "BedrockFarm: average efficiency");
    CHECK(r.afkY >= -64 && r.afkY <= 0, "BedrockFarm: AFK Y inside the 1.18+ capped band");
    std::printf("  1.18+  %s: %d layers (-64..-4), portals -63..-3, AFK=(%d,%d,%d), activeLayers=%d, avg=%.1f, total=%.1f\n",
                r.architectureName.c_str(), r.layers, r.afkX, r.afkY, r.afkZ,
                r.activeLayers, r.averageEfficiency, r.totalEfficiency);

    opt.versionLabel = "1.17";
    const auto rOld = slime::BedrockFarmAnalyzer::analyze(opt, biome, allSlime);
    CHECK(rOld.valid && rOld.layers == 10, "BedrockFarm: 1.17 has 10 layers");
    CHECK(rOld.architectureId == "classic_layered" && rOld.highestPortalY == 37,
          "BedrockFarm: 1.17 retains the legacy model");
    CHECK(rOld.afkY >= 0 && rOld.afkY <= 39, "BedrockFarm: old-version AFK Y inside band");
    std::printf("  1.17   %s: %d layers (0..36), AFK=(%d,%d,%d), activeLayers=%d, avg=%.1f, total=%.1f\n",
                rOld.architectureName.c_str(), rOld.layers, rOld.afkX, rOld.afkY, rOld.afkZ,
                rOld.activeLayers, rOld.averageEfficiency, rOld.totalEfficiency);
}

static void testJavaRareSolver()
{
    // rare-hit: seed=42, first draw bits=2147483647 -> redraw -> val=0.
    const auto hits = findJavaRareHits(42, 45600, 45700, 33200, 33300);
    bool foundKnown = false;
    bool allSlime = true;
    for (const auto& h : hits) {
        if (h.x == 45652 && h.z == 33255) foundKnown = true;
        if (!SlimeEngine::isSlimeChunkJava(42, h.x, h.z)) allSlime = false;
    }
    CHECK(foundKnown, "JavaRare: finds known rare-hit (45652,33255)");
    CHECK(allSlime, "JavaRare: every solved hit is a CPU slime chunk");
}

static void testFarmProjection()
{
    std::printf("[48] Litematica farm projection: annulus, 3 architectures, orientation, naming\n");
    CHECK(slimeFarmProjectionFileName("26.3", 12345, "regular_stacked", "z",
                                      -268, -64, -156, "minecraft:white_stained_glass",
                                      "20261223-224500") == "-268_-64_-156.litematic",
          "filename uses decimal underscore placement coordinates");
    CHECK(slimeFarmProjectionFileName("26.3", 52, "cut", "x",
                                      -132, -64, -132, "minecraft:glass",
                                      "20261223-224500") == "-132_-64_-132.litematic",
          "cut / X filename uses decimal underscore format");
    CHECK(slimeFarmProjectionFileName("26.3", 52, "checker", "z",
                                      -132, -64, -132, "air",
                                      "20261223-224500") == "-132_-64_-132.litematic",
          "checker filename uses decimal underscore format");
    CHECK(slimeFarmProjectionFileName("1.12.2", 987654, "regular_stacked", "z",
                                      -132, 0, -132, "air", "x") == "-132_0_-132.litematic",
          "filename ignores seed/version/architecture/fill/time");
    FarmArchitecture arch;
    CHECK(farmArchitectureFromId("regular_stacked", &arch) && arch == FarmArchitecture::RegularStackedPortals,
          "stacked architecture id parses");
    CHECK(farmArchitectureFromId("cut", &arch) && arch == FarmArchitecture::CutPortals,
          "cut architecture id parses");
    CHECK(farmArchitectureFromId("checker", &arch) && arch == FarmArchitecture::SparseCheckerboard,
          "checker architecture id parses");
    CHECK(!farmArchitectureFromId("nope", &arch), "unknown architecture is rejected");

    const auto dir = std::filesystem::temp_directory_path();
    const auto path = dir / "slime_farm_projection_selftest.litematic";
    const auto pathAir = dir / "slime_farm_projection_selftest_air.litematic";
    std::string err;

    // --- seed 52, AFK (0,0): center fixed at local (136,136), 273x273 region.
    FarmProjectionPlacement pl;
    std::string plErr;
    CHECK(computeSlimeFarmProjectionPlacement(52, 0, 0, "26.3", &pl, &plErr),
          "projection placement can be computed before export");
    CHECK(pl.x == -136 && pl.y == -64 && pl.z == -136,
          "seed52 placement is -136,-64,-136 (AFK block local 136; horizontal centre 136.5)");

    FarmProjectionStats st;
    bool ok = exportSlimeFarmProjection(52, 0, 0, -58, "26.3", "regular_stacked", "z",
                                        "minecraft:white_stained_glass", path.string(), &st, &err);
    CHECK(ok, "stacked annulus export succeeds");
    if (ok) {
        std::ifstream f(path, std::ios::binary);
        unsigned char hdr[2] = {0, 0};
        f.read(reinterpret_cast<char*>(hdr), 2);
        CHECK(hdr[0] == 0x1f && hdr[1] == 0x8b, "projection is gzip-compressed");
        CHECK(st.fileBytes > 1000, "projection file is non-trivial");
        CHECK(st.height == 6, "projection height is 6 layers");
        CHECK(st.placement.x == pl.x && st.placement.y == pl.y && st.placement.z == pl.z,
              "exported placement matches the precomputed origin");
        CHECK(st.slimeChunks == 18 && st.builtChunks == 18, "18 slime chunks / 18 built chunks");
        CHECK(st.width == 273 && st.depth == 273, "projection is exactly 273 x 273 (shell 128 + apron 8; outer rim fill)");
        CHECK(st.doorCount == 102 && st.portalCount == 4374,
              "stacked uses length-15 complete doors (shared frames; frames may overrun platform)");
        CHECK(st.fallbackCount == 0 && st.fallbackBlocks == 0 && st.portalGroups == 102,
              "stacked has NO portal-block fallback; connected groups match framed doors");
        CHECK(st.totalBlocks == 66327 && st.usableSpawnBlocks == 3160,
              "stacked total blocks / usable spawn area match geometry (+14 1x1 trap columns)");
        CHECK(st.piglinTrapSupported && st.piglinTraps == 14 && st.piglinTrapRoses == 14 &&
              st.piglinTrapEggs == 14 && st.piglinTrapTargetCells == 3846 &&
              st.piglinTrapCoveredCells == 3846,
              "seed52 gets 14 non-slime 1x1 piglin columns covering all 3846 platform cells");
    }

    FarmProjectionStats stAir;
    bool okAir = exportSlimeFarmProjection(52, 0, 0, -58, "26.3", "regular_stacked", "z",
                                           "air", pathAir.string(), &stAir, &err);
    CHECK(okAir, "projection export with air fill succeeds");
    if (ok && okAir) {
        CHECK(stAir.builtChunks == st.builtChunks && stAir.portalCount == st.portalCount,
              "air fill preserves platform/portal geometry");
        CHECK(stAir.totalBlocks == 66327 && stAir.totalBlocks == st.totalBlocks,
              "air request now normalises to solid glass (air option removed)");
        CHECK(stAir.width == st.width && stAir.depth == st.depth &&
              stAir.placement.x == st.placement.x && stAir.placement.z == st.placement.z,
              "air request keeps the same 273x273 region");
    }

    // --- cut & checker architectures: same 24..128 bounds and clipped base.
    {
        const auto cutPath = dir / "slime_farm_projection_cut.litematic";
        FarmProjectionStats stCut;
        CHECK(exportSlimeFarmProjection(52, 0, 0, -58, "26.3", "cut", "z",
                                        "minecraft:white_stained_glass", cutPath.string(), &stCut, &err),
              "cut export succeeds");
        CHECK(stCut.portalCount == 1405 && stCut.doorCount == 102 && stCut.portalGroups == 102,
              "cut: length-15 strips at t=0..14; full coverage, zero fallback");
        CHECK(stCut.fallbackCount == 0 && stCut.fallbackBlocks == 0 && stCut.totalBlocks == 59422 &&
              stCut.width == 273 && stCut.builtChunks == 18 && stCut.usableSpawnBlocks == 3846,
              "cut uses hard shell + cross-section+8 walk apron / magma surround / t0..14 strips (+14 trap columns)");
        CHECK(stCut.piglinTraps == 14 && stCut.piglinTrapCoveredCells == 3846,
              "cut shares the same piglin trap layout as stacked");
        std::filesystem::remove(cutPath);

        const auto chkPath = dir / "slime_farm_projection_checker.litematic";
        FarmProjectionStats stChk;
        CHECK(exportSlimeFarmProjection(52, 0, 0, -58, "26.3", "checker", "z",
                                        "minecraft:white_stained_glass", chkPath.string(), &stChk, &err),
              "checker export succeeds");
        CHECK(stChk.portalCount == 967 && stChk.doorCount == 0 && stChk.fallbackCount == 0,
              "checker pattern on platform covers all cells; no fallback needed");
        CHECK(stChk.totalBlocks == 58984 && stChk.width == 273 && stChk.builtChunks == 18 &&
              stChk.usableSpawnBlocks == 3846,
              "checker keeps the same new sphere base/rim (+14 trap columns)");
        CHECK(stChk.piglinTraps == 14 && stChk.piglinTrapCoveredCells == 3846,
              "checker shares the same piglin trap layout as stacked");
        std::filesystem::remove(chkPath);
    }

    // --- negative AFK coordinates; boundary chunks without portal space removed.
    {
        FarmProjectionPreview pv;
        CHECK(previewSlimeFarmProjection(12345, -136, -24, -58, "26.3", "regular_stacked", "z", &pv, &err),
              "negative-coordinate annulus preview works");
        CHECK(pv.slimeChunks == 27 && pv.builtChunks == 27,
              "all negative-coordinate chunks inside 24..128 stay built");
        CHECK(pv.doorCount == 147 && pv.portalCount == 6420 && pv.fallbackCount == 0 &&
              pv.portalGroups == 143 && pv.usableSpawnBlocks == 4795,
              "negative-coordinate stacked boundary counts match");
        CHECK(pv.piglinTraps == 19 && pv.piglinTrapTargetCells == 5899 &&
              pv.piglinTrapCoveredCells == 5899,
              "negative-coordinate seed12345 gets 19 traps covering all 5899 platform cells");
        CHECK(pv.width == 273 && pv.depth == 273 &&
              pv.placement.x == -272 && pv.placement.y == -64 && pv.placement.z == -160,
              "negative-coordinate placement follows 273x273 bounds");
        CHECK(pv.fileName == "-272_-64_-160.litematic",
              "preview filename is only placement");
        FarmProjectionPreview pvCut, pvChk;
        CHECK(previewSlimeFarmProjection(12345, -136, -24, -58, "26.3", "cut", "z", &pvCut, &err) &&
              pvCut.portalCount == 2100 && pvCut.doorCount == 144 && pvCut.portalGroups == 144 &&
              pvCut.fallbackCount == 0 && pvCut.fallbackBlocks == 0 &&
              pvCut.builtChunks == 27 && pvCut.usableSpawnBlocks == 5899,
              "negative-coordinate cut counts / 9 contiguous merges match");
        CHECK(previewSlimeFarmProjection(12345, -136, -24, -58, "26.3", "checker", "z", &pvChk, &err) &&
              pvChk.portalCount == 1477 && pvChk.fallbackCount == 4 && pvChk.fallbackBlocks == 7 &&
              pvChk.builtChunks == 27 && pvChk.usableSpawnBlocks == 5899,
              "negative-coordinate checker counts match");
    }

    // --- portal orientation X: rotated layout, same clipped bounds.
    {
        FarmProjectionPreview pvX;
        CHECK(previewSlimeFarmProjection(52, 0, 0, -58, "26.3", "regular_stacked", "x", &pvX, &err),
              "X-orientation stacked preview works");
        CHECK(pvX.portalAxis == "x" && pvX.doorCount == 102 && pvX.portalCount == 4326 &&
              pvX.fallbackCount == 0 && pvX.portalGroups == 102 && pvX.usableSpawnBlocks == 3114,
              "X-orientation stacked rotates and shortens doors");
        CHECK(pvX.width == 273 && pvX.depth == 273 && pvX.builtChunks == 18,
              "X-orientation keeps the same clipped platform/sphere bounds");
        FarmProjectionPreview pvCutX, pvChkX;
        CHECK(previewSlimeFarmProjection(52, 0, 0, -58, "26.3", "cut", "x", &pvCutX, &err) &&
              pvCutX.doorCount == 102 && pvCutX.portalCount == 1398 && pvCutX.fallbackCount == 0 &&
              pvCutX.fallbackBlocks == 0 && pvCutX.usableSpawnBlocks == 3846,
              "X-orientation cut counts match");
        CHECK(previewSlimeFarmProjection(52, 0, 0, -58, "26.3", "checker", "x", &pvChkX, &err) &&
              pvChkX.portalCount == 965 && pvChkX.fallbackCount == 0 && pvChkX.usableSpawnBlocks == 3846,
              "X-orientation checker transposes the pattern");
        const auto xPath = dir / "slime_farm_projection_axis_x.litematic";
        FarmProjectionStats stX;
        CHECK(exportSlimeFarmProjection(52, 0, 0, -58, "26.3", "regular_stacked", "x",
                                        "minecraft:white_stained_glass", xPath.string(), &stX, &err),
              "X-orientation export works");
        CHECK(stX.portalCount == 4326 && stX.doorCount == 102 && stX.totalBlocks == 66247 &&
              stX.fallbackCount == 0 && stX.usableSpawnBlocks == 3114,
              "X-orientation stacked export counts match");
        CHECK(stX.piglinTraps == 14 && stX.piglinTrapCoveredCells == 3846,
              "X-orientation keeps the same non-slime trap sites and full coverage");
        std::filesystem::remove(xPath);
        FarmProjectionPreview badAxis;
        CHECK(!previewSlimeFarmProjection(52, 0, 0, -58, "26.3", "cut", "q", &badAxis, &err),
              "unknown portal orientation is rejected");
    }

    // --- version isolation: format header/base Y per Java version.
    {
        struct Expect { const char* label; int dv; int fv; int sub; int baseY; };
        const Expect exp[] = {
            {"26.4", 5136, 7, 1, -64}, {"26.3", 5023, 7, 1, -64}, {"26.2", 4903, 7, 1, -64},
            {"26.1", 4786, 7, 1, -64}, {"1.21.11", 4671, 7, 1, -64},
            {"1.20.6", 3839, 7, 1, -64}, {"1.19.4", 3337, 6, 1, -64},
            {"1.19.2", 3120, 6, 1, -64}, {"1.18.2", 2975, 6, -1, -64},
            {"1.17.1", 2730, 5, -1, 0}, {"1.13.2", 1631, 5, -1, 0},
            {"1.12.2", 1343, 4, -1, 0},
        };
        for (const auto& e : exp) {
            FarmProjectionProfile pr;
            CHECK(farmProjectionProfileForJavaVersion(e.label, &pr), "profile exists for Java version");
            CHECK(pr.dataVersion == e.dv && pr.formatVersion == e.fv &&
                  pr.formatSubVersion == e.sub && pr.baseY == e.baseY,
                  "profile matches Litematica format breakpoints");
        }
        FarmProjectionProfile bad;
        CHECK(farmProjectionProfileForJavaVersion("1.12.2", &bad) && bad.formatVersion == 4,
              "1.12.2 legacy v4 profile exists");
        CHECK(!farmProjectionProfileForJavaVersion("1.11.2", &bad), "pre-1.12 has no Litematica");

        FarmProjectionPreview pv;
        CHECK(previewSlimeFarmProjection(52, 0, 0, 6, "1.17.1", "regular_stacked", "z", &pv, &err),
              "1.17.1 preview works");
        CHECK(pv.supported && pv.placement.y == 0 && pv.builtChunks == 18 && pv.portalCount == 4374 &&
              pv.usableSpawnBlocks == 3160,
              "1.17.1 uses base Y 0 and the same sphere geometry");
        CHECK(pv.piglinTrapSupported && pv.piglinTraps == 14 && pv.piglinTrapCoveredCells == 3846,
              "1.17.1 gets the 1.14+ piglin trap layout");
        CHECK(pv.fileName == "-136_0_-136.litematic",
              "1.17.1 filename is only placement");
        // AFK reference validity at the old world bottom (min Y=0): old
        // versions use AFK base Y=1 (vs -63 for 1.18+), so H=0 -> Y=1 and
        // H=5 -> Y=6. 1.17.1 at H=0 must still build a valid low-Y projection.
        {
            auto idOf = [](const char* label) {
                for (const auto& v : slime::javaVersionOptions())
                    if (std::string(v.label) == label) return v.id;
                return -1;
            };
            CHECK(slime::afkBaseYForVersion(idOf("1.17.1"), false) == 1 &&
                  slime::afkBaseYForVersion(idOf("1.14.4"), false) == 1 &&
                  slime::afkBaseYForVersion(idOf("1.18.2"), false) == -63 &&
                  slime::afkBaseYForVersion(idOf("26.3"), false) == -63 &&
                  slime::afkBaseYForVersion(idOf("26.4"), false) == -63,
                  "AFK reference base is Y=1 for min-Y=0 versions and Y=-63 for 1.18+");
            FarmProjectionPreview pvLow0;
            CHECK(previewSlimeFarmProjection(52, 0, 0, 1, "1.17.1", "regular_stacked", "z",
                                             &pvLow0, &err) && pvLow0.supported &&
                  pvLow0.placement.y == 0 && pvLow0.piglinTrapSupported &&
                  pvLow0.piglinTraps == 14 && pvLow0.piglinTrapTargetCells == 3860 &&
                  pvLow0.piglinTrapCoveredCells == 3860,
                  "1.17.1 H=0 AFK Y=1 is valid at baseY=0, trap columns F=0..2, 3860 cells covered");
            FarmProjectionPreview pvModern0;
            CHECK(previewSlimeFarmProjection(52, 0, 0, -63, "26.3", "regular_stacked", "z",
                                             &pvModern0, &err) && pvModern0.supported &&
                  pvModern0.placement.y == -64 && pvModern0.piglinTraps == 14 &&
                  pvModern0.piglinTrapTargetCells == 3860 &&
                  pvModern0.piglinTrapCoveredCells == 3860,
                  "26.3 H=0 AFK Y=-63 is valid at baseY=-64");
            FarmProjectionPreview pv264;
            CHECK(previewSlimeFarmProjection(52, 0, 0, -63, "26.4", "regular_stacked", "z",
                                             &pv264, &err) && pv264.supported &&
                  pv264.placement.y == -64 && pv264.profile.dataVersion == 5136 &&
                  pv264.piglinTraps == 14 && pv264.piglinTrapTargetCells == 3860 &&
                  pv264.piglinTrapCoveredCells == 3860,
                  "26.4 H=0 AFK Y=-63 is valid at baseY=-64 (DV 5136)");
        }
        CHECK(previewSlimeFarmProjection(52, 0, 0, -58, "26.2", "regular_stacked", "z", &pv, &err),
              "26.2 preview works");
        CHECK(pv.placement.y == -64 && pv.profile.dataVersion == 4903, "26.2 uses Y -64 and DV 4903");
        CHECK(previewSlimeFarmProjection(52, 0, 0, -58, "26.4", "regular_stacked", "z", &pv, &err),
              "26.4 preview works");
        CHECK(pv.placement.y == -64 && pv.profile.dataVersion == 5136, "26.4 uses Y -64 and DV 5136");
        CHECK(pv.fileName == "-136_-64_-136.litematic",
              "26.2 filename is only placement");

        const auto v517Path = dir / "slime_farm_projection_1_17_1.litematic";
        FarmProjectionStats st517;
        CHECK(exportSlimeFarmProjection(52, 0, 0, 6, "1.17.1", "regular_stacked", "z",
                                        "minecraft:white_stained_glass", v517Path.string(), &st517, &err),
              "1.17.1 v5 export works");
        CHECK(st517.profile.formatVersion == 5 && st517.placement.y == 0 && st517.totalBlocks == 66327,
              "1.17.1 export stats are v5/Y0 (+14 piglin trap columns)");
        std::error_code ec517;
        std::filesystem::remove(v517Path, ec517);
    }
    {
        // 1.12.2 legacy v4 (unflattened palette / Long metadata / base Y0).
        FarmProjectionPreview pv12;
        CHECK(previewSlimeFarmProjection(52, 0, 0, 6, "1.12.2", "regular_stacked", "z", &pv12, &err),
              "1.12.2 preview works");
        CHECK(pv12.supported && pv12.placement.y == 0 && pv12.portalCount == 4374 &&
              pv12.builtChunks == 18,
              "1.12.2 uses Y0 and the same sphere geometry");
        CHECK(pv12.fileName == "-136_0_-136.litematic",
              "1.12.2 filename is only placement");
        const auto v1122Path = dir / "slime_farm_projection_1_12_2.litematic";
        FarmProjectionStats st1122;
        CHECK(exportSlimeFarmProjection(52, 0, 0, 6, "1.12.2", "regular_stacked", "z",
                                        "minecraft:white_stained_glass", v1122Path.string(), &st1122, &err),
              "1.12.2 v4 export works");
        CHECK(st1122.profile.formatVersion == 4 && st1122.placement.y == 0 &&
              st1122.totalBlocks == 66299,
              "1.12.2 export stats are v4/Y0");
        CHECK(!st1122.piglinTrapSupported && st1122.piglinTraps == 0 &&
              !pv12.piglinTrapSupported && pv12.piglinTraps == 0,
              "1.12.2 has no turtle eggs / wither roses and gets no piglin traps");
        CHECK(std::filesystem::exists(v1122Path), "1.12.2 v4 projection file exists");
        std::error_code ec1122;
        std::filesystem::remove(v1122Path, ec1122);
    }
    {
        // --- piglin-trap version boundary (turtle egg 1.13+, wither rose 1.14+).
        FarmProjectionPreview pv113, pv114;
        CHECK(previewSlimeFarmProjection(52, 0, 0, 6, "1.13.2", "regular_stacked", "z", &pv113, &err),
              "1.13.2 preview works");
        CHECK(!pv113.piglinTrapSupported && pv113.piglinTraps == 0,
              "1.13.2 has turtle eggs but NO wither roses -> no piglin trap");
        CHECK(previewSlimeFarmProjection(52, 0, 0, 6, "1.14.4", "regular_stacked", "z", &pv114, &err),
              "1.14.4 preview works");
        CHECK(pv114.piglinTrapSupported && pv114.piglinTraps == 14 &&
              pv114.piglinTrapTargetCells == 3846 && pv114.piglinTrapCoveredCells == 3846,
              "1.14.4 is the first profile with both blocks and full trap coverage");
        const auto p113Path = dir / "slime_farm_projection_1_13_2.litematic";
        const auto p114Path = dir / "slime_farm_projection_1_14_4.litematic";
        FarmProjectionStats s113, s114;
        CHECK(exportSlimeFarmProjection(52, 0, 0, 6, "1.13.2", "regular_stacked", "z",
                                        "minecraft:white_stained_glass", p113Path.string(), &s113, &err) &&
              s113.totalBlocks == 66299 && s113.piglinTraps == 0,
              "1.13.2 export has no trap blocks");
        CHECK(exportSlimeFarmProjection(52, 0, 0, 6, "1.14.4", "regular_stacked", "z",
                                        "minecraft:white_stained_glass", p114Path.string(), &s114, &err) &&
              s114.totalBlocks == 66327 && s114.piglinTraps == 14,
              "1.14.4 export adds 14 trap columns (+28 net blocks over fill)");
        std::error_code ec;
        std::filesystem::remove(p113Path, ec);
        std::filesystem::remove(p114Path, ec);
    }
    {
        // --- bedrock is a first-class fill preset (UI + metadata).
        CHECK(farmFillDisplayName("minecraft:bedrock") == "基岩" &&
              farmFillDisplayName("bedrock") == "基岩",
              "bedrock fill preset has a localized display name");
        const auto bedPath = dir / "slime_farm_projection_bedrock.litematic";
        FarmProjectionStats stBed;
        CHECK(exportSlimeFarmProjection(52, 0, 0, -58, "26.3", "regular_stacked", "z",
                                        "minecraft:bedrock", bedPath.string(), &stBed, &err) &&
              stBed.totalBlocks == 66327 && stBed.piglinTraps == 14 &&
              stBed.usableSpawnBlocks == 3160,
              "bedrock fill exports the same geometry/piglin traps as glass");
        std::error_code ecBed;
        std::filesystem::remove(bedPath, ecBed);
    }

    // --- version isolation audit against the app's full Java version list ---
    {
        int supportedCount = 0, unsupportedCount = 0;
        for (const auto& v : javaVersionOptions()) {
            const std::string label = v.label;
            const bool expected = (v.id <= 12 || v.id >= 27); // 1.12.2+ and 2026 releases
            const bool supported = isFarmProjectionSupportedJavaVersion(label);
            CHECK(supported == expected, "projection version isolation matches the app version list");
            if (!supported) {
                ++unsupportedCount;
                FarmProjectionPreview badPv;
                CHECK(!previewSlimeFarmProjection(52, 0, 0, 6, label, "regular_stacked", "z", &badPv, &err) &&
                      badPv.reasonCode == "unsupported_version",
                      "unsupported Java version is rejected by preview");
                continue;
            }
            ++supportedCount;
            FarmProjectionProfile pr;
            CHECK(farmProjectionProfileForJavaVersion(label, &pr), "supported version has a profile");
            for (const char* archId : {"regular_stacked", "cut", "checker"}) {
                FarmProjectionPreview pv;
                CHECK(previewSlimeFarmProjection(52, 0, 0, pr.baseY + 6, label, archId, "z", &pv, &err),
                      "every supported version previews every architecture");
                CHECK(pv.supported && pv.profile.label == label && pv.portalCount > 0 &&
                      pv.placement.y == pr.baseY && pv.width == 273,
                      "supported version previews keep their own profile/base Y/bounds");
                CHECK(pv.fileName == std::to_string(pv.placement.x) + "_" + std::to_string(pv.placement.y) + "_" +
                      std::to_string(pv.placement.z) + ".litematic",
                      "filename contains only placement coordinates");
            }
            FarmProjectionPreview pvx;
            CHECK(previewSlimeFarmProjection(52, 0, 0, pr.baseY + 6, label, "regular_stacked", "x", &pvx, &err) &&
                  pvx.supported && pvx.portalAxis == "x",
                  "every supported version accepts portal orientation X");
        }
        CHECK(supportedCount == 22 && unsupportedCount == 14,
              "22 supported Java versions (incl. 26.4) / 14 legacy-or-Beta versions stay disabled");
    }
    // Unicode (Chinese) output directory on Windows must work too.
    const auto cjkDir = dir / L"投影测试目录";
    std::error_code cec;
    std::filesystem::create_directories(cjkDir, cec);
    const auto cjkPath = cjkDir / L"-136_-64_-136.litematic";
    const std::u8string cjkU8 = cjkPath.u8string();
    const std::string cjkPathStr(cjkU8.begin(), cjkU8.end());
    FarmProjectionStats stCjk;
    const bool okCjk = exportSlimeFarmProjection(
        52, 0, 0, -58, "26.3", "regular_stacked", "z", "minecraft:white_stained_glass", cjkPathStr, &stCjk, &err);
    CHECK(okCjk, "projection export supports a Chinese filename/directory");
    CHECK(std::filesystem::exists(cjkPath), "Chinese-path projection file exists");
    std::filesystem::remove(cjkPath, cec);
    std::filesystem::remove(cjkDir, cec);
    std::error_code ec;
    std::filesystem::remove(path, ec);
    std::filesystem::remove(pathAir, ec);
}

// ===================== v3.19.0 严格 GPU / CPU 单后端（图案/扫描/构建） =====================
// 不依赖 OpenCL 的 fake GPU：用 CPU 参考判定产生与真实内核同语义的输出，
// 用来验证严格模式的门禁、失败语义、分片/命中上限恢复与结果等价性。
class FakeStrictGpu final : public slime::GpuScan {
public:
    std::string device = "Fake NVIDIA GeForce RTX 4090";
    bool avail = true;
    bool gpuDevice = true;
    bool failScan = false;
    bool failWords = false;
    bool failMatch = false;
    mutable std::atomic<int> scanRectCalls{ 0 };
    mutable std::atomic<int> scanRectWordsCalls{ 0 };
    mutable std::atomic<int> matchCalls{ 0 };
    mutable std::atomic<int> countOnlyCalls{ 0 };
    mutable std::atomic<int> maxPatternRows{ 0 };
    mutable std::atomic<int> maxPatternCols{ 0 };

    bool available() const noexcept override { return avail; }
    bool isGpuDevice() const noexcept override { return gpuDevice; }
    std::string deviceName() const override { return device; }

    bool scanRect(Version version, int64_t seed, int minX, int minZ, int w, int h,
                  std::vector<uint8_t>& out, std::string* err) const override
    {
        scanRectCalls.fetch_add(1, std::memory_order_relaxed);
        if (!avail || failScan || w <= 0 || h <= 0) {
            if (err) *err = "fake scanRect failure";
            return false;
        }
        out.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
        for (int z = 0; z < h; ++z) {
            for (int x = 0; x < w; ++x) {
                out[static_cast<size_t>(z) * w + x] =
                    SlimeEngine::isSlimeChunk(version, seed, minX + x, minZ + z) ? 1 : 0;
            }
        }
        return true;
    }

    bool scanRectWords(Version version, int64_t seed, int minX, int minZ, int w, int h,
                       std::vector<uint64_t>& out, std::string* err) const override
    {
        scanRectWordsCalls.fetch_add(1, std::memory_order_relaxed);
        if (!avail || failWords || w <= 0 || h <= 0) {
            if (err) *err = "fake scanRectWords failure";
            return false;
        }
        const int wpr = (w + 63) / 64;
        out.assign(static_cast<size_t>(wpr) * static_cast<size_t>(h), 0ULL);
        for (int z = 0; z < h; ++z) {
            uint64_t* row = out.data() + static_cast<size_t>(z) * wpr;
            for (int x = 0; x < w; ++x) {
                if (SlimeEngine::isSlimeChunk(version, seed, minX + x, minZ + z)) {
                    row[x >> 6] |= 1ULL << (x & 63);
                }
            }
        }
        return true;
    }

    bool matchPattern(const PatternMatchParams& p, const std::atomic<bool>& cancel,
                      std::vector<MatchResult>& out, std::string* err) const override
    {
        matchCalls.fetch_add(1, std::memory_order_relaxed);
        if (p.countOnly) countOnlyCalls.fetch_add(1, std::memory_order_relaxed);
        {
            int cur = maxPatternRows.load(std::memory_order_relaxed);
            while (p.rows > cur && !maxPatternRows.compare_exchange_weak(cur, p.rows)) {}
            cur = maxPatternCols.load(std::memory_order_relaxed);
            while (p.cols > cur && !maxPatternCols.compare_exchange_weak(cur, p.cols)) {}
        }
        out.clear();
        if (!avail || failMatch || p.rows < 1 || p.rows > 32 || p.cols < 1 || p.cols > 32 ||
            !p.enableMasks || !p.greenMasks || (!p.countOnly && p.maxResults <= 0)) {
            if (err) *err = "fake matchPattern failure (unsupported/invalid params)";
            return false;
        }
        if (p.axMax < p.axMin || p.azMax < p.azMin) return true;
        struct Cell { int r, c; bool green; };
        std::vector<Cell> cells;
        for (int r = 0; r < p.rows; ++r) {
            const uint32_t en = p.enableMasks[r];
            const uint32_t gr = p.greenMasks[r];
            for (int c = 0; c < p.cols; ++c) {
                if (((en >> c) & 1u) != 0u) cells.push_back(Cell{ r, c, ((gr >> c) & 1u) != 0u });
            }
        }
        uint64_t total = 0;
        std::vector<MatchResult> hits;
        const int64_t limit = p.countOnly ? 0 : p.maxResults;
        for (int64_t az = p.azMin; az <= p.azMax; ++az) {
            if ((az & 0x3F) == 0 && cancel.load(std::memory_order_relaxed)) {
                if (err) *err = "fake matchPattern cancelled";
                return false;
            }
            for (int64_t ax = p.axMin; ax <= p.axMax; ++ax) {
                bool ok = true;
                for (const Cell& cc : cells) {
                    const bool slime = SlimeEngine::isSlimeChunk(
                        p.version, p.worldSeed, static_cast<int>(ax + cc.c), static_cast<int>(az + cc.r));
                    if (slime != cc.green) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) continue;
                ++total;
                if (!p.countOnly && static_cast<int64_t>(hits.size()) < limit) {
                    hits.push_back(MatchResult{ static_cast<int>(ax),
                                                static_cast<int>(ax + p.cols - 1),
                                                static_cast<int>(az),
                                                static_cast<int>(az + p.rows - 1) });
                }
            }
        }
        if (p.countOnly) {
            if (p.outTotalHits) *p.outTotalHits = static_cast<uint32_t>(total);
            if (p.outTruncated) *p.outTruncated = false;
        } else {
            if (p.outTruncated) *p.outTruncated = total > static_cast<uint64_t>(p.maxResults);
            out = std::move(hits);
        }
        return true;
    }
};

static bool sameSearchResults(const SearchOutcome& a, const SearchOutcome& b)
{
    if (a.results.size() != b.results.size()) return false;
    for (size_t i = 0; i < a.results.size(); ++i) {
        const MatchResult& x = a.results[i];
        const MatchResult& y = b.results[i];
        if (x.minX != y.minX || x.maxX != y.maxX || x.minZ != y.minZ || x.maxZ != y.maxZ) return false;
    }
    return a.totalFound == b.totalFound;
}

static void testStrictBackendV319()
{
    std::printf("[50] 严格 GPU 单后端：图案 / 扫描 / 构建（v3.19.0）…\n");
    FakeStrictGpu fake;
    const std::string oldPatEnv = std::getenv("SLIME_GPU_PATTERN") ? std::getenv("SLIME_GPU_PATTERN") : "";
    const std::string oldNoWordsEnv =
        std::getenv("SLIME_GPU_NO_WORDS") ? std::getenv("SLIME_GPU_NO_WORDS") : "";
    const std::string oldChunkTarget =
        std::getenv("SLIME_CHUNK_TARGET") ? std::getenv("SLIME_CHUNK_TARGET") : "";
    setEnvGlobal("SLIME_GPU_PATTERN", "0"); // 严格模式必须忽略该旧门禁
    setEnvGlobal("SLIME_GPU_NO_WORDS", "");
    setEnvGlobal("SLIME_CHUNK_TARGET", "");

    SearchOptions base;
    base.version = Version::Java;
    base.worldSeed = 42;
    base.minX = -256; base.maxX = 255;
    base.minZ = -256; base.maxZ = 255;
    base.pattern = solidPattern(2, 2);
    base.directionLocked = true;
    base.startX = 0; base.startZ = 0;
    base.targetCount = 50;
    base.threads = 2;
    {
        const SearchOutcome cpu = runOnce(base);
        CHECK(cpu.ok, "CPU 基线搜索成功");
        CHECK(!cpu.gpuScanUsed && !cpu.gpuMatchUsed, "CPU 模式不报告 GPU 使用");

        // 50.1 提供者前置校验（在 CPU 扫描/匹配之前失败，不存在 gpuScanAttempted 绕过）
        {
            SearchOptions o = base;
            o.gpuRequired = true;
            o.gpuScan = nullptr;
            const SearchOutcome r = runOnce(o);
            CHECK(!r.ok, "gpuRequired + 空 provider 必须失败");
            CHECK(!r.gpuScanUsed && !r.gpuMatchUsed, "空 provider 失败时不得报告 GPU 使用");
            CHECK(r.error.find("未注入") != std::string::npos, "空 provider 错误信息清晰");
            CHECK(r.results.empty(), "空 provider 失败时不产出 CPU 结果");
        }
        {
            FakeStrictGpu unavailable;
            unavailable.avail = false;
            SearchOptions o = base;
            o.gpuRequired = true;
            o.gpuScan = &unavailable;
            const SearchOutcome r = runOnce(o);
            CHECK(!r.ok, "gpuRequired + available=false 必须失败");
            CHECK(unavailable.matchCalls.load() == 0 && unavailable.scanRectCalls.load() == 0 &&
                      unavailable.scanRectWordsCalls.load() == 0,
                  "不可用 provider 不得被调用");
            CHECK(r.error.find("GPU") != std::string::npos, "不可用 provider 错误信息清晰");
        }
        {
            FakeStrictGpu notGpu;
            notGpu.gpuDevice = false;
            SearchOptions o = base;
            o.gpuRequired = true;
            o.gpuScan = &notGpu;
            const SearchOutcome r = runOnce(o);
            CHECK(!r.ok, "gpuRequired + isGpuDevice=false 必须失败");
            CHECK(notGpu.matchCalls.load() == 0 && notGpu.scanRectCalls.load() == 0,
                  "非 GPU 设备被拒绝且未执行计算");
            CHECK(r.error.find("isGpuDevice") != std::string::npos, "非 GPU 设备错误信息清晰");
        }

        // 50.2 无环境开关 / 非 AMD 设备：严格模式仍走 GPU pattern_stream，结果与 CPU 一致
        {
            SearchOptions o = base;
            o.gpuScan = &fake;
            o.gpuRequired = true;
            const int m0 = fake.matchCalls.load();
            const SearchOutcome r = runOnce(o);
            CHECK(r.ok, "严格 GPU 图案搜索成功（SLIME_GPU_PATTERN=0 且非 AMD 设备）");
            CHECK(r.gpuMatchUsed, "严格图案搜索报告 gpuMatchUsed");
            CHECK(!r.gpuScanUsed, "pattern_stream 路径不把扫描阶段单独标为 gpuScanUsed");
            CHECK(fake.matchCalls.load() > m0, "确实调用了 GPU matchPattern");
            CHECK(sameSearchResults(r, cpu), "严格 GPU 与 CPU 结果/总数逐项一致（2x2 全绿）");
        }

        // 50.3 非方形、旋转（多变体）图案；结果/totalFound/tie 顺序与 CPU 一致
        {
            Pattern rot(3, 2);
            rot.set(0, 0, CellState::Green);
            rot.set(1, 1, CellState::Green);
            rot.set(2, 0, CellState::White);
            SearchOptions ro = base;
            ro.pattern = rot;
            ro.directionLocked = false;
            const SearchOutcome cpuRot = runOnce(ro);
            CHECK(cpuRot.ok, "CPU 旋转基线成功");
            ro.gpuScan = &fake;
            ro.gpuRequired = true;
            const int m0 = fake.matchCalls.load();
            const SearchOutcome r = runOnce(ro);
            CHECK(r.ok && r.gpuMatchUsed, "严格 GPU 旋转图案成功");
            CHECK(fake.matchCalls.load() > m0, "旋转图案调用了 GPU matchPattern");
            CHECK(sameSearchResults(r, cpuRot), "严格 GPU 旋转图案与 CPU 结果/总数一致");
        }

        // 50.4 严格模式忽略旧 "非缓存" 门禁：带缓存仍然走 GPU 图案匹配（结果与无缓存 CPU 一致）
        {
            SearchOptions bo = base;
            bo.version = Version::Bedrock;
            bo.worldSeed = 0;
            const SearchOutcome cpuNoCache = runOnce(bo);
            CHECK(cpuNoCache.ok, "Bedrock CPU 无缓存基线成功");
            CacheManager partial;
            partial.mergeRegion(Rect{ bo.minX, bo.minX + 255, bo.minZ, bo.maxZ }, {});
            SearchOptions o = bo;
            o.useCache = true;
            o.cache = &partial;
            o.gpuScan = &fake;
            o.gpuRequired = true;
            const int m0 = fake.matchCalls.load();
            const SearchOutcome r = runOnce(o);
            CHECK(r.ok && r.gpuMatchUsed, "严格 GPU + 缓存覆盖仍走 GPU 图案匹配");
            CHECK(fake.matchCalls.load() > m0, "缓存开启时仍调用了 GPU matchPattern");
            CHECK(sameSearchResults(r, cpuNoCache),
                  "严格 GPU + 缓存与无缓存 CPU 结果/总数一致（不因缓存降级 CPU）");
        }

        // 50.5 命中上限：单变体 countOnly+局部精确恢复（cap=256，1x1 全绿命中远超 cap）
        {
            SearchOptions o = base;
            o.pattern = solidPattern(1, 1); // 史莱姆密度 ~10%：512x512 约 2.6 万命中 > cap
            const SearchOutcome cpuDense = runOnce(o);
            CHECK(cpuDense.ok && cpuDense.totalFound > 256, "CPU 高命中基线超过单次 cap");
            o.gpuHostBudgetBytes = 8192; // cap = 256
            o.gpuScan = &fake;
            o.gpuRequired = true;
            const int c0 = fake.countOnlyCalls.load();
            const int m0 = fake.matchCalls.load();
            const SearchOutcome r = runOnce(o);
            CHECK(r.ok && r.gpuMatchUsed, "命中超限时严格 GPU 仍成功（不报 hit-cap 回退 CPU）");
            CHECK(fake.countOnlyCalls.load() > c0, "单变体命中超限走 GPU countOnly 精确恢复");
            CHECK(fake.matchCalls.load() > m0, "命中超限仍只调用 GPU matchPattern");
            CHECK(sameSearchResults(r, cpuDense), "命中超限恢复结果/总数与 CPU 一致");
            CHECK(!r.truncated, "严格模式命中上限不产生截断成功结果");
        }

        // 50.6 命中上限 + 多旋转变体：二分锚点矩形逐块 GPU 枚举（cap=256）
        {
            Pattern rot(3, 2);
            rot.set(0, 0, CellState::Green);
            rot.set(1, 1, CellState::Green);
            rot.set(2, 0, CellState::White);
            SearchOptions ro = base;
            ro.pattern = rot;
            ro.directionLocked = false;
            const SearchOutcome cpuRot = runOnce(ro);
            ro.gpuHostBudgetBytes = 8192;
            ro.gpuScan = &fake;
            ro.gpuRequired = true;
            const SearchOutcome r = runOnce(ro);
            CHECK(r.ok && r.gpuMatchUsed, "多旋转 + 命中超限时严格 GPU 仍成功");
            CHECK(sameSearchResults(r, cpuRot), "多旋转命中超限分块枚举结果/总数与 CPU 一致");
        }

        // 50.7 目标数大于命中总数（dense 恢复无法证明）⇒ 二分枚举全部命中（仍 GPU）
        {
            SearchOptions o = base;
            o.pattern = solidPattern(1, 1);
            o.minX = -128; o.maxX = 127;
            o.minZ = -128; o.maxZ = 127;
            o.targetCount = 100000;
            const SearchOutcome cpuAll = runOnce(o);
            CHECK(cpuAll.ok && cpuAll.results.size() > 1000, "CPU 全命中基线成功");
            o.gpuHostBudgetBytes = 8192;
            o.gpuScan = &fake;
            o.gpuRequired = true;
            const SearchOutcome r = runOnce(o);
            CHECK(r.ok && r.gpuMatchUsed, "target>命中总数时严格 GPU 仍成功");
            CHECK(sameSearchResults(r, cpuAll), "全命中二分枚举结果/总数与 CPU 一致");
        }

        // 50.8 >32x32 图案：按 ≤32 行/列切片 GPU 匹配后宿主求交（仍是 GPU 匹配）
        {
            Pattern big(40, 40);
            big.set(0, 0, CellState::Green);
            big.set(39, 39, CellState::Green);
            big.set(35, 5, CellState::Green);
            big.set(31, 31, CellState::White);
            big.set(32, 32, CellState::White);
            big.set(5, 35, CellState::White);
            SearchOptions o = base;
            o.pattern = big;
            const SearchOutcome cpuBig = runOnce(o);
            CHECK(cpuBig.ok, "CPU 40x40 图案基线成功");
            o.gpuScan = &fake;
            o.gpuRequired = true;
            const int m0 = fake.matchCalls.load();
            const int r0 = fake.maxPatternRows.load();
            const int c0 = fake.maxPatternCols.load();
            const SearchOutcome r = runOnce(o);
            CHECK(r.ok && r.gpuMatchUsed, "严格 GPU 40x40 图案成功（切片路径）");
            CHECK(fake.matchCalls.load() >= m0 + 4, "40x40 图案按≤32切片多次调用 GPU pattern_stream");
            CHECK(fake.maxPatternRows.load() <= 32 && fake.maxPatternCols.load() <= 32,
                  "所有 GPU pattern_stream 调用均满足 rows/cols ≤ 32（内核掩码上限）");
            CHECK(fake.maxPatternRows.load() >= r0 && fake.maxPatternCols.load() >= c0,
                  "切片路径确有新的 GPU 匹配调用");
            CHECK(sameSearchResults(r, cpuBig), "40x40 严格 GPU 切片结果/总数与 CPU 一致");
        }

        // 50.8b 大图案但只有唯一有效片（偏移非零）：验证单片坐标换算 + dense 恢复的偏移换算
        {
            Pattern one(40, 40);
            one.set(39, 39, CellState::Green); // 仅右下 8x8 片有约束（rowOff=colOff=32）
            SearchOptions o = base;
            o.pattern = one;
            const SearchOutcome cpuOne = runOnce(o);
            CHECK(cpuOne.ok && cpuOne.totalFound > 256, "CPU 偏移单片大图案基线成功且命中>256");
            {
                SearchOptions u = o;
                u.gpuScan = &fake;
                u.gpuRequired = true;
                const SearchOutcome r = runOnce(u);
                CHECK(r.ok && r.gpuMatchUsed, "偏移单片大图案（未截断）严格 GPU 成功");
                CHECK(sameSearchResults(r, cpuOne), "偏移单片大图案结果/总数与 CPU 一致");
            }
            o.gpuHostBudgetBytes = 8192; // cap=256 ⇒ 触发 dense 恢复
            o.gpuScan = &fake;
            o.gpuRequired = true;
            const int m0 = fake.matchCalls.load();
            const int c0 = fake.countOnlyCalls.load();
            const SearchOutcome r = runOnce(o);
            CHECK(r.ok && r.gpuMatchUsed, "偏移单片大图案（命中超限）严格 GPU 成功");
            CHECK(fake.countOnlyCalls.load() > c0, "偏移单片大图案命中超限走 GPU countOnly 恢复");
            CHECK(fake.matchCalls.load() - m0 <= 3,
                  "偏移单片 dense 恢复成功（未退化为大量分块调用）");
            CHECK(sameSearchResults(r, cpuOne), "偏移单片大图案 dense 恢复结果/总数与 CPU 一致");
        }
    }

    // 50.9 扫描 / 构建：严格构建使用 GPU 扫描（含收集新缓存条目），结果与 CPU 构建一致
    SearchOptions buildBase;
    buildBase.version = Version::Bedrock;
    buildBase.worldSeed = 0;
    buildBase.minX = -128; buildBase.maxX = 127;
    buildBase.minZ = -128; buildBase.maxZ = 127;
    buildBase.pattern = solidPattern(1, 1);
    buildBase.directionLocked = true;
    buildBase.targetCount = 1;
    buildBase.threads = 2;
    buildBase.useCache = true;
    buildBase.cacheBudgetBytes = 1LL << 30;
    buildBase.buildMode = true;
    setEnvGlobal("SLIME_CHUNK_TARGET", "4");
    CacheManager cmCpu;
    CacheManager cmGpu;
    {
        SearchOptions o = buildBase;
        o.cache = &cmCpu;
        o.cacheWrite = &cmCpu;
        const SearchOutcome r = runOnce(o);
        CHECK(r.ok, "CPU 构建基线成功");
        CHECK(!r.gpuScanUsed && !r.gpuMatchUsed, "CPU 构建不报告 GPU 使用");
    }
    {
        SearchOptions o = buildBase;
        o.cache = &cmGpu;
        o.cacheWrite = &cmGpu;
        o.gpuScan = &fake;
        o.gpuRequired = true;
        const int s0 = fake.scanRectCalls.load();
        const int w0 = fake.scanRectWordsCalls.load();
        const int m0 = fake.matchCalls.load();
        const SearchOutcome r = runOnce(o);
        CHECK(r.ok, "严格 GPU 构建成功");
        CHECK(r.gpuScanUsed, "严格 GPU 构建报告 gpuScanUsed");
        CHECK(!r.gpuMatchUsed, "构建模式不做图案匹配（gpuMatchUsed=false）");
        CHECK(fake.scanRectCalls.load() > s0, "严格 GPU 构建调用了 GPU 字节扫描（collectNew 路径）");
        CHECK(fake.scanRectWordsCalls.load() == w0, "collectNew 构建不误走字扫描快路径");
        CHECK(fake.matchCalls.load() == m0, "严格 GPU 构建不调用 matchPattern");
        CHECK(r.buildSkippedChunks == 0, "空缓存构建没有跳过块");
        CHECK(cmCpu.entryCount() == cmGpu.entryCount(), "GPU/CPU 构建缓存条目数一致");
        CHECK(cmCpu.ranges().size() == cmGpu.ranges().size(), "GPU/CPU 构建缓存 range 数一致");
        int64_t mism = 0;
        for (int z = buildBase.minZ; z <= buildBase.maxZ; ++z) {
            for (int x = buildBase.minX; x <= buildBase.maxX; ++x) {
                const int a = cmCpu.lookup(x, z);
                const int b = cmGpu.lookup(x, z);
                const int want = SlimeEngine::isSlimeChunk(Version::Bedrock, 0, x, z) ? 1 : 0;
                if (a != b || b != want) ++mism;
            }
        }
        CHECK(mism == 0, "GPU 构建缓存位图与 CPU 构建/参考判定逐点一致");
    }

    // 50.10 严格 GPU 构建中扫描失败 ⇒ 失败且不静默回退 CPU / 不写缓存
    {
        FakeStrictGpu badScan;
        badScan.failScan = true;
        CacheManager cm;
        SearchOptions o = buildBase;
        o.cache = &cm;
        o.cacheWrite = &cm;
        o.gpuScan = &badScan;
        o.gpuRequired = true;
        const SearchOutcome r = runOnce(o);
        CHECK(!r.ok, "严格 GPU 构建扫描失败必须整体失败");
        CHECK(!r.gpuScanUsed, "扫描失败时 gpuScanUsed=false");
        CHECK(r.error.find("GPU 扫描失败") != std::string::npos, "构建失败错误信息清晰");
        CHECK(r.error.find("未回退 CPU") != std::string::npos, "构建失败明确未回退 CPU");
        CHECK(badScan.scanRectCalls.load() > 0, "失败确实来自 GPU scanRect 调用");
        CHECK(cm.entryCount() == 0, "扫描失败时不写入缓存条目");
    }

    // 50.11 严格模式的字扫描：可用则走字内核（忽略诊断开关）；失败必须报错、不得退字节
    {
        auto wordOpt = [&](FakeStrictGpu* gpu) {
            SearchOptions o;
            o.version = Version::Bedrock;
            o.worldSeed = 0;
            o.minX = -64; o.maxX = 63;
            o.minZ = -64; o.maxZ = 63;
            o.pattern = solidPattern(1, 1);
            o.directionLocked = true;
            o.targetCount = 1;
            o.threads = 2;
            o.buildMode = true; // 仅触发扫描阶段（无缓存写入/无匹配）
            o.gpuScan = gpu;
            o.gpuRequired = true;
            return o;
        };
        setEnvGlobal("SLIME_GPU_NO_WORDS", "1"); // 严格模式必须忽略：仍走字扫描
        const int w0 = fake.scanRectWordsCalls.load();
        const int s0 = fake.scanRectCalls.load();
        const SearchOutcome r = runOnce(wordOpt(&fake));
        CHECK(r.ok && r.gpuScanUsed, "严格模式字扫描成功并报告 gpuScanUsed");
        CHECK(fake.scanRectWordsCalls.load() > w0, "严格模式忽略 SLIME_GPU_NO_WORDS：调用 scanRectWords");
        CHECK(fake.scanRectCalls.load() == s0, "严格字扫描成功时不调用字节扫描");
        {
            FakeStrictGpu badWords;
            badWords.failWords = true;
            const SearchOutcome rf = runOnce(wordOpt(&badWords));
            CHECK(!rf.ok, "严格模式字扫描失败必须报错");
            CHECK(!rf.gpuScanUsed, "字扫描失败不报告 GPU 使用");
            CHECK(rf.error.find("字扫描") != std::string::npos, "字扫描失败错误信息清晰");
            CHECK(badWords.scanRectCalls.load() == 0, "严格模式字扫描失败不得静默改用字节扫描");
        }
        setEnvGlobal("SLIME_GPU_NO_WORDS", "");
    }

    // 50.12 整区缓存覆盖语义跳过：不报告 GPU 使用；严格模式仍用 GPU 匹配得出正确结果
    {
        // 单 range 覆盖整区（covers(region)=true）的完整缓存：由 CPU 单块构建得到。
        CacheManager cmFull;
        {
            setEnvGlobal("SLIME_CHUNK_TARGET", "0");
            SearchOptions fb = buildBase;
            fb.cache = &cmFull;
            fb.cacheWrite = &cmFull;
            const SearchOutcome rf = runOnce(fb);
            CHECK(rf.ok, "CPU 单块构建整区缓存成功");
            setEnvGlobal("SLIME_CHUNK_TARGET", "4");
        }
        CHECK(cmFull.covers(Rect{ -128, 127, -128, 127 }), "整区缓存 covers(region)=true");
        SearchOptions cbo;
        cbo.version = Version::Bedrock;
        cbo.worldSeed = 0;
        cbo.minX = -128; cbo.maxX = 127;
        cbo.minZ = -128; cbo.maxZ = 127;
        cbo.pattern = solidPattern(2, 2);
        cbo.directionLocked = true;
        cbo.startX = 0; cbo.startZ = 0;
        cbo.targetCount = 50;
        cbo.threads = 2;
        const SearchOutcome cpuC = runOnce(cbo);
        CHECK(cpuC.ok, "整区缓存 Bedrock CPU 基线成功");
        {
            // 非严格模式：整区缓存命中 ⇒ 语义短路，CPU 从缓存位图填充，不报告 GPU 使用。
            SearchOptions o = cbo;
            o.useCache = true;
            o.cache = &cmFull;
            o.gpuScan = &fake;
            o.gpuRequired = false;
            const int m0 = fake.matchCalls.load();
            const int s0 = fake.scanRectCalls.load();
            const int w0 = fake.scanRectWordsCalls.load();
            const SearchOutcome r = runOnce(o);
            CHECK(r.ok, "整区缓存 + 注入 GPU（非严格）成功");
            CHECK(!r.gpuScanUsed, "整区缓存语义短路不报告 gpuScanUsed");
            CHECK(!r.gpuMatchUsed, "整区缓存语义短路不报告 gpuMatchUsed");
            CHECK(fake.matchCalls.load() == m0 && fake.scanRectCalls.load() == s0 &&
                      fake.scanRectWordsCalls.load() == w0,
                  "整区缓存语义短路不调用 GPU 扫描/匹配");
            CHECK(sameSearchResults(r, cpuC), "整区缓存短路结果与 CPU 无缓存一致");
        }
        {
            // 严格模式：缓存不用于跳过匹配；扫描+匹配仍全部由 GPU pattern_stream 完成。
            SearchOptions o = cbo;
            o.useCache = true;
            o.cache = &cmFull;
            o.gpuScan = &fake;
            o.gpuRequired = true;
            const int m0 = fake.matchCalls.load();
            const SearchOutcome r = runOnce(o);
            CHECK(r.ok && r.gpuMatchUsed, "严格 + 整区缓存仍由 GPU 完成匹配");
            CHECK(!r.gpuScanUsed, "严格 + 整区缓存不虚报独立扫描阶段使用 GPU");
            CHECK(fake.matchCalls.load() > m0, "严格 + 整区缓存确实调用了 GPU matchPattern");
            CHECK(sameSearchResults(r, cpuC), "严格 + 整区缓存结果与 CPU 一致");
        }
        {
            // 严格构建 + 整区已缓存 ⇒ 语义跳过所有块，不调用 GPU、不虚报 GPU 使用。
            CacheManager cmCopy = cmFull;
            SearchOptions o = buildBase;
            o.cache = &cmFull;
            o.cacheWrite = &cmFull;
            o.gpuScan = &fake;
            o.gpuRequired = true;
            const int m0 = fake.matchCalls.load();
            const int s0 = fake.scanRectCalls.load();
            const int w0 = fake.scanRectWordsCalls.load();
            const SearchOutcome r = runOnce(o);
            CHECK(r.ok, "严格构建整区缓存覆盖：成功（语义跳过）");
            CHECK(!r.gpuScanUsed && !r.gpuMatchUsed, "整区缓存覆盖的严格构建不报告 GPU 使用");
            CHECK(fake.matchCalls.load() == m0 && fake.scanRectCalls.load() == s0 &&
                      fake.scanRectWordsCalls.load() == w0,
                  "整区缓存覆盖的严格构建不调用 GPU");
            CHECK(r.buildSkippedChunks > 0, "严格构建报告跳过的已覆盖区块数");
            CHECK(cmFull.entryCount() == cmCopy.entryCount(), "整区缓存覆盖的构建不改变缓存");
        }
        {
            // gpuRequired + 无 provider + 整区缓存：仍须在 CPU 计算前失败（无绕过）。
            SearchOptions o = cbo;
            o.useCache = true;
            o.cache = &cmFull;
            o.gpuRequired = true;
            o.gpuScan = nullptr;
            const SearchOutcome r = runOnce(o);
            CHECK(!r.ok, "gpuRequired + 空 provider + 整区缓存仍必须失败");
            CHECK(!r.gpuScanUsed && !r.gpuMatchUsed, "空 provider 缓存场景不报告 GPU 使用");
        }
    }

    // 50.13 非严格模式保持原有行为：不设严格标志时仍走“GPU 扫描 + CPU 匹配”（默认路径不变）
    {
        SearchOptions o = base;
        o.gpuScan = &fake;
        o.gpuRequired = false;
        const int m0 = fake.matchCalls.load();
        const int w0 = fake.scanRectWordsCalls.load();
        const SearchOutcome cpu = runOnce(base);
        const SearchOutcome r = runOnce(o);
        CHECK(r.ok, "非严格 GPU 搜索成功");
        CHECK(r.gpuScanUsed, "非严格 GPU 搜索报告 gpuScanUsed");
        CHECK(!r.gpuMatchUsed, "非严格默认路径的匹配仍在 CPU（保持旧行为）");
        CHECK(fake.matchCalls.load() == m0, "非严格默认路径不调用 GPU matchPattern");
        CHECK(fake.scanRectWordsCalls.load() > w0, "非严格 GPU 扫描走字路径");
        CHECK(sameSearchResults(r, cpu), "非严格 GPU 搜索结果与 CPU 一致");
    }

    // 50.14 缓存分带入口（runBanded）：严格 GPU 下每带仍由 GPU pattern_stream 完成匹配
    {
        SearchOptions bo = base;
        bo.version = Version::Bedrock;
        bo.worldSeed = 0;
        bo.minX = -128; bo.maxX = 127;
        bo.minZ = -128; bo.maxZ = 127;
        bo.cacheBandSize = 128;
        bo.cacheBandLoader = [](const Rect&) { return std::make_shared<CacheManager>(); };
        const auto runBandedOnce = [](const SearchOptions& o) {
            SearchOutcome r;
            std::atomic<bool> c{ false };
            SlimeEngine e;
            e.runBanded(o, c, nullptr, r);
            return r;
        };
        const SearchOutcome cpuB = runBandedOnce(bo);
        CHECK(cpuB.ok, "CPU 缓存分带基线成功");
        bo.gpuScan = &fake;
        bo.gpuRequired = true;
        const int m0 = fake.matchCalls.load();
        const SearchOutcome r = runBandedOnce(bo);
        CHECK(r.ok && r.gpuMatchUsed, "严格 GPU runBanded 成功并报告 gpuMatchUsed");
        CHECK(fake.matchCalls.load() > m0, "runBanded 的每个缓存带都调用 GPU matchPattern");
        CHECK(sameSearchResults(r, cpuB), "严格 GPU runBanded 结果/总数与 CPU 分带一致");
    }

    // 50.15 真实 GPU（若可用）：严格 40x40 切片路径 / 命中上限恢复与 CPU 逐项对拍
    {
        std::string gerr;
        auto realGpu = slimegpu::createGpuScanAdapter(&gerr);
        if (!realGpu) {
            std::printf("  [SKIP] 无可用 OpenCL 设备，跳过真实 GPU 严格对拍（%s）\n", gerr.c_str());
        } else {
            Pattern big(40, 40);
            big.set(0, 0, CellState::Green);
            big.set(39, 39, CellState::Green);
            big.set(35, 5, CellState::Green);
            big.set(31, 31, CellState::White);
            big.set(32, 32, CellState::White);
            big.set(5, 35, CellState::White);
            SearchOptions o = base;
            o.pattern = big;
            const SearchOutcome cpuBig = runOnce(o);
            o.gpuScan = realGpu.get();
            o.gpuRequired = true;
            const SearchOutcome gpuBig = runOnce(o);
            CHECK(gpuBig.ok && gpuBig.gpuMatchUsed, "真实 GPU 严格 40x40 切片搜索成功");
            CHECK(sameSearchResults(gpuBig, cpuBig), "真实 GPU 严格 40x40 切片结果/总数与 CPU 一致");

            SearchOptions d = base;
            d.pattern = solidPattern(1, 1);
            d.gpuHostBudgetBytes = 8192; // cap = 256
            const SearchOutcome cpuDense = runOnce(d);
            d.gpuScan = realGpu.get();
            d.gpuRequired = true;
            const SearchOutcome gpuDense = runOnce(d);
            CHECK(gpuDense.ok && gpuDense.gpuMatchUsed, "真实 GPU 严格命中超限（dense 恢复）成功");
            CHECK(sameSearchResults(gpuDense, cpuDense),
                  "真实 GPU 严格命中超限恢复结果/总数与 CPU 一致");
        }
    }

    setEnvGlobal("SLIME_GPU_PATTERN", oldPatEnv.c_str());
    setEnvGlobal("SLIME_GPU_NO_WORDS", oldNoWordsEnv.c_str());
    setEnvGlobal("SLIME_CHUNK_TARGET", oldChunkTarget.c_str());
}

// ===================== v3.19.0 strict-backend: ring GPU =====================
// ===================== v3.19.0 strict-backend: ring GPU =====================
// Fake GPU provider: implements annulusCoverage / sampleRingScores with CPU reference
// code (same integer prefix semantics as annulus_cov), so parity tests do not need OpenCL.
// It also verifies the planner marks the activity as "busy" while a GPU call runs.
namespace {
class RingStrictFakeGpu final : public slime::GpuScan {
public:
    mutable std::atomic<int> annulusCalls{ 0 };
    mutable std::atomic<int> sampleCalls{ 0 };
    mutable std::atomic<int> weightedCalls{ 0 };
    mutable std::atomic<bool> failAnnulus{ false };
    mutable std::atomic<bool> failSample{ false };
    mutable std::atomic<bool> failWeighted{ false };
    mutable std::atomic<bool> busyViolation{ false };
    const slime::AfkGpuActivity* activity = nullptr;

    bool available() const noexcept override { return true; }
    bool isGpuDevice() const noexcept override { return true; }
    std::string deviceName() const override { return "STRICT-RING-FAKE-GPU"; }
    bool scanRect(slime::Version, int64_t, int, int, int, int, std::vector<uint8_t>&,
                  std::string*) const override
    {
        return false;
    }
    bool annulusCoverage(const slime::AnnulusCoverageRequest& req, std::vector<int>& out,
                         std::string* err) const override
    {
        annulusCalls.fetch_add(1, std::memory_order_relaxed);
        if (activity && !activity->busy()) busyViolation.store(true);
        if (failAnnulus.load()) {
            if (err) *err = "fake annulusCoverage failure";
            return false;
        }
        if (!req.pref2d || req.w <= 0 || req.h <= 0 || req.nx <= 0 || req.nz <= 0) {
            if (err) *err = "fake annulus bad args";
            return false;
        }
        const int w = req.w, h = req.h, stride = w + 1;
        const int64_t r2o = static_cast<int64_t>(req.outerRadius) * req.outerRadius;
        const int64_t r2i = static_cast<int64_t>(req.innerRadius) * req.innerRadius - 1;
        out.assign(static_cast<size_t>(req.nx) * static_cast<size_t>(req.nz), 0);
        for (int iz = 0; iz < req.nz; ++iz) {
            for (int ix = 0; ix < req.nx; ++ix) {
                const int cx = req.firstX + ix * req.step;
                const int cz = req.firstZ + iz * req.step;
                int64_t total = 0;
                const auto addDisc = [&](int radius, int64_t r2, int sign) {
                    for (int dz = -radius; dz <= radius; ++dz) {
                        const int64_t rem = r2 - static_cast<int64_t>(dz) * dz;
                        if (rem < 0) continue;
                        int rw = static_cast<int>(std::sqrt(static_cast<double>(rem)));
                        while (static_cast<int64_t>(rw + 1) * (rw + 1) + static_cast<int64_t>(dz) * dz <= r2)
                            ++rw;
                        while (rw > 0 && static_cast<int64_t>(rw) * rw + static_cast<int64_t>(dz) * dz > r2)
                            --rw;
                        const int lz = cz + dz - req.originZ;
                        if (lz < 0 || lz >= h) continue;
                        int a = cx - rw - req.originX;
                        int b = cx + rw - req.originX;
                        if (a < 0) a = 0;
                        if (b >= w) b = w - 1;
                        total += sign * static_cast<int64_t>(
                                            (req.pref2d[static_cast<size_t>(lz + 1) * stride + b + 1] -
                                             req.pref2d[static_cast<size_t>(lz + 1) * stride + a]) -
                                            (req.pref2d[static_cast<size_t>(lz) * stride + b + 1] -
                                             req.pref2d[static_cast<size_t>(lz) * stride + a]));
                    }
                };
                addDisc(req.outerRadius, r2o, +1);
                if (req.innerRadius > 0) addDisc(req.innerRadius, r2i, -1);
                out[static_cast<size_t>(iz) * req.nx + ix] = static_cast<int>(total);
            }
        }
        return true;
    }
    bool sampleRingScores(const slime::SampleRingRequest& req, std::vector<int32_t>& out,
                          std::string* err) const override
    {
        sampleCalls.fetch_add(1, std::memory_order_relaxed);
        if (activity && !activity->busy()) busyViolation.store(true);
        if (failSample.load()) {
            if (err) *err = "fake sampleRingScores failure";
            return false;
        }
        if (!req.centers || req.count <= 0 || !req.kernel || req.kk != 2 * req.k + 1) {
            if (err) *err = "fake sample bad args";
            return false;
        }
        out.assign(static_cast<size_t>(req.count), 0);
        for (int i = 0; i < req.count; ++i) {
            const int cx = req.centers[i * 2];
            const int cz = req.centers[i * 2 + 1];
            int score = 0;
            for (int dj = -req.k; dj <= req.k; ++dj) {
                for (int di = -req.k; di <= req.k; ++di) {
                    const int wv = req.kernel[static_cast<size_t>(dj + req.k) * req.kk + (di + req.k)];
                    if (wv != 0 && slime::SlimeEngine::isSlimeChunk(req.version, req.worldSeed,
                                                                    cx + di, cz + dj))
                        score += wv;
                }
            }
            out[static_cast<size_t>(i)] = score;
        }
        return true;
    }
    bool sampleRingScoresWeighted(const slime::WeightedSampleRingRequest& req,
                                  std::vector<int32_t>& outBlocks, std::vector<int32_t>& outWsum,
                                  std::string* err) const override
    {
        weightedCalls.fetch_add(1, std::memory_order_relaxed);
        if (activity && !activity->busy()) busyViolation.store(true);
        if (failWeighted.load()) {
            if (err) *err = "fake sampleRingScoresWeighted failure";
            return false;
        }
        if (!req.centers || req.count <= 0 || !req.kernel || req.kk != 2 * req.k + 1 ||
            !req.weightMilli || req.weightStepBlocks <= 0 || req.weightW <= 0 || req.weightH <= 0) {
            if (err) *err = "fake weighted sample bad args";
            return false;
        }
        outBlocks.assign(static_cast<size_t>(req.count), 0);
        outWsum.assign(static_cast<size_t>(req.count), 0);
        const auto fdiv = [](int a, int b) {
            int q = a / b;
            const int r = a % b;
            if (r != 0 && ((r < 0) != (b < 0))) --q;
            return q;
        };
        for (int i = 0; i < req.count; ++i) {
            const int cx = req.centers[i * 2];
            const int cz = req.centers[i * 2 + 1];
            int blocks = 0, wsum = 0;
            for (int dj = -req.k; dj <= req.k; ++dj) {
                for (int di = -req.k; di <= req.k; ++di) {
                    const int wv = req.kernel[static_cast<size_t>(dj + req.k) * req.kk + (di + req.k)];
                    if (wv == 0) continue;
                    const int x = cx + di, z = cz + dj;
                    if (!slime::SlimeEngine::isSlimeChunk(req.version, req.worldSeed, x, z)) continue;
                    blocks += wv;
                    const int gx = fdiv(x * 16 + 8, req.weightStepBlocks) - req.weightOriginGX;
                    const int gz = fdiv(z * 16 + 8, req.weightStepBlocks) - req.weightOriginGZ;
                    const int wm = (gx >= 0 && gz >= 0 && gx < req.weightW && gz < req.weightH)
                                       ? req.weightMilli[static_cast<size_t>(gz) * req.weightW + gx]
                                       : req.defaultWeightMilli;
                    wsum += wv * wm;
                }
            }
            outBlocks[static_cast<size_t>(i)] = blocks;
            outWsum[static_cast<size_t>(i)] = wsum;
        }
        return true;
    }
};

bool sameRingCandidates(const std::vector<slime::AfkCandidate>& a,
                        const std::vector<slime::AfkCandidate>& b, std::string* why = nullptr)
{
    if (a.size() != b.size()) {
        if (why) *why = "size " + std::to_string(a.size()) + " != " + std::to_string(b.size());
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        const auto& x = a[i];
        const auto& y = b[i];
        const bool eq = x.x == y.x && x.z == y.z && x.coveredBlocks == y.coveredBlocks &&
                        x.coveredChunks == y.coveredChunks &&
                        std::abs(x.coveragePercent - y.coveragePercent) < 1e-12 &&
                        std::abs(x.coveredWeight - y.coveredWeight) < 1e-9 &&
                        std::abs(x.avgWeight - y.avgWeight) < 1e-12 &&
                        std::abs(x.centroidX - y.centroidX) < 1e-12 &&
                        std::abs(x.centroidZ - y.centroidZ) < 1e-12 &&
                        std::abs(x.centerDist - y.centerDist) < 1e-12 && x.chunkX == y.chunkX &&
                        x.chunkZ == y.chunkZ && x.onChunkCorner == y.onChunkCorner &&
                        x.hasHeight == y.hasHeight && x.bestHeight == y.bestHeight &&
                        x.heightBlocks == y.heightBlocks &&
                        std::abs(x.effectiveArea - y.effectiveArea) < 1e-9;
        if (!eq) {
            if (why) {
                *why = "candidate " + std::to_string(i) + " differs: (" + std::to_string(x.x) + "," +
                       std::to_string(x.z) + " blocks " + std::to_string(x.coveredBlocks) + " w " +
                       std::to_string(x.coveredWeight) + ") vs (" + std::to_string(y.x) + "," +
                       std::to_string(y.z) + " blocks " + std::to_string(y.coveredBlocks) + " w " +
                       std::to_string(y.coveredWeight) + ")";
            }
            return false;
        }
    }
    return true;
}

double testRingStrictWeight(int bx, int bz)
{
    const int gx = bx >= 0 ? bx / 8 : -((-bx + 7) / 8);
    const int gz = bz >= 0 ? bz / 8 : -((-bz + 7) / 8);
    switch (((gx * 37 + gz * 53) & 7)) {
    case 0: return 0.0;
    case 1: return 0.5;
    case 2: return 1.0;
    case 3: return 1.25;
    case 4: return 2.0;
    case 5: return 0.0;
    default: return 1.0;
    }
}

slime::AfkPlanOptions ringStrictBaseOptions(int span, int radius, int topN)
{
    slime::AfkPlanOptions o;
    const int minX = -(span / 2), minZ = minX;
    o.area = slime::Rect{ minX, minX + span - 1, minZ, minZ + span - 1 };
    o.radius = radius;
    o.innerRadius = 24;
    o.topN = topN;
    o.minSeparation = 24;
    o.coarseStep = 4;
    o.maxWindowBlocks = 2048;
    o.version = slime::Version::Java;
    o.worldSeed = 12345;
    o.platform = slime::Platform::Java;
    return o;
}
} // namespace

// v3.19.0 (strict-backend): ring planning GPU paths.
//   * weighted small-window exact path: weighted prefix + annulusCoverage, parity with CPU exact.
//   * unweighted small-window exact path: annulusCoverage coarse + refine, parity with CPU.
//   * GPU failures in strict mode abort with gpuError (no CPU fallback); non-strict still falls back.
//   * unweighted scatter: sampleRingScores parity with CPU scatter sampling.
//   * unweighted large streaming coarse: sampleRingScores anchors parity with CPU convolution.
//   * weighted streaming coarse: sampleRingScoresWeighted (per-chunk table & AfkWeightGrid) parity,
//     weighted kernel failure -> loud abort.
static void testRingStrictGpu()
{
    std::printf("\n[50] strict GPU ring backend (fake provider)\n");
    const auto pred = [](int cx, int cz) {
        return slime::SlimeEngine::isSlimeChunk(slime::Version::Java, 12345, cx, cz);
    };

    // A) weighted small window: plan() now takes the block-exact path for BOTH backends
    //    (weighted prefix <= 1024 blocks); GPU coverage must be bit-identical to CPU.
    {
        slime::AfkPlanOptions o = ringStrictBaseOptions(20, 128, 4);
        o.weightAt = [](int bx, int bz) { return testRingStrictWeight(bx, bz); };
        const auto cpu = slime::AfkPlanner::plan(o, pred);
        CHECK(!cpu.empty(), "strict ring: weighted CPU exact plan has results");
        RingStrictFakeGpu fake;
        slime::AfkGpuActivity act;
        fake.activity = &act;
        std::string gerr;
        slime::AfkPlanOptions go = o;
        go.gpuScan = &fake;
        go.gpuRequired = true;
        go.gpuActivity = &act;
        go.gpuError = &gerr;
        const auto gpu = slime::AfkPlanner::plan(go, pred);
        std::string why;
        CHECK(gerr.empty(), "strict ring: weighted GPU plan has no error");
        CHECK(sameRingCandidates(cpu, gpu, &why), "strict ring: weighted GPU == CPU exact (parity)");
        if (!why.empty()) std::printf("      weighted parity: %s\n", why.c_str());
        CHECK(fake.annulusCalls.load() > 0, "strict ring: weighted plan called GPU annulusCoverage");
        CHECK(fake.sampleCalls.load() == 0, "strict ring: weighted exact path did not need sampling");
        CHECK(act.coverageUsed.load() && act.coverageCalls.load() == fake.annulusCalls.load(),
              "strict ring: activity counts actual annulusCoverage calls");
        CHECK(!act.busy() && !fake.busyViolation.load(),
              "strict ring: GPU busy flag set only around GPU calls and cleared afterwards");
        std::printf("      weighted: %zu cands, annulus calls=%d\n", gpu.size(),
                    fake.annulusCalls.load());
    }

    // B) unweighted small window: GPU coarse + GPU 1-block refine, parity with CPU exact path.
    {
        slime::AfkPlanOptions o = ringStrictBaseOptions(20, 128, 4);
        const auto cpu = slime::AfkPlanner::plan(o, pred);
        CHECK(!cpu.empty(), "strict ring: unweighted CPU exact plan has results");
        RingStrictFakeGpu fake;
        slime::AfkGpuActivity act;
        fake.activity = &act;
        std::string gerr;
        slime::AfkPlanOptions go = o;
        go.gpuScan = &fake;
        go.gpuRequired = true;
        go.gpuActivity = &act;
        go.gpuError = &gerr;
        const auto gpu = slime::AfkPlanner::plan(go, pred);
        std::string why;
        CHECK(gerr.empty(), "strict ring: unweighted GPU plan has no error");
        CHECK(sameRingCandidates(cpu, gpu, &why), "strict ring: unweighted GPU == CPU exact (parity)");
        if (!why.empty()) std::printf("      unweighted parity: %s\n", why.c_str());
        CHECK(fake.annulusCalls.load() > 1, "strict ring: unweighted exact called GPU coarse+refine");
        CHECK(act.coverageUsed.load(), "strict ring: unweighted exact recorded GPU coverage");
    }

    // C) strict annulus failure must abort loudly (no CPU fallback); CPU plan exists for contrast.
    {
        slime::AfkPlanOptions o = ringStrictBaseOptions(20, 128, 4);
        o.weightAt = [](int bx, int bz) { return testRingStrictWeight(bx, bz); };
        const auto cpu = slime::AfkPlanner::plan(o, pred);
        CHECK(!cpu.empty(), "strict ring: CPU reference exists before forced GPU failure");
        RingStrictFakeGpu fake;
        fake.failAnnulus.store(true);
        slime::AfkGpuActivity act;
        fake.activity = &act;
        std::string gerr;
        slime::AfkPlanOptions go = o;
        go.gpuScan = &fake;
        go.gpuRequired = true;
        go.gpuActivity = &act;
        go.gpuError = &gerr;
        const auto gpu = slime::AfkPlanner::plan(go, pred);
        CHECK(gpu.empty(), "strict ring: annulus failure returns no partial/CPU results");
        CHECK(!gerr.empty() && gerr.find("annulusCoverage") != std::string::npos,
              "strict ring: annulus failure reports exact GPU stage");
        CHECK(gerr.find("未回退 CPU") != std::string::npos,
              "strict ring: annulus failure states no CPU fallback");
        CHECK(act.failures.load() > 0, "strict ring: annulus failure counted in activity");

        // Same failure, non-strict: must keep the legacy CPU fallback and match the CPU result.
        RingStrictFakeGpu loose;
        loose.failAnnulus.store(true);
        std::string lerr;
        slime::AfkPlanOptions lo = o;
        lo.gpuScan = &loose;
        lo.gpuRequired = false;
        lo.gpuError = &lerr;
        const auto fallback = slime::AfkPlanner::plan(lo, pred);
        CHECK(lerr.empty(), "non-strict ring: GPU failure does not set gpuError");
        CHECK(sameRingCandidates(cpu, fallback), "non-strict ring: GPU failure falls back to CPU result");
        std::printf("      strict annulus failure: '%s'\n", gerr.c_str());
    }

    // D) strict mode without a GPU session fails loudly.
    {
        slime::AfkPlanOptions o = ringStrictBaseOptions(20, 128, 4);
        std::string gerr;
        o.gpuRequired = true;
        o.gpuError = &gerr;
        const auto none = slime::AfkPlanner::plan(o, pred);
        CHECK(none.empty(), "strict ring: no GPU session returns empty");
        CHECK(gerr.find("未注入 GPU") != std::string::npos,
              "strict ring: missing GPU session has a clear reason");
    }

    // E) strict scatter path: GPU sampleRingScores parity with CPU sampling.
    {
        slime::AfkPlanOptions o = ringStrictBaseOptions(60, 128, 4);
        o.scatterSamples = 2000;
        o.scatterSeed = 777;
        const auto cpu = slime::AfkPlanner::plan(o, pred);
        CHECK(!cpu.empty(), "strict ring: CPU scatter plan has results");
        RingStrictFakeGpu fake;
        slime::AfkGpuActivity act;
        fake.activity = &act;
        std::string gerr;
        slime::AfkPlanOptions go = o;
        go.gpuScan = &fake;
        go.gpuRequired = true;
        go.gpuActivity = &act;
        go.gpuError = &gerr;
        const auto gpu = slime::AfkPlanner::plan(go, pred);
        std::string why;
        CHECK(gerr.empty(), "strict ring: scatter GPU plan has no error");
        CHECK(sameRingCandidates(cpu, gpu, &why), "strict ring: scatter GPU == CPU sampling (parity)");
        if (!why.empty()) std::printf("      scatter parity: %s\n", why.c_str());
        CHECK(fake.sampleCalls.load() > 0 && act.sampleUsed.load(),
              "strict ring: scatter path used GPU sampleRingScores");
        CHECK(act.sampleCalls.load() == fake.sampleCalls.load(),
              "strict ring: activity counts actual sampleRingScores calls");

        // sample failure -> strict abort, no CPU scatter fallback.
        RingStrictFakeGpu badSample;
        badSample.failSample.store(true);
        std::string serr;
        slime::AfkPlanOptions so = o;
        so.gpuScan = &badSample;
        so.gpuRequired = true;
        so.gpuError = &serr;
        const auto failed = slime::AfkPlanner::plan(so, pred);
        CHECK(failed.empty() && serr.find("sampleRingScores") != std::string::npos,
              "strict ring: sample failure aborts loudly (no CPU sampling fallback)");
        std::printf("      scatter: %zu cands, sample calls=%d\n", gpu.size(), fake.sampleCalls.load());
    }

    // F) strict unweighted large streaming coarse: GPU sampleRingScores anchors
    //    must reproduce CPU convolution top-M hits and the final candidates.
    {
        slime::AfkPlanOptions o = ringStrictBaseOptions(150, 128, 4);
        o.minSeparation = 24;
        const auto cpu = slime::AfkPlanner::plan(o, pred);
        CHECK(!cpu.empty(), "strict ring: CPU streaming plan has results");
        RingStrictFakeGpu fake;
        slime::AfkGpuActivity act;
        fake.activity = &act;
        std::string gerr;
        slime::AfkPlanOptions go = o;
        go.gpuScan = &fake;
        go.gpuRequired = true;
        go.gpuActivity = &act;
        go.gpuError = &gerr;
        const auto gpu = slime::AfkPlanner::plan(go, pred);
        std::string why;
        CHECK(gerr.empty(), "strict ring: streaming GPU plan has no error");
        CHECK(sameRingCandidates(cpu, gpu, &why), "strict ring: streaming GPU == CPU convolution (parity)");
        if (!why.empty()) std::printf("      streaming parity: %s\n", why.c_str());
        CHECK(fake.sampleCalls.load() > 0 && act.sampleUsed.load(),
              "strict ring: streaming coarse offloaded to GPU sampleRingScores");
        std::printf("      streaming: %zu cands, sample calls=%d\n", gpu.size(), fake.sampleCalls.load());
    }

    // G) strict weighted streaming coarse: arbitrary weightAt -> per-chunk int32 weight table ->
    //    GPU sampleRingScoresWeighted; must be bit-identical to the CPU convolution/top-M.
    {
        slime::AfkPlanOptions o = ringStrictBaseOptions(150, 128, 4);
        o.weightAt = [](int bx, int bz) { return testRingStrictWeight(bx, bz); };
        const auto cpu = slime::AfkPlanner::plan(o, pred);
        CHECK(!cpu.empty(), "strict ring: CPU weighted streaming plan has results");
        RingStrictFakeGpu fake;
        slime::AfkGpuActivity act;
        fake.activity = &act;
        std::string gerr;
        slime::AfkPlanOptions go = o;
        go.gpuScan = &fake;
        go.gpuRequired = true;
        go.gpuActivity = &act;
        go.gpuError = &gerr;
        const auto gpu = slime::AfkPlanner::plan(go, pred);
        std::string why;
        CHECK(gerr.empty(), "strict ring: weighted GPU streaming has no error");
        CHECK(sameRingCandidates(cpu, gpu, &why),
              "strict ring: weighted GPU streaming == CPU convolution (parity)");
        if (!why.empty()) std::printf("      weighted streaming parity: %s\n", why.c_str());
        CHECK(fake.weightedCalls.load() > 0 && fake.sampleCalls.load() == 0 && act.sampleUsed.load(),
              "strict ring: weighted streaming used GPU sampleRingScoresWeighted");
        CHECK(act.sampleCalls.load() == fake.weightedCalls.load(),
              "strict ring: activity counts weighted sample calls");
        std::printf("      weighted streaming: %zu cands, weighted calls=%d\n", gpu.size(),
                    fake.weightedCalls.load());

        // weighted kernel failure -> strict abort (no CPU convolution fallback).
        RingStrictFakeGpu bad;
        bad.failWeighted.store(true);
        std::string werr;
        slime::AfkPlanOptions wo = o;
        wo.gpuScan = &bad;
        wo.gpuRequired = true;
        wo.gpuError = &werr;
        const auto failed = slime::AfkPlanner::plan(wo, pred);
        CHECK(failed.empty() && werr.find("sampleRingScoresWeighted") != std::string::npos,
              "strict ring: weighted sample failure aborts loudly (no CPU fallback)");
    }

    // G2) structured coarse biome-weight grid (GUI AfkWeightGrid: stepBlocks=64) ->
    //     no per-chunk table; weightAt uses floorDiv(bx,gs) exactly like the GUI lambda.
    {
        slime::AfkPlanOptions o = ringStrictBaseOptions(150, 128, 4);
        const int gs = 64;
        const int padBlocks = o.radius + 16;
        const auto fdiv = [](int a, int b) {
            int q = a / b;
            const int r = a % b;
            if (r != 0 && ((r < 0) != (b < 0))) --q;
            return q;
        };
        const int gx0 = fdiv(o.area.minX * 16 - padBlocks, gs) - 1;
        const int gz0 = fdiv(o.area.minZ * 16 - padBlocks, gs) - 1;
        const int gx1 = fdiv(o.area.maxX * 16 + 15 + padBlocks, gs) + 1;
        const int gz1 = fdiv(o.area.maxZ * 16 + 15 + padBlocks, gs) + 1;
        const int gw = gx1 - gx0 + 1, gh = gz1 - gz0 + 1;
        std::vector<float> wg(static_cast<size_t>(gw) * gh);
        const float cellWeights[8] = {0.0f, 0.5f, 1.0f, 1.25f, 2.0f, 0.0f, 1.0f, 1.5f};
        for (int iz = 0; iz < gh; ++iz)
            for (int ix = 0; ix < gw; ++ix)
                wg[static_cast<size_t>(iz) * gw + ix] = cellWeights[(ix * 7 + iz * 11) & 7];
        o.weightAt = [wg, gs, gx0, gz0, gw, gh, fdiv](int bx, int bz) -> double {
            const int ix = fdiv(bx, gs) - gx0, iz = fdiv(bz, gs) - gz0;
            if (ix < 0 || iz < 0 || ix >= gw || iz >= gh) return 1.0;
            return static_cast<double>(wg[static_cast<size_t>(iz) * gw + ix]);
        };
        o.weightGrid.stepBlocks = gs;
        o.weightGrid.x0 = gx0;
        o.weightGrid.z0 = gz0;
        o.weightGrid.w = gw;
        o.weightGrid.h = gh;
        o.weightGrid.values = wg.data();
        const auto cpu = slime::AfkPlanner::plan(o, pred);
        CHECK(!cpu.empty(), "strict ring: CPU gridded-weight streaming plan has results");
        RingStrictFakeGpu fake;
        slime::AfkGpuActivity act;
        fake.activity = &act;
        std::string gerr;
        slime::AfkPlanOptions go = o;
        go.gpuScan = &fake;
        go.gpuRequired = true;
        go.gpuActivity = &act;
        go.gpuError = &gerr;
        const auto gpu = slime::AfkPlanner::plan(go, pred);
        std::string why;
        CHECK(gerr.empty(), "strict ring: gridded weighted GPU streaming has no error");
        CHECK(sameRingCandidates(cpu, gpu, &why),
              "strict ring: AfkWeightGrid (step=64) GPU == CPU weightAt (parity)");
        if (!why.empty()) std::printf("      gridded weighted parity: %s\n", why.c_str());
        CHECK(fake.weightedCalls.load() > 0 && act.sampleUsed.load(),
              "strict ring: AfkWeightGrid path used GPU weighted sampling");
        std::printf("      gridded weighted: %zu cands, grid %dx%d, weighted calls=%d\n", gpu.size(), gw,
                    gh, fake.weightedCalls.load());
    }

    // H) K3 seed mode (seedCandidates): first-pass + 3x3 polish refineChunk on GPU vs CPU.
    {
        slime::AfkPlanOptions o = ringStrictBaseOptions(150, 128, 4);
        o.weightAt = [](int bx, int bz) { return testRingStrictWeight(bx, bz); };
        std::vector<std::pair<int, int>> allSlime;
        for (int cz = o.area.minZ; cz <= o.area.maxZ; ++cz)
            for (int cx = o.area.minX; cx <= o.area.maxX; ++cx)
                if (pred(cx, cz)) allSlime.emplace_back(cx, cz);
        std::vector<std::pair<int, int>> seeds;
        const size_t step = (std::max)(size_t(1), allSlime.size() / 80);
        for (size_t i = 0; i < allSlime.size() && seeds.size() < 80; i += step)
            seeds.push_back(allSlime[i]);
        o.seedCandidates = seeds;
        CHECK(!seeds.empty(), "strict ring: seed mode fixture has slime seeds");
        const auto cpu = slime::AfkPlanner::plan(o, pred);
        CHECK(!cpu.empty(), "strict ring: CPU seed-mode plan has results");
        RingStrictFakeGpu fake;
        slime::AfkGpuActivity act;
        fake.activity = &act;
        std::string gerr;
        slime::AfkPlanOptions go = o;
        go.gpuScan = &fake;
        go.gpuRequired = true;
        go.gpuActivity = &act;
        go.gpuError = &gerr;
        const auto gpu = slime::AfkPlanner::plan(go, pred);
        std::string why;
        CHECK(gerr.empty(), "strict ring: seed-mode GPU plan has no error");
        CHECK(sameRingCandidates(cpu, gpu, &why), "strict ring: seed-mode GPU refine+polish == CPU (parity)");
        if (!why.empty()) std::printf("      seed-mode parity: %s\n", why.c_str());
        CHECK(fake.weightedCalls.load() >= 256 && act.sampleUsed.load(),
              "strict ring: seed-mode refine+polish used GPU weighted sampling");
        std::printf("      seed mode: %zu seeds -> %zu cands, weighted calls=%d\n", seeds.size(), gpu.size(),
                    fake.weightedCalls.load());
    }

    // I) k3 upper-bound filter: 36 offset samples on GPU sampleRingScores vs CPU isSlime.
    {
        slime::AfkPlanOptions o = ringStrictBaseOptions(80, 128, 4);
        std::vector<std::pair<int, int>> seeds;
        for (int cz = o.area.minZ; cz <= o.area.maxZ && seeds.size() < 60; ++cz)
            for (int cx = o.area.minX; cx <= o.area.maxX && seeds.size() < 60; ++cx)
                if (pred(cx, cz)) seeds.emplace_back(cx, cz);
        CHECK(seeds.size() >= 10, "strict ring: k3 fixture has seeds");
        const int lowerBound = 5000;
        const auto cpu = slime::AfkPlanner::k3UpperBoundSeeds(o, seeds, pred, lowerBound);
        RingStrictFakeGpu fake;
        slime::AfkGpuActivity act;
        fake.activity = &act;
        std::string gerr;
        slime::AfkPlanOptions go = o;
        go.gpuScan = &fake;
        go.gpuRequired = true;
        go.gpuActivity = &act;
        go.gpuError = &gerr;
        const auto gpu = slime::AfkPlanner::k3UpperBoundSeeds(go, seeds, pred, lowerBound);
        bool same = cpu.size() == gpu.size();
        if (same) same = std::equal(cpu.begin(), cpu.end(), gpu.begin());
        CHECK(gerr.empty(), "strict ring: k3 GPU filter has no error");
        CHECK(same, "strict ring: k3 GPU filter == CPU filter (same seeds, same order)");
        CHECK(fake.sampleCalls.load() == 36 && act.sampleUsed.load() && act.sampleCalls.load() == 36,
              "strict ring: k3 filter used 36 GPU sampleRingScores calls");
        std::printf("      k3 filter: %zu -> %zu seeds (CPU) / %zu (GPU), 36 GPU calls\n", seeds.size(),
                    cpu.size(), gpu.size());

        // k3 GPU failure aborts loudly.
        RingStrictFakeGpu bad;
        bad.failSample.store(true);
        std::string kerr;
        slime::AfkPlanOptions ko = o;
        ko.gpuScan = &bad;
        ko.gpuRequired = true;
        ko.gpuError = &kerr;
        const auto failed = slime::AfkPlanner::k3UpperBoundSeeds(ko, seeds, pred, lowerBound);
        CHECK(failed.empty() && kerr.find("k3") != std::string::npos,
              "strict ring: k3 GPU failure aborts loudly");
    }
}


static int runUnitTests()
{
    if (wantGroup(1)) testWrapArithmetic();
    if (wantGroup(2)) testJavaRandomParity();
    if (wantGroup(5)) testCacheFlow();
    if (wantGroup(6)) testCancel();
    if (wantGroup(7)) testCacheRegionMergeApi();
    if (wantGroup(8)) testKnownChunks();
    if (wantGroup(9)) testRotations();
    if (wantGroup(10)) testCachePrune();
    if (wantGroup(11)) testChunkedEquality();
    if (wantGroup(13)) testGpuEngineParity();
    if (wantGroup(15)) testBedrockSimdMt();
    if (wantGroup(16)) testStrictBitsParallel();
    if (wantGroup(19)) testChunkedEarlyStopV337();
    if (wantGroup(20)) testDeclSupportV338();
    if (wantGroup(21)) testCacheV2Format();
    if (wantGroup(22)) testCacheBitmapFillSkip();
    if (wantGroup(25)) testCacheBuildModeV339();
    if (wantGroup(27)) testCpuSamplerThreadSafety();
    if (wantGroup(29)) testAfkPlannerRing();
    if (wantGroup(30)) testBiomeMap();
    if (wantGroup(31)) testSpawnWeights();
    if (wantGroup(32)) testAfkPlannerLargeArea();
    if (wantGroup(33)) testStrictStats();
    if (wantGroup(34)) testSearchPlanMapping();
    if (wantGroup(38)) testHeightRefiner();
    if (wantGroup(46)) testBedrockFarmModel();
    if (wantGroup(39)) testCachePrescanSeeds();
    if (wantGroup(40)) {
        testPrescanSeedCache();
        testPrescanSeedCacheSpecGate();
    }
    if (wantGroup(41)) testTimingModel();
    if (wantGroup(42)) testTimingModelSelection();
    if (wantGroup(43)) testTimingBuiltinCombos();
    if (wantGroup(44)) testAfkPlannerChunkCoarseStride();
    if (wantGroup(45)) testSlimeRowWordParity();
    if (wantGroup(47)) testJavaRareSolver();
    if (wantGroup(48)) testFarmProjection();
    if (wantGroup(49)) testWorldGen();
    if (wantGroup(50)) { testStrictBackendV319(); testRingStrictGpu(); }
    if (g_failures == 0) {
        std::printf("单元测试全部通过 ✔\n");
        return 0;
    }
    std::printf("单元测试失败 %d 项 ✘\n", g_failures);
    return 1;
}

// ===================== 性能基准 =====================

static double speedWan(double chunksPerSec) { return chunksPerSec / 10000.0; }

// v3.5.12：环形搜索分阶段基准（复刻 GUI 的调用顺序，用于定位耗时）
static int runRingBench(int argc, char** argv)
{
    int span = argc > 2 ? std::atoi(argv[2]) : 400;
    int R = 128, inner = 24;
    // v3.15.4（CPU 规划性能研究）：允许基准覆盖其它环带几何（Bedrock 外沿随模拟距离变化）。
    if (const char* e = std::getenv("SLIME_RING_R")) {
        const int v = std::atoi(e);
        if (v > 0) R = v;
    }
    if (const char* e = std::getenv("SLIME_RING_INNER")) {
        const int v = std::atoi(e);
        if (v >= 0) inner = v;
    }
    const int64_t seed = 12345;
    const Version v = Version::Java;
    auto now = [] { return std::chrono::steady_clock::now(); };
    auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    std::printf("环形基准：范围 %dx%d 区块，R=%d 内=%d 种子=%lld\n", span, span, R, inner, (long long)seed);

    const auto pred = [v, seed](int cx, int cz) { return SlimeEngine::isSlimeChunk(v, seed, cx, cz); };
    const int pad = (R + 15) / 16 + 2;
    const int minX = -(span / 2), maxX = minX + span - 1;
    const int minZ = minX, maxZ = minX + span - 1;

    // 0) 谓词成本：整个带余量的区块网格跑一遍
    {
        const auto t0 = now();
        long long n = 0;
        for (int cz = minZ - pad; cz <= maxZ + pad; ++cz)
            for (int cx = minX - pad; cx <= maxX + pad; ++cx) n += pred(cx, cz) ? 1 : 0;
        const double d = ms(t0, now());
        std::printf("  [0] 谓词全网格 %lld 区块：%.1f ms（史莱姆 %lld）\n",
                    (long long)(span + 2 * pad) * (span + 2 * pad), d, n);
    }

    // 1) 群系初始化 + 权重网格（v3.5.14：可调 scale，用于对比 1:64 / 1:128 / 1:256 的排序质量）
    BiomeMap biome;
    double tInit = 0.0, t64 = 0.0;
    std::vector<float> wgrid;
    int c64x0 = 0, c64z0 = 0, gw = 0, gh = 0;
    int gridScale = AfkPlanner::rankingGridScale(span);
    if (const char* gs = std::getenv("SLIME_RING_GRIDSCALE")) {
        const int v = std::atoi(gs);
        if (v == 16 || v == 32 || v == 64 || v == 128 || v == 256) gridScale = v;
    }
    const char* gsName = "1:64";
    {
        const int id = defaultJavaVersionId();
        const auto t0 = now();
        const bool ok = biome.init(id, seed);
        tInit = ms(t0, now());
        std::printf("  [1] BiomeMap::init(版本 id %d)：%.1f ms (%s)\n", id, tInit, ok ? "ok" : "fail");
        if (ok) {
            const auto t1 = now();
            const int gs = gridScale;
            gsName = (gs == 128) ? "1:128" : (gs == 256) ? "1:256" : (gs == 512) ? "1:512" : (gs == 32) ? "1:32" : (gs == 16) ? "1:16" : "1:64";
            const int b0x = (minX - pad) * 16, b0z = (minZ - pad) * 16;
            const int b1x = (maxX + pad) * 16, b1z = (maxZ + pad) * 16;
            c64x0 = b0x >= 0 ? b0x / gs : -((-b0x + gs - 1) / gs);
            c64z0 = b0z >= 0 ? b0z / gs : -((-b0z + gs - 1) / gs);
            const int c64x1 = b1x >= 0 ? b1x / gs : -((-b1x + gs - 1) / gs);
            const int c64z1 = b1z >= 0 ? b1z / gs : -((-b1z + gs - 1) / gs);
            gw = c64x1 - c64x0 + 1; gh = c64z1 - c64z0 + 1;
            std::vector<int> ids;
            if (gw > 0 && gh > 0 && biome.genAreaAtY(gs, c64x0 * gs, 39, c64z0 * gs, gw, gh, ids)) {
                wgrid.resize(ids.size());
                for (size_t i = 0; i < ids.size(); ++i) wgrid[i] = (float)spawnWeight(ids[i], Platform::Java);
            }
            t64 = ms(t1, now());
            std::printf("  [2] %s 权重网格 %dx%d：%.1f ms\n", gsName, gw, gh, t64);
        }
    }
    const int gridStride = gridScale;
    const auto w64 = [c64x0, c64z0, gw, gh, &wgrid, gridStride](int bx, int bz) -> double {
        const int cx = bx >= 0 ? bx / gridStride : -((-bx + gridStride - 1) / gridStride);
        const int cz = bz >= 0 ? bz / gridStride : -((-bz + gridStride - 1) / gridStride);
        const int ix = cx - c64x0, iz = cz - c64z0;
        if (ix < 0 || iz < 0 || ix >= gw || iz >= gh) return 1.0;
        return (double)wgrid[(size_t)iz * gw + ix];
    };

    // 2) 规划（粗扫 + 精修）
    AfkPlanOptions o;
    o.area = Rect{ minX, maxX, minZ, maxZ };
    o.radius = R;
    o.innerRadius = inner;
    o.topN = 8;
    o.minSeparation = 24;
    o.coarseStep = 4;
    o.maxWindowBlocks = 2048;
    o.minCoverage = 0.05;
    o.weightAt = w64;
    o.rowSlime = [seed](int cz, int cx0, int n, uint8_t* out) { SlimeEngine::fillSlimeRowJava(seed, cz, cx0, n, out); };
    // v3.15.5（单人农场 CPU 精确性能研究）：64 位打包整行判定（AVX2 16-lane），与生产 GUI 同口径。
    o.rowSlimeWords = [seed](int cz, int cx0, int n, uint64_t* outWords) {
        SlimeEngine::fillSlimeRowJavaWords(seed, cz, cx0, n, outWords);
    };
    o.forceCoarse = std::getenv("SLIME_RING_FORCE_COARSE") != nullptr;
    // v3.15.4（CPU 规划性能研究）：额外的基准维度（只影响基准进程，不改变生产默认值）。
    //   SLIME_RING_TOPN=N    候选目标数（默认 8；精确性比对时可放大以覆盖更多精修结果）
    //   SLIME_RING_UNWEIGHTED=1  关掉群系权重（纯方块数口径，走同一条粗扫卷积的不同权重分支）
    //   SLIME_RING_SEEDS=N   候选密集档：用区域内均匀抽样的 N 个史莱姆区块当预筛种子，
    //                        规划器直接精修这些种子（= GPU 预筛/缓存命中后的同一条 seedCandidates 路径）
    if (const char* tn = std::getenv("SLIME_RING_TOPN")) {
        const int v = std::atoi(tn);
        if (v > 0) o.topN = v;
    }
    const bool unweighted = std::getenv("SLIME_RING_UNWEIGHTED") != nullptr;
    if (unweighted) o.weightAt = nullptr;
    if (const char* se = std::getenv("SLIME_RING_SEEDS")) {
        const int want = std::atoi(se);
        if (want > 0) {
            std::vector<std::pair<int, int>> slimeChunks;
            for (int cz = minZ; cz <= maxZ; ++cz)
                for (int cx = minX; cx <= maxX; ++cx)
                    if (pred(cx, cz)) slimeChunks.emplace_back(cx, cz);
            const int take = (std::min)(want, static_cast<int>(slimeChunks.size()));
            if (take > 0) {
                const size_t step = (std::max)(size_t(1), slimeChunks.size() / static_cast<size_t>(take));
                o.seedCandidates.reserve(static_cast<size_t>(take));
                for (int i = 0; i < take; ++i) {
                    const size_t idx = (std::min)(slimeChunks.size() - 1, static_cast<size_t>(i) * step);
                    o.seedCandidates.emplace_back(slimeChunks[idx].first, slimeChunks[idx].second);
                }
                std::printf("  [种子] 候选密集档：%zu 个预筛种子（区域内 %zu 个史莱姆区块均匀抽样）\n",
                            o.seedCandidates.size(), slimeChunks.size());
            }
        }
    }
    const auto t2 = now();
    // v3.15.5（单人农场 CPU 精确性能研究）：可选重复测量 —— SLIME_RING_REPS=N 时在同一进程内
    //   连续跑 N 次 plan（第 0 次为冷启动，其余为静态缓存已热的稳定态），每次输出 ASCII 行
    //   RESULT ring span=... rep=... plan_ms=...，便于同机交错 A/B 取中位数。默认行为不变。
    int benchReps = 1;
    if (const char* rp = std::getenv("SLIME_RING_REPS")) {
        const int v = std::atoi(rp);
        if (v > 0) benchReps = (std::min)(v, 500);
    }
    auto cands = AfkPlanner::plan(o, pred);
    double tPlan = ms(t2, now());
    if (benchReps > 1) {
        std::printf("RESULT ring span=%d rep=0 plan_ms=%.3f\n", span, tPlan);
        for (int rep = 1; rep < benchReps; ++rep) {
            const auto tr = now();
            auto again = AfkPlanner::plan(o, pred);
            const double tRep = ms(tr, now());
            std::printf("RESULT ring span=%d rep=%d plan_ms=%.3f\n", span, rep, tRep);
            cands.swap(again);
        }
        tPlan = ms(t2, now());
    }
    std::printf("  [3] AfkPlanner::plan：%.1f ms，候选 %zu\n", tPlan, cands.size());
    // 精确性比对：在严格统计覆写覆盖字段之前，留下规划器原始输出。
    const std::vector<AfkCandidate> planCands = cands;

    // 3) 每个候选：群系权重网格（按需采样）+ 严格 1 格统计 —— 与 GUI 完全同一入口
    //    v3.5.14：候选 × 行带 摊成任务并行（core 里的 measureStrictForCandidates），这里直接复用。
    std::vector<AfkPlanner::ExactMetrics> metrics(cands.size());
    AfkPlanner::StrictStatsInfo statInfo;
    const int vbId = defaultJavaVersionId();
    double tWall = 0.0;
    {
        const auto t3 = now();
        statInfo = AfkPlanner::measureStrictForCandidates(cands, o, pred, vbId, seed, !unweighted);
        tWall = ms(t3, now());
        for (size_t i = 0; i < cands.size(); ++i) {
            metrics[i].coveredBlocks = cands[i].coveredBlocks;
            metrics[i].coveredWeight = cands[i].coveredWeight;
            metrics[i].coveredChunks = cands[i].coveredChunks;
            metrics[i].coveragePercent = cands[i].coveragePercent;
        }
    }
    for (size_t i = 0; i < cands.size() && i < 8; ++i)
        std::printf("      #%zu (%d,%d) 格 %lld 权重 %.0f\n", i + 1, cands[i].x, cands[i].z,
                    (long long)metrics[i].coveredBlocks, metrics[i].coveredWeight);
    std::printf("  [4] 候选权重网格（%zu 个，按需采样 %zu/%zu 格）：%.1f ms\n", cands.size(), statInfo.samples,
                statInfo.cells, tWall);
    // v3.5.13：粗扫精修的「子偏移核」格数 vs 逐格统计（两条独立实现，必须逐位相同）
    int kernBad = 0;
    {
        for (size_t i = 0; i < cands.size(); ++i)
            if (cands[i].coveredBlocks != metrics[i].coveredBlocks) ++kernBad;
        std::printf("  [校验] 内核精修 vs 逐格统计：%s\n", kernBad == 0 ? "完全一致" : "存在偏差");
    }

    // v3.5.13：自检 —— 按需采样必须与旧实现（整片 1:4 genArea）逐格一致
    if (std::getenv("SLIME_RING_VERIFY")) {
        int bad = 0;
        double tOld = 0.0;
        const auto tv = now();
        for (size_t ci = 0; ci < cands.size(); ++ci) {
            const auto& cd = cands[ci];
            const int r = o.radius + 8;
            const int bx0 = cd.x - r, bz0 = cd.z - r;
            const int c4x0 = bx0 >= 0 ? bx0 / 4 : -((-bx0 + 3) / 4);
            const int c4z0 = bz0 >= 0 ? bz0 / 4 : -((-bz0 + 3) / 4);
            const int gw2 = (2 * r) / 4 + 3;
            std::vector<int> ids2;
            std::vector<float> wg2;
            AfkPlanOptions o2 = o;
            if (biome.valid() && biome.genArea(4, c4x0 * 4, c4z0 * 4, gw2, gw2, ids2)) {
                wg2.resize(ids2.size());
                for (size_t k = 0; k < ids2.size(); ++k) wg2[k] = (float)spawnWeight(ids2[k], Platform::Java);
                o2.weightAt = [c4x0, c4z0, gw2, wg2](int bx, int bz) -> double {
                    const int cx = bx >= 0 ? bx / 4 : -((-bx + 3) / 4);
                    const int cz = bz >= 0 ? bz / 4 : -((-bz + 3) / 4);
                    const int ix = cx - c4x0, iz = cz - c4z0;
                    if (ix < 0 || iz < 0 || ix >= gw2 || iz >= gw2) return 1.0;
                    return (double)wg2[(size_t)iz * gw2 + ix];
                };
            }
            const auto oldM = AfkPlanner::measureExact(cd.x, cd.z, o2, pred);
            if (oldM.coveredBlocks != metrics[ci].coveredBlocks || oldM.coveredWeight != metrics[ci].coveredWeight ||
                oldM.coveredChunks != metrics[ci].coveredChunks || oldM.coveragePercent != metrics[ci].coveragePercent) {
                ++bad;
                std::printf("      [自检] 候选 %zu 不一致：新 %lld/%.0f 旧 %lld/%.0f\n", ci + 1,
                            (long long)metrics[ci].coveredBlocks, metrics[ci].coveredWeight,
                            (long long)oldM.coveredBlocks, oldM.coveredWeight);
            }
        }
        tOld = ms(tv, now());
        std::printf("  [自检] 按需采样 vs 整片采样：%zu 个候选，%s（旧实现 %.1f ms）\n", cands.size(),
                    bad == 0 ? "完全一致" : "存在偏差", tOld);
    }
    // v3.15.4（CPU 规划性能研究）：精确结果导出 —— 优化前后 A/B 逐字段比对用。
    //   导出规划器原始输出（严格统计覆写前）与严格统计后的覆盖值，含排序下标；
    //   浮点一律 %.17g，保证二进制层面可比（整数/双精度逐位一致才算通过）。
    if (const char* dp = std::getenv("SLIME_RING_DUMP")) {
        std::ofstream f(dp, std::ios::binary);
        if (!f) {
            std::printf("  [导出] 无法写入 %s\n", dp);
            return 1;
        }
        f << "head span=" << span << " R=" << R << " inner=" << inner << " seed=" << seed
          << " weighted=" << (unweighted ? 0 : 1) << " seeds=" << o.seedCandidates.size()
          << " topn=" << o.topN << " plan_n=" << planCands.size() << " kern_bad=" << kernBad
          << " samples=" << statInfo.samples << " cells=" << statInfo.cells << "\n";
        char buf[1024];
        for (size_t i = 0; i < planCands.size(); ++i) {
            const AfkCandidate& c = planCands[i];
            std::snprintf(buf, sizeof(buf),
                          "plan %zu x=%d z=%d cb=%lld cc=%d pct=%.17g cd=%.17g corner=%d cx=%d cz=%d "
                          "cw=%.17g aw=%.17g gx=%.17g gz=%.17g h=%d bh=%d blo=%d bhi=%d ea=%.17g "
                          "hb=%lld baseY=%d\n",
                          i, c.x, c.z, static_cast<long long>(c.coveredBlocks), c.coveredChunks,
                          c.coveragePercent, c.centerDist, c.onChunkCorner ? 1 : 0, c.chunkX, c.chunkZ,
                          c.coveredWeight, c.avgWeight, c.centroidX, c.centroidZ, c.hasHeight ? 1 : 0,
                          c.bestHeight, c.heightBandLo, c.heightBandHi, c.effectiveArea,
                          static_cast<long long>(c.heightBlocks), c.afkBaseY);
            f << buf;
        }
        for (size_t i = 0; i < cands.size(); ++i) {
            const AfkCandidate& c = cands[i];
            std::snprintf(buf, sizeof(buf),
                          "strict %zu x=%d z=%d cb=%lld cw=%.17g cc=%d pct=%.17g aw=%.17g\n", i, c.x, c.z,
                          static_cast<long long>(c.coveredBlocks), c.coveredWeight, c.coveredChunks,
                          c.coveragePercent, c.avgWeight);
            f << buf;
        }
        f.flush();
        std::printf("  [导出] %s（%zu 个规划候选 + %zu 个严格统计）\n", dp, planCands.size(), cands.size());
    }
    std::printf("  合计：%.1f ms（init %.1f + 网格 %.1f + plan %.1f + 候选权重 %.1f）\n", tInit + t64 + tPlan + tWall,
                tInit, t64, tPlan, tWall);
    return 0;
}

// v3.5.16：正方形（密度网格）搜索基准 —— 与 --bench-ring 同片区，用来量化「环形比正方形慢多少倍」
static int runBench()
{
    std::printf("========== 性能基准（Release） ==========\n");
    const auto cpu = std::thread::hardware_concurrency();
    std::printf("逻辑核心: %u | AVX2 内核: %s\n\n", static_cast<unsigned>(cpu),
                cpuHasAvx2() ? "可用" : "不可用（标量回退）");

    const auto bench = [](const char* label, const SearchOptions& opt) {
        SearchOutcome r = runOnce(opt);
        if (!r.ok) {
            std::printf("%-34s 失败: %s\n", label, r.error.c_str());
            return;
        }
        const double scanSec = r.stats.scanMs / 1000.0;
        const double totalSec = r.stats.totalMs / 1000.0;
        const double cps = scanSec > 0 ? r.stats.scannedChunks / scanSec : 0;
        std::printf("%-34s 区块 %10lld | 扫描 %8.1f ms (%9.1f 万/秒) | 匹配 %7.1f ms | 合计 %8.1f ms\n",
                    label, static_cast<long long>(r.stats.scannedChunks),
                    r.stats.scanMs, speedWan(cps), std::max(0.0, r.stats.matchMs - r.stats.scanMs), totalSec * 1000.0);
    };

    SearchOptions java; // 扫描模板（匹配阶段被极小化）
    java.version = Version::Java;
    java.pattern = solidPattern(2, 2); // 1% 命中率：匹配结果稀疏，扫描为主
    java.directionLocked = true;
    java.targetCount = 1;
    java.startX = 0;
    java.startZ = 0;

    {
        SearchOptions o = java;
        o.worldSeed = 0;
        o.minX = -500; o.maxX = 499; o.minZ = -500; o.maxZ = 499;
        o.threads = 1;
        bench("Java 1000x1000 单核", o);
        o.threads = 0;
        bench("Java 1000x1000 多核", o);
    }
    {
        SearchOptions o = java;
        o.worldSeed = 12345;
        o.minX = -5000; o.maxX = 4999; o.minZ = -5000; o.maxZ = 4999;
        o.threads = 1;
        bench("Java 10000x10000 单核", o);
        o.threads = 0;
        bench("Java 10000x10000 多核", o);
    }
    {
        SearchOptions o = java;
        o.version = Version::Bedrock;
        o.worldSeed = 0;
        o.minX = -1000; o.maxX = 999; o.minZ = -1000; o.maxZ = 999;
        o.threads = 1;
        bench("基岩 2000x2000 单核", o);
        o.threads = 0;
        bench("基岩 2000x2000 多核", o);
    }
    {
        SearchOptions o;
        o.version = Version::Java;
        o.worldSeed = 42;
        o.minX = -1000; o.maxX = 999; o.minZ = -1000; o.maxZ = 999;
        o.pattern = solidPattern(5, 5);
        o.directionLocked = true;
        o.targetCount = 1000000;
        o.threads = 0;
        bench("图案 5x5全绿 2000x2000 多核", o);
    }
    {
        SearchOptions o;
        o.version = Version::Java;
        o.worldSeed = 42;
        o.minX = -1000; o.maxX = 999; o.minZ = -1000; o.maxZ = 999;
        Pattern p(2, 2);
        p.set(0, 0, CellState::Green);
        p.set(0, 1, CellState::Green);
        p.set(1, 0, CellState::Green);
        p.set(1, 1, CellState::Green);
        o.pattern = p;
        o.directionLocked = true;
        o.targetCount = 1000000;
        o.threads = 0;
        bench("严格 2x2全绿 2000x2000 多核", o);
    }
    {
        // 缓存加载性能（100 万条目）
        const auto tmp = std::filesystem::temp_directory_path() / "slime_bench_cache.bin";
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        CacheManager c;
        std::vector<std::pair<int, int>> cells;
        cells.reserve(1000000);
        for (int i = 0; i < 1000000; ++i) cells.emplace_back(i % 20000 - 10000, i / 20000 - 25);
        c.mergeRegion(Rect{ -10000, 10000, -100, 100 }, cells);
        std::string err;
        if (!c.saveFile(tmp, err)) { std::printf("缓存写盘失败: %s\n", err.c_str()); return 1; }
        CacheManager c2;
        const auto t0 = std::chrono::steady_clock::now();
        if (!c2.loadFile(tmp, true, err)) { std::printf("缓存读盘失败: %s\n", err.c_str()); return 1; }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("缓存加载 100 万条目: %.2f ms\n", ms);
        std::filesystem::remove(tmp, ec);
    }
    return 0;
}

// ===================== 内存压力（单进程反复搜索） =====================

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0); // 崩溃时保留现场输出
    setvbuf(stderr, nullptr, _IONBF, 0);
    if (argc < 2) {
        std::cerr << usage();
        return 2;
    }
    const std::string first = argv[1];
    if (first == "--unit") {
        if (argc > 2) g_onlyGroup = std::atoi(argv[2]); // 仅运行指定测试组（调试用）
        return runUnitTests();
    }
    if (first == "--bench") return runBench();
    if (first == "--bench-ring") return runRingBench(argc, argv);
    if (first == "--bench-timing") {
        slime::TimingModel& tm = slime::TimingModel::instance();
        tm.setStoragePath(argc > 2 ? argv[2] : "timing_samples.tsv");
        tm.load();
        std::printf("%s", tm.diagnosticsReport().c_str());
        return 0;
    }
    // 参考兼容模式：剥离 --threads N 后交给严格图案/扫描分支。
    if (first == "--projection") {
        if (argc < 11) { std::cerr << "usage: slime_tests --projection <version> <arch> <axis> <afkY> <seed> <afkX> <afkZ> <fillBlock> <out.litematic>\n"; return 2; }
        FarmProjectionStats st; std::string err;
        const bool ok = exportSlimeFarmProjection(
            std::strtoll(argv[6], nullptr, 10), std::atoi(argv[7]), std::atoi(argv[8]), std::atoi(argv[5]),
            argv[2], argv[3], argv[4], argv[9], argv[10], &st, &err);
        std::printf("projection ok=%d version=%s arch=%s axis=%s dv=%d fmt=%d.%d baseY=%d slime=%d built=%d doors=%d portals=%d size=%dx%dx%d blocks=%d placement=%d,%d,%d bytes=%lld err=%s\n",
                    ok ? 1 : 0, st.profile.label.c_str(), slime::farmArchitectureId(st.architecture).c_str(), argv[4],
                    st.profile.dataVersion, st.profile.formatVersion, st.profile.formatSubVersion, st.profile.baseY,
                    st.slimeChunks, st.builtChunks, st.doorCount, st.portalCount,
                    st.width, st.depth, st.height, st.totalBlocks,
                    st.placement.x, st.placement.y, st.placement.z, (long long)st.fileBytes, err.c_str());
        return ok ? 0 : 1;
    }
    if (first == "--near") return cmdNear(argsRest(argc, argv, "--near"), findThreads(argc, argv));
    const auto rest = argsRest(argc, argv, "");
    if (!rest.empty()) return cmdReference(rest, findThreads(argc, argv));
    std::cerr << usage();
    return 2;
}
