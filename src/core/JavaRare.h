// JavaRare.h - Java nextInt(10) 稀有拒绝命中坐标求解（独立实现）
//
// 思路来源：li_zi_O_o / SlimeFinder 的“rare rejection separation”公开优化说明。
// 本项目只借鉴思路并独立实现；不复制其源代码/表格。
#pragma once
#include <cstdint>
#include <vector>
namespace slime {
struct JavaRareHit { int32_t x=0; int32_t z=0; };
// 返回 [minX,maxX]×[minZ,maxZ] 内，首抽落入 Java nextInt(10) 拒绝区间、
// 重抽后最终判定为史莱姆的区块坐标。结果无序。
std::vector<JavaRareHit> findJavaRareHits(int64_t worldSeed, int32_t minX, int32_t maxX,
                                          int32_t minZ, int32_t maxZ);
} // namespace slime
