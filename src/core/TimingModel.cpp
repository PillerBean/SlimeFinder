#include "core/TimingModel.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

namespace slime {

namespace {

constexpr size_t kMaxSamples = 2000;
constexpr double kMinModelSamples = 5.0;   // v3.15.x：>=5 条即可在线性/对数中选模
constexpr double kFullModelSamples = 8.0;  // >=8 条才允许 quadratic/piecewise
constexpr double kMinCalibrateSamples = 3.0;

uint64_t fnv1a(const std::string& text)
{
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : text) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ull;
    }
    return h;
}

std::string hexHash(const std::string& text)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(fnv1a(text)));
    return std::string(buf);
}

std::filesystem::path utf8Path(const std::string& utf8)
{
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

std::string trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

double quantile(std::vector<double> v, double q)
{
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    if (v.size() == 1) return v[0];
    const double pos = q * static_cast<double>(v.size() - 1);
    const size_t i = static_cast<size_t>(std::floor(pos));
    const size_t j = (std::min)(v.size() - 1, i + 1);
    const double frac = pos - static_cast<double>(i);
    return v[i] * (1.0 - frac) + v[j] * frac;
}

double median(std::vector<double> v)
{
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 == 1 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

struct Pt {
    double x = 0.0;   // workChunks
    double t = 0.0;   // 归一化 x（0..1，用于数值稳定）
    double y = 0.0;   // 秒
};

struct Fit {
    std::string name;
    int kind = 0;   // 0 const 1 linear 2 log 3 quadratic 4 piecewise
    bool valid = false;
    double c0 = 0.0;      // 常数
    double a = 0.0, b = 0.0;   // 线性/二次（t）
    double qa = 0.0;      // 二次项
    double lpA = 0.0, lpB = 0.0; // log(1+x)
    double breakT = 0.5;  // piecewise 断点（归一化 t）
    double seg1a = 0.0, seg1b = 0.0;
    double seg2a = 0.0, seg2b = 0.0;

    double eval(double x, double xMax) const
    {
        switch (kind) {
        case 0: return c0;
        case 1: return a * (x) + b;   // a,b 存的是相对 x（原单位）
        case 2: return lpA * std::log1p((std::max)(0.0, x)) + lpB;
        case 3: {
            const double u = x;
            return qa * u * u + a * u + b;
        }
        case 4: {
            const double tt = xMax > 0.0 ? (x / xMax) : 0.0;
            return tt <= breakT ? (seg1a * tt + seg1b) : (seg2a * tt + seg2b);
        }
        default: return 0.0;
        }
    }
};

Fit fitConstant(const std::vector<Pt>& pts)
{
    Fit f;
    f.kind = 0;
    f.name = "constant";
    if (pts.empty()) return f;
    std::vector<double> ys;
    ys.reserve(pts.size());
    for (const auto& p : pts) ys.push_back(p.y);
    f.c0 = median(ys);
    f.valid = f.c0 >= 0.0;
    return f;
}

Fit fitLinear(const std::vector<Pt>& pts)
{
    Fit f;
    f.kind = 1;
    f.name = "linear";
    if (pts.size() < 2) return f;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (const auto& p : pts) {
        sx += p.x;
        sy += p.y;
        sxx += p.x * p.x;
        sxy += p.x * p.y;
    }
    const double n = static_cast<double>(pts.size());
    const double den = n * sxx - sx * sx;
    if (std::abs(den) < 1e-18) return f;
    f.a = (n * sxy - sx * sy) / den;
    f.b = (sy - f.a * sx) / n;
    f.valid = std::isfinite(f.a) && std::isfinite(f.b);
    return f;
}

Fit fitLog(const std::vector<Pt>& pts)
{
    Fit f;
    f.kind = 2;
    f.name = "log";
    if (pts.size() < 2) return f;
    double su = 0, sy = 0, suu = 0, suy = 0;
    for (const auto& p : pts) {
        const double u = std::log1p((std::max)(0.0, p.x));
        su += u;
        sy += p.y;
        suu += u * u;
        suy += u * p.y;
    }
    const double n = static_cast<double>(pts.size());
    const double den = n * suu - su * su;
    if (std::abs(den) < 1e-18) return f;
    f.lpA = (n * suy - su * sy) / den;
    f.lpB = (sy - f.lpA * su) / n;
    f.valid = std::isfinite(f.lpA) && std::isfinite(f.lpB);
    return f;
}

// 二次项在极大 x（1e13）下会病态；用归一化 t 拟合（内部 t 存为 x/xMax 的近似）。
Fit fitQuadratic(const std::vector<Pt>& pts, double xMax)
{
    Fit f;
    f.kind = 3;
    f.name = "quadratic";
    if (pts.size() < 4 || xMax <= 0.0) return f;
    // 用 t = x/xMax 拟合 y = A t^2 + B t + C，再换算成原 x 系数。
    double st = 0, stt = 0, sttt = 0, stttt = 0, sy = 0, sty = 0, stty = 0;
    for (const auto& p : pts) {
        const double t = p.x / xMax;
        st += t;
        stt += t * t;
        sttt += t * t * t;
        stttt += t * t * t * t;
        sy += p.y;
        sty += t * p.y;
        stty += t * t * p.y;
    }
    // 正规方程 [t^2 t 1] 最小二乘
    const double m[3][4] = {
        { stttt, sttt, stt, stty },
        { sttt, stt, st, sty },
        { stt, st, static_cast<double>(pts.size()), sy },
    };
    double a[3][4];
    std::memcpy(a, m, sizeof(a));
    for (int col = 0; col < 3; ++col) {
        int piv = col;
        for (int r = col + 1; r < 3; ++r)
            if (std::abs(a[r][col]) > std::abs(a[piv][col])) piv = r;
        if (std::abs(a[piv][col]) < 1e-18) return f;
        if (piv != col)
            for (int c = col; c < 4; ++c) std::swap(a[piv][c], a[col][c]);
        const double d = a[col][col];
        for (int c = col; c < 4; ++c) a[col][c] /= d;
        for (int r = 0; r < 3; ++r) {
            if (r == col) continue;
            const double factor = a[r][col];
            for (int c = col; c < 4; ++c) a[r][c] -= factor * a[col][c];
        }
    }
    const double A = a[0][3], B = a[1][3], C = a[2][3];
    f.qa = A / (xMax * xMax);
    f.a = B / xMax;
    f.b = C;
    f.valid = std::isfinite(f.qa) && std::isfinite(f.a) && std::isfinite(f.b);
    return f;
}

Fit fitPiecewise(const std::vector<Pt>& pts, double xMax)
{
    Fit f;
    f.kind = 4;
    f.name = "piecewise";
    if (pts.size() < 4 || xMax <= 0.0) return f;
    std::vector<Pt> sorted = pts;
    for (auto& p : sorted) p.t = xMax > 0.0 ? p.x / xMax : 0.0;
    std::sort(sorted.begin(), sorted.end(), [](const Pt& a, const Pt& b) { return a.t < b.t; });
    double bestSse = -1.0;
    double btk = 0.5, s1a = 0, s1b = 0, s2a = 0, s2b = 0;
    for (size_t split = 2; split + 2 <= sorted.size(); ++split) {
        const double bt = (sorted[split - 1].t + sorted[split].t) * 0.5;
        auto fitSeg = [&](size_t lo, size_t hi, double& sa, double& sb) -> double {
            double st = 0, sy = 0, stt = 0, sty = 0;
            for (size_t i = lo; i < hi; ++i) {
                st += sorted[i].t;
                sy += sorted[i].y;
                stt += sorted[i].t * sorted[i].t;
                sty += sorted[i].t * sorted[i].y;
            }
            const double n = static_cast<double>(hi - lo);
            const double den = n * stt - st * st;
            if (std::abs(den) < 1e-18) return -1.0;
            sa = (n * sty - st * sy) / den;
            sb = (sy - sa * st) / n;
            double sse = 0;
            for (size_t i = lo; i < hi; ++i)
                sse += std::pow(sorted[i].y - (sa * sorted[i].t + sb), 2.0);
            return sse;
        };
        double a1, b1, a2, b2;
        const double s1 = fitSeg(0, split, a1, b1);
        const double s2 = fitSeg(split, sorted.size(), a2, b2);
        if (s1 < 0.0 || s2 < 0.0) continue;
        const double sse = s1 + s2;
        if (bestSse < 0.0 || sse < bestSse) {
            bestSse = sse;
            btk = bt;
            s1a = a1;
            s1b = b1;
            s2a = a2;
            s2b = b2;
        }
    }
    if (bestSse < 0.0) return f;
    f.breakT = btk;
    f.seg1a = s1a;
    f.seg1b = s1b;
    f.seg2a = s2a;
    f.seg2b = s2b;
    f.valid = true;
    return f;
}

// v3.15.x：把内置组合公式的「常数项 C」与「N 系数 / 线程系数」显式提取成结构，
//   所有组合统一用 T = C + a·N + b·(N/threads) 计算；数据来自真实样本回归。
//   - N = 扫描/评估 chunk 数（窗口按实际路径；环形按预筛面积）
//   - 常数项 C 覆盖启动、派发、结果收尾等与规模无关的固定开销
struct BuiltinFormula {
    double constantSec = 0.3;       // 常数项 C
    double linearPerChunk = 0.0;    // 与 N 成正比的系数 a
    double perThreadPerChunk = 0.0; // 与 N/threads 成正比的系数 b
};

BuiltinFormula builtinFormula(const TimingContext& ctx)
{
    BuiltinFormula f;
    const int thr = (std::max)(1, ctx.threads);
    (void)thr;
    if (ctx.kind == TimingKind::Ring) {
        // 环形公式：C 来自各档实测截距；预筛斜率由全图实测反推。
        if (ctx.sourceClass == 2) {   // 缓存/种子缓存命中：固定收尾开销
            f.constantSec = 5.9;
            return f;
        }
        if (ctx.variant == 0) {       // 快速抽样：抽样点数有上限，约常数
            f.constantSec = 0.45;
            return f;
        }
        if (ctx.variant == 1) {       // 精确逐区块：CPU 判定为主
            f.constantSec = 0.5;
            f.linearPerChunk = (ctx.version == Version::Bedrock) ? 2.9e-9 : 3.7e-10;
            return f;
        }
        // 自动预筛 / k3：GPU 全图方形预筛主导；v3.14 实测 kernel+阈值优化后
        //   full-map total ≈ 143.8s（prep/plan/strict 后约 148s），half ≈ 11.4s。
        //   C≈5.5s（含宿主收尾），a≈1.014e-11（由 half/full 两点反推）。
        f.constantSec = 5.5;
        f.linearPerChunk = (ctx.version == Version::Bedrock) ? 2.53e-9 : 1.014e-11;
        return f;
    }
    // 窗口搜索
    if (ctx.algorithm == Algorithm::Sample) {
        // 抽样算法（含勾 GPU，实际 CPU 路径）：回归 C=0.28s、a=2.147e-9、b=1.718e-8
        f.constantSec = 0.28;
        f.linearPerChunk = 2.147e-9;
        f.perThreadPerChunk = 1.718e-8;
        return f;
    }
    if (ctx.version == Version::Bedrock) {
        f.constantSec = 0.3;
        if (ctx.gpuUsed) {
            f.linearPerChunk = 6.07e-10;   // 实测 1.6e9 chunk / 1.0s
        } else {
            f.perThreadPerChunk = 4.26e-8; // 12 线程≈3.55e-9 s/chunk
        }
        return f;
    }
    if (ctx.gpuUsed) {
        f.constantSec = 0.3;
        f.linearPerChunk = 3.20e-11;   // 实测 250k/500k 两点回归（截距≈0）
        return f;
    }
    // Java CPU：实测回归 C=0.27s、a=1.641e-10、b=1.303e-9（Layered ×1.09）
    f.constantSec = 0.27;
    f.linearPerChunk = 1.641e-10;
    f.perThreadPerChunk = 1.303e-9;
    if (ctx.algorithm == Algorithm::Layered) {
        f.linearPerChunk *= 1.09;
        f.perThreadPerChunk *= 1.09;
    }
    return f;
}

double builtinSeconds(const BuiltinFormula& f, const TimingContext& ctx)
{
    const int thr = (std::max)(1, ctx.threads);
    const double n = static_cast<double>((std::max)(int64_t{ 0 }, ctx.workChunks));
    double secs = f.constantSec + f.linearPerChunk * n + f.perThreadPerChunk * n / static_cast<double>(thr);
    if (!std::isfinite(secs) || secs < 0.05) secs = 0.05;
    return secs;
}

std::string builtinFormulaTextFor(const TimingContext& ctx)
{
    const BuiltinFormula f = builtinFormula(ctx);
    char buf[256];
    if (f.perThreadPerChunk > 0.0) {
        std::snprintf(buf, sizeof(buf), "T = %.4g + %.4g×N + %.4g×(N/%d)", f.constantSec,
                      f.linearPerChunk, f.perThreadPerChunk, (std::max)(1, ctx.threads));
    } else {
        std::snprintf(buf, sizeof(buf), "T = %.4g + %.4g×N", f.constantSec, f.linearPerChunk);
    }
    return std::string(buf);
}

bool ctxMatchesAtLevel(const TimingContext& a, const TimingContext& b, int level)
{
    if (a.kind != b.kind || a.version != b.version) return false;
    if (a.sourceClass != b.sourceClass || a.gpuUsed != b.gpuUsed) return false;
    if (a.variant != b.variant) return false;
    // v3.15.x（样本测试教训）：算法差异会带来数量级差异，任何层级都不混用算法。
    // level1=精确（含目标数/线程/模式/缓存）；2=放宽目标数；3=再放宽线程；
    // 4=再放宽缓存来源；5=再放宽模式（Strict/Density）。
    if (a.algorithm != b.algorithm) return false;
    if (level <= 2 && a.targetCount != b.targetCount) return false;
    if (level <= 3 && a.threads != b.threads) return false;
    if (level <= 4 && a.cacheUsed != b.cacheUsed) return false;
    if (level <= 5 && a.mode != b.mode) return false;
    return true;
}

Fit selectBestModel(const std::vector<Pt>& pts)
{
    Fit chosen = fitConstant(pts);
    chosen.name = "constant";
    if (pts.size() < static_cast<size_t>(kMinModelSamples)) return chosen;
    double xMax = 0.0;
    for (const auto& p : pts) xMax = (std::max)(xMax, p.x);
    if (xMax <= 0.0) return chosen;
    std::vector<Fit> candidates;
    candidates.push_back(chosen);
    candidates.push_back(fitLinear(pts));
    candidates.push_back(fitLog(pts));
    if (pts.size() >= static_cast<size_t>(kFullModelSamples)) {
        candidates.push_back(fitQuadratic(pts, xMax));
        candidates.push_back(fitPiecewise(pts, xMax));
    }
    double bestErr = 1e300;
    const int k = static_cast<int>((std::min)(size_t{ 5 }, pts.size()));
    for (auto& cand : candidates) {
        if (!cand.valid) continue;
        double errSum = 0.0;
        int errN = 0;
        for (int fold = 0; fold < k; ++fold) {
            std::vector<Pt> train;
            std::vector<Pt> test;
            for (size_t i = 0; i < pts.size(); ++i) {
                if (static_cast<int>(i % static_cast<size_t>(k)) == fold)
                    test.push_back(pts[i]);
                else
                    train.push_back(pts[i]);
            }
            if (train.size() < 2 || test.empty()) continue;
            double trainMax = 0.0;
            for (const auto& p : train) trainMax = (std::max)(trainMax, p.x);
            Fit f;
            if (cand.kind == 0) f = fitConstant(train);
            else if (cand.kind == 1) f = fitLinear(train);
            else if (cand.kind == 2) f = fitLog(train);
            else if (cand.kind == 3) f = fitQuadratic(train, trainMax);
            else f = fitPiecewise(train, trainMax);
            if (!f.valid) continue;
            for (const auto& p : test) {
                const double pred = (std::max)(0.0, f.eval(p.x, trainMax));
                errSum += std::abs(pred - p.y);
                ++errN;
            }
        }
        if (errN == 0) continue;
        const double err = errSum / static_cast<double>(errN);
        if (err < bestErr - 1e-12) {
            bestErr = err;
            chosen = cand;
        }
    }
    if (pts.front().x == pts.back().x) {
        Fit f = fitConstant(pts);
        f.name = "constant";
        return f;
    }
    return chosen;
}

} // namespace

std::string TimingModel::builtinFormulaText(const TimingContext& ctx)
{
    return builtinFormulaTextFor(ctx);
}

std::string TimingModel::contextKey(const TimingContext& c)
{
    std::ostringstream os;
    os << "k" << static_cast<int>(c.kind) << "|v" << static_cast<int>(c.version) << "|m"
       << static_cast<int>(c.mode) << "|a" << static_cast<int>(c.algorithm) << "|s" << c.sourceClass
       << "|gpu" << (c.gpuUsed ? 1 : 0) << "|cache" << (c.cacheUsed ? 1 : 0) << "|thr" << c.threads
       << "|tgt" << c.targetCount << "|var" << c.variant;
    return os.str();
}

std::string TimingModel::deviceKeyForTest(int variant)
{
    return hexHash("test-device-" + std::to_string(variant));
}

std::string TimingModel::currentDeviceKey(const std::string& gpuName)
{
    std::string cpu = "unknown";
    if (const char* env = std::getenv("PROCESSOR_IDENTIFIER")) cpu = env;
    if (cpu == "unknown") {
        if (const char* arch = std::getenv("PROCESSOR_ARCHITECTURE")) cpu = arch;
    }
    std::string cpuModel = cpu;
#ifdef _WIN32
    // PROCESSOR_IDENTIFIER 只有家族/型号级别；补上逻辑核 + 内存档位足以区分本机。
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    std::string ramClass = "ram?";
    if (GlobalMemoryStatusEx(&mem)) {
        const double gb = static_cast<double>(mem.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0);
        const int cls = static_cast<int>(std::llround(gb / 8.0)) * 8;
        ramClass = "ram" + std::to_string((std::max)(8, cls));
    }
    const unsigned logical = std::thread::hardware_concurrency();
    std::string gpu = gpuName.empty() ? "gpu?" : gpuName;
    for (char& ch : gpu)
        if (ch == '|' || ch == '\t' || ch == '\n') ch = ' ';
    return hexHash(cpuModel + "|cores" + std::to_string(logical) + "|" + ramClass + "|" + gpu);
#else
    const unsigned logical = std::thread::hardware_concurrency();
    return hexHash(cpuModel + "|cores" + std::to_string(logical) + "|" + gpuName);
#endif
}

TimingModel& TimingModel::instance()
{
    static TimingModel model;
    return model;
}

namespace {
struct TimingImpl {
    mutable std::mutex mu;
    std::vector<TimingSample> samples;
    std::string storagePath;
};

TimingImpl& sharedImpl()
{
    static TimingImpl impl;
    return impl;
}
} // namespace

std::string TimingModel::storagePath() const
{
    auto& impl = sharedImpl();
    std::lock_guard<std::mutex> lk(impl.mu);
    return impl.storagePath;
}

void TimingModel::setStoragePath(const std::string& path)
{
    auto& impl = sharedImpl();
    std::lock_guard<std::mutex> lk(impl.mu);
    impl.storagePath = path;
}

void TimingModel::load()
{
    auto& impl = sharedImpl();
    std::lock_guard<std::mutex> lk(impl.mu);
    impl.samples.clear();
    if (impl.storagePath.empty()) return;
    std::ifstream f(utf8Path(impl.storagePath));
    if (!f) return;
    std::string line;
    std::getline(f, line);   // header
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream is(line);
        std::vector<std::string> cols;
        std::string cell;
        while (std::getline(is, cell, '\t')) cols.push_back(cell);
        if (cols.size() < 18) continue;
        TimingSample s;
        s.timestamp = std::atoll(cols[0].c_str());
        s.appVersion = cols[1];
        s.ctx.kind = static_cast<TimingKind>(std::atoi(cols[2].c_str()));
        s.ctx.version = static_cast<Version>(std::atoi(cols[3].c_str()));
        s.ctx.mode = static_cast<Mode>(std::atoi(cols[4].c_str()));
        s.ctx.algorithm = static_cast<Algorithm>(std::atoi(cols[5].c_str()));
        s.ctx.sourceClass = std::atoi(cols[6].c_str());
        s.ctx.gpuUsed = std::atoi(cols[7].c_str()) != 0;
        s.ctx.cacheUsed = std::atoi(cols[8].c_str()) != 0;
        s.ctx.threads = std::atoi(cols[9].c_str());
        s.ctx.workChunks = std::atoll(cols[10].c_str());
        s.ctx.targetCount = std::atoll(cols[11].c_str());
        s.ctx.deviceKey = cols[12];
        s.prescanMs = std::atof(cols[13].c_str());
        s.matchMs = std::atof(cols[14].c_str());
        s.refineMs = std::atof(cols[15].c_str());
        s.sortMs = std::atof(cols[16].c_str());
        s.totalMs = std::atof(cols[17].c_str());
        s.ctx.variant = cols.size() > 19 ? std::atoi(cols[19].c_str()) : 0;
        s.cancelled = cols.size() > 18 && std::atoi(cols[18].c_str()) != 0;
        if (s.totalMs > 0.0) impl.samples.push_back(std::move(s));
    }
    if (impl.samples.size() > kMaxSamples)
        impl.samples.erase(impl.samples.begin(),
                           impl.samples.begin() + static_cast<long>(impl.samples.size() - kMaxSamples));
}

