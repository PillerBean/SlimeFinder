// gpu_selftest_test.cpp - v3.19.0（strict-backend）GPU 严格自检测试
//
// 覆盖：
//   1) 本机真实 GPU（AMD RX6750GRE）：GpuSession::selfCheck() / GpuScanAdapter::selfCheck()
//      必须通过；报告必须覆盖全部 28 个必需内核与关键数值 parity；selfCheckPassed() 语义。
//   2) 强制 CPU 设备（SLIME_GPU_FORCE_CPU_DEVICE=1）：init 必须失败且给出明确中文错误，
//      available()/isGpuDevice() 为 false，createGpuScanAdapter 返回 nullptr。
//      另用 SLIME_GPU_TEST_SPOOF_CPU_TYPE=1 把真实 GPU 的 CL_DEVICE_TYPE 伪装成 CPU，
//      验证 init 按设备自身类型拒绝（不信任枚举类型；不依赖机器上存在 OpenCL CPU 设备）。
//   3) 缺必需内核（SLIME_GPU_DISABLE_KERNELS=...）：init 可成功（保留诊断），但 selfCheck
//      必须失败并点名缺失内核；单缺（window_scores，含 adapter 转发）与全缺（26 个可选内核）
//      两种场景；主内核 scan_java_slime / scan_bedrock_slime 缺失时 init 直接失败。
//   4) 环境恢复后重新 selfCheck 通过（无粘滞状态）。
//
// 用法：slime_gpu_selftest.exe [--require-gpu]
//   默认：无真实 GPU 时打印 [SKIP] 并 exit 0（非 GPU 机器不阻断 CI）。
//   --require-gpu 或 SLIME_REQUIRE_GPU=1：无真实 GPU 视为失败（本机验证用）。
// 退出码：0 = 全部通过（或非严格模式 SKIP）；1 = 存在失败项。
//
// 注：SLIME_GPU_FORCE_CPU_DEVICE / SLIME_GPU_DISABLE_KERNELS 仅为本测试/诊断用开关，
//     默认不设置；本测试开始时会保存并临时清除它们，结束时恢复。

#include "core/SlimeEngine.h" // slime::GpuScan（适配器基类完整定义）
#include "gpu/GpuScanAdapter.h"
#include "gpu/GpuSession.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using slimegpu::GpuSession;

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what)
{
    ++g_checks;
    if (ok) {
        std::printf("  [PASS] %s\n", what.c_str());
    } else {
        ++g_failures;
        std::printf("  [FAIL] %s\n", what.c_str());
    }
}

