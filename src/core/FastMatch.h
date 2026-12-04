// FastMatch.h - v3.3.0 AVX2 加速内核（严格图案匹配）
//
// 说明：实现位于独立编译单元 FastMatch.cpp（仅该文件启用 /arch:AVX2 或 -mavx2），
// 所有函数在运行时先由 cpuHasAvx2() 检查；不可用时调用方走标量实现（完全等价）。
// 头文件不暴露任何 SIMD 类型，可被 Qt 无关的核心引擎安全包含。
// v3.15.0：方形密度搜索删除后，密度 g×g 计数/滑窗内核一并删除，只保留严格匹配内核。
#pragma once

#include <cstdint>

namespace slime {

// 运行时 AVX2 检测（OSXSAVE + XCR0 YMM + CPUID.7.EBX.AVX2），结果缓存
bool cpuHasAvx2() noexcept;

// ---- 严格匹配：整行一次处理 ----
// 对锚点行 az 的全部窗口（x ∈ [axMin, axMax]）逐窗口输出标记（1=匹配，0=不匹配）。
// rows 为 az..az+rowCount-1 各行位图首地址；outFlags 长度须 ≥ axMax-axMin+1。
// 适用：图案行多且每行约束少（行通过率高）时优于标量早退；引擎按图案特征自适应选择。
void strictRowAvx2(const uint64_t* const* rows, const uint64_t* enf, const uint64_t* grn,
                   int rowCount, int wpr, int x0, int axMin, int axMax, uint64_t colMask,
                   unsigned char* outFlags) noexcept;

} // namespace slime