bool TimingModel::save() const
{
    auto& impl = sharedImpl();
    std::lock_guard<std::mutex> lk(impl.mu);
    if (impl.storagePath.empty()) return false;
    const std::filesystem::path path = utf8Path(impl.storagePath);
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    const std::filesystem::path tmp = path.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f) return false;
        f << "# SlimeFinder timing samples v1\n";
        for (const auto& s : impl.samples) {
            f << s.timestamp << '\t' << s.appVersion << '\t' << static_cast<int>(s.ctx.kind) << '\t'
              << static_cast<int>(s.ctx.version) << '\t' << static_cast<int>(s.ctx.mode) << '\t'
              << static_cast<int>(s.ctx.algorithm) << '\t' << s.ctx.sourceClass << '\t'
              << (s.ctx.gpuUsed ? 1 : 0) << '\t' << (s.ctx.cacheUsed ? 1 : 0) << '\t' << s.ctx.threads
              << '\t' << s.ctx.workChunks << '\t' << s.ctx.targetCount << '\t' << s.ctx.deviceKey << '\t'
              << s.prescanMs << '\t' << s.matchMs << '\t' << s.refineMs << '\t' << s.sortMs << '\t'
              << s.totalMs << '\t' << (s.cancelled ? 1 : 0) << '\t' << s.ctx.variant << '\n';
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

void TimingModel::clearSamples()
{
    auto& impl = sharedImpl();
    std::lock_guard<std::mutex> lk(impl.mu);
    impl.samples.clear();
    if (!impl.storagePath.empty()) {
        std::error_code ec;
        std::filesystem::remove(utf8Path(impl.storagePath), ec);
    }
}

int TimingModel::sampleCount() const
{
    auto& impl = sharedImpl();
    std::lock_guard<std::mutex> lk(impl.mu);
    return static_cast<int>(impl.samples.size());
}

void TimingModel::observe(const TimingSample& sample)
{
    if (sample.cancelled || sample.totalMs <= 0.0) return;
    auto& impl = sharedImpl();
    {
        std::lock_guard<std::mutex> lk(impl.mu);
        impl.samples.push_back(sample);
        if (impl.samples.size() > kMaxSamples)
            impl.samples.erase(impl.samples.begin(),
                               impl.samples.begin() + static_cast<long>(impl.samples.size() - kMaxSamples));
    }
    save();
}

void TimingModel::addSamplesForTest(const std::vector<TimingSample>& samples)
{
    auto& impl = sharedImpl();
    std::lock_guard<std::mutex> lk(impl.mu);
    for (const auto& s : samples) {
        if (s.cancelled || s.totalMs <= 0.0) continue;
        impl.samples.push_back(s);
        if (impl.samples.size() > kMaxSamples) impl.samples.erase(impl.samples.begin());
    }
}

std::vector<TimingSample> TimingModel::samplesForTest() const
{
    auto& impl = sharedImpl();
    std::lock_guard<std::mutex> lk(impl.mu);
    return impl.samples;
}

TimingPrediction TimingModel::predict(const TimingContext& ctx) const
{
    TimingPrediction out;
    const std::string key = contextKey(ctx);
    const std::string device =
        ctx.deviceKey.empty() ? currentDeviceKey(std::string()) : ctx.deviceKey;

    std::vector<TimingSample> deviceSamples;
    {
        auto& impl = sharedImpl();
        std::lock_guard<std::mutex> lk(impl.mu);
        for (const auto& s : impl.samples) {
            if (s.cancelled || s.totalMs <= 0.0) continue;
            if (s.ctx.deviceKey != device) continue;
            deviceSamples.push_back(s);
        }
    }
    // 分层兜底：精确分组 → 放宽目标数 → 放宽线程 → 放宽模式/算法 → 放宽缓存；
    // 都是同一设备/版本/GPU 来源，避免跨设备/跨版本混样本。
    std::vector<TimingSample> group;
    int groupLevel = -1;
    if (!deviceSamples.empty()) {
        for (int level = 1; level <= 5; ++level) {
            group.clear();
            for (const auto& s : deviceSamples) {
                if (ctxMatchesAtLevel(s.ctx, ctx, level)) group.push_back(s);
            }
            if (group.size() >= 3) {
                groupLevel = level;
                break;
            }
        }
    }

    const BuiltinFormula builtin = builtinFormula(ctx);
    const double builtinBase = builtinSeconds(builtin, ctx);
    if (groupLevel < 0 || group.size() < 3) {
        out.ok = true;
        out.fromDefault = true;
        out.sampleCount = static_cast<int>(group.size());
        out.modelName = "fallback";
        out.formula = builtinFormulaTextFor(ctx);
        out.groupLevel = -1;
        out.seconds = builtinBase;
        return out;
    }
    if (group.size() < static_cast<size_t>(kMinModelSamples)) {
        // v3.15.x：3~4 条样本不足以选曲线，但也不该取"常数中位数"（扫描量跨度大时误差极大）。
        //   用内置速率公式 + 本组样本的中位缩放比校准，样本够多后再切换真实模型。
        std::vector<double> ratios;
        for (const auto& s2 : group) {
            const double bx = builtinSeconds(builtin, s2.ctx);
            if (bx > 1e-6) ratios.push_back((s2.totalMs / 1000.0) / bx);
        }
        double scale = ratios.empty() ? 1.0 : median(ratios);
        scale = std::clamp(scale, 0.15, 6.0);
        out.ok = true;
        out.fromDefault = false;
        out.modelName = "fallback-calibrated";
        out.groupLevel = groupLevel;
        out.sampleCount = static_cast<int>(group.size());
        out.seconds = builtinBase * scale;
        out.formula = builtinFormulaTextFor(ctx) + " × calibrated";
        if (out.seconds < 0.05) out.seconds = 0.05;
        if (ratios.size() >= 3) {
            out.hasInterval = true;
            out.lowSec = out.seconds * std::clamp(quantile(ratios, 0.10) / scale, 0.2, 5.0);
            out.highSec = out.seconds * std::clamp(quantile(ratios, 0.90) / scale, 0.2, 20.0);
            if (out.highSec < out.lowSec) std::swap(out.highSec, out.lowSec);
        }
        return out;
    }
    (void)key;

    std::vector<Pt> pts;
    pts.reserve(group.size());
    double xMax = 0.0;
    for (const auto& s : group) {
        Pt p;
        p.x = static_cast<double>((std::max)(int64_t{ 0 }, s.ctx.workChunks));
        p.y = s.totalMs / 1000.0;
        xMax = (std::max)(xMax, p.x);
        pts.push_back(p);
    }
    for (auto& p : pts) p.t = xMax > 0.0 ? p.x / xMax : 0.0;
    std::sort(pts.begin(), pts.end(), [](const Pt& a, const Pt& b) { return a.x < b.x; });

    const double px = static_cast<double>((std::max)(int64_t{ 0 }, ctx.workChunks));
    Fit chosen = selectBestModel(pts);
    // 外推保护：二次/分段模型在训练 x 范围外会剧烈跑偏；目标值超出训练范围 2 倍时退回线性。
    if (pts.size() >= 2 && (px < pts.front().x * 0.5 || px > pts.back().x * 2.0)) {
        if (chosen.kind >= 3 || chosen.kind == 0) {
            Fit lin = fitLinear(pts);
            if (lin.valid) chosen = lin;
        }
    }

    out.ok = true;
    out.modelName = chosen.name;
    out.formula = "fitted(" + chosen.name + ")";
    out.fromDefault = false;
    out.sampleCount = static_cast<int>(group.size());
    out.groupLevel = groupLevel;
    double pred = chosen.eval(px, xMax);
    if (!std::isfinite(pred)) pred = 0.0;
    out.seconds = (std::max)(0.05, pred);

    // 交叉验证残差分位数 → 区间（样本 >=3 才有）
    if (group.size() >= 3) {
        std::vector<double> signedRes;
        const int k = static_cast<int>((std::min)(size_t{ 5 }, pts.size()));
        for (int fold = 0; fold < k; ++fold) {
            std::vector<Pt> train;
            std::vector<Pt> test;
            double trainMax = 0.0;
            for (size_t i = 0; i < pts.size(); ++i) {
                if (static_cast<int>(i % static_cast<size_t>(k)) == fold)
                    test.push_back(pts[i]);
                else
                    train.push_back(pts[i]);
            }
            for (const auto& p : train) trainMax = (std::max)(trainMax, p.x);
            if (train.size() < 2 || test.empty()) continue;
            Fit f;
            if (chosen.kind == 0) f = fitConstant(train);
            else if (chosen.kind == 1) f = fitLinear(train);
            else if (chosen.kind == 2) f = fitLog(train);
            else if (chosen.kind == 3) f = fitQuadratic(train, trainMax);
            else f = fitPiecewise(train, trainMax);
            if (!f.valid) continue;
            for (const auto& p : test) {
                const double predTest = (std::max)(0.0, f.eval(p.x, trainMax));
                signedRes.push_back(p.y - predTest);
            }
        }
        if (signedRes.size() >= 3) {
            const double lo = quantile(signedRes, 0.10);
            const double hi = quantile(signedRes, 0.90);
            out.hasInterval = true;
            out.lowSec = (std::max)(0.0, out.seconds + lo);
            out.highSec = (std::max)(out.lowSec, out.seconds + hi);
        }
    }
    return out;
}

std::string TimingModel::diagnosticsReport() const
{
    std::vector<TimingSample> samples;
    {
        auto& impl = sharedImpl();
        std::lock_guard<std::mutex> lk(impl.mu);
        samples = impl.samples;
    }
    std::map<std::string, std::vector<TimingSample>> groups;
    for (const auto& s : samples) {
        if (s.cancelled || s.totalMs <= 0.0) continue;
        groups[s.ctx.deviceKey + "|" + contextKey(s.ctx)].push_back(s);
    }
    std::vector<std::pair<std::string, std::vector<TimingSample>>> ordered(groups.begin(), groups.end());
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
        if (a.second.size() != b.second.size()) return a.second.size() > b.second.size();
        return a.first < b.first;
    });
    std::ostringstream os;
    os << "timing samples: total=" << samples.size() << " groups=" << ordered.size() << "\n";
    os << "groups with n>=8: ";
    int fitGroups = 0, fallbackGroups = 0;
    for (const auto& g : ordered)
        if (g.second.size() >= 8) ++fitGroups;
    for (const auto& g : ordered)
        if (g.second.size() < 3) ++fallbackGroups;
    os << fitGroups << ", groups with n<3 (fallback): " << fallbackGroups << "\n";
    os << "group | n | model | MAPE50 | MAPE90 | x-range(s) | y-range(s)\n";
    for (const auto& entry : ordered) {
        const auto& g = entry.second;
        if (g.size() < 3) {
            os << entry.first << " | " << g.size() << " | fallback | - | - | - | -\n";
            continue;
        }
        std::vector<Pt> pts;
        pts.reserve(g.size());
        for (const auto& s : g) {
            Pt p;
            p.x = static_cast<double>((std::max)(int64_t{ 0 }, s.ctx.workChunks));
            p.y = s.totalMs / 1000.0;
            pts.push_back(p);
        }
        std::sort(pts.begin(), pts.end(), [](const Pt& a, const Pt& b) { return a.x < b.x; });
        const Fit model = selectBestModel(pts);
        std::string modelName =
            g.size() >= static_cast<size_t>(kMinModelSamples) ? model.name : "constant";
        std::vector<double> errs;
        for (size_t i = 0; i < pts.size(); ++i) {
            std::vector<Pt> train;
            for (size_t j = 0; j < pts.size(); ++j)
                if (j != i) train.push_back(pts[j]);
            if (train.size() < 2) continue;
            const Fit f = train.size() >= static_cast<size_t>(kMinModelSamples)
                              ? selectBestModel(train)
                              : fitConstant(train);
            double trainMax = 0.0;
            for (const auto& p : train) trainMax = (std::max)(trainMax, p.x);
            if (pts[i].y <= 0.0) continue;
            const double pred = (std::max)(0.01, f.eval(pts[i].x, trainMax));
            errs.push_back(std::abs(pred - pts[i].y) / pts[i].y * 100.0);
        }
        const double mape50 = quantile(errs, 0.50);
        const double mape90 = quantile(errs, 0.90);
        char xr[96], yr[96];
        std::snprintf(xr, sizeof(xr), "%.3g..%.3g", pts.front().x, pts.back().x);
        std::snprintf(yr, sizeof(yr), "%.3g..%.3g", pts.front().y, pts.back().y);
        os << entry.first << " | " << g.size() << " | " << modelName << " | " << mape50 << " | "
           << mape90 << " | " << xr << " | " << yr << "\n";
    }
    return os.str();
}

} // namespace slime