std::string envGet(const char* name)
{
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

void envSet(const char* name, const std::string& value)
{
#ifdef _WIN32
    _putenv_s(name, value.c_str()); // 空串 = 删除该变量（MSVC 语义）
#else
    if (value.empty()) unsetenv(name);
    else setenv(name, value.c_str(), 1);
#endif
}

// 作用域环境变量：析构时恢复原值（原本不存在则删除）。
class ScopedEnvVar {
public:
    ScopedEnvVar(const char* name, const char* value) : m_name(name)
    {
        const char* old = std::getenv(name);
        if (old != nullptr) {
            m_hadOld = true;
            m_old = old;
        }
        envSet(name, value ? std::string(value) : std::string());
    }
    ~ScopedEnvVar() { envSet(m_name.c_str(), m_hadOld ? m_old : std::string()); }
    ScopedEnvVar(const ScopedEnvVar&) = delete;
    ScopedEnvVar& operator=(const ScopedEnvVar&) = delete;

private:
    std::string m_name;
    std::string m_old;
    bool m_hadOld = false;
};

std::vector<std::string> splitComma(const std::string& s)
{
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= s.size()) {
        const size_t comma = s.find(',', pos);
        const size_t end = (comma == std::string::npos) ? s.size() : comma;
        if (end > pos) out.push_back(s.substr(pos, end - pos));
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    return out;
}

const char* const kAllRequiredKernels[] = {
    "scan_java_slime",         "scan_java_words",           "scan_java_words_phase4",
    "scan_java_words_phase8",  "scan_java_words_phase15",   "scan_bedrock_slime",
    "scan_bedrock_words",      "annulus_cov",               "density_stream",
    "density_stream_h1",       "dens_h1_phase_fill1",       "dens_h1_phase_fill15",
    "dens_h1_phase_stage1",    "dens_h1_phase_stage15",     "dens_h1_phase_stage15fast",
    "dens_h1_phase_stagec15",  "dens_h1_phase_fillc15",     "pack_h1_compact",
    "pattern_stream",          "sample_ring_scores",        "sample_ring_scores_weighted",
    "window_scores",           "multi_farm_top_candidates", "biome_weights_grid",
    "fast_eval_positions",     "multi_farm_micro_prefix_rows",
    "multi_farm_micro_prefix_cols", "multi_farm_local_search",
};

// 除 scan_java_slime / scan_bedrock_slime（init 必须成功创建）之外的 26 个可选内核。
const char* const kOptionalKernelsCsv =
    "scan_java_words,scan_java_words_phase4,scan_java_words_phase8,scan_java_words_phase15,"
    "scan_bedrock_words,annulus_cov,density_stream,density_stream_h1,"
    "dens_h1_phase_fill1,dens_h1_phase_fill15,dens_h1_phase_stage1,dens_h1_phase_stage15,"
    "dens_h1_phase_stage15fast,dens_h1_phase_stagec15,dens_h1_phase_fillc15,"
    "pack_h1_compact,pattern_stream,sample_ring_scores,sample_ring_scores_weighted,window_scores,"
    "multi_farm_top_candidates,biome_weights_grid,fast_eval_positions,"
    "multi_farm_micro_prefix_rows,multi_farm_micro_prefix_cols,multi_farm_local_search";

void testRealGpuSelfCheck()
{
    std::printf("\n--- 1) 本机真实 GPU：GpuSession 严格自检 ---\n");
    GpuSession s;
    std::string err;
    if (!s.init(&err)) {
        std::printf("  [SKIP] GpuSession::init 失败（无可用真实 GPU）：%s\n", err.c_str());
        return;
    }
    check(s.available(), "init 后 available()==true");
    check(s.isGpuDevice(), "GpuSession::isGpuDevice()==true（CL_DEVICE_TYPE_GPU，非 CPU 设备）");
    check(s.device().isGpu, "device().isGpu==true");
    check(!s.selfCheckPassed(), "init 后 selfCheckPassed()==false（尚未自检）");
    const std::string devName = s.device().name;

    std::string report, scerr;
    const auto t0 = std::chrono::steady_clock::now();
    const bool sc = s.selfCheck(&report, &scerr);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::printf("%s", report.c_str());
    std::printf("  [INFO] 本次 selfCheck 用时 %.1f ms（含全部 GPU 执行 + CPU 对拍 + 64MiB 分配回读探针）\n", ms);
    check(sc, "GpuSession::selfCheck() 在真实 GPU 上通过" + (scerr.empty() ? "" : "（err=" + scerr + "）"));
    check(scerr.empty(), "自检通过时 err 为空");
    check(s.selfCheckPassed(), "自检通过后 selfCheckPassed()==true");
    check(report.find("[FAIL]") == std::string::npos, "自检报告无 FAIL 项");
    check(report.find("结果: PASS") != std::string::npos, "自检报告结论为 PASS");

    std::string notInReport;
    for (const char* name : kAllRequiredKernels) {
        if (report.find(name) == std::string::npos) {
            if (!notInReport.empty()) notInReport += ",";
            notInReport += name;
        }
    }
    check(notInReport.empty(), "自检报告覆盖全部 28 个必需内核" +
                                   (notInReport.empty() ? std::string() : "（缺: " + notInReport + "）"));
    check(report.find("设备类型校验") != std::string::npos, "自检报告包含设备类型（真实 GPU）检查");
    check(report.find("Java-A 字节扫描") != std::string::npos &&
              report.find("Java-A 打包字扫描") != std::string::npos &&
              report.find("Bedrock-A(w=129→wpr=3) 字节扫描") != std::string::npos &&
              report.find("Bedrock-A(w=129→wpr=3) 打包字扫描") != std::string::npos,
          "自检覆盖 Java/Bedrock 字节 + 打包字扫描（含负坐标/非 64 对齐/负种子）");
    check(report.find("scan_java_words_phase4/8/15：") != std::string::npos,
          "自检覆盖 scan_java_words_phase4/8/15 相位复用内核 parity");
    check(report.find("window_scores：") != std::string::npos, "自检覆盖 window_scores parity");
    check(report.find("multi_farm_top_candidates：") != std::string::npos &&
              report.find("poolN=1") != std::string::npos && report.find("poolN=16") != std::string::npos &&
              report.find("poolN=32") != std::string::npos && report.find("poolN=64") != std::string::npos,
          "自检覆盖 multi_farm_top_candidates parity（poolN=1/16/32/64，并列/负原点/越界/填充）");
    check(report.find("fast_eval_positions：") != std::string::npos,
          "自检覆盖 fast_eval_positions parity（候选池+2 轮交换+容斥并集；共享/逐位置前缀）");
    check(report.find("multi_farm_local_search：") != std::string::npos &&
              report.find("pick,poolN") != std::string::npos,
          "自检覆盖 multi_farm_local_search parity（K<=8/K>8、poolN>32、并列/多趟交换）");
    check(report.find("biome_weights_grid：") != std::string::npos &&
              report.find("cl_khr_fp64") != std::string::npos,
          "自检覆盖 biome_weights_grid parity 与 cl_khr_fp64 能力项");
    check(report.find("sample_ring_scores：") != std::string::npos, "自检覆盖 sample_ring_scores parity");
    check(report.find("sample_ring_scores_weighted：") != std::string::npos,
          "自检覆盖 sample_ring_scores_weighted parity");
    check(report.find("annulus_cov：") != std::string::npos, "自检覆盖 annulus_cov parity");
    check(report.find("pattern_stream：") != std::string::npos, "自检覆盖 pattern_stream parity");
    check(report.find("density_stream 窗口计数") != std::string::npos, "自检覆盖 density_stream 窗口计数 parity");
    check(report.find("density_stream_h1 窗口计数") != std::string::npos ||
              report.find("density_stream_h1 数值对拍") != std::string::npos,
          "自检覆盖 density_stream_h1（默认启用 H1 时执行 parity，或明确报告环境禁用）");
    check(report.find("H1 相位 nBand=1") != std::string::npos && report.find("H1 相位 nBand=15") != std::string::npos,
          "自检覆盖 H1 相位 fill1/stage1 与 fill15/stage15 parity");
    check(report.find("pack_h1_compact：") != std::string::npos, "自检覆盖 pack_h1_compact parity");
    check(report.find("分配/回读探针：") != std::string::npos && report.find("逐字一致") != std::string::npos,
          "自检覆盖有界分配/写入/回读探针");
    check(report.find(devName) != std::string::npos || devName.empty(), "自检报告含设备名称: " + devName);

    // 幂等性：再次自检仍通过。
    std::string report2, err2;
    check(s.selfCheck(&report2, &err2), "再次 selfCheck() 仍通过（幂等）");
    check(s.selfCheckPassed(), "再次通过后 selfCheckPassed()==true");

    // 失效标志语义：invalidateSelfCheck() 后为 false，重新自检可恢复。
    s.invalidateSelfCheck();
    check(!s.selfCheckPassed(), "invalidateSelfCheck() 后 selfCheckPassed()==false");
    std::string report3, err3;
    check(s.selfCheck(&report3, &err3), "失效后重新 selfCheck() 通过");
    check(s.selfCheckPassed(), "重新通过后 selfCheckPassed()==true");
}

void testAdapterForwarding()
{
    std::printf("\n--- 2) GpuScanAdapter：isGpuDevice / selfCheck 转发 ---\n");
    std::string err;
    std::unique_ptr<slime::GpuScan> gpu = slimegpu::createGpuScanAdapter(&err);
    if (!gpu) {
        std::printf("  [SKIP] createGpuScanAdapter 失败（无可用真实 GPU）：%s\n", err.c_str());
        return;
    }
    check(gpu->available(), "adapter available()==true");
    check(gpu->isGpuDevice(), "GpuScanAdapter::isGpuDevice()==true（转发到真实 GPU 身份）");
    std::string report, scerr;
    const bool ok = gpu->selfCheck(&report, &scerr);
    check(ok, "GpuScanAdapter::selfCheck() 通过（转发到 GpuSession）" + (scerr.empty() ? "" : "（err=" + scerr + "）"));
    check(scerr.empty(), "adapter selfCheck 成功时 err 为空");
    check(report.find("结果: PASS") != std::string::npos, "adapter selfCheck 返回报告为 PASS");
}

void testCpuDeviceRejected()
{
    std::printf("\n--- 3) 强制 CPU 设备（SLIME_GPU_FORCE_CPU_DEVICE=1）必须被拒绝 ---\n");
    {
        ScopedEnvVar forceCpu("SLIME_GPU_FORCE_CPU_DEVICE", "1");
        GpuSession cpu;
        std::string err;
        const bool ok = cpu.init(&err);
        check(!ok, "仅枚举 OpenCL CPU 设备时 init 必须失败（绝不回退 CPU）");
        check(err.find("CPU") != std::string::npos, "init 错误信息明确提到 CPU: " + err);
        check(err.find("拒绝") != std::string::npos || err.find("不回退") != std::string::npos,
              "init 错误信息说明「拒绝/不回退 CPU」");
        check(!cpu.available(), "CPU 被拒后 available()==false");
        check(!cpu.isGpuDevice(), "CPU 被拒后 isGpuDevice()==false");
        check(!cpu.selfCheckPassed(), "CPU 被拒后 selfCheckPassed()==false");

        std::string aerr;
        std::unique_ptr<slime::GpuScan> adapter = slimegpu::createGpuScanAdapter(&aerr);
        check(!adapter, "CPU 设备被拒时 createGpuScanAdapter 返回 nullptr");
        check(aerr.find("CPU") != std::string::npos || aerr.find("不回退") != std::string::npos,
              "adapter 失败原因同样明确: " + aerr);
    }

    // 本机没有 OpenCL CPU 运行时（上面 force 枚举 CPU 时找不到设备），因此再模拟
    // 「驱动把 CPU 设备列在 GPU 查询结果中」：把真实 GPU 的 CL_DEVICE_TYPE 视作 CPU，
    // 必须命中「设备自身类型非 GPU → 拒绝并列出设备」分支。
    {
        ScopedEnvVar spoof("SLIME_GPU_TEST_SPOOF_CPU_TYPE", "1");
        GpuSession s;
        std::string e;
        const bool initOk = s.init(&e);
        check(!initOk, "模拟 CL_DEVICE_TYPE=CPU 的设备时 init 必须失败（不信任 GPU 枚举结果）");
        check(e.find("CPU") != std::string::npos && e.find("拒绝") != std::string::npos,
              "模拟 CPU 类型设备被明确拒绝: " + e);
        check(e.find("AMD Radeon") != std::string::npos || e.find("OpenCL CPU 设备") != std::string::npos,
              "拒绝信息列出被拒设备名/设备类型");
        check(!s.available() && !s.isGpuDevice() && !s.selfCheckPassed(),
              "模拟 CPU 类型设备被拒后 available()/isGpuDevice()/selfCheckPassed() 均为 false");
        std::string ae;
        std::unique_ptr<slime::GpuScan> a = slimegpu::createGpuScanAdapter(&ae);
        check(!a, "模拟 CPU 类型设备被拒时 createGpuScanAdapter 返回 nullptr");
    }
}

void testMissingKernelFailsSelfCheck()
{
    std::printf("\n--- 4) 缺必需内核：selfCheck 必须失败并点名（SLIME_GPU_DISABLE_KERNELS） ---\n");
    {
        ScopedEnvVar disable("SLIME_GPU_DISABLE_KERNELS", "window_scores");
        GpuSession s;
        std::string err;
        check(s.init(&err), "禁用 window_scores 后 init 仍成功（留给 selfCheck 强制）: " + err);
        check(s.available() && s.isGpuDevice(), "init 后 available()/isGpuDevice() 仍为 true（可诊断）");
        std::string report, scerr;
        const bool sc = s.selfCheck(&report, &scerr);
        check(!sc, "缺 window_scores 时 selfCheck 必须失败");
        check(scerr.find("window_scores") != std::string::npos, "selfCheck 错误点名 window_scores: " + scerr);
        check(report.find("[FAIL]") != std::string::npos, "selfCheck 报告含 FAIL 项");
        check(report.find("必需内核缺失") != std::string::npos, "selfCheck 报告说明必需内核缺失");
        check(!s.selfCheckPassed(), "自检失败后 selfCheckPassed()==false");
        check(s.available(), "自检失败后 available() 仍为 true（仅诊断；GUI 不注入）");

        std::string aerr;
        std::unique_ptr<slime::GpuScan> adapter = slimegpu::createGpuScanAdapter(&aerr);
        check(adapter != nullptr, "缺可选内核时 createGpuScanAdapter 仍可返回（等 selfCheck 把关）");
        if (adapter) {
            check(adapter->available() && adapter->isGpuDevice(), "失败 adapter 的 available()/isGpuDevice() 仍反映硬件");
            std::string r2, e2;
            check(!adapter->selfCheck(&r2, &e2), "adapter::selfCheck 转发缺失内核失败");
            check(e2.find("window_scores") != std::string::npos, "adapter selfCheck 错误点名 window_scores: " + e2);
        }
    }

// 26 个可选内核全部缺失：一次 init，selfCheck 必须把 26 个名字全部列出（证明必需清单完整）。
    {
        ScopedEnvVar disable("SLIME_GPU_DISABLE_KERNELS", kOptionalKernelsCsv);
        GpuSession s;
        std::string err;
        const bool initOk = s.init(&err);
    check(initOk, "26 个可选内核全部禁用时 init 仍成功");
        if (initOk) {
            std::string report, scerr;
            const bool sc = s.selfCheck(&report, &scerr);
    check(!sc, "26 个可选内核全部缺失时 selfCheck 必须失败");
            const std::vector<std::string> names = splitComma(kOptionalKernelsCsv);
    check(names.size() == 26, "测试清单含 26 个可选内核");
            std::string notNamed;
            for (const auto& n : names) {
                if (scerr.find(n) == std::string::npos) {
                    if (!notNamed.empty()) notNamed += ",";
                    notNamed += n;
                }
            }
    check(notNamed.empty(), "selfCheck 错误点名全部 26 个缺失内核" +
                                        (notNamed.empty() ? std::string() : "（未点名: " + notNamed + "）"));
    check(scerr.find("26 个") != std::string::npos, "selfCheck 报告缺失计数 26: " + scerr);
            check(report.find("[FAIL]") != std::string::npos, "全缺报告含 FAIL 项");
            check(!s.selfCheckPassed(), "全缺自检后 selfCheckPassed()==false");
        }
    }

    // 主内核（init 阶段即强制）缺失：init 直接失败。
    for (const char* mandatory : {"scan_java_slime", "scan_bedrock_slime"}) {
        ScopedEnvVar disable("SLIME_GPU_DISABLE_KERNELS", mandatory);
        GpuSession s;
        std::string err;
        const bool initOk = s.init(&err);
        check(!initOk, std::string("禁用主内核 ") + mandatory + " 时 init 直接失败");
        check(err.find(mandatory) != std::string::npos,
              std::string("init 错误点名主内核 ") + mandatory + ": " + err);
        check(!s.available() && !s.isGpuDevice(), std::string("主内核缺失后 available()/isGpuDevice() 为 false: ") + mandatory);
    }
}

void testEnvRestoredAndFreshPass()
{
    std::printf("\n--- 5) 环境恢复后全新会话自检通过（无粘滞失败状态） ---\n");
    GpuSession s;
    std::string err;
    if (!s.init(&err)) {
        check(false, "环境恢复后重新 init 失败: " + err);
        return;
    }
    std::string report, scerr;
    const bool ok = s.selfCheck(&report, &scerr);
    check(ok, "恢复环境后新会话 selfCheck 通过" + (scerr.empty() ? "" : "（err=" + scerr + "）"));
    check(s.selfCheckPassed(), "新会话 selfCheckPassed()==true");
    check(envGet("SLIME_GPU_FORCE_CPU_DEVICE").empty(), "SLIME_GPU_FORCE_CPU_DEVICE 已恢复为空");
    check(envGet("SLIME_GPU_DISABLE_KERNELS").empty(), "SLIME_GPU_DISABLE_KERNELS 已恢复为空");
    check(envGet("SLIME_GPU_TEST_SPOOF_CPU_TYPE").empty(), "SLIME_GPU_TEST_SPOOF_CPU_TYPE 已恢复为空");
    check(envGet("SLIME_GPU_PHASE_WORDS").empty(), "自检临时开启的 SLIME_GPU_PHASE_WORDS 已恢复为空");
    check(envGet("SLIME_H1_PHASE_MIN_EFF").empty(), "自检临时放宽的 SLIME_H1_PHASE_MIN_EFF 已恢复为空");
}

} // namespace

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    bool requireGpu = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--require-gpu") == 0) requireGpu = true;
    }
    if (envGet("SLIME_REQUIRE_GPU") == "1") requireGpu = true;

    std::printf("================ SlimeFinder v3.19.0 GPU 严格自检测试 ================\n");
    std::printf("SLIME_REQUIRE_GPU = %s\n", requireGpu ? "1（无真实 GPU 视为失败）" : "(未设置；无 GPU 时 SKIP)");

    // 测试自身管理诊断开关：先保存并清空外部可能残留的值，退出时恢复。
    ScopedEnvVar guardForceCpu("SLIME_GPU_FORCE_CPU_DEVICE", nullptr);
    ScopedEnvVar guardDisable("SLIME_GPU_DISABLE_KERNELS", nullptr);
    ScopedEnvVar guardSpoof("SLIME_GPU_TEST_SPOOF_CPU_TYPE", nullptr);

    // 先探测本机是否有真实 GPU；无 GPU 时默认 SKIP（不要求非 GPU 机器通过 GPU 测试）。
    {
        GpuSession probe;
        std::string perr;
        const bool probeOk = probe.init(&perr);
        if (!probeOk) {
            if (requireGpu) {
                check(false, "本机必须存在可用真实 GPU（--require-gpu）：" + perr);
            } else {
                std::printf("\n[SKIP] 未找到可用真实 GPU，跳过 GPU 严格自检测试：%s\n", perr.c_str());
                std::printf("（需要本机 GPU 验证时使用 --require-gpu 或 SLIME_REQUIRE_GPU=1）\n");
            }
            std::printf("\n================ 汇总：%d 项检查，%d 项失败 ================\n", g_checks, g_failures);
            return g_failures == 0 ? 0 : 1;
        }
        check(probe.isGpuDevice(), "探测：init 成功会话 isGpuDevice()==true（非 CPU 设备）");
    }

    testRealGpuSelfCheck();
    testAdapterForwarding();
    testCpuDeviceRejected();
    testMissingKernelFailsSelfCheck();
    testEnvRestoredAndFreshPass();

    std::printf("\n================ 汇总：%d 项检查，%d 项失败 ================\n", g_checks, g_failures);
    if (g_failures == 0) std::printf("RESULT: ALL PASS\n");
    else std::printf("RESULT: FAILED (%d)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
