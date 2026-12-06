// TimingModel.h - v3.15.x：本地耗时样本 + 自动模型选择（Qt 无关）
//
// 目标：用使用者本机的历史搜索样本，自动拟合「扫描量 -> 总耗时」函数，并给出置信区间。
// 不使用任何预定义固定公式作为主路径：模型在 constant/linear/log/quadratic/piecewise 中
// 用交叉验证选优；无本地样本时返回 ok=false/noLocalData，不显示模拟耗时；
// 仅有 1~4 条本地样本时用内置粗估做校准（fromDefault 仅表示该校准路径）。
// 数据只存本机（timing_samples.tsv），不上传。
#pragma once

#include "core/SlimeEngine.h"

#include <cstdint>
#include <string>
#include <vector>

namespace slime {

enum class TimingKind : uint8_t {
    Window = 0,   // 普通窗口搜索
    Ring = 1,     // 环形挂机点搜索
};

// 一次搜索的预测上下文。workChunks 是"代表扫描量"：
//   - Window：实际扫描/缓存命中的区块数
//   - Ring：sourceClass=1(GPU 预筛) 时为预筛范围面积；sourceClass=2(缓存命中) 时 0；
//           sourceClass=0(快速抽样) 时为抽样点数。
struct TimingContext {
    TimingKind kind = TimingKind::Window;
    Version version = Version::Java;
    int sourceClass = 0;   // Window: 0=CPU, 1=GPU；Ring: 0=快速抽样, 1=GPU预筛, 2=缓存/种子缓存命中
    int variant = 0;       // Ring: 0=快速 1=精确 2=自动预筛 3=k3；Window: 0
    bool gpuUsed = false;
    bool cacheUsed = false;
    int threads = 1;
    int64_t workChunks = 0;
    int64_t targetCount = 1;
    std::string deviceKey;   // 空 = 调用方在用当前设备
};

struct TimingSample {
    int64_t timestamp = 0;
    std::string appVersion;
    TimingContext ctx;
    // 阶段耗时（毫秒；-1=未知）
    double prescanMs = -1.0;
    double matchMs = -1.0;
    double refineMs = -1.0;
    double sortMs = -1.0;
    double totalMs = 0.0;
    bool cancelled = false;
};

struct TimingPrediction {
    bool ok = false;            // false = 无本地样本/无匹配分组，不应显示模拟耗时
    bool noLocalData = false;   // true = 当前设备/配置没有可用本地样本
    bool hasInterval = false;
    bool fromDefault = false;   // true = 样本不足，使用内置粗估表做校准（仅在有本地样本时）
    double seconds = 0.0;
    double lowSec = 0.0;
    double highSec = 0.0;
    int sampleCount = 0;
    std::string modelName;      // fallback/constant/linear/log/quadratic/piecewise
    std::string formula;        // 内置公式文本（如 T = 6.19 + 1.386e-11 × N），便于日志/校验
    int groupLevel = 0;         // 命中层级：1=精确分组 2=放宽目标数 3=再放宽线程 4=再放宽缓存；-1=内置粗估
};

class TimingModel {
public:
    static TimingModel& instance();

    // 本机设备指纹（CPU 标识 + 物理核 + 内存档位；GPU 名由调用方附加）。
    static std::string currentDeviceKey(const std::string& gpuName);

    // 样本文件（TSV）。空 = 当前工作目录/timing_samples.tsv。
    void setStoragePath(const std::string& path);
    std::string storagePath() const;
    void load();
    bool save() const;
    void clearSamples();
    int sampleCount() const;

    // 记录一条样本（自动落盘；超过上限丢弃最旧）。
    void observe(const TimingSample& sample);

    // 预测（只读；按 kind/version/sourceClass/设备 分组）。
    TimingPrediction predict(const TimingContext& ctx) const;

    // 离线诊断：按精确分组做留一交叉验证，输出每个分组的样本数/模型/MAPE。
    std::string diagnosticsReport() const;

    // 自检/离线工具：直接注入/读取样本（不写文件）。
    void addSamplesForTest(const std::vector<TimingSample>& samples);
    std::vector<TimingSample> samplesForTest() const;
    static std::string contextKey(const TimingContext& ctx);
    // 内置组合公式文本（供日志/自检；同一 ctx 与 predict 的内置回退一致）。
    static std::string builtinFormulaText(const TimingContext& ctx);
    // 仅用于诊断/测试：内置粗估的秒数（正常 UI 无本地样本时不再展示它）。
    static double builtinEstimateSeconds(const TimingContext& ctx);
    static std::string deviceKeyForTest(int variant);

private:
    TimingModel() = default;
};

} // namespace slime
