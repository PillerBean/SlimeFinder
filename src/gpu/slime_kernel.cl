// slime_kernel.cl - 史莱姆区块判定 OpenCL 内核（扫描用；v3.2.0 起）
//
// 与 CPU 引擎（src/core/SlimeEngine.cpp）逐位一致：
//   Java 版：LCG 判定（种子合成中的 32 位溢出/符号扩展、48 位 LCG 单步）
//   基岩版：MT19937 完整 init(624) + twist(624) + 首次加扰输出
//
// 全部使用无符号算术/显式位宽（OpenCL C 保证 uint/ulong 模回绕），
// 整数乘不依赖有符号溢出行为，保证跨品牌 GPU 结果一致。
//
// v3.3.1：GPU「密度匹配」内核（scan_*_bitmap / density_count_emit*）的开发已暂停，
//         相关代码（含未完成调试代码）移至 src/gpu/experimental/slime_kernel.cl.wip，
//         作为 v3.4.0 起点；本文件只保留扫描内核（scan_java_slime / scan_bedrock_slime）。
//
// 【重要实现注记 / 教训】Java 判定不要用「uint4 向量化 + 逐分量取用」的写法：实测 AMD
// OpenCL 编译器对 `uint4 z4 = ...; z4 * z4; (long)(int)zz.s0 ...` 这类组合会产生与标量
// 路径不一致的结果（v3.3.1 实验内核自检中 128 行里 127 行与引擎不符，标量路径 0 行不符）。
// 因此扫描路径一律使用已验证的标量 java_is_slime。

// ---------- Java 版辅助 ----------

// int32 符号扩展为 int64（C 语义：保值转换 → 算术右移等价扩展，全平台一致）
static inline long sext32(int v) { return (long)v; }

// 每行基座：worldSeed + se64(int32Mul(cz,cz))*4392871（64 位回绕）+ se64(int32Mul(cz,389711))
static inline ulong java_row_base(long worldSeed, int cz)
{
    uint czu = (uint)cz;
    uint t3u = czu * czu;                     // int32Mul(cz,cz) 低 32 位（无符号回绕）
    long t3s = sext32((int)t3u);              // 符号扩展
    uint t4u = czu * 389711u;                 // int32Mul(cz,389711)
    long t4s = sext32((int)t4u);
    ulong b = (ulong)worldSeed;
    b += (ulong)((ulong)t3s * 4392871UL);      // 64 位回绕乘法（无符号，位模式与 CPU 一致）
    b += (ulong)t4s;
    return b;
}

// x 尾项：se64(int32Mul(int32Mul(x,x),4987142)) + se64(int32Mul(x,5947611))
static inline ulong java_x_tail(int x)
{
    uint xu = (uint)x;
    uint t1u = (xu * xu) * 4987142u;          // (x*x) 与 *4987142 均取低 32 位
    uint t2u = xu * 5947611u;
    return (ulong)(long)(int)t1u + (ulong)(long)(int)t2u;
}

// v3.7.7：GPU 的整数除法/取模是模拟的（很贵），这里用魔数乘法判定 bits % 10 == 0
static inline int mod10_is_zero(uint bits)
{
    // bits ∈ [0, 2^31)；%10==0 ⇔ 偶数且 %5==0。
    // 32 位模逆 5^{-1}=0xCCCCCCCD；x 为 5 的倍数 ⇔ x*inv5 (mod 2^32) <= (2^32-1)/5。
    // 比 64 位乘 + q*10 少一次 64 位乘法/乘法。
    if ((bits & 1u) != 0u) return 0;
    return ((bits * 0xCCCCCCCDu) <= 0x33333333u) ? 1 : 0;
}

// v3.16.x: Java nextInt(10) rare-rejection redraw (bits >= 2147483640).
//   The common path stays branchless; only the ~3.7e-9 rare states enter this loop.
static inline int java_mod10_from_lcg(ulong lcg, uint bits)
{
    if (__builtin_expect(bits >= 2147483640u, 0)) {
        const ulong kMask = 0xFFFFFFFFFFFFUL;
        ulong s = lcg & kMask;
        for (;;) {
            s = (s * 0x5DEECE66DUL + 0xBUL) & kMask;
            const uint b = (uint)(s >> 17u);
            const uint v = b % 10u;
            if (b - v + 9u < 0x80000000u) return v == 0 ? 1 : 0;
        }
    }
    return mod10_is_zero(bits);
}

// 判定：s ^= 987234911 → JavaRandom.next(31)（单步 LCG，31 位无符号 → 无拒绝循环）→ %10==0
// v3.7.7：48 位 LCG 乘法改用 32 位乘法拼装（GPU 的 64×64 乘法是模拟的，很慢），
//   并且把「行基座」（只与 cz 有关）提到每行算一次，避免每区块重复 64 位乘法。
static inline ulong java_lcg48(ulong x) // x < 2^48；返回 (x * MULT + 0xB) & (2^48-1)
{
    const uint kMlo = 0xDEECE66Du;   // MULT 低 32 位
    const uint kMhi = 5u;            // MULT 高 32 位
    const uint kMlo16 = 0xE66Du;     // MULT 低 16 位
    const uint lo = (uint)x;                     // 低 32 位
    const uint hi = (uint)(x >> 32) & 0xFFFFu;   // 高 16 位（x < 2^48）
    const ulong p1 = (ulong)lo * (ulong)kMlo;    // 32×32→64，单条 mad
    const uint cross = ((uint)(lo * kMhi) + (uint)(hi * kMlo16)) & 0xFFFFu;
    return (p1 + ((ulong)cross << 32) + 0xBUL) & 0xFFFFFFFFFFFFUL;
}

static inline int java_is_slime_from_base(ulong rowBase, int cx)
{
    ulong s = rowBase + java_x_tail(cx);
    s ^= 987234911UL;
    const ulong lcg = java_lcg48((s ^ 0x5DEECE66DUL) & 0xFFFFFFFFFFFFUL);
    const uint bits = (uint)(lcg >> 17);
    return java_mod10_from_lcg(lcg, bits);
}

static inline int java_is_slime(long worldSeed, int cx, int cz)
{
    return java_is_slime_from_base(java_row_base(worldSeed, cz), cx);
}

// v3.8.3：尾项用差分递推（每区块 3 次加法替代 3 次乘法），状态拆成两个 uint32。
//   t1(x) = (x^2)*4987142 mod 2^32，t2(x) = x*5947611 mod 2^32，
//   t1(x+1)-t1(x) = (2x+1)*4987142（其差分恒为 2*4987142），t2(x+1)-t2(x) = 5947611。
static inline void java_tail_init(int x, uint* t1, uint* d, uint* t2)
{
    const uint xu = (uint)x;
    *t1 = (xu * xu) * 4987142u;
    *t2 = xu * 5947611u;
    *d = (2u * xu + 1u) * 4987142u;
}

static inline int java_hit_incr(uint baseLo, uint baseHi, uint t1, uint d, uint t2)
{
    (void)d;
    const uint lo = t1 + t2;
    const uint carry = (lo < t1) ? 1u : 0u;
    const int hiTail = (int)carry - (int)(t1 >> 31) - (int)(t2 >> 31);
    const uint sLo = baseLo + lo;
    const uint carry2 = (sLo < baseLo) ? 1u : 0u;
    // v3.15.5：两个 XOR 常量合并成一个（编译器理论上可折叠，显式写出更稳）。
    const uint lcgLo = sLo ^ (987234911u ^ 0xDEECE66Du);
    const uint lcgHi = ((baseHi + (uint)hiTail + carry2) ^ 5u) & 0xFFFFu;
    // v3.15.5：cross 只需要低 16 位 ⇒ lcgLo*5 用「左移+加」代替 32 位乘法
    //   （GPU 上 32 位乘法比加法贵；*5 mod 2^16 与 (<<2)+ 等价，逐位不变）。
    const ulong prod = (ulong)lcgLo * (ulong)0xDEECE66Du;
    const uint cross = ((lcgLo << 2u) + lcgLo + lcgHi * 0xE66Du) & 0xFFFFu;
    // v3.15.5：直接拼出 >>17 后的 31 位，省掉一次 64 位 & 0xFFFFFFFFFFFF。
    const ulong a = prod + 0xBUL;
    const uint bits = ((uint)a >> 17u) + ((((uint)(a >> 32u) + cross) & 0xFFFFu) << 15u);
    // Rare redraw needs the full 48-bit next state: low p1 + cross<<32.
    return java_mod10_from_lcg((a + ((ulong)cross << 32u)) & 0xFFFFFFFFFFFFUL, bits);
}

// 连续 32 个区块 → 一个 32 位掩码（状态在 t1/d/t2 中前进）
static inline uint java_hits_word32(uint baseLo, uint baseHi, uint* t1, uint* d, uint* t2)
{
    // v3.10.12.8 实测：4 路展开无收益（填充阶段受 int32 乘法吞吐限制），保持简单循环。
    uint bits = 0u;
    uint l1 = *t1, dd = *d, l2 = *t2;
    for (int b = 0; b < 32; ++b) {
        bits |= (uint)java_hit_incr(baseLo, baseHi, l1, dd, l2) << b;
        l1 += dd;
        dd += 2u * 4987142u;
        l2 += 5947611u;
    }
    *t1 = l1;
    *d = dd;
    *t2 = l2;
    return bits;
}

// ---------- 基岩版辅助 ----------

// MT19937：init(624) + twist(624) + 首次加扰（与 CPU 引擎逐位一致；保留作对照/回退）
static inline int bedrock_is_slime(int cx, int cz)
{
    uint seed = ((uint)cx * 0x1F1F1F1Fu) ^ (uint)cz;
    uint mt[624];
    mt[0] = seed;
    for (int i = 1; i < 624; ++i) {
        mt[i] = 1812433253u * (mt[i - 1] ^ (mt[i - 1] >> 30u)) + (uint)i;
    }
    // twist 三段（无取模版本，与 CPU 相同：i<227 读 mt[i+397]，之后读 mt[i-227]）
    for (int i = 0; i < 227; ++i) {
        uint y = (mt[i] & 0x80000000u) | (mt[i + 1] & 0x7FFFFFFFu);
        mt[i] = mt[i + 397] ^ (y >> 1u) ^ (0x9908B0DFu & (0u - (y & 1u)));
    }
    for (int i = 227; i < 623; ++i) {
        uint y = (mt[i] & 0x80000000u) | (mt[i + 1] & 0x7FFFFFFFu);
        mt[i] = mt[i - 227] ^ (y >> 1u) ^ (0x9908B0DFu & (0u - (y & 1u)));
    }
    {
        uint y = (mt[623] & 0x80000000u) | (mt[0] & 0x7FFFFFFFu);
        mt[623] = mt[396] ^ (y >> 1u) ^ (0x9908B0DFu & (0u - (y & 1u)));
    }
    uint v = mt[0];
    v ^= (v >> 11u);
    v ^= (v << 7u) & 0x9D2C5680u;
    v ^= (v << 15u) & 0xEFC60000u;
    v ^= (v >> 18u);
    return (v % 10u) == 0u ? 1 : 0;
}

// 基岩版代数等价捷径（证明同 src/core/FastMt.cpp 顶部）：
//   首次输出只依赖 twist 之后的 mt[0]，而 twist 第 0 次迭代写入的正是 mt[0]，它读取的
//   三个旧字 mt[0]/mt[1]/mt[397] 此时仍为 init 阶段的原始值，twist 其余迭代不参与首次输出
//   ⇒ 只需 init 递推到 mt[397] 即可，结果与完整 624+624 步逐位相同。
static inline int bedrock_is_slime_fast(int cx, int cz)
{
    uint m0 = ((uint)cx * 0x1F1F1F1Fu) ^ (uint)cz;
    uint m1 = 1812433253u * (m0 ^ (m0 >> 30u)) + 1u;
    uint cur = m1;
    for (uint i = 2u; i <= 397u; ++i) {
        cur = 1812433253u * (cur ^ (cur >> 30u)) + i;
    }
    uint y = (m0 & 0x80000000u) | (m1 & 0x7FFFFFFFu);
    uint v = cur ^ (y >> 1u) ^ (0x9908B0DFu & (0u - (y & 1u)));
    v ^= (v >> 11u);
    v ^= (v << 7u) & 0x9D2C5680u;
    v ^= (v << 15u) & 0xEFC60000u;
    v ^= (v >> 18u);
    return (v % 10u) == 0u ? 1 : 0;
}

// ---------- 扫描内核（字节输出，供 GpuSession::scanRect 使用） ----------

// 二维矩形区域扫描（行主序，out 尺寸 w*h）：gid -> (cx,cz)，x 连续方向为行
__kernel void scan_java_slime(long worldSeed, int minX, int minZ, int w, int h,
                              __global uchar* out)
{
    size_t idx = get_global_id(0);
    if (idx >= (size_t)w * (size_t)h) return;
    int cx = minX + (int)(idx % (size_t)w);
    int cz = minZ + (int)(idx / (size_t)w);
    out[idx] = (uchar)java_is_slime(worldSeed, cx, cz);
}

// v3.7.3：Java 版「一次 64 区块 → 一个 ulong」打包输出（回读量降到 1/8）
// v3.8.1（流程优化）：全 GPU 流式密度匹配 —— 判定 + 窗口统计都在 GPU 内完成，
//   只回传命中（坐标 + 窗口计数），不回传位图、CPU 不参与匹配。
//   结构：work-group 处理 TILE_W x TILE_H 区块，先用共享位图存本块判定结果，
//   再由组内线程按「锚点分区」求 g×g 窗口计数（g ≤ 32）。
#define DENS_TILE_W 256
#define DENS_TILE_H 256
// v3.10.12.2：锚点阶段改为「按列滑窗」——每个线程负责一列 x，只算两行的窗口 popcount，
//   窗口计数用列和递增/递减维护；旧版每个锚点要重算 g 行（g=8 时约 4 倍冗余）。
#define DENS_WORDS (DENS_TILE_W / 32)
#define DENS_SHARED (DENS_WORDS * DENS_TILE_H)
#define DENS_ANCHOR_SLIDE 1
#define DENS_ROW_WIN 1
static inline int dens_row_win_popcount(__local const uint* bits, int row, int x, int g, uint mask)
{
    const int word = x >> 5;
    const int shift = x & 31;
    if (shift + g <= 32) {
        return (int)popcount((bits[row * DENS_WORDS + word] >> shift) & mask);
    }
    const uint v = (bits[row * DENS_WORDS + word] >> shift) |
                   (bits[row * DENS_WORDS + word + 1] << (32 - shift));
    return (int)popcount(v & mask);
}

// v3.8.10：两遍模式 —— mode=0 只统计距离直方图（不写命中），mode=1 只回写 d2 <= cutoffD2 的命中。
__kernel void density_stream(long worldSeed, int minX, int minZ, int w, int h, int ozBase,
                             int gridSize, int thr, int axMin, int axMax, int azMin, int azMax,
                             int bedrock, uint maxHits,
                             __global int2* hits, __global uchar* counts, __global uint* counter,
                             int mode, int bucketShift, long start2x, long start2z, long cutoffD2,
                             __global uint* hist)
{
    __local uint bits[DENS_SHARED];
    // v3.10.12.1：块预留连续回写 —— 每 workgroup 局部暂存至多 256 条命中，
    //   循环末尾一次 atomic_add 预留连续区间并整块写出；超过 256 条的极端密度
    //   自动退回逐命中全局原子（不丢结果）。
    __local uint lhitX[256];
    __local uint lhitZ[256];
    __local uchar lhitC[256];
    __local uint lcount;
    __local uint lbase;
    __local int densColCnt[256];   // v3.10.12.2：每列当前 g 行窗口计数（strideX ≤ 256）
    // v3.14.0：缓存最近 g 行的横向 g 窗口计数（0..15，uchar 足够），
    // 使每行每列只做 1 次 popcount；滑动时复用旧行，避免 add/sub 各一次。
    __local uchar densRowWin[15][256];
    const int g = gridSize;
    const int lid = (int)get_local_id(0);
    const int strideX = DENS_TILE_W - g + 1;
    const int strideZ = DENS_TILE_H - g + 1;
    const int tilesX = (w - g + strideX) / strideX;
    const int tileIdx = (int)get_group_id(0);
    const int tx = tileIdx % tilesX;
    const int tz = tileIdx / tilesX;
    const int ox = tx * strideX;
    const int oz = ozBase + tz * strideZ;   // 分带派发：ozBase = 本带起始行

    // ① 每个线程算 32 个连续区块（一个 32 位字）写入共享位图
    for (int wordIdx = lid; wordIdx < DENS_SHARED; wordIdx += (int)get_local_size(0)) {
        const int lz = wordIdx / DENS_WORDS;
        const int wx = (wordIdx % DENS_WORDS) * 32;
        const int cz = oz + lz;
        const int cx0 = minX + ox + wx;
        uint v = 0;
        if (cz < h && ox + wx < w) {
            if (bedrock) {
                for (int b = 0; b < 32; ++b) {
                    const int cx = ox + wx + b;
                    if (cx >= w) break;
                    v |= (uint)bedrock_is_slime_fast(minX + cx, minZ + cz) << b;
                }
            } else {
                const ulong rb = java_row_base(worldSeed, minZ + cz);
                const uint baseLo = (uint)rb, baseHi = (uint)(rb >> 32);
                uint t1 = 0, dd = 0, t2 = 0;
                java_tail_init(minX + ox + wx, &t1, &dd, &t2);   // v3.8.8 修正：必须用绝对 x（原来漏加 minX）
                v = java_hits_word32(baseLo, baseHi, &t1, &dd, &t2);
                if (ox + wx + 32 > w) {
                    const int valid = w - (ox + wx);
                    v &= (valid >= 32) ? 0xFFFFFFFFu : ((1u << valid) - 1u);
                }
            }
        }
        bits[wordIdx] = v;
    }
    if (lid == 0) { lcount = 0u; lbase = 0u; }
    barrier(CLK_LOCAL_MEM_FENCE);

    // ② 锚点分区（v3.10.12.2：按列滑窗，线程 = 列 x，窗口计数只维护列和）
#if DENS_ROW_WIN
    {
        const uint mask = (g >= 32) ? 0xFFFFFFFFu : ((1u << g) - 1u);
        // v3.14.0：按行计算横向窗口计数，g 行环形缓存；每行每列只 popcount 一次。
        //   对 r<g：colSum += hc；对 r>=g：colSum += hc - rowWin[r-g]。
        //   第 r 行产生 anchor az=r-g+1，恰好覆盖 0..strideZ-1。
        if (lid < strideX) {
            const int word = lid >> 5;
            const int shift = lid & 31;
            const int cx = minX + ox + lid;
            const bool xOk = (cx >= axMin && cx <= axMax);
            const int azLo = azMin - (minZ + oz);
            const int azHi = azMax - (minZ + oz);
            densColCnt[lid] = 0;
            int slot = 0;
            if (xOk) {
                for (int r = 0; r < strideZ + g - 1; ++r) {
                    // 15 宽窗口可能跨 32-bit 字；shift+g>32 时合并相邻字。
                    const uint hcv = bits[r * DENS_WORDS + word];
                    int hc;
                    if (shift + g <= 32) {
                        hc = (int)popcount((hcv >> shift) & mask);
                    } else {
                        const uint hcv2 = bits[r * DENS_WORDS + word + 1];
                        hc = (int)popcount(((hcv >> shift) | (hcv2 << (32 - shift))) & mask);
                    }
                    int cnt = densColCnt[lid];
                    if (r < g) {
                        cnt += hc;
                    } else {
                        cnt += hc - (int)densRowWin[slot][lid];
                    }
                    densRowWin[slot][lid] = (uchar)hc;
                    densColCnt[lid] = cnt;
                    if (r >= g - 1) {
                        const int az = r - g + 1;
                        const int cz = minZ + oz + az;
                        if (az >= azLo && az <= azHi) {
                            if (cnt >= thr) {
                                if (mode == 0) {
                                    if (hist) {
                                        const long off2x = 2L * (long)cx + (long)(g - 1) - start2x;
                                        const long off2z = 2L * (long)cz + (long)(g - 1) - start2z;
                                        const long d2 = off2x * off2x + off2z * off2z;
                                        long bucket = d2 >> bucketShift;
                                        if (bucket > 1023L) bucket = 1023L;
                                        atomic_inc(&hist[bucket]);
                                    }
                                    const uint li = atomic_inc(&lcount);
                                    if (li < 256u) {
                                        lhitX[li] = (uint)cx;
                                        lhitZ[li] = (uint)cz;
                                        lhitC[li] = (uchar)cnt;
                                    } else {
                                        const uint hslot = atomic_inc(counter);
                                        if (hslot < maxHits) {
                                            hits[hslot] = (int2)(cx, cz);
                                            counts[hslot] = (uchar)cnt;
                                        }
                                    }
                                } else {
                                    const long off2x = 2L * (long)cx + (long)(g - 1) - start2x;
                                    const long off2z = 2L * (long)cz + (long)(g - 1) - start2z;
                                    const long d2 = off2x * off2x + off2z * off2z;
                                    if (d2 <= cutoffD2) {
                                        const uint hslot = atomic_inc(counter);
                                        if (hslot < maxHits) {
                                            hits[hslot] = (int2)(cx, cz);
                                            counts[hslot] = (uchar)cnt;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    if (++slot == g) slot = 0;
                }
            }
        }
    }
#elif DENS_ANCHOR_SLIDE
    {
        const uint mask = (g >= 32) ? 0xFFFFFFFFu : ((1u << g) - 1u);
        // 初始：每列 = 行 0..g-1 的窗口 popcount 之和
        if (lid < strideX) {
            int sum = 0;
            for (int r = 0; r < g; ++r) sum += dens_row_win_popcount(bits, r, lid, g, mask);
            densColCnt[lid] = sum;
        }
        for (int az = 0; az < strideZ; ++az) {
            if (lid < strideX) {
                const int cnt = densColCnt[lid];
                const int cx = minX + ox + lid;
                const int cz = minZ + oz + az;
                if (cx >= axMin && cx <= axMax && cz >= azMin && cz <= azMax) {
                    if (cnt >= thr) {
            if (mode == 0) {
                // 第一遍：照常回写全部命中（稀疏时直接可用），同时统计距离直方图
                if (hist) {
                    const long off2x = 2L * (long)cx + (long)(g - 1) - start2x;
                    const long off2z = 2L * (long)cz + (long)(g - 1) - start2z;
                    const long d2 = off2x * off2x + off2z * off2z;
                    long bucket = d2 >> bucketShift;
                    if (bucket > 1023L) bucket = 1023L;
                    atomic_inc(&hist[bucket]);
                }
                // v3.10.12.1：先写组内暂存；容量 256 满时才逐命中走全局原子
                const uint li = atomic_inc(&lcount);
                if (li < 256u) {
                    lhitX[li] = (uint)cx;
                    lhitZ[li] = (uint)cz;
                    lhitC[li] = (uchar)cnt;
                } else {
                    const uint slot = atomic_inc(counter);
                    if (slot < maxHits) {
                        hits[slot] = (int2)(cx, cz);
                        counts[slot] = (uchar)cnt;
                    }
                }
            } else {
                const long off2x = 2L * (long)cx + (long)(g - 1) - start2x;
                const long off2z = 2L * (long)cz + (long)(g - 1) - start2z;
                const long d2 = off2x * off2x + off2z * off2z;
                if (d2 <= cutoffD2) {
                    const uint slot = atomic_inc(counter);
                    if (slot < maxHits) {
                        hits[slot] = (int2)(cx, cz);
                        counts[slot] = (uchar)cnt;
                    }
                }
            }
                            }
                }
                if (az + 1 < strideZ) {
                    // 列和滑窗：+ 新进入的行 az+g，- 离开的行 az（同一线程独占本列，无需 barrier）
                    densColCnt[lid] += dens_row_win_popcount(bits, az + g, lid, g, mask);
                    densColCnt[lid] -= dens_row_win_popcount(bits, az, lid, g, mask);
                }
            }
        }
    }
#else
    // ② 锚点分区：每组负责 (strideX x strideZ) 个锚点，恰好覆盖、不重不漏
    //   v3.8.2：遍历改成「按行 + 行内跨步」，去掉每锚点两次整数除法（GPU 上除法是模拟的，很贵；实测 +7.7%）
    const int mask = (g >= 32) ? 0xFFFFFFFFu : ((1u << g) - 1u);
    for (int az = 0; az < strideZ; ++az) {
        for (int ax = lid; ax < strideX; ax += 256) {
        const int cx = minX + ox + ax;
        const int cz = minZ + oz + az;
        if (cx < axMin || cx > axMax || cz < azMin || cz > azMax) continue;
        int cnt = 0;
        for (int dz = 0; dz < g; ++dz) {
            const int rowBase = (az + dz) * DENS_WORDS;
            const int word = ax >> 5;
            const int shift = ax & 31;
            uint v;
            if (shift + g <= 32) {
                v = (bits[rowBase + word] >> shift) & mask;
            } else {
                const uint v1 = bits[rowBase + word] >> shift;
                const uint v2 = bits[rowBase + word + 1] << (32 - shift);
                v = (v1 | v2) & mask;
            }
            cnt += (int)popcount(v);
        }
        if (cnt >= thr) {
            if (mode == 0) {
                // 第一遍：照常回写全部命中（稀疏时直接可用），同时统计距离直方图
                if (hist) {
                    const long off2x = 2L * (long)cx + (long)(g - 1) - start2x;
                    const long off2z = 2L * (long)cz + (long)(g - 1) - start2z;
                    const long d2 = off2x * off2x + off2z * off2z;
                    long bucket = d2 >> bucketShift;
                    if (bucket > 1023L) bucket = 1023L;
                    atomic_inc(&hist[bucket]);
                }
                // v3.10.12.1：先写组内暂存；容量 256 满时才逐命中走全局原子
                const uint li = atomic_inc(&lcount);
                if (li < 256u) {
                    lhitX[li] = (uint)cx;
                    lhitZ[li] = (uint)cz;
                    lhitC[li] = (uchar)cnt;
                } else {
                    const uint slot = atomic_inc(counter);
                    if (slot < maxHits) {
                        hits[slot] = (int2)(cx, cz);
                        counts[slot] = (uchar)cnt;
                    }
                }
            } else {
                const long off2x = 2L * (long)cx + (long)(g - 1) - start2x;
                const long off2z = 2L * (long)cz + (long)(g - 1) - start2z;
                const long d2 = off2x * off2x + off2z * off2z;
                if (d2 <= cutoffD2) {
                    const uint slot = atomic_inc(counter);
                    if (slot < maxHits) {
                        hits[slot] = (int2)(cx, cz);
                        counts[slot] = (uchar)cnt;
                    }
                }
            }
        }
        }
    }

#endif
    // v3.10.12.1：块预留 —— 每 workgroup 一次 global atomic_add 预留连续区间，整块写出。
    //   与溢出的逐命中 atomic_inc 共用同一计数器：atomic_add(n) 与单槽占用互不重叠，
    //   最终 [0, counter[0]) 无空洞，宿主一次连续回读即可。
    barrier(CLK_LOCAL_MEM_FENCE);
    if (lid == 0) {
        const uint n = (lcount < 256u) ? lcount : 256u;
        lbase = atomic_add(counter, n);
    }
    barrier(CLK_LOCAL_MEM_FENCE);
    {
        const uint n = (lcount < 256u) ? lcount : 256u;
        if (lbase < maxHits) {
            const uint lim = (lbase + n <= maxHits) ? n : (maxHits - lbase);
            for (uint i = (uint)lid; i < lim; i += (uint)get_local_size(0)) {
                hits[lbase + i] = (int2)((int)lhitX[i], (int)lhitZ[i]);
                counts[lbase + i] = (uchar)lhitC[i];
            }
        }
    }
}

// ======================= H1：认证式两级预筛（v3.14.0 研究变体；v3.15.5 K2 填充优化） =======================
//
// 仅在宿主设置环境变量 SLIME_RING_H1=0 时回退基线；默认启用，基线 density_stream 完全不变。
// 目标：保持 tile 256x256 与 g=15 的 15x15 窗口语义，把锚点按 4x4 分块，用 18x18 超集上界 U
//       认证式跳过整块，从而把窗口阶段每锚点的 popcount 从约 1 次降到约 0.3 次。
//
// 分块与几何：
//   - 锚点网格步长改为 240（= 60 块 × 4 锚点）；tile 仍覆盖 256x256 chunks，块对齐到 240 网格；
//   - 块内 4x4 个锚点的 15x15 窗口全部落在超集 [x0,x0+17] x [z0,z0+17]（18x18）内，
//     故 U（18x18 内史莱姆数）≥ 块内任一窗口计数：U < thr ⇒ 整块 16 个锚点都可安全跳过；
//   - U ≥ thr ⇒ 精算 16 个 15x15 计数，并按与基线 density_stream 完全相同的语义发射/暂存命中。
//   - 边界：锚点范围过滤与基线一致（[axMin,axMax] x [azMin,azMax]）；tile 边缘未哈希的位为 0，
//     只可能让 U 变小，但「在域窗口 ⊆ 超集」的包含关系不变 ⇒ 不会丢任何阈值命中。
//
// 线程分工（local size 恒为 256，由宿主与基线相同的 dispatch 方式启动）：
//   A) 块级扫描（240 线程 = 4 组 × 60 块列）：每组负责连续 15 个块行；相邻块行窗口重叠 14/18 行,
//      每前进一个块行只滑入/滑出 4 行，每线程共 18 + 14×4 = 74 次 18-bit popcount。
//      18 行竖向滑动和 U 在寄存器中维护；每个块行边界检查 U，通过的块写入本地紧凑列表
//      （容量 512；溢出则退回全量精算，保证正确性）。
//   B) 精算（256 线程按「通过块×16 锚点」展开任务）：每任务 1 个 15x15 窗口（15 次 popcount），
//      命中语义（组内暂存 256 条 + 溢出全局原子 + maxHits 上限）与基线逐字一致。
//   C) 位图填充（Java 路径）：v3.15.5 K2 起改为「按 x 列预计算 tail 表 + 两行一组的寄存器批量」，
//      消除逐区块的有符号 tail 重建（详见内核内注释）；Bedrock 路径仍用逐区块判定。
//
// 与基线的差异仅限「执行顺序/工作量」；同一 seed、同一 thr、同一范围下发射的 (cx,cz,count) 多重集相同。
#define DENS_H1_TILE_W 256
#define DENS_H1_TILE_H 256
#define DENS_H1_STRIDE 240            // 锚点 tile 步长 = 4 锚点/块 × 60 块（H1 专用）
#define DENS_H1_BLOCKS 60             // 每轴块数：240/4
#define DENS_H1_WU 18                 // 超集宽度 = 4 + 15 - 1
#define DENS_H1_BLOCK_AREA (DENS_H1_BLOCKS * DENS_H1_BLOCKS)
#define DENS_H1_LIST_CAP 512          // 通过块本地列表容量（生产阈值 0.20 时约 45 块/tile；0.18 时约 240）
#define DENS_H1_UMASK 0x3FFFFu        // 18-bit
// 阶段 A 的分组：G 组 × 60 块列（每组负责连续 60/G 个块行；G 必须整除 60）。
//   G=4 时 240 线程 / 8 warps 活跃，每线程串行 74 行；环缓存 [18][240] 使 H1 总 LDS 约 15.5 KB
//   （≤ 16 KB，与基线 rowWin 版本相同，保持每 CU 4 个 workgroup 的占用）。
#define DENS_H1_GROUPS 4
#define DENS_H1_BPG (DENS_H1_BLOCKS / DENS_H1_GROUPS)       // 每组连续块行数
#define DENS_H1_THREADS (DENS_H1_BLOCKS * DENS_H1_GROUPS)   // 阶段 A 活跃线程数（≤ 256）
#if (DENS_H1_BLOCKS % DENS_H1_GROUPS) != 0
#error "DENS_H1_GROUPS must divide DENS_H1_BLOCKS"
#endif
#if DENS_H1_THREADS > 256
#error "DENS_H1_THREADS must not exceed the local workgroup size (256)"
#endif

// 读取行 row 上从 bit 偏移 shift 开始的 18-bit 横向窗口（低 18 位有效）。
// 与基线一样必须处理跨 32-bit 字；仅在确实跨字时读取相邻字（H1 的 240 对齐几何下 word<7，安全）。
static inline uint dens_h1_row_bits(__local const uint* bits, int row, int word, int shift)
{
    const int base = row * DENS_WORDS + word;
    uint v = bits[base] >> shift;
    if (shift + DENS_H1_WU > 32) {
        v |= bits[base + 1] << (32 - shift);
    }
    return v;
}

// 15x15 精确窗口计数（位并行：每行 15 位 popcount，共 15 行；跨字合并同基线）。
// cross 在整个循环内恒定，因此分支不会逐行发散；仅跨字列读取相邻字。
static inline int dens_h1_window_count(__local const uint* bits, int ax, int azLocal, int g, uint mask)
{
    const int word = ax >> 5;
    const int shift = ax & 31;
    const bool cross = (shift + g > 32);
    int cnt = 0;
    for (int i = 0; i < g; ++i) {
        const int base = (azLocal + i) * DENS_WORDS + word;
        uint v = bits[base] >> shift;
        if (cross) v |= bits[base + 1] << (32 - shift);
        cnt += (int)popcount(v & mask);
    }
    return cnt;
}

// 与基线 density_stream 逐字一致的命中发射语义
//   mode=0：可选距离直方图 + 组内暂存 256 条（溢出走全局原子并受 maxHits 上限）
//   mode=1：只回写 d2 <= cutoffD2 的命中
static inline void dens_h1_emit(int mode, int cx, int cz, int cnt, int g, int bucketShift,
                                long start2x, long start2z, long cutoffD2,
                                __global uint* hist, __global int2* hits, __global uchar* counts,
                                __global uint* counter, uint maxHits,
                                __local uint* lhitX, __local uint* lhitZ, __local uchar* lhitC,
                                __local uint* lcount)
{
    if (mode == 0 || mode == 2) {
        if (mode == 0 && hist) {
            const long off2x = 2L * (long)cx + (long)(g - 1) - start2x;
            const long off2z = 2L * (long)cz + (long)(g - 1) - start2z;
            const long d2 = off2x * off2x + off2z * off2z;
            long bucket = d2 >> bucketShift;
            if (bucket > 1023L) bucket = 1023L;
            atomic_inc(&hist[bucket]);
        }
        const uint li = atomic_inc(lcount);
        if (li < 256u) {
            lhitX[li] = (uint)cx;
            lhitZ[li] = (uint)cz;
            lhitC[li] = (uchar)cnt;
        } else {
            const uint hslot = atomic_inc(counter);
            if (hslot < maxHits) {
                hits[hslot] = (int2)(cx, cz);
                counts[hslot] = (uchar)cnt;
            }
        }
    } else {
        const long off2x = 2L * (long)cx + (long)(g - 1) - start2x;
        const long off2z = 2L * (long)cz + (long)(g - 1) - start2z;
        const long d2 = off2x * off2x + off2z * off2z;
        if (d2 <= cutoffD2) {
            const uint hslot = atomic_inc(counter);
            if (hslot < maxHits) {
                hits[hslot] = (int2)(cx, cz);
                counts[hslot] = (uchar)cnt;
            }
        }
    }
}

// 认证式两级预筛内核：参数列表与 density_stream 完全一致（宿主只切换 kernel + tile 步长）。
//
// v3.15.5 K2（质量零变化）：位图填充阶段的逐区块 LCG 判定改用「按列预计算 tail 表」
//   + 「两行一组、每列 8 个区块」的寄存器批量结构，消除每个区块的 tail 有符号重建
//   （原 java_hit_incr 每区块约 10 条重建/状态指令）。数学恒等：
//     s(x,z) = rowBase(z) + sext(t1(x)) + sext(t2(x))（mod 2^48）
//     T(x)   = sext(t1(x)) + sext(t2(x))（mod 2^64，只需低 48 位参与 LCG）
//     ⇒ s = rowBase + T(x)（64 位加法，逐位相同）
//   tail 表 T[c] 仅与 tile 的 x 列有关（与 z 行无关），每 tile 由 256 个线程算一次。
//   表放在与阶段 A 环缓存同一块 LDS（生命周期不重叠），总 LDS 不变（≈15.5 KB，
//   4 workgroup/CU 占用不变）。
//   填充遍历顺序改为「j=3→0、i=7→0、两组行同步」，用 acc=(acc<<1)|hit 累积，
//   省掉每区块一次变址移位；输出位图逐位相同。
__kernel void density_stream_h1(long worldSeed, int minX, int minZ, int w, int h, int ozBase,
                                int gridSize, int thr, int axMin, int axMax, int azMin, int azMax,
                                int bedrock, uint maxHits,
                                __global int2* hits, __global uchar* counts, __global uint* counter,
                                int mode, int bucketShift, long start2x, long start2z, long cutoffD2,
                                __global uint* hist)
{
    __local uint bits[DENS_SHARED];
    __local uint lhitX[256];
    __local uint lhitZ[256];
    __local uchar lhitC[256];
    __local uint lcount;
    __local uint lbase;
    // H1 专用本地数据（约 6.3 KB；总 LDS 约 15.5 KB，≤ 16 KB 以保持 4 workgroup/CU 占用）
    // 4320 B 双用途区：
    //   ① 位图填充阶段：tail 表 T[c]（ulong[256] = 2048 B；Java 路径）
    //   ② 阶段 A：18 行 × 240 列的横向窗口计数环（uchar[240][18] = 4320 B）
    // 两段生命周期不重叠：tail 表在填充结束后的 barrier 之后即不再读取。
    __local ulong h1Scratch[540];
    __local ulong* h1Tail = h1Scratch;
    __local uchar* h1RingB = (__local uchar*)h1Scratch;
    __local uchar h1PassQ[DENS_H1_LIST_CAP];
    __local uchar h1PassBX[DENS_H1_LIST_CAP];
    __local uint h1PassCount;
    __local uint h1Overflow;
    const int g = gridSize;   // H1 按 g=15 实现；宿主仅在 g=15 时选择本内核
    const int lid = (int)get_local_id(0);
    const int strideX = DENS_H1_STRIDE;
    const int strideZ = DENS_H1_STRIDE;
    const int tilesX = (w - g + strideX) / strideX;
    const int tileIdx = (int)get_group_id(0);
    const int tx = tileIdx % tilesX;
    const int tz = tileIdx / tilesX;
    const int ox = tx * strideX;
    const int oz = ozBase + tz * strideZ;   // 分带派发：ozBase = 本带起始行

    // ①-a tail 表：T(c) = sext32((x^2)*4987142) + sext32(x*5947611)，x = minX+ox+c
    //     （与 java_tail_init/java_hit_incr 的逐区块 tail 逐位相同；仅 Java 路径使用）
    //     v3.15.5 K2b：表项在 32 列块之间插入 1 个 ulong 空洞（c + c/32），使同一 warp 内
    //     8 个列块（lid&7）的 64 位 LDS 读分布在 8 组不同 bank 上（无 padding 时全部落在
    //     同一组 bank ⇒ 8 路冲突）。语义不变，仅 LDS 地址不同。
    if (lid < 256) {
        const int xx = minX + ox + lid;
        const uint xu = (uint)xx;
        const uint tt1 = (xu * xu) * 4987142u;
        const uint tt2 = xu * 5947611u;
        const uint lo = tt1 + tt2;
        const uint carry = (lo < tt1) ? 1u : 0u;
        const uint hi = carry - (tt1 >> 31) - (tt2 >> 31);
        h1Tail[lid + (lid >> 5)] = (ulong)lo + (((ulong)hi & 0xFFFFu) << 32);
    }
    barrier(CLK_LOCAL_MEM_FENCE);

    // ① 每个线程算 32 个连续区块（一个 32 位字）写入共享位图（与基线 density_stream 相同）
    if (bedrock) {
        for (int wordIdx = lid; wordIdx < DENS_SHARED; wordIdx += (int)get_local_size(0)) {
            const int lz = wordIdx / DENS_WORDS;
            const int wx = (wordIdx % DENS_WORDS) * 32;
            const int cz = oz + lz;
            uint v = 0;
            if (cz < h && ox + wx < w) {
                for (int b = 0; b < 32; ++b) {
                    const int cx = ox + wx + b;
                    if (cx >= w) break;
                    v |= (uint)bedrock_is_slime_fast(minX + cx, minZ + cz) << b;
                }
            }
            bits[wordIdx] = v;
        }
    } else {
        // Java 路径：线程 lid 负责 wordCol = lid&7（32 个连续 x 列）与 8 行
        //   lz = (lid>>3) + 32*k（k=0..7）。按「两行一组 × 每列 8 个区块」展开：
        //   每组行共用一份 tail 寄存器块 T[8]，逐区块只做「64 位加 + LCG 两步 + %10」。
        const int wxCol = (lid & 7) * 32;
        const int lz0 = lid >> 3;
        const int wordCol = (wxCol >> 5);
        const int colOff = w - (ox + wxCol);
        const bool colOk = (colOff > 0);
        for (int p = 0; p < 4; ++p) {
            const int lzA = lz0 + 64 * p;
            const int lzB = lzA + 32;
            const int czA = oz + lzA;
            const int czB = oz + lzB;
            const ulong rA = java_row_base(worldSeed, minZ + czA);
            const ulong rB = java_row_base(worldSeed, minZ + czB);
            uint accA = 0u, accB = 0u;
            // 反向遍历（j 3→0、i 7→0）使 acc=(acc<<1)|hit 直接得到正确位序。
            for (int j = 3; j >= 0; --j) {
                ulong T[8];
                for (int i = 0; i < 8; ++i) T[i] = h1Tail[wxCol + 8 * j + i + wordCol];
                for (int i = 7; i >= 0; --i) {
                    const ulong sA = rA + T[i];
                    const ulong sB = rB + T[i];
                    const uint lcgLoA = (uint)sA ^ (987234911u ^ 0xDEECE66Du);
                    const uint lcgLoB = (uint)sB ^ (987234911u ^ 0xDEECE66Du);
                    const uint lcgHiA = ((uint)(sA >> 32u)) ^ 5u;
                    const uint lcgHiB = ((uint)(sB >> 32u)) ^ 5u;
                    const ulong prodA = (ulong)lcgLoA * (ulong)0xDEECE66Du;
                    const ulong prodB = (ulong)lcgLoB * (ulong)0xDEECE66Du;
                    const uint crossA = ((lcgLoA << 2u) + lcgLoA + lcgHiA * 0xE66Du) & 0xFFFFu;
                    const uint crossB = ((lcgLoB << 2u) + lcgLoB + lcgHiB * 0xE66Du) & 0xFFFFu;
                    const ulong aA = prodA + 0xBUL;
                    const ulong aB = prodB + 0xBUL;
                    const uint bitsA =
                        ((uint)aA >> 17u) + ((((uint)(aA >> 32u) + crossA) & 0xFFFFu) << 15u);
                    const uint bitsB =
                        ((uint)aB >> 17u) + ((((uint)(aB >> 32u) + crossB) & 0xFFFFu) << 15u);
                    accA = (accA << 1u) |
                           (uint)java_mod10_from_lcg((aA + ((ulong)crossA << 32u)) & 0xFFFFFFFFFFFFUL, bitsA);
                    accB = (accB << 1u) |
                           (uint)java_mod10_from_lcg((aB + ((ulong)crossB << 32u)) & 0xFFFFFFFFFFFFUL, bitsB);
                }
            }
            // 与基线逐字一致的越界语义：整字越界 → 0；行越界 → 0；右缘不足 32 列 → 掩码。
            if (!colOk) {
                accA = 0u;
                accB = 0u;
            } else if (colOff < 32) {
                const uint m = (1u << colOff) - 1u;
                accA &= m;
                accB &= m;
            }
            if (czA >= h) accA = 0u;
            if (czB >= h) accB = 0u;
            bits[lzA * DENS_WORDS + wordCol] = accA;
            bits[lzB * DENS_WORDS + wordCol] = accB;
        }
    }
    if (lid == 0) {
        lcount = 0u;
        lbase = 0u;
        h1PassCount = 0u;
        h1Overflow = 0u;
    }
    barrier(CLK_LOCAL_MEM_FENCE);

    // ② 阶段 A：块级 18x18 超集上界 U（240 线程 = 4 组 × 60 块列；每组负责连续 15 个块行）
    //    相邻块行窗口重叠 14/18 行 ⇒ 每前进一个块行只补 4 行、滑出 4 行，每线程 18+14×4=74 次 popcount。
    if (lid < DENS_H1_THREADS) {
        const int grp = lid / DENS_H1_BLOCKS;
        const int bx = lid - grp * DENS_H1_BLOCKS;
        const int x0 = bx * 4;
        const int word = x0 >> 5;
        const int shift = x0 & 31;
        const int q0 = grp * DENS_H1_BPG;
        int slot = (4 * q0) % DENS_H1_WU;   // 初始窗口首行（= 4*q0）的环槽位
        int u = 0;
        int r = 4 * q0;
        for (int i = 0; i < DENS_H1_WU; ++i, ++r) {
            const int hc = (int)popcount(dens_h1_row_bits(bits, r, word, shift) & DENS_H1_UMASK);
            u += hc;
            h1RingB[lid * DENS_H1_WU + slot] = (uchar)hc;
            if (++slot == DENS_H1_WU) slot = 0;
        }
        for (int k = 0; k < DENS_H1_BPG; ++k) {
            const int q = q0 + k;
            if (u >= thr) {
                const uint li = atomic_inc(&h1PassCount);
                if (li < DENS_H1_LIST_CAP) {
                    h1PassQ[li] = (uchar)q;
                    h1PassBX[li] = (uchar)bx;
                } else {
                    h1Overflow = 1u;
                }
            }
            if (k + 1 < DENS_H1_BPG) {
                const int rAdd = 4 * q + 18;   // 下一个块行窗口需补入的 4 行首行
                for (int i = 0; i < 4; ++i) {
                    const int rn = rAdd + i;
                    const int hc = (int)popcount(dens_h1_row_bits(bits, rn, word, shift) & DENS_H1_UMASK);
                    const int old = (int)h1RingB[lid * DENS_H1_WU + slot];
                    h1RingB[lid * DENS_H1_WU + slot] = (uchar)hc;
                    if (++slot == DENS_H1_WU) slot = 0;
                    u += hc - old;
                }
            }
        }
    }
    barrier(CLK_LOCAL_MEM_FENCE);

    // ③ 阶段 B：按「通过块 × 16 锚点」展开精算任务，命中语义与基线完全一致
    const uint mask = (g >= 32) ? 0xFFFFFFFFu : ((1u << g) - 1u);
    if (h1Overflow == 0u) {
        // v3.16.x: 每个 (通过块, dx) 一条线程，先算 18 行横向窗口，再 4 个 dz 滑动求和；
        //   省掉 16 锚点 × 15 行的重复 popcount（原 240 次/块 → 72 次/块 + 加法）。
        const uint tasks = h1PassCount * 4u;
        for (uint t = (uint)lid; t < tasks; t += (uint)get_local_size(0)) {
            const uint bi = t >> 2;
            const uint dx = t & 3u;
            const int bx2 = (int)h1PassBX[bi];
            const int q2 = (int)h1PassQ[bi];
            const int ax = 4 * bx2 + (int)dx;
            const int cx = minX + ox + ax;
            if (cx < axMin || cx > axMax) continue;
            const int word = ax >> 5;
            const int shift = ax & 31;
            int h[18];
#pragma unroll
            for (int r = 0; r < 18; ++r) {
                h[r] = (int)popcount(dens_h1_row_bits(bits, 4 * q2 + r, word, shift) & mask);
            }
            int cnt = 0;
#pragma unroll
            for (int r = 0; r < 15; ++r) cnt += h[r];
            for (int dz = 0; dz < 4; ++dz) {
                const int cz = minZ + oz + 4 * q2 + dz;
                if (cz >= azMin && cz <= azMax && cnt >= thr) {
                    dens_h1_emit(mode, cx, cz, cnt, g, bucketShift, start2x, start2z, cutoffD2, hist,
                                 hits, counts, counter, maxHits, lhitX, lhitZ, lhitC, &lcount);
                }
                if (dz < 3) cnt += h[15 + dz] - h[dz];
            }
        }
    } else {
        // 列表溢出（只在阈值极低、通过块数 > 512 时发生）：退回逐块全量精算，保证正确性（会变慢）。
        for (int bi = lid; bi < DENS_H1_BLOCK_AREA; bi += (int)get_local_size(0)) {
            const int q2 = bi / DENS_H1_BLOCKS;
            const int bx2 = bi - q2 * DENS_H1_BLOCKS;
            for (int dz = 0; dz < 4; ++dz) {
                const int azLocal = 4 * q2 + dz;
                const int cz = minZ + oz + azLocal;
                if (cz < azMin || cz > azMax) continue;
                for (int dx = 0; dx < 4; ++dx) {
                    const int ax = 4 * bx2 + dx;
                    const int cx = minX + ox + ax;
                    if (cx < axMin || cx > axMax) continue;
                    const int cnt = dens_h1_window_count(bits, ax, azLocal, g, mask);
                    if (cnt >= thr) {
                        dens_h1_emit(mode, cx, cz, cnt, g, bucketShift, start2x, start2z, cutoffD2, hist,
                                     hits, counts, counter, maxHits, lhitX, lhitZ, lhitC, &lcount);
                    }
                }
            }
        }
    }

    // ④ 块预留连续回写（与基线 density_stream 相同的收尾逻辑）
    barrier(CLK_LOCAL_MEM_FENCE);
    if (lid == 0) {
        const uint n = (lcount < 256u) ? lcount : 256u;
        lbase = atomic_add(counter, n);
    }
    barrier(CLK_LOCAL_MEM_FENCE);
    {
        const uint n = (lcount < 256u) ? lcount : 256u;
        if (lbase < maxHits) {
            const uint lim = (lbase + n <= maxHits) ? n : (maxHits - lbase);
            for (uint i = (uint)lid; i < lim; i += (uint)get_local_size(0)) {
                hits[lbase + i] = (int2)((int)lhitX[i], (int)lhitZ[i]);
                counts[lbase + i] = (uchar)lhitC[i];
            }
        }
    }
}

// v3.8.4：严格图案流式匹配 —— 共享位图上按图案行掩码做位并行 AND，只回传命中。
//   enable/green 为 rows 个掩码（长度 = cols ≤ 32），由宿主按变体预先算好。
#define PAT_TILE_W 256
#define PAT_TILE_H 64
#define PAT_WORDS (PAT_TILE_W / 32)
#define PAT_SHARED (PAT_WORDS * PAT_TILE_H)

__kernel void pattern_stream(long worldSeed, int bedrock, int minX, int minZ, int w, int h,
                             int rows, int cols, int ozBase,
                             __global const uint* enableMasks, __global const uint* greenMasks,
                             int axMin, int axMax, int azMin, int azMax, uint maxHits,
                             __global int2* hits, __global uint* counter)
{
    __local uint bits[PAT_SHARED];
    __local uint enL[32];
    __local uint grL[32];
    // v3.10.12.4：图案命中同样改为「块预留连续写」，避免每命中一次全局原子（密集图案可达百万命中）
    __local uint lhitX[256];
    __local uint lhitZ[256];
    __local uint lcount;
    __local uint lbase;
    const int lid = (int)get_local_id(0);
    if (lid < rows) {
        enL[lid] = enableMasks[lid];
        grL[lid] = greenMasks[lid];
    }
    barrier(CLK_LOCAL_MEM_FENCE);
    const int strideX = PAT_TILE_W - cols + 1;
    const int strideZ = PAT_TILE_H - rows + 1;
    const int tilesX = (w - cols + strideX) / strideX;
    const int tileIdx = (int)get_group_id(0);
    const int ox = (tileIdx % tilesX) * strideX;
    const int oz = ozBase + (tileIdx / tilesX) * strideZ;
    const uint colMask = (cols >= 32) ? 0xFFFFFFFFu : ((1u << cols) - 1u);

    for (int wordIdx = lid; wordIdx < PAT_SHARED; wordIdx += (int)get_local_size(0)) {
        const int lz = wordIdx / PAT_WORDS;
        const int wx = (wordIdx % PAT_WORDS) * 32;
        const int cz = oz + lz;
        uint v = 0;
        if (cz < h && ox + wx < w) {
            if (bedrock) {
                for (int b = 0; b < 32; ++b) {
                    const int cx = ox + wx + b;
                    if (cx >= w) break;
                    v |= (uint)bedrock_is_slime_fast(minX + cx, minZ + cz) << b;
                }
            } else {
                // v3.10.12.4：与密度流式内核一致，用「32 区块一个字的批量内核」代替逐区块判定
                //   （后者每区块都要一次 48 位 LCG，图案 GPU 流式 40k² 曾有 ~170 ms 花在填充位图上）
                const ulong rb = java_row_base(worldSeed, minZ + cz);
                const uint baseLo = (uint)rb, baseHi = (uint)(rb >> 32);
                uint t1 = 0, dd = 0, t2 = 0;
                java_tail_init(minX + ox + wx, &t1, &dd, &t2);
                v = java_hits_word32(baseLo, baseHi, &t1, &dd, &t2);
                if (ox + wx + 32 > w) {
                    const int valid = w - (ox + wx);
                    v &= (valid >= 32) ? 0xFFFFFFFFu : ((1u << valid) - 1u);
                }
            }
        }
        bits[wordIdx] = v;
    }
    if (lid == 0) { lcount = 0u; lbase = 0u; }
    barrier(CLK_LOCAL_MEM_FENCE);

    const int axMaxTile = strideX - 1;
    // v3.10.12.7：32 锚点位并行（纯 32 位运算，避免 64 位模拟开销）+ 按「行×组」展平任务，
    //   每个线程都有活干（每行 8 组，256 线程可跑 2 行）。
    const int groupsX32 = (strideX + 31) >> 5;
    const int totalTasks = strideZ * groupsX32;
    for (int task = lid; task < totalTasks; task += 256) {
        const int az = task / groupsX32;
        const int A = (task % groupsX32) * 32;
        uint ok = 0xFFFFFFFFu;
        for (int dz = 0; dz < rows; ++dz) {
            const uint en = enL[dz];
            if (en == 0u) continue;
            const uint gr = grL[dz];
            const int rowBase = (az + dz) * PAT_WORDS;
            for (int cc = 0; cc < cols; ++cc) {
                if (((en >> cc) & 1u) == 0u) continue;
                const int pos = A + cc;
                const int word = pos >> 5;
                const int sh = pos & 31;
                const int rb = rowBase + word;
                uint v;
                if (sh == 0) {
                    v = bits[rb];
                } else {
                    const uint hi = (word + 1 < PAT_WORDS) ? bits[rb + 1] : 0u;
                    v = (bits[rb] >> sh) | (hi << (32 - sh));
                }
                if (((gr >> cc) & 1u) != 0u) {
                    ok &= v;
                } else {
                    ok &= ~v;
                }
            }
        }
        if (maxHits == 0u) {
            // count-only: no hit output, no per-hit global atomic
            const int gz = minZ + oz + az;
            if (gz >= azMin && gz <= azMax) {
                const int gxBase = minX + ox + A;
                int lo = axMin - gxBase;
                int hi = axMax - gxBase;
                if (lo < 0) lo = 0;
                if (hi > 31) hi = 31;
                const int tileHi = axMaxTile - A;
                if (hi > tileHi) hi = tileHi;
                if (lo <= hi) {
                    uint mask = (hi >= 31) ? 0xFFFFFFFFu : ((1u << (hi + 1)) - 1u);
                    if (lo > 0) mask &= ~((1u << lo) - 1u);
                    const uint cnt = (uint)popcount(ok & mask);
                    if (cnt) atomic_add(&lcount, cnt);
                }
            }
            continue;
        }
        for (int i = 0; i < 32; ++i) {
            if (((ok >> i) & 1u) == 0u) continue;
            const int ax = A + i;
            if (ax > axMaxTile) break;
            const int cx = minX + ox + ax;
            const int cz = minZ + oz + az;
            if (cx < axMin || cx > axMax || cz < azMin || cz > azMax) continue;
            const uint li = atomic_inc(&lcount);
            if (li < 256u) {
                lhitX[li] = (uint)cx;
                lhitZ[li] = (uint)cz;
            } else {
                const uint slot = atomic_inc(counter);
                if (slot < maxHits) hits[slot] = (int2)(cx, cz);
            }
        }
    }

    // v3.10.12.4：每 workgroup 一次块预留，整块写出
    barrier(CLK_LOCAL_MEM_FENCE);
    if (maxHits == 0u) {
        if (lid == 0 && lcount > 0u) atomic_add(counter, lcount);
        return;
    }
    if (lid == 0) {
        const uint n = (lcount < 256u) ? lcount : 256u;
        lbase = atomic_add(counter, n);
    }
    barrier(CLK_LOCAL_MEM_FENCE);
    {
        const uint n = (lcount < 256u) ? lcount : 256u;
        if (lbase < maxHits) {
            const uint lim = (lbase + n <= maxHits) ? n : (maxHits - lbase);
            for (uint i = (uint)lid; i < lim; i += (uint)get_local_size(0)) {
                hits[lbase + i] = (int2)((int)lhitX[i], (int)lhitZ[i]);
            }
        }
    }
}

__kernel void scan_java_words(long worldSeed, int minX, int minZ, int w, int h, int wpr,
                              __global ulong* out)
{
    size_t idx = get_global_id(0);
    if (idx >= (size_t)wpr * (size_t)h) return;
    const int row = (int)(idx / (size_t)wpr);
    const int word = (int)(idx % (size_t)wpr);
    const int cxBase = minX + word * 64;
    const int cz = minZ + row;
    const ulong rowBase = java_row_base(worldSeed, cz);   // 每行一次
    const uint baseLo = (uint)rowBase, baseHi = (uint)(rowBase >> 32);
    uint t1 = 0, dd = 0, t2 = 0;
    java_tail_init(cxBase, &t1, &dd, &t2);
    const uint lo32 = java_hits_word32(baseLo, baseHi, &t1, &dd, &t2);
    const uint hi32 = java_hits_word32(baseLo, baseHi, &t1, &dd, &t2);
    out[idx] = (ulong)lo32 | ((ulong)hi32 << 32);
}

// ---------------------------------------------------------------------------
// v3.16.x 原型：相位复用打包字扫描 scan_java_words_phase（默认关闭，实验路径）。
//
// 思路来源：li_zi_O_o / SlimeFinder，commit 5dda64d，公开的 X/Z 相位复用说明；
// 本文件为独立实现（公式推导与本项目原型验证见 docs/research/3.16.1/），不复制其代码。
//
// 覆盖几何：以 base tile [baseX, baseX+tileW) x [baseZ, baseZ+tileH) 为「基准格」，
//   取 2 个 x 相位（步进 2^17）x NB 个 z 带（步进 2^17）。平面 (k,b) 即 base tile
//   平移到 (baseX + k*2^17, baseZ + b*2^17) 后的区域（每平面 tileW x tileH 区块）。
//   若把每个平面按上述偏移放回世界坐标，则恰好无重叠地覆盖
//   [baseX, baseX+2*2^17) x [baseZ, baseZ+NB*2^17) 的相位覆盖矩形（base tile = 格内区域）。
//
// 输出：平面优先（plane = k*NB+b），每个平面行主序，每 64 个连续 x 区块一个 word。
//   为在 AMD 上使用 32 位累加器，device 端输出为 uint 交错数组：uint 下标 2*W 为
//   word 低 32 位（x 偏移 W 段 0..31），2*W+1 为高 32 位（32..63）。
//   小端 host（产品现状 Windows/x64 + 小端 GPU）可直接按 ulong 数组回读（字节布局即
//   [lo32, hi32]）；其它字节序由 host 合成 ulong。两种方式都与 scan_java_words 的
//   ulong word 布局逐位一致。
//
// 数学（独立推导；C:\Temp\phase_reuse 原型 + tools/gpu/phase_words_probe 逐位验证）：
//   A(x) = termX(x) = sext32(x*x*4987142) + sext32(x*5947611)，
//   B(z) 由 java_row_base 给出。相位律（对任意 int32 坐标成立）：
//     A(x+2^17) - A(x) ≡ 2^17 (mod 2^18)，且低 17 位不变；B(z+2^17) 同理。
//   ⇒ state0 = (s ^ K ^ M) & (2^48-1) 按 16 位拆开后：
//       lo = (s_low16) ^ 0xE432、w、bias 只依赖低 16 位（相位间共享）；
//       vhi = thi(x+kP) + zhi(z+bP) + carry 的低 32 位（每平面一次加法）。
//   ⇒ 每个 chunk 的「一步 LCG」q = next>>16 可写成 q = vhi*0xDEECE66D + B (mod 2^32)，
//     而 bits = q>>1；旋转一乘测试
//       ((q - (q&1)) * 5^{-1} mod 2^32) < 0x33333330
//     精确等价于 bits%5==0 且 bits < 2147483640（与 2 的因子无关）。
//   ⇒ 首抽 bits 的奇偶 = parity(0,0) ^ k ^ b：每个 (k,b) 平面只有一侧是偶侧，
//     只有偶侧可能常规命中（bits%10==0 ⇒ bits 为偶），故每个平面只需对偶侧做一次
//     32 位乘（vh * 0xC62F6149 + bias）和一次无符号区间比较。
//   rare rejection：首抽 bits>=2147483640（概率 2^-28）的稀有态本内核输出 0
//     （上述阈值天然排除），host 用 findJavaRareHits 对输出 OR 修正——见
//     GpuSession::scanJavaWordsPhase；不做该修正时输出与旧内核的差异恰好是 rare hit。
//
// 参数限制（GpuSession 侧校验）：NB ∈ {4,8,15}（下面生成三个固定展开的内核）；
//   tileW,tileH > 0；tileW 不要求 64 对齐（尾 word 的越界位与 scan_java_words
//   一样按公式计算，旧内核同样保留这些位，故逐字节对拍成立）。
#define PHASE_STRIDE 131072
#define PHASE_T_MUL 0xC62F6149u   // (0xDEECE66D * modinv(5)) mod 2^32

// 每个 work-item 处理：(halfIdx, row, word)：word 的低/高 32 位段，一次算 2 个 x 相位。
//   - 两相位共享 low16 split（carry/loC/w/bias/parity），只需两条 tail 递推；
//   - 每个 band 的偶侧相位由 parity(0,0)^b 决定：偶数 band 用 thiEven、奇数 band 用 thiOdd，
//     每个 band 只做一次 32 位乘 + 一次区间比较，直接写进对应相位的累加器；
//   - 32 位累加器（每 work-item 共 2*NB 个 uint）；小端 host 直接按 ulong 回读，
//     其它字节序回退到 host 端合成。
// global size = 2 (halfIdx) * tileH * wpr。
#define PHASE_DEFINE_KERNEL(NAME, NB)                                                  \
__kernel void scan_java_words_phase##NAME(long worldSeed, int baseX, int baseZ,        \
                                          int tileH, int wpr,                          \
                                          __global uint* out)                          \
{                                                                                      \
    const size_t gid = get_global_id(0);                                               \
    const size_t nwords = (size_t)wpr * (size_t)tileH;                                 \
    if (gid >= 2u * nwords) return;                                                    \
    const size_t word = gid % (size_t)wpr;                                             \
    size_t t = gid / (size_t)wpr;                                                      \
    const int row = (int)(t % (size_t)tileH);                                          \
    const int halfIdx = (int)(t / (size_t)tileH);                                      \
    const int cxBase = baseX + (int)word * 64 + halfIdx * 32;                          \
    const int cz = baseZ + row;                                                        \
    const ulong rowBase0 = java_row_base(worldSeed, cz);                               \
    const uint zlo = (uint)rowBase0 & 0xFFFFu;                                         \
    uint zhi[NB];                                                                      \
    zhi[0] = (uint)((rowBase0 >> 16) & 0xFFFFFFFFUL);                                  \
    _Pragma("unroll")                                                                  \
    for (int b = 1; b < NB; ++b)                                                       \
        zhi[b] = (uint)((java_row_base(worldSeed, cz + b * PHASE_STRIDE) >> 16)         \
                        & 0xFFFFFFFFUL);                                               \
    uint acc0[NB], acc1[NB];                                                           \
    _Pragma("unroll")                                                                  \
    for (int b = 0; b < NB; ++b) { acc0[b] = 0u; acc1[b] = 0u; }                       \
    uint t1a, dda, t2a;                                                                \
    java_tail_init(cxBase, &t1a, &dda, &t2a);                                          \
    uint t1b, ddb, t2b;                                                                \
    java_tail_init(cxBase + PHASE_STRIDE, &t1b, &ddb, &t2b);                           \
    _Pragma("unroll 4")                                                                \
    for (int i = 0; i < 32; ++i) {                                                     \
        const uint loA = t1a + t2a;                                                    \
        const uint carryTa = (loA < t1a) ? 1u : 0u;                                    \
        const uint hiTailA = carryTa - (t1a >> 31u) - (t2a >> 31u);                    \
        const uint tlo = loA & 0xFFFFu;                                                \
        const uint thi0 = (loA >> 16u) | ((hiTailA & 0xFFFFu) << 16u);                 \
        const uint loB = t1b + t2b;                                                    \
        const uint carryTb = (loB < t1b) ? 1u : 0u;                                    \
        const uint hiTailB = carryTb - (t1b >> 31u) - (t2b >> 31u);                    \
        const uint thi1 = (loB >> 16u) | ((hiTailB & 0xFFFFu) << 16u);                 \
        const uint sum = tlo + zlo;                                                    \
        const uint carry = sum >> 16u;                                                 \
        const uint loC = (sum & 0xFFFFu) ^ 0xE432u;                                    \
        const uint lower = loC * 0xE66Du + 11u;                                        \
        const uint w = loC * 0xDEECu + (lower >> 16u);                                 \
        const uint shiw = thi0 + zhi[0] + carry + w;                                   \
        const uint parity = (shiw >> 1u) & 1u;                                         \
        const uint r0 = shiw & 1u;                                                     \
        const uint bias = (w - r0) * 0xCCCCCCCDu + ((loC ^ 0x8000u) << 16u);           \
        const uint maskTo1 = 0u - parity;                                              \
        const uint maskTo0 = ~maskTo1;                                                 \
        const uint thiEven = parity ? thi1 : thi0;                                     \
        const uint thiOdd = parity ? thi0 : thi1;                                      \
        _Pragma("unroll")                                                              \
        for (int b = 0; b < NB; b += 2) {                                              \
            const uint vh = (thiEven + zhi[b] + carry) ^ 0x5E434u;                     \
            const uint rem = vh * PHASE_T_MUL + bias;                                  \
            const uint pass = ((rem - 0x80000000u) < 0x33333330u) ? 1u : 0u;           \
            const uint bit = pass << (uint)i;                                          \
            acc0[b] |= bit & maskTo0;                                                  \
            acc1[b] |= bit & maskTo1;                                                  \
        }                                                                              \
        _Pragma("unroll")                                                              \
        for (int b = 1; b < NB; b += 2) {                                              \
            const uint vh = (thiOdd + zhi[b] + carry) ^ 0x5E434u;                      \
            const uint rem = vh * PHASE_T_MUL + bias;                                  \
            const uint pass = ((rem - 0x80000000u) < 0x33333330u) ? 1u : 0u;           \
            const uint bit = pass << (uint)i;                                          \
            acc0[b] |= bit & maskTo1;                                                  \
            acc1[b] |= bit & maskTo0;                                                  \
        }                                                                              \
        t1a += dda; dda += 2u * 4987142u; t2a += 5947611u;                           \
        t1b += ddb; ddb += 2u * 4987142u; t2b += 5947611u;                           \
    }                                                                                  \
    const size_t planeStride = (size_t)tileH * (size_t)wpr;                            \
    _Pragma("unroll")                                                                  \
    for (int b = 0; b < NB; ++b) {                                                     \
        const size_t base = (size_t)row * (size_t)wpr + word;                          \
        const size_t planeOff0 = (size_t)b * planeStride + base;                              \
        const size_t planeOff1 = ((size_t)NB + (size_t)b) * planeStride + base;               \
        out[2u * planeOff0 + (size_t)halfIdx] = acc0[b];                                      \
        out[2u * planeOff1 + (size_t)halfIdx] = acc1[b];                                      \
    }                                                                                  \
}
PHASE_DEFINE_KERNEL(4, 4)
PHASE_DEFINE_KERNEL(8, 8)
PHASE_DEFINE_KERNEL(15, 15)
#undef PHASE_DEFINE_KERNEL

// ================= v3.16.x H1 相位复用 streaming 原型（默认关闭） =================
// 目标：把 H1 预筛的 bitmap fill 从「逐 tile K2 fill」改为「2 个 x 相位 × NB 个 z 带的
//   相位复用 fill」，随后在同一 bitmap 语义上做阶段 A/B，dens_h1_emit 语义与
//   density_stream_h1 完全一致。默认关闭（host 需 SLIME_RING_H1_PHASE=1 才调用）。
//
// 覆盖几何（原型：256 步长 tile 网格 + group）：
//   P = 2^17 = 131072 = 512 × 256，故 256 步长的锚点 tile 网格与相位平移 (kP, bP) 自洽
//   （旧 H1 的 240 步长 tile 无法与 2^17 对齐，故本原型另立 256 网格；每个 tile 覆盖
//   256×256 个锚点（4×4 锚点块 × 64×64 块），emit 前按 ax/az 边界过滤，锚点集合与旧
//   H1 完全相同 ⇒ 命中多重集不变）。
//   - 一个 group = 基 tile 原点 (tileX + gi*256, tileZ + gj*256) 的 2 个 x 相位
//     （步进 P）× NB 个 z 带（步进 P），共 2*NB 个 tile；
//     平面 p = k*NB + b 的 tile 原点 = 基 tile 原点 + (kP, bP)。
//   - 每个 tile 填 DENS_H1P_BMW(272) 列 × DENS_H1P_BMH(270) 行 bitmap：
//     锚点 = 左上 256×256；右侧/下侧 halo 14 用于 15×15 窗口；多出的 2 列/0 行仅对齐。
//   - 一个覆盖矩形（coverage rect）= 2P（x）× NB*P（z），恰由 512×512 个 group 的
//     2*NB 个 tile 无重叠铺满；host 可按需只派发需要的 group 子集。
//
// 相位数学（与 scan_java_words_phase 相同，独立推导见 docs/research/3.16.1/
//   gpu_phase_reuse_analysis.md 与 C:\Temp\phase_reuse\）：
//   A(x+2^17)-A(x) ≡ 2^17 (mod 2^18) 且低 17 位不变；B(z+2^17) 同理。
//   ⇒ 同一 (x,z) 的全部 2*NB 个平面共享 low16 拆分（carry/loC/w/bias/r0/parity），
//     每个平面只剩一次 32 位乘 + 一次无符号区间比较。
//   偶侧选择：首抽 bits 奇偶 = parity(0,0) ^ k ^ b，只有偶侧可能常规命中，
//     故每列只需 NB 次乘法（每带恰好一个相位是偶侧），另一半相位恒 0。
//   rare-rejection：首抽 bits ≥ 2147483640 的稀有态本内核一律输出 0（上述阈值天然
//     排除）；host 用 JavaRare 的 findJavaRareHits 预计算 rare 命中坐标，并在阶段内核
//     把对应位 OR 回 LDS bitmap（填充内核不处理 rare，避免每平面额外的检测成本）。
//
// bitmap 输出布局（fill 内核）：group → plane(k*NB+b) → row(270) → word(9) uint，
//   word w 的 bit i = 列 w*32+i；word 8 仅低 16 位有效（列 256..271），高位恒 0。
#define DENS_H1P_P 131072
#define DENS_H1P_STRIDE 256
#define DENS_H1P_BLOCKS 64                 // 每轴 4x4 锚点块数：256/4
#define DENS_H1P_BPG 16                    // 阶段 A 每组负责的连续块行数（64/4）
#define DENS_H1P_GROUPS 4
#define DENS_H1P_WU 18                     // 超集宽度 = 4 + 15 - 1
#define DENS_H1P_UMASK 0x3FFFFu
#define DENS_H1P_BMW 272                   // bitmap 列数
#define DENS_H1P_BMH 270                   // bitmap 行数
#define DENS_H1P_WORDS 9                   // 272/32 向上取整
#define DENS_H1P_PLANE_WORDS (DENS_H1P_BMH * DENS_H1P_WORDS)   // 2430
#define DENS_H1P_THREADS 256
#define DENS_H1P_LIST_CAP 512

static inline uint dens_h1p_row_bits(__local const uint* bits, int row, int word, int shift)
{
    const int base = row * DENS_H1P_WORDS + word;
    uint v = bits[base] >> shift;
    if (shift + DENS_H1P_WU > 32) {
        v |= bits[base + 1] << (32 - shift);
    }
    return v;
}

static inline int dens_h1p_window_count(__local const uint* bits, int ax, int azLocal, uint mask)
{
    const int word = ax >> 5;
    const int shift = ax & 31;
    const bool cross = (shift + 15 > 32);
    int cnt = 0;
    for (int i = 0; i < 15; ++i) {
        const int base = (azLocal + i) * DENS_H1P_WORDS + word;
        uint v = bits[base] >> shift;
        if (cross) v |= bits[base + 1] << (32 - shift);
        cnt += (int)popcount(v & mask);
    }
    return cnt;
}

// ① 相位复用填充内核：每个 work-item 处理一个 (group, row, word)
//   = 32 个 x 列 × 2 个 x 相位 × NB 个 z 带；输出 2*NB 个 32 位字。
#define DENS_H1P_DEFINE_FILL(NAME, NB)                                                  \
__kernel void dens_h1_phase_fill##NAME(long worldSeed, int tileX, int tileZ,            \
                                       int groupsX, int groupsZ,                        \
                                       __global uint* out)                              \
{                                                                                       \
    const size_t total = (size_t)groupsX * (size_t)groupsZ *                           \
                         (size_t)(DENS_H1P_BMH * DENS_H1P_WORDS);                       \
    const size_t gid = get_global_id(0);                                                \
    if (gid >= total) return;                                                           \
    const uint word = (uint)(gid % (size_t)DENS_H1P_WORDS);                             \
    size_t t = gid / (size_t)DENS_H1P_WORDS;                                            \
    const int row = (int)(t % (size_t)DENS_H1P_BMH);                                    \
    const size_t groupIdx = t / (size_t)DENS_H1P_BMH;                                   \
    const int gi = (int)(groupIdx % (size_t)groupsX);                                   \
    const int gj = (int)(groupIdx / (size_t)groupsX);                                   \
    const int originX = tileX + gi * DENS_H1P_STRIDE;                                   \
    const int originZ = tileZ + gj * DENS_H1P_STRIDE;                                   \
    const int cz = originZ + row;                                                       \
    const ulong rowBase0 = java_row_base(worldSeed, cz);                                \
    const uint zlo = (uint)rowBase0 & 0xFFFFu;                                          \
    uint zhi[NB];                                                                       \
    zhi[0] = (uint)((rowBase0 >> 16) & 0xFFFFFFFFUL);                                   \
    _Pragma("unroll")                                                                   \
    for (int b = 1; b < NB; ++b)                                                        \
        zhi[b] = (uint)((java_row_base(worldSeed, cz + b * DENS_H1P_P) >> 16)           \
                        & 0xFFFFFFFFUL);                                                \
    const int cxBase = originX + (int)word * 32;                                        \
    uint acc0[NB], acc1[NB];                                                            \
    _Pragma("unroll")                                                                   \
    for (int b = 0; b < NB; ++b) { acc0[b] = 0u; acc1[b] = 0u; }                        \
    uint t1a, dda, t2a;                                                                 \
    java_tail_init(cxBase, &t1a, &dda, &t2a);                                           \
    uint t1b, ddb, t2b;                                                                 \
    java_tail_init(cxBase + DENS_H1P_P, &t1b, &ddb, &t2b);                              \
    _Pragma("unroll 4")                                                                \
    for (int i = 0; i < 32; ++i) {                                                      \
        const uint loA = t1a + t2a;                                                     \
        const uint carryTa = (loA < t1a) ? 1u : 0u;                                     \
        const uint hiTailA = carryTa - (t1a >> 31u) - (t2a >> 31u);                     \
        const uint tlo = loA & 0xFFFFu;                                                 \
        const uint thi0 = (loA >> 16u) | ((hiTailA & 0xFFFFu) << 16u);                  \
        const uint loB = t1b + t2b;                                                     \
        const uint carryTb = (loB < t1b) ? 1u : 0u;                                     \
        const uint hiTailB = carryTb - (t1b >> 31u) - (t2b >> 31u);                     \
        const uint thi1 = (loB >> 16u) | ((hiTailB & 0xFFFFu) << 16u);                  \
        const uint sum = tlo + zlo;                                                     \
        const uint carry = sum >> 16u;                                                  \
        const uint loC = (sum & 0xFFFFu) ^ 0xE432u;                                     \
        const uint lower = loC * 0xE66Du + 11u;                                         \
        const uint w = loC * 0xDEECu + (lower >> 16u);                                  \
        const uint shiw = thi0 + zhi[0] + carry + w;                                    \
        const uint parity = (shiw >> 1u) & 1u;                                          \
        const uint r0 = shiw & 1u;                                                      \
        const uint bias = (w - r0) * 0xCCCCCCCDu + ((loC ^ 0x8000u) << 16u);            \
        const uint maskTo1 = 0u - parity;                                               \
        const uint maskTo0 = ~maskTo1;                                                  \
        const uint thiEven = parity ? thi1 : thi0;                                      \
        const uint thiOdd = parity ? thi0 : thi1;                                       \
        _Pragma("unroll")                                                               \
        for (int b = 0; b < NB; b += 2) {                                               \
            const uint vh = (thiEven + zhi[b] + carry) ^ 0x5E434u;                      \
            const uint rem = vh * PHASE_T_MUL + bias;                                   \
            const uint pass = ((rem - 0x80000000u) < 0x33333330u) ? 1u : 0u;            \
            const uint bit = pass << (uint)i;                                           \
            acc0[b] |= bit & maskTo0;                                                   \
            acc1[b] |= bit & maskTo1;                                                   \
        }                                                                               \
        _Pragma("unroll")                                                               \
        for (int b = 1; b < NB; b += 2) {                                               \
            const uint vh = (thiOdd + zhi[b] + carry) ^ 0x5E434u;                       \
            const uint rem = vh * PHASE_T_MUL + bias;                                   \
            const uint pass = ((rem - 0x80000000u) < 0x33333330u) ? 1u : 0u;            \
            const uint bit = pass << (uint)i;                                           \
            acc0[b] |= bit & maskTo1;                                                   \
            acc1[b] |= bit & maskTo0;                                                   \
        }                                                                               \
        t1a += dda; dda += 2u * 4987142u; t2a += 5947611u;                              \
        t1b += ddb; ddb += 2u * 4987142u; t2b += 5947611u;                              \
    }                                                                                   \
    if (word == (uint)(DENS_H1P_WORDS - 1)) {                                           \
        const uint keep = (1u << (DENS_H1P_BMW - 32 * (DENS_H1P_WORDS - 1))) - 1u;      \
        _Pragma("unroll")                                                               \
        for (int b = 0; b < NB; ++b) { acc0[b] &= keep; acc1[b] &= keep; }              \
    }                                                                                   \
    const size_t groupStride = (size_t)(2 * NB) * (size_t)DENS_H1P_PLANE_WORDS;         \
    const size_t slide = (size_t)row * (size_t)DENS_H1P_WORDS + (size_t)word;           \
    _Pragma("unroll")                                                                   \
    for (int b = 0; b < NB; ++b) {                                                      \
        out[(size_t)groupIdx * groupStride + (size_t)b * (size_t)DENS_H1P_PLANE_WORDS   \
            + slide] = acc0[b];                                                         \
        out[(size_t)groupIdx * groupStride + (size_t)(NB + b) * (size_t)DENS_H1P_PLANE_WORDS \
            + slide] = acc1[b];                                                         \
    }                                                                                   \
}

DENS_H1P_DEFINE_FILL(1, 1)
DENS_H1P_DEFINE_FILL(15, 15)

#undef DENS_H1P_DEFINE_FILL

// ② H1 阶段 A/B 内核：一个 workgroup 处理一个 tile（从全局 bitmap 载入 LDS，9.7 KB），
//   阶段 A 块级 18×18 上界 + 阶段 B 精确 15×15 计数，发射语义与 density_stream_h1 相同。
//   rare 修正：把 host 预计算的 rare 命中位 OR 进 LDS bitmap（在 barrier 之前）。



__kernel void dens_h1_phase_fillc15(long worldSeed, int tileX, int tileZ,                                                    int groupsX, int groupsZ,                                                                __global uint* out, int axMin, int axMax, int azMin, int azMax)                               {                                                                                            const size_t total = (size_t)groupsX * (size_t)groupsZ *                                                     (size_t)(DENS_H1P_BMH * DENS_H1P_WORDS);                            const size_t gid = get_global_id(0);                                                     if (gid >= total) return;                                                                const uint word = (uint)(gid % (size_t)DENS_H1P_WORDS);                                  size_t t = gid / (size_t)DENS_H1P_WORDS;                                                 const int row = (int)(t % (size_t)DENS_H1P_BMH);                                         const size_t groupIdx = t / (size_t)DENS_H1P_BMH;                                        const int gi = (int)(groupIdx % (size_t)groupsX);                                        const int gj = (int)(groupIdx / (size_t)groupsX);                                        const int originX = tileX + gi * DENS_H1P_STRIDE;                                        const int originZ = tileZ + gj * DENS_H1P_STRIDE;                                        const int cz = originZ + row;                                                            const ulong rowBase0 = java_row_base(worldSeed, cz);                                     const uint zlo = (uint)rowBase0 & 0xFFFFu;                                                                                                    const int cxBase = originX + (int)word * 32;                                             uint uniAcc[15];
    if (originX > axMax || originX + DENS_H1P_BMW - 1 < axMin ||
        originZ > azMax || originZ + DENS_H1P_BMH - 1 < azMin) return;
    uint parityAcc = 0u;                                                                 _Pragma("unroll")                                                                        for (int b = 0; b < 15; ++b) uniAcc[b] = 0u;                             uint t1a, dda, t2a;                                                                      java_tail_init(cxBase, &t1a, &dda, &t2a);                                                uint t1b, ddb, t2b;                                                                      java_tail_init(cxBase + DENS_H1P_P, &t1b, &ddb, &t2b);                                   _Pragma("unroll 4")                                                                     for (int i = 0; i < 32; ++i) {                                                               const uint loA = t1a + t2a;                                                              const uint carryTa = (loA < t1a) ? 1u : 0u;                                              const uint hiTailA = carryTa - (t1a >> 31u) - (t2a >> 31u);                              const uint tlo = loA & 0xFFFFu;                                                          const uint thi0 = (loA >> 16u) | ((hiTailA & 0xFFFFu) << 16u);                           const uint loB = t1b + t2b;                                                              const uint carryTb = (loB < t1b) ? 1u : 0u;                                              const uint hiTailB = carryTb - (t1b >> 31u) - (t2b >> 31u);                              const uint thi1 = (loB >> 16u) | ((hiTailB & 0xFFFFu) << 16u);                           const uint sum = tlo + zlo;                                                              const uint carry = sum >> 16u;                                                           const uint loC = (sum & 0xFFFFu) ^ 0xE432u;                                              const uint lower = loC * 0xE66Du + 11u;                                                  const uint w = loC * 0xDEECu + (lower >> 16u);                                           const uint shiw = thi0 + (uint)((rowBase0 >> 16) & 0xFFFFFFFFUL) + carry + w;                                             const uint parity = (shiw >> 1u) & 1u;                                                   const uint r0 = shiw & 1u;                                                               const uint bias = (w - r0) * 0xCCCCCCCDu + ((loC ^ 0x8000u) << 16u);                     
    parityAcc |= parity << (uint)i;                                                           const uint thiEven = parity ? thi1 : thi0;                                               const uint thiOdd = parity ? thi0 : thi1;                                                _Pragma("unroll")                                                                        for (int b = 0; b < 15; b += 2) {                                                            const uint vh = (thiEven + (uint)((java_row_base(worldSeed, cz + b * DENS_H1P_P) >> 16) & 0xFFFFFFFFUL) + carry) ^ 0x5E434u;                                   const uint rem = vh * PHASE_T_MUL + bias;                                                const uint pass = ((rem - 0x80000000u) < 0x33333330u) ? 1u : 0u;                         uniAcc[b] |= pass << (uint)i;                                                            }                                                                                        _Pragma("unroll")                                                                        for (int b = 1; b < 15; b += 2) {                                                            const uint vh = (thiOdd + (uint)((java_row_base(worldSeed, cz + b * DENS_H1P_P) >> 16) & 0xFFFFFFFFUL) + carry) ^ 0x5E434u;                                    const uint rem = vh * PHASE_T_MUL + bias;                                                const uint pass = ((rem - 0x80000000u) < 0x33333330u) ? 1u : 0u;                         uniAcc[b] |= pass << (uint)i;                                                            }                                                                                        t1a += dda; dda += 2u * 4987142u; t2a += 5947611u;                                       t1b += ddb; ddb += 2u * 4987142u; t2b += 5947611u;                                   }                                                                                        if (word == (uint)(DENS_H1P_WORDS - 1)) {                                                    const uint keep = (1u << (DENS_H1P_BMW - 32 * (DENS_H1P_WORDS - 1))) - 1u;               _Pragma("unroll")                                                                        for (int b = 0; b < 15; ++b) uniAcc[b] &= keep;                   }                                                                                        const size_t groupStride = (size_t)16 * (size_t)DENS_H1P_PLANE_WORDS;
    const size_t slide = (size_t)row * (size_t)DENS_H1P_WORDS + (size_t)word;
    _Pragma("unroll")
    for (int b = 0; b < 15; ++b) {
        out[(size_t)groupIdx * groupStride + (size_t)b * (size_t)DENS_H1P_PLANE_WORDS
            + slide] = uniAcc[b];
    }
    out[(size_t)groupIdx * groupStride + (size_t)15 * (size_t)DENS_H1P_PLANE_WORDS
        + slide] = parityAcc;
}

#define DENS_H1P_DEFINE_STAGE(NAME, NB)                                                 \
__kernel void dens_h1_phase_stage##NAME(int tileX, int tileZ, int groupsX,              \
                                        int thr, int axMin, int axMax, int azMin,       \
                                        int azMax, uint maxHits,                        \
                                        __global const uint* bitmap,                    \
                                        __global const int4* rareEntries, int rareCount, \
                                        __global int2* hits, __global uchar* counts,    \
                                        __global uint* counter, int mode,               \
                                        int bucketShift, long start2x, long start2z,    \
                                        long cutoffD2, __global uint* hist)             \
{                                                                                       \
    __local uint bits[DENS_H1P_PLANE_WORDS];                                            \
    __local uchar h1Ring[DENS_H1P_THREADS * (DENS_H1P_WU / 2)];                               \
    __local uchar h1PassQ[DENS_H1P_LIST_CAP];                                           \
    __local uchar h1PassBX[DENS_H1P_LIST_CAP];                                          \
    __local uint h1PassCount;                                                           \
    __local uint h1Overflow;                                                            \
    __local uint lhitX[256];                                                            \
    __local uint lhitZ[256];                                                            \
    __local uchar lhitC[256];                                                           \
    __local uint lcount;                                                                \
    __local uint lbase;                                                                 \
    const int lid = (int)get_local_id(0);                                               \
    const int wg = (int)get_group_id(0);                                                \
    const int planesPerGroup = 2 * NB;                                                  \
    const int p = wg % planesPerGroup;                                                  \
    const int groupIdx = wg / planesPerGroup;                                           \
    const int k = (p >= NB) ? 1 : 0;                                                    \
    const int b = p - k * NB;                                                           \
    const int gi = groupIdx % groupsX;                                                  \
    const int gj = groupIdx / groupsX;                                                  \
    const int originX = tileX + gi * DENS_H1P_STRIDE + k * DENS_H1P_P;                  \
    const int originZ = tileZ + gj * DENS_H1P_STRIDE + b * DENS_H1P_P;                  \
    if (originX > axMax || originX + DENS_H1P_BMW - 1 < axMin ||                        \
        originZ > azMax || originZ + DENS_H1P_BMH - 1 < azMin) return;                     \
    const size_t bitmapBase = ((size_t)groupIdx * (size_t)planesPerGroup + (size_t)p)   \
                              * (size_t)DENS_H1P_PLANE_WORDS;                           \
    for (int i = lid; i < DENS_H1P_PLANE_WORDS; i += DENS_H1P_THREADS)                  \
        bits[i] = bitmap[bitmapBase + (size_t)i];                                       \
    for (int i = lid; i < rareCount; i += DENS_H1P_THREADS) {                           \
        const int4 e = rareEntries[i];                                                  \
        if (e.s0 == groupIdx && e.s1 == p) bits[e.s2] |= (uint)e.s3;                    \
    }                                                                                   \
    if (lid == 0) {                                                                     \
        lcount = 0u; lbase = 0u; h1PassCount = 0u; h1Overflow = 0u;                     \
    }                                                                                   \
    barrier(CLK_LOCAL_MEM_FENCE);                                                       \
    /* 阶段 A：256 线程 = 4 组 × 64 块列；每组连续 16 个块行 */                        \
    {                                                                                   \
                        const int grp = lid / DENS_H1P_BLOCKS;                                          \
        const int bx = lid - grp * DENS_H1P_BLOCKS;                                     \
        const int x0 = bx * 4;                                                          \
        const int word = x0 >> 5;                                                       \
        const int shift = x0 & 31;                                                      \
        const int q0 = grp * DENS_H1P_BPG;                                              \
        int slot = (2 * q0) % (DENS_H1P_WU / 2);                                        \
        int u = 0;                                                                      \
        for (int i = 0; i < DENS_H1P_WU / 2; ++i) {                                     \
            const int r = 4 * q0 + 2 * i;                                               \
            const uint lo = dens_h1p_row_bits(bits, r, word, shift) & DENS_H1P_UMASK;   \
            const uint hi = dens_h1p_row_bits(bits, r + 1, word, shift) & DENS_H1P_UMASK; \
            const int hc = (int)popcount(((ulong)hi << 18) | (ulong)lo);                \
            u += hc;                                                                    \
            h1Ring[lid * (DENS_H1P_WU / 2) + slot] = (uchar)hc;                               \
            if (++slot == DENS_H1P_WU / 2) slot = 0;                                    \
        }                                                                               \
        for (int kk = 0; kk < DENS_H1P_BPG; ++kk) {                                     \
            const int q = q0 + kk;                                                      \
            if (u >= thr) {                                                             \
                const uint li = atomic_inc(&h1PassCount);                               \
                if (li < DENS_H1P_LIST_CAP) {                                           \
                    h1PassQ[li] = (uchar)q;                                             \
                    h1PassBX[li] = (uchar)bx;                                           \
                } else {                                                                \
                    h1Overflow = 1u;                                                    \
                }                                                                       \
            }                                                                           \
            if (kk + 1 < DENS_H1P_BPG) {                                                \
                const int rAdd = 4 * q + DENS_H1P_WU;                                   \
                for (int i = 0; i < 2; ++i) {                                           \
                    const int rn = rAdd + 2 * i;                                        \
                    const uint lo = dens_h1p_row_bits(bits, rn, word, shift) & DENS_H1P_UMASK; \
                    const uint hi = dens_h1p_row_bits(bits, rn + 1, word, shift) & DENS_H1P_UMASK; \
                    const int hc = (int)popcount(((ulong)hi << 18) | (ulong)lo);        \
                    const int old = (int)h1Ring[lid * (DENS_H1P_WU / 2) + slot];              \
                    h1Ring[lid * (DENS_H1P_WU / 2) + slot] = (uchar)hc;                       \
                    if (++slot == DENS_H1P_WU / 2) slot = 0;                            \
                    u += hc - old;                                                      \
                }                                                                       \
            }                                                                           \
        }                                                                               \
    }                                                                               \
barrier(CLK_LOCAL_MEM_FENCE);                                                       \
    const uint wmask = (1u << 15) - 1u;                                                 \
    if (h1Overflow == 0u) {                                                             \
                        const uint tasks = h1PassCount * 2u;                                            \
        for (uint t = (uint)lid; t < tasks; t += DENS_H1P_THREADS) {                    \
            const uint bi = t >> 1;                                                     \
            const int side2 = (int)(t & 1u);                                             \
            const int bx2 = (int)h1PassBX[bi];                                          \
            const int q2 = (int)h1PassQ[bi];                                            \
            const int ax0 = 4 * bx2 + 2 * side2;                                         \
            const int word0 = ax0 >> 5;                                                 \
            const int shift0 = ax0 & 31;                                                \
            int h[2][18];                                                               \
            _Pragma("unroll")                                                           \
            for (int r = 0; r < 18; ++r) {                                              \
                const uint v18 = dens_h1p_row_bits(bits, 4 * q2 + r, word0, shift0)     \
                                 & 0x3FFFFu;                                            \
                int c = (int)popcount(v18 & 0x7FFFu);                                   \
                h[0][r] = c;                                                            \
                c = c - (int)((v18 >> 0) & 1u) + (int)((v18 >> 15) & 1u);               \
                h[1][r] = c;                                                            \
            }                                                                           \
            for (int hx = 0; hx < 2; ++hx) {                                            \
                const int ax = ax0 + hx;                                                \
                const int cx = originX + ax;                                            \
                if (cx < axMin || cx > axMax) continue;                                 \
                int cnt = 0;                                                            \
                _Pragma("unroll")                                                       \
                for (int r = 0; r < 15; ++r) cnt += h[hx][r];                           \
                for (int dz = 0; dz < 4; ++dz) {                                        \
                    const int cz = originZ + 4 * q2 + dz;                               \
                    if (cz >= azMin && cz <= azMax && cnt >= thr) {                     \
                        dens_h1_emit(mode, cx, cz, cnt, 15, bucketShift, start2x,       \
                                     start2z, cutoffD2, hist, hits, counts, counter,    \
                                     maxHits, lhitX, lhitZ, lhitC, &lcount);            \
                    }                                                                   \
                    if (dz < 3) cnt += h[hx][15 + dz] - h[hx][dz];                      \
                }                                                                       \
            }                                                                           \
        }                                                                               \
    } else {                                                                            \
        for (int bi = lid; bi < DENS_H1P_BLOCKS * DENS_H1P_BLOCKS;                      \
             bi += DENS_H1P_THREADS) {                                                  \
            const int q2 = bi / DENS_H1P_BLOCKS;                                        \
            const int bx2 = bi - q2 * DENS_H1P_BLOCKS;                                  \
            for (int dz = 0; dz < 4; ++dz) {                                            \
                const int azLocal = 4 * q2 + dz;                                        \
                const int cz = originZ + azLocal;                                       \
                if (cz < azMin || cz > azMax) continue;                                 \
                for (int dx = 0; dx < 4; ++dx) {                                        \
                    const int ax = 4 * bx2 + dx;                                        \
                    const int cx = originX + ax;                                        \
                    if (cx < axMin || cx > axMax) continue;                             \
                    const int cnt = dens_h1p_window_count(bits, ax, azLocal, wmask);    \
                    if (cnt >= thr) {                                                   \
                        dens_h1_emit(mode, cx, cz, cnt, 15, bucketShift, start2x,       \
                                     start2z, cutoffD2, hist, hits, counts, counter,    \
                                     maxHits, lhitX, lhitZ, lhitC, &lcount);            \
                    }                                                                   \
                }                                                                       \
            }                                                                           \
        }                                                                               \
    }                                                                                   \
    barrier(CLK_LOCAL_MEM_FENCE);                                                       \
    if (lid == 0) {                                                                     \
        const uint n = (lcount < 256u) ? lcount : 256u;                                 \
        lbase = atomic_add(counter, n);                                                 \
    }                                                                                   \
    barrier(CLK_LOCAL_MEM_FENCE);                                                       \
    {                                                                                   \
        const uint n = (lcount < 256u) ? lcount : 256u;                                 \
        if (lbase < maxHits) {                                                          \
            const uint lim = (lbase + n <= maxHits) ? n : (maxHits - lbase);            \
            for (uint i = (uint)lid; i < lim; i += DENS_H1P_THREADS) {                  \
                hits[lbase + i] = (int2)((int)lhitX[i], (int)lhitZ[i]);                 \
                counts[lbase + i] = (uchar)lhitC[i];                                    \
            }                                                                           \
        }                                                                               \
    }                                                                                   \
}

DENS_H1P_DEFINE_STAGE(1, 1)
DENS_H1P_DEFINE_STAGE(15, 15)
#define DENS_H1P_DEFINE_STAGE_C(NAME, NB)                                                 \
__kernel void dens_h1_phase_stagec##NAME(int tileX, int tileZ, int groupsX,              \
                                        int thr, int axMin, int axMax, int azMin,       \
                                        int azMax, uint maxHits,                        \
                                        __global const uint* bitmap,                    \
                                        __global const int4* rareEntries, int rareCount, \
                                        __global int2* hits, __global uchar* counts,    \
                                        __global uint* counter, int mode,               \
                                        int bucketShift, long start2x, long start2z,    \
                                        long cutoffD2, __global uint* hist)             \
{                                                                                       \
    __local uint bits[DENS_H1P_PLANE_WORDS];                                            \
    __local uchar h1Ring[DENS_H1P_THREADS * DENS_H1P_WU];                               \
    __local uchar h1PassQ[DENS_H1P_LIST_CAP];                                           \
    __local uchar h1PassBX[DENS_H1P_LIST_CAP];                                          \
    __local uint h1PassCount;                                                           \
    __local uint h1Overflow;                                                            \
    __local uint lhitX[256];                                                            \
    __local uint lhitZ[256];                                                            \
    __local uchar lhitC[256];                                                           \
    __local uint lcount;                                                                \
    __local uint lbase;                                                                 \
    const int lid = (int)get_local_id(0);                                               \
    const int wg = (int)get_group_id(0);                                                \
    const int planesPerGroup = 2 * NB;                                                  \
    const int p = wg % planesPerGroup;                                                  \
    const int groupIdx = wg / planesPerGroup;                                           \
    const int k = (p >= NB) ? 1 : 0;                                                    \
    const int b = p - k * NB;                                                           \
    const int gi = groupIdx % groupsX;                                                  \
    const int gj = groupIdx / groupsX;                                                  \
    const int originX = tileX + gi * DENS_H1P_STRIDE + k * DENS_H1P_P;                  \
    const int originZ = tileZ + gj * DENS_H1P_STRIDE + b * DENS_H1P_P;                  \
    if (originX > axMax || originX + DENS_H1P_BMW - 1 < axMin ||                        \
        originZ > azMax || originZ + DENS_H1P_BMH - 1 < azMin) return;                     \
    const size_t groupBaseC = (size_t)groupIdx * 16u * (size_t)DENS_H1P_PLANE_WORDS;    \
    const size_t planeBaseC = groupBaseC + (size_t)b * (size_t)DENS_H1P_PLANE_WORDS;    \
    const size_t parityBaseC = groupBaseC + 15u * (size_t)DENS_H1P_PLANE_WORDS;          \
    for (int i = lid; i < DENS_H1P_PLANE_WORDS; i += DENS_H1P_THREADS) {                 \
        const uint uniC = bitmap[planeBaseC + (size_t)i];                               \
        const uint parC = bitmap[parityBaseC + (size_t)i];                              \
        const uint maskC = (((b & 1) == 0) == (k == 0)) ? ~parC : parC;                 \
        bits[i] = uniC & maskC;                                                         \
    }                                                                                   \
    for (int i = lid; i < rareCount; i += DENS_H1P_THREADS) {                           \
        const int4 e = rareEntries[i];                                                  \
        if (e.s0 == groupIdx && e.s1 == p) bits[e.s2] |= (uint)e.s3;                    \
    }                                                                                   \
    if (lid == 0) {                                                                     \
        lcount = 0u; lbase = 0u; h1PassCount = 0u; h1Overflow = 0u;                     \
    }                                                                                   \
    barrier(CLK_LOCAL_MEM_FENCE);                                                       \
    /* 阶段 A：256 线程 = 4 组 × 64 块列；每组连续 16 个块行 */                        \
    {                                                                                   \
        const int grp = lid / DENS_H1P_BLOCKS;                                          \
        const int bx = lid - grp * DENS_H1P_BLOCKS;                                     \
        const int x0 = bx * 4;                                                          \
        const int word = x0 >> 5;                                                       \
        const int shift = x0 & 31;                                                      \
        const int q0 = grp * DENS_H1P_BPG;                                              \
        int slot = (4 * q0) % DENS_H1P_WU;                                              \
        int u = 0;                                                                      \
        int r = 4 * q0;                                                                 \
        for (int i = 0; i < DENS_H1P_WU; ++i, ++r) {                                    \
            const int hc = (int)popcount(dens_h1p_row_bits(bits, r, word, shift)        \
                                         & DENS_H1P_UMASK);                             \
            u += hc;                                                                    \
            h1Ring[lid * DENS_H1P_WU + slot] = (uchar)hc;                               \
            if (++slot == DENS_H1P_WU) slot = 0;                                        \
        }                                                                               \
        for (int kk = 0; kk < DENS_H1P_BPG; ++kk) {                                     \
            const int q = q0 + kk;                                                      \
            if (u >= thr) {                                                             \
                const uint li = atomic_inc(&h1PassCount);                               \
                if (li < DENS_H1P_LIST_CAP) {                                           \
                    h1PassQ[li] = (uchar)q;                                             \
                    h1PassBX[li] = (uchar)bx;                                           \
                } else {                                                                \
                    h1Overflow = 1u;                                                    \
                }                                                                       \
            }                                                                           \
            if (kk + 1 < DENS_H1P_BPG) {                                                \
                const int rAdd = 4 * q + DENS_H1P_WU;                                   \
                for (int i = 0; i < 4; ++i) {                                           \
                    const int rn = rAdd + i;                                            \
                    const int hc = (int)popcount(dens_h1p_row_bits(bits, rn, word,      \
                                                                   shift)               \
                                                 & DENS_H1P_UMASK);                     \
                    const int old = (int)h1Ring[lid * DENS_H1P_WU + slot];              \
                    h1Ring[lid * DENS_H1P_WU + slot] = (uchar)hc;                       \
                    if (++slot == DENS_H1P_WU) slot = 0;                                \
                    u += hc - old;                                                      \
                }                                                                       \
            }                                                                           \
        }                                                                               \
    }                                                                                   \
    barrier(CLK_LOCAL_MEM_FENCE);                                                       \
    const uint wmask = (1u << 15) - 1u;                                                 \
    if (h1Overflow == 0u) {                                                             \
                        const uint tasks = h1PassCount * 2u;                                            \
        for (uint t = (uint)lid; t < tasks; t += DENS_H1P_THREADS) {                    \
            const uint bi = t >> 1;                                                     \
            const int side2 = (int)(t & 1u);                                             \
            const int bx2 = (int)h1PassBX[bi];                                          \
            const int q2 = (int)h1PassQ[bi];                                            \
            const int ax0 = 4 * bx2 + 2 * side2;                                         \
            const int word0 = ax0 >> 5;                                                 \
            const int shift0 = ax0 & 31;                                                \
            int h[2][18];                                                               \
            _Pragma("unroll")                                                           \
            for (int r = 0; r < 18; ++r) {                                              \
                const uint v18 = dens_h1p_row_bits(bits, 4 * q2 + r, word0, shift0)     \
                                 & 0x3FFFFu;                                            \
                int c = (int)popcount(v18 & 0x7FFFu);                                   \
                h[0][r] = c;                                                            \
                c = c - (int)((v18 >> 0) & 1u) + (int)((v18 >> 15) & 1u);               \
                h[1][r] = c;                                                            \
            }                                                                           \
            for (int hx = 0; hx < 2; ++hx) {                                            \
                const int ax = ax0 + hx;                                                \
                const int cx = originX + ax;                                            \
                if (cx < axMin || cx > axMax) continue;                                 \
                int cnt = 0;                                                            \
                _Pragma("unroll")                                                       \
                for (int r = 0; r < 15; ++r) cnt += h[hx][r];                           \
                for (int dz = 0; dz < 4; ++dz) {                                        \
                    const int cz = originZ + 4 * q2 + dz;                               \
                    if (cz >= azMin && cz <= azMax && cnt >= thr) {                     \
                        dens_h1_emit(mode, cx, cz, cnt, 15, bucketShift, start2x,       \
                                     start2z, cutoffD2, hist, hits, counts, counter,    \
                                     maxHits, lhitX, lhitZ, lhitC, &lcount);            \
                    }                                                                   \
                    if (dz < 3) cnt += h[hx][15 + dz] - h[hx][dz];                      \
                }                                                                       \
            }                                                                           \
        }                                                                               \
    } else {                                                                            \
        for (int bi = lid; bi < DENS_H1P_BLOCKS * DENS_H1P_BLOCKS;                      \
             bi += DENS_H1P_THREADS) {                                                  \
            const int q2 = bi / DENS_H1P_BLOCKS;                                        \
            const int bx2 = bi - q2 * DENS_H1P_BLOCKS;                                  \
            for (int dz = 0; dz < 4; ++dz) {                                            \
                const int azLocal = 4 * q2 + dz;                                        \
                const int cz = originZ + azLocal;                                       \
                if (cz < azMin || cz > azMax) continue;                                 \
                for (int dx = 0; dx < 4; ++dx) {                                        \
                    const int ax = 4 * bx2 + dx;                                        \
                    const int cx = originX + ax;                                        \
                    if (cx < axMin || cx > axMax) continue;                             \
                    const int cnt = dens_h1p_window_count(bits, ax, azLocal, wmask);    \
                    if (cnt >= thr) {                                                   \
                        dens_h1_emit(mode, cx, cz, cnt, 15, bucketShift, start2x,       \
                                     start2z, cutoffD2, hist, hits, counts, counter,    \
                                     maxHits, lhitX, lhitZ, lhitC, &lcount);            \
                    }                                                                   \
                }                                                                       \
            }                                                                           \
        }                                                                               \
    }                                                                                   \
    barrier(CLK_LOCAL_MEM_FENCE);                                                       \
    if (lid == 0) {                                                                     \
        const uint n = (lcount < 256u) ? lcount : 256u;                                 \
        lbase = atomic_add(counter, n);                                                 \
    }                                                                                   \
    barrier(CLK_LOCAL_MEM_FENCE);                                                       \
    {                                                                                   \
        const uint n = (lcount < 256u) ? lcount : 256u;                                 \
        if (lbase < maxHits) {                                                          \
            const uint lim = (lbase + n <= maxHits) ? n : (maxHits - lbase);            \
            for (uint i = (uint)lid; i < lim; i += DENS_H1P_THREADS) {                  \
                hits[lbase + i] = (int2)((int)lhitX[i], (int)lhitZ[i]);                 \
                counts[lbase + i] = (uchar)lhitC[i];                                    \
            }                                                                           \
        }                                                                               \
    }                                                                                   \
}


DENS_H1P_DEFINE_STAGE_C(15, 15)
#undef DENS_H1P_DEFINE_STAGE_C

#undef DENS_H1P_DEFINE_STAGE

// v3.17.x research: fast stage A using 4x4 block sums + 2D prefix in local memory.
// Safe pruning: 20x20 block upper bound >= 18x18 exact upper bound used by the classic stage.
// Exact 15x15 emission and rare-bit merge are unchanged, so accepted hits are a superset.
__kernel void dens_h1_phase_stage15fast(int tileX, int tileZ, int groupsX,
                                        int thr, int axMin, int axMax, int azMin,
                                        int azMax, uint maxHits,
                                        __global const uint* bitmap,
                                        __global const int4* rareEntries, int rareCount,
                                        __global int2* hits, __global uchar* counts,
                                        __global uint* counter, int mode,
                                        int bucketShift, long start2x, long start2z,
                                        long cutoffD2, __global uint* hist)
{
    __local uint bits[(DENS_H1P_BMH + 2) * DENS_H1P_WORDS];
    __local uchar blkSum[68 * 68];
    __local ushort pref[69 * 68];
    __local uint lhitX[256];
    __local uint lhitZ[256];
    __local uchar lhitC[256];
    __local uint lcount;
    const int lid = (int)get_local_id(0);
    const int wg = (int)get_group_id(0);
    const int p = wg % 30;
    const int groupIdx = wg / 30;
    const int k = (p >= 15) ? 1 : 0;
    const int b = p - k * 15;
    const int gi = groupIdx % groupsX;
    const int gj = groupIdx / groupsX;
    const int originX = tileX + gi * DENS_H1P_STRIDE + k * DENS_H1P_P;
    const int originZ = tileZ + gj * DENS_H1P_STRIDE + b * DENS_H1P_P;
    if (originX > axMax || originX + DENS_H1P_BMW - 1 < axMin ||                        \
        originZ > azMax || originZ + DENS_H1P_BMH - 1 < azMin) return;                     \
    const size_t bitmapBase = ((size_t)groupIdx * 30u + (size_t)p) * (size_t)DENS_H1P_PLANE_WORDS;
    for (int i = lid; i < (DENS_H1P_BMH + 2) * DENS_H1P_WORDS; i += DENS_H1P_THREADS)
        bits[i] = (i < DENS_H1P_PLANE_WORDS) ? bitmap[bitmapBase + (size_t)i] : 0u;
    for (int i = lid; i < rareCount; i += DENS_H1P_THREADS) {
        const int4 e = rareEntries[i];
        if (e.s0 == groupIdx && e.s1 == p) bits[e.s2] |= (uint)e.s3;
    }
    if (lid == 0) lcount = 0u;
    barrier(CLK_LOCAL_MEM_FENCE);

    // 4x4 chunk block counts.
    for (int t = lid; t < 68 * 68; t += DENS_H1P_THREADS) {
        const int bx = t % 68;
        const int bz = t / 68;
        const int ax = bx * 4;
        const int word = ax >> 5;
        const int shift = ax & 31;
        uint c = 0u;
        for (int r = 0; r < 4; ++r)
            c += (uint)popcount(dens_h1p_row_bits(bits, bz * 4 + r, word, shift) & 0xFu);
        blkSum[t] = (uchar)c;
    }
    barrier(CLK_LOCAL_MEM_FENCE);
    for (int z = lid; z < 68; z += DENS_H1P_THREADS) {
        ushort s = 0;
        pref[z * 69] = 0;
        for (int x = 0; x < 68; ++x) {
            s = (ushort)(s + (ushort)blkSum[z * 68 + x]);
            pref[z * 69 + x + 1] = s;
        }
    }
    barrier(CLK_LOCAL_MEM_FENCE);
    const uint wmask = (1u << 15) - 1u;
    for (int t = lid; t < 64 * 64; t += DENS_H1P_THREADS) {
        const int bx = t % 64;
        const int q = t / 64;
        uint ub = 0u;
        for (int zz = q; zz < q + 5; ++zz)
            ub += (uint)pref[zz * 69 + bx + 5] - (uint)pref[zz * 69 + bx];
        if (ub < (uint)thr) continue;
        // Exact 18x18 count at the block origin: any 15x15 window in this
        // 4x4 anchor block is contained here, so this is a safe second cut.
        {
            const int ax18 = 4 * bx;
            const int word18 = ax18 >> 5;
            const int shift18 = ax18 & 31;
            uint m18 = (1u << 18) - 1u;
            uint c18 = 0u;
            for (int r = 0; r < 18; ++r)
                c18 += (uint)popcount(dens_h1p_row_bits(bits, 4 * q + r, word18, shift18) & m18);
            if (c18 < (uint)thr) continue;
        }
        for (int dx = 0; dx < 4; ++dx) {
            const int ax = 4 * bx + dx;
            const int cx = originX + ax;
            if (cx < axMin || cx > axMax) continue;
            const int word = ax >> 5;
            const int shift = ax & 31;
            int h[18];
            _Pragma("unroll")
            for (int r = 0; r < 18; ++r)
                h[r] = (int)popcount(dens_h1p_row_bits(bits, 4 * q + r, word, shift) & wmask);
            int cnt = 0;
            _Pragma("unroll")
            for (int r = 0; r < 15; ++r) cnt += h[r];
            for (int dz = 0; dz < 4; ++dz) {
                const int cz = originZ + 4 * q + dz;
                if (cz >= azMin && cz <= azMax && cnt >= thr) {
                    dens_h1_emit(mode, cx, cz, cnt, 15, bucketShift, start2x, start2z,
                                 cutoffD2, hist, hits, counts, counter, maxHits,
                                 lhitX, lhitZ, lhitC, &lcount);
                }
                if (dz < 3) cnt += h[15 + dz] - h[dz];
            }
        }
    }
    barrier(CLK_LOCAL_MEM_FENCE);
    uint base = 0u;
    if (lid == 0) base = atomic_add(counter, (lcount < 256u) ? lcount : 256u);
    barrier(CLK_LOCAL_MEM_FENCE);
    {
        const uint n = (lcount < 256u) ? lcount : 256u;
        if (base < maxHits) {
            const uint lim = (base + n <= maxHits) ? n : (maxHits - base);
            for (uint i = (uint)lid; i < lim; i += DENS_H1P_THREADS) {
                hits[base + i] = (int2)((int)lhitX[i], (int)lhitZ[i]);
                counts[base + i] = (uchar)lhitC[i];
            }
        }
    }
}


__kernel void pack_h1_compact(__global const uint* src, __global uint* dst,
                              int groups, int planeWords)
{
    const size_t total = (size_t)groups * (size_t)planeWords;
    const size_t gid = get_global_id(0);
    if (gid >= total) return;
    const int group = (int)(gid / (size_t)planeWords);
    const int idx = (int)(gid % (size_t)planeWords);
    const size_t srcBase = (size_t)group * 30u * (size_t)planeWords;
    const size_t dstBase = (size_t)group * 16u * (size_t)planeWords;
    uint parity = 0u;
    for (int b = 0; b < 15; ++b) {
        const uint a0 = src[srcBase + (size_t)b * (size_t)planeWords + (size_t)idx];
        const uint a1 = src[srcBase + (size_t)(15 + b) * (size_t)planeWords + (size_t)idx];
        const uint uni = a0 | a1;
        dst[dstBase + (size_t)b * (size_t)planeWords + (size_t)idx] = uni;
        if ((b & 1) == 0) parity |= a1;
        else parity |= (~a1) & uni;
    }
    dst[dstBase + 15u * (size_t)planeWords + (size_t)idx] = parity;
}
#undef DENS_H1P_LIST_CAP
#undef DENS_H1P_THREADS
#undef DENS_H1P_PLANE_WORDS
#undef DENS_H1P_WORDS
#undef DENS_H1P_BMH
#undef DENS_H1P_BMW
#undef DENS_H1P_GROUPS
#undef DENS_H1P_BPG
#undef DENS_H1P_BLOCKS
#undef DENS_H1P_STRIDE
#undef DENS_H1P_P

// v3.7.4：基岩版「一次 64 区块 → 一个 ulong」打包输出
// v3.7.7：两个区块的种子链交错推进（每步算 2 条链 ⇒ 把乘法的 4+ 周期延迟藏起来）
static inline uint bedrock_output(uint m0, uint m1, uint cur)
{
    uint y = (m0 & 0x80000000u) | (m1 & 0x7FFFFFFFu);
    uint v = cur ^ (y >> 1u) ^ (0x9908B0DFu & (0u - (y & 1u)));
    v ^= (v >> 11u);
    v ^= (v << 7u) & 0x9D2C5680u;
    v ^= (v << 15u) & 0xEFC60000u;
    v ^= (v >> 18u);
    return mod10_is_zero(v);
}

static inline void bedrock_pair(int cxA, int cxB, int cz, uint* hitA, uint* hitB)
{
    const uint m0a = ((uint)cxA * 0x1F1F1F1Fu) ^ (uint)cz;
    const uint m0b = ((uint)cxB * 0x1F1F1F1Fu) ^ (uint)cz;
    uint ma = 1812433253u * (m0a ^ (m0a >> 30u)) + 1u;
    uint mb = 1812433253u * (m0b ^ (m0b >> 30u)) + 1u;
    const uint m1a = ma, m1b = mb;
    for (uint i = 2u; i <= 397u; ++i) {
        ma = 1812433253u * (ma ^ (ma >> 30u)) + i;
        mb = 1812433253u * (mb ^ (mb >> 30u)) + i;
    }
    *hitA = bedrock_output(m0a, m1a, ma);
    *hitB = bedrock_output(m0b, m1b, mb);
}

__kernel void scan_bedrock_words(int minX, int minZ, int w, int h, int wpr,
                                 __global ulong* out)
{
    size_t idx = get_global_id(0);
    if (idx >= (size_t)wpr * (size_t)h) return;
    const int row = (int)(idx / (size_t)wpr);
    const int word = (int)(idx % (size_t)wpr);
    const int cxBase = minX + word * 64;
    const int cz = minZ + row;
    const int cxEnd = minX + w;
    ulong bits = 0;
    for (int b = 0; b < 32; ++b) {
        const int cxA = cxBase + b;
        const int cxB = cxBase + b + 32;
        if (cxB < cxEnd) {
            uint ha = 0, hb = 0;
            bedrock_pair(cxA, cxB, cz, &ha, &hb);
            bits |= (ulong)ha << b;
            bits |= (ulong)hb << (b + 32);
        } else {
            // v3.19.0 修复：原实现只补 cxA 后立即 break，若该 word 尾部剩余 2..32 个
            // 区块（例如 minX=63,w=70 的第二个 word 只有 6 个有效位），b=1.. 的有效位
            // 会被漏算。cxA 仍有效时继续逐位补齐（cxA>=cxEnd 后自然不再写入）。
            if (cxA < cxEnd) bits |= (ulong)(uint)bedrock_is_slime_fast(cxA, cz) << b;
        }
    }
    out[idx] = bits;
}

// v3.7.6：环形覆盖 —— 每个 work-item 算一个候选中心的「环带内史莱姆格数」。
//   rowPref 为占用图的逐行前缀和（(w+1)*h，int32），ocx/ocz 为占用图原点（方块坐标）。
//   与 CPU 的 Occupancy::rect 语义一致：越界按 0 处理（夹到边界）。
__kernel void annulus_cov(__global const int* pref2d, int w, int h,
                          int ocx, int ocz, int step, int nx, int nz,
                          int cx0, int cz0, int rIn, int rOut, __global int* out)
{
    int idx = (int)get_global_id(0);
    if (idx >= nx * nz) return;
    const int ix = idx % nx;
    const int iz = idx / nx;
    const int cx = cx0 + ix * step;
    const int cz = cz0 + iz * step;
    int total = 0;
    const long r2o = (long)rOut * rOut;
    for (int dz = -rOut; dz <= rOut; ++dz) {
        long rem = r2o - (long)dz * dz;
        if (rem < 0) continue;
        int rw = (int)sqrt((float)rem);
        while ((long)(rw + 1) * (rw + 1) + (long)dz * dz <= r2o) ++rw;
        while (rw > 0 && (long)rw * rw + (long)dz * dz > r2o) --rw;
        const int lz = cz + dz - ocz;
        if (lz < 0 || lz >= h) continue;
        int a = cx - rw - ocx;
        int b = cx + rw - ocx;
        if (a < 0) a = 0;
        if (b >= w) b = w - 1;
        const int stride = w + 1;
        total += (pref2d[(lz + 1) * stride + b + 1] - pref2d[(lz + 1) * stride + a]) -
                 (pref2d[lz * stride + b + 1] - pref2d[lz * stride + a]);
    }
    if (rIn > 0) {
        const long r2i = (long)rIn * rIn - 1;
        for (int dz = -rIn; dz <= rIn; ++dz) {
            long rem = r2i - (long)dz * dz;
            if (rem < 0) continue;
            int rw = (int)sqrt((float)rem);
            while ((long)(rw + 1) * (rw + 1) + (long)dz * dz <= r2i) ++rw;
            while (rw > 0 && (long)rw * rw + (long)dz * dz > r2i) --rw;
            const int lz = cz + dz - ocz;
            if (lz < 0 || lz >= h) continue;
            int a = cx - rw - ocx;
            int b = cx + rw - ocx;
            if (a < 0) a = 0;
            if (b >= w) b = w - 1;
            const int stride = w + 1;
            total -= (pref2d[(lz + 1) * stride + b + 1] - pref2d[(lz + 1) * stride + a]) -
                     (pref2d[lz * stride + b + 1] - pref2d[lz * stride + a]);
        }
    }
    out[idx] = total;
}

__kernel void scan_bedrock_slime(int minX, int minZ, int w, int h,
                                 __global uchar* out)
{
    size_t idx = get_global_id(0);
    if (idx >= (size_t)w * (size_t)h) return;
    int cx = minX + (int)(idx % (size_t)w);
    int cz = minZ + (int)(idx / (size_t)w);
    // v3.6.21 实验：改用 398 步代数等价捷径（原为 624 init + 624 twist + 624 项私有数组）
    out[idx] = (uchar)bedrock_is_slime_fast(cx, cz);
}

// ===================== v3.15.1: 多人农场窗口加权得分 =====================
// 输入：区块史莱姆位图 + 每区块 1e9 定点权重（由 CPU 预计算并上传）。
// 输出：每个 8 格点阵候选中心（cx=nx*8, cz=nz*8）的 256x256 窗口加权面积。
static inline int ws_floor_div16(int v)
{
    return (v >= 0) ? (v / 16) : -(((-v) + 15) / 16);
}

static inline int ws_max(int a, int b) { return a > b ? a : b; }
static inline int ws_min(int a, int b) { return a < b ? a : b; }

__kernel void window_scores(__global const ulong* slimeWords,
                            __global const long* weights,
                            const int wpr,
                            const int regionMinCX,
                            const int regionMinCZ,
                            const int regionW,
                            const int regionH,
                            const int nxMin,
                            const int nzMin,
                            const int nxCount,
                            const int nzCount,
                            const int halfWindow,
                            __global long* out)
{
    const int id = (int)get_global_id(0);
    if (id >= nxCount * nzCount) return;
    const int ix = id % nxCount;
    const int iz = id / nxCount;
    const int cx = (nxMin + ix) * 8;
    const int cz = (nzMin + iz) * 8;
    const int minX = cx - halfWindow;
    const int maxX = cx + halfWindow - 1;
    const int minZ = cz - halfWindow;
    const int maxZ = cz + halfWindow - 1;
    const int ccx0 = ws_floor_div16(minX);
    const int ccx1 = ws_floor_div16(maxX);
    const int ccz0 = ws_floor_div16(minZ);
    const int ccz1 = ws_floor_div16(maxZ);
    long total = 0;
    for (int ccz = ccz0; ccz <= ccz1; ++ccz) {
        const int z0 = ws_max(minZ, ccz * 16);
        const int z1 = ws_min(maxZ, ccz * 16 + 15);
        const int lz = ccz - regionMinCZ;
        if (lz < 0 || lz >= regionH || z1 < z0) continue;
        for (int ccx = ccx0; ccx <= ccx1; ++ccx) {
            const int lx = ccx - regionMinCX;
            if (lx < 0 || lx >= regionW) continue;
            const ulong word = slimeWords[(ulong)lz * (ulong)wpr + ((ulong)lx >> 6)];
            if (((word >> ((ulong)lx & 63UL)) & 1UL) == 0UL) continue;
            const long weight = weights[(ulong)lz * (ulong)regionW + (ulong)lx];
            if (weight <= 0) continue;
            const int x0 = ws_max(minX, ccx * 16);
            const int x1 = ws_min(maxX, ccx * 16 + 15);
            if (x1 < x0) continue;
            total += (long)(x1 - x0 + 1) * (long)(z1 - z0 + 1) * weight;
        }
    }
    out[id] = total;
}

// v3.16.x: 任意采样中心的环形覆盖分数（GPU 直接判定，不依赖整区域位图）。
// centers: x,z 交错；kernel: (2k+1)^2 行主序权重；out: count 个覆盖分数。
__kernel void sample_ring_scores(int version, long worldSeed, __global const int* centers,
                                 __global const int* kern, int k, int kk,
                                 __global int* out, int count)
{
    int idx = (int)get_global_id(0);
    if (idx >= count) return;
    const int cx = centers[idx * 2];
    const int cz = centers[idx * 2 + 1];
    int score = 0;
    for (int dj = -k; dj <= k; ++dj) {
        const int krow = (dj + k) * kk;
        const int z = cz + dj;
        for (int di = -k; di <= k; ++di) {
            const int w = kern[krow + di + k];
            if (w == 0) continue;
            const int x = cx + di;
            const int hit = (version == 0) ? java_is_slime(worldSeed, x, z)
                                           : bedrock_is_slime_fast(x, z);
            if (hit) score += w;
        }
    }
    out[idx] = score;
}

// ===================== v3.19.0 (strict-ring-weighted): weighted ring sampling =====================
// 与 sample_ring_scores 完全相同的 centers/kernel 定义（kernSum 仍为 +0.5 方块中心的 4 子偏移核之和），
// 但对每个命中的史莱姆区块再乘以该区块的千分比权重：
//   weight(x,z) = weights[(floorDiv((x*16+8), weightStepBlocks) - weightOriginGX)
//                        + (floorDiv((z*16+8), weightStepBlocks) - weightOriginGZ) * weightW]
//   越界取 defaultWeightMilli（与 CPU weightAt(...) 越界返回 1.0 → 1000 一致）。
// weightStepBlocks=16 表示逐区块权重表；>16（如 GUI 的 rankingGridScale=64/128/...）表示
// 群系粗网格（与 GUI weightAt 的 bx/gs 向下取整映射逐值一致）。
// outBlocks = Σ kern（未加权区块覆盖）；outWsum = Σ kern * weightMilli（加权粗扫排序分）。
// 两者都用 int（32 位）累加，与 CPU planChunkCoarse 的 int32_t sc / wm 口径一致。
static inline int srw_floor_div(int a, int b)
{
    int q = a / b;
    const int r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) --q;
    return q;
}

__kernel void sample_ring_scores_weighted(
    int version, long worldSeed,
    __global const int* centers, int count,
    __global const int* kern, int k, int kk,
    __global const int* weights, int weightStepBlocks,
    int weightOriginGX, int weightOriginGZ, int weightW, int weightH,
    int defaultWeightMilli,
    __global int* outBlocks, __global int* outWsum)
{
    const int idx = (int)get_global_id(0);
    if (idx >= count) return;
    const int cx = centers[idx * 2];
    const int cz = centers[idx * 2 + 1];
    int blocks = 0;
    int wsum = 0;
    for (int dj = -k; dj <= k; ++dj) {
        const int krow = (dj + k) * kk;
        const int z = cz + dj;
        for (int di = -k; di <= k; ++di) {
            const int w = kern[krow + di + k];
            if (w == 0) continue;
            const int x = cx + di;
            const int hit = (version == 0) ? java_is_slime(worldSeed, x, z)
                                           : bedrock_is_slime_fast(x, z);
            if (hit == 0) continue;
            blocks += w;
            const int gx = srw_floor_div(x * 16 + 8, weightStepBlocks) - weightOriginGX;
            const int gz = srw_floor_div(z * 16 + 8, weightStepBlocks) - weightOriginGZ;
            const int wm = (gx >= 0 && gz >= 0 && gx < weightW && gz < weightH)
                               ? weights[gz * weightW + gx]
                               : defaultWeightMilli;
            wsum += w * wm;
        }
    }
    outBlocks[idx] = blocks;
    outWsum[idx] = wsum;
}

// ===================== v3.18.5: multi-farm exhaustive candidate top-K =====================
// multi_farm_top_candidates:
//   For each position p (one 32-work-item group; get_group_id(0) == p), pick the
//   best poolN (1..32) lattice candidates from the inclusive rectangle
//       bounds[p*4+0] = minNx, bounds[p*4+1] = maxNx,
//       bounds[p*4+2] = minNz, bounds[p*4+3] = maxNz
//   using the score table scores[(nz-nzMin)*nxCount + (nx-nxMin)].
//
//   Comparator ("betterSingle"): score DESC, then nz ASC, then nx ASC.
//   For in-table candidates flat = (nz-nzMin)*nxCount + (nx-nxMin) is strictly
//   increasing in (nz, nx) lexicographic order: every flat index of row nz is
//   smaller than every flat index of row nz+1. Therefore "nz ASC, nx ASC" is
//   identical to "flat index ASC", and the tie-break only needs the flat index.
//   A padding entry (rectangle has fewer than poolN candidates) is marked by
//   idx = -1, score = -1 and is worse than every real candidate (real flat
//   indices are >= 0), so a real score of -1 still sorts before the padding.
//
//   Layout / algorithm:
//     global size = positionCount * 32, local size = 32, group id = position.
//     Work-item tid scans rows nz = clamped(minNz)..clamped(maxNz) and columns
//       nx = clamped(minNx)+tid, nx += 32 (coalesced 64-bit score loads).
//     It maintains a private sorted top list pScore[0..poolN-1] / pIdx[...]
//       by insertion (strict comparator; unused tail stays padding).
//     The 32 private lists are stored in local memory as lists
//       lScore[tid*32 + r] / lIdx[tid*32 + r], r = 0..poolN-1 (12 KiB total).
//     In-place pairwise merge rounds: for stride = 16,8,4,2,1, work-item
//       t < stride merges list t with list t+stride and writes the strongest
//       poolN back to list t. Within a round only work-item t reads list t
//       (the other input t+stride is read by t only and written by nobody), so
//       one barrier(CLK_LOCAL_MEM_FENCE) after the writes of each round is
//       sufficient. After stride=1 list 0 is the exact top poolN; work-item 0
//       writes outScores[p*poolN+r] / outIndices[p*poolN+r], r = 0..poolN-1.
//   The merge tree is fixed, the comparator is a strict total order over unique
//   candidate indices, and no atomics are used: the result is deterministic.
//   outIndices holds the flat score-table index; the caller reconstructs
//   nx = nxMin + flat % nxCount, nz = nzMin + flat / nxCount.
static inline int mftk_better(long as, int ai, long bs, int bi)
{
    if (ai < 0) return 0;            // padding (or invalid) never beats anything
    if (bi < 0) return 1;            // real candidate always beats padding
    if (as != bs) return as > bs;    // score descending
    return ai < bi;                  // flat index asc == (nz asc, nx asc)
}

__kernel void multi_farm_top_candidates(
    __global const long* scores,
    const int nxMin,
    const int nzMin,
    const int nxCount,
    const int nzCount,
    __global const int* bounds,
    const int positionCount,
    const int poolN,
    __global long* outScores,
    __global int* outIndices)
{
    __local long lScore[32 * 64];
    __local int lIdx[32 * 64];

    const int p = (int)get_group_id(0);
    if (p >= positionCount) return;       // uniform per work-group
    if (poolN < 1 || poolN > 64) return;  // host validates; defensive

    const int tid = (int)get_local_id(0);

    long pScore[64];
    int pIdx[64];
    for (int r = 0; r < 64; ++r) {
        pScore[r] = -1L;
        pIdx[r] = -1;
    }
    int pCount = 0;

    // Inclusive rectangle, clamped to the score table (defensive; caller guarantees in-table).
    long loX = (long)bounds[p * 4 + 0];
    long hiX = (long)bounds[p * 4 + 1];
    long loZ = (long)bounds[p * 4 + 2];
    long hiZ = (long)bounds[p * 4 + 3];
    const long tableXMax = (long)nxMin + (long)nxCount - 1L;
    const long tableZMax = (long)nzMin + (long)nzCount - 1L;
    if (loX < (long)nxMin) loX = (long)nxMin;
    if (hiX > tableXMax) hiX = tableXMax;
    if (loZ < (long)nzMin) loZ = (long)nzMin;
    if (hiZ > tableZMax) hiZ = tableZMax;

    if (loX <= hiX && loZ <= hiZ) {
        for (long nz = loZ; nz <= hiZ; ++nz) {
            const long rowBase = (nz - (long)nzMin) * (long)nxCount;
            for (long nx = loX + (long)tid; nx <= hiX; nx += 32L) {
                const long flat = rowBase + (nx - (long)nxMin);
                const long s = scores[flat];
                const int fi = (int)flat;
                if (pCount < poolN) {
                    int pos = pCount;
                    while (pos > 0 && mftk_better(s, fi, pScore[pos - 1], pIdx[pos - 1])) {
                        pScore[pos] = pScore[pos - 1];
                        pIdx[pos] = pIdx[pos - 1];
                        --pos;
                    }
                    pScore[pos] = s;
                    pIdx[pos] = fi;
                    ++pCount;
                } else if (mftk_better(s, fi, pScore[poolN - 1], pIdx[poolN - 1])) {
                    int pos = poolN - 1;
                    while (pos > 0 && mftk_better(s, fi, pScore[pos - 1], pIdx[pos - 1])) {
                        pScore[pos] = pScore[pos - 1];
                        pIdx[pos] = pIdx[pos - 1];
                        --pos;
                    }
                    pScore[pos] = s;
                    pIdx[pos] = fi;
                }
            }
        }
    }

    // Publish this work-item's sorted list.
    for (int r = 0; r < poolN; ++r) {
        lScore[tid * 64 + r] = pScore[r];
        lIdx[tid * 64 + r] = pIdx[r];
    }
    barrier(CLK_LOCAL_MEM_FENCE);

    // In-place pairwise top-poolN merge over the 32 sorted lists.
    for (int stride = 16; stride >= 1; stride >>= 1) {
        if (tid < stride) {
            int a = 0;
            int b = 0;
            for (int k = 0; k < poolN; ++k) {
                long va = -1L;
                int ia = -1;
                long vb = -1L;
                int ib = -1;
                const int hasA = (a < poolN);
                const int hasB = (b < poolN);
                if (hasA) {
                    va = lScore[tid * 64 + a];
                    ia = lIdx[tid * 64 + a];
                }
                if (hasB) {
                    vb = lScore[(tid + stride) * 64 + b];
                    ib = lIdx[(tid + stride) * 64 + b];
                }
                if (hasA && (!hasB || mftk_better(va, ia, vb, ib))) {
                    pScore[k] = va;
                    pIdx[k] = ia;
                    ++a;
                } else if (hasB) {
                    pScore[k] = vb;
                    pIdx[k] = ib;
                    ++b;
                } else {
                    pScore[k] = -1L;
                    pIdx[k] = -1;
                }
            }
            for (int r = 0; r < poolN; ++r) {
                lScore[tid * 64 + r] = pScore[r];
                lIdx[tid * 64 + r] = pIdx[r];
            }
        }
        barrier(CLK_LOCAL_MEM_FENCE);
    }

    if (tid == 0) {
        const long base = (long)p * (long)poolN;
        for (int r = 0; r < poolN; ++r) {
            outScores[base + r] = lScore[r];
            outIndices[base + r] = lIdx[r];
        }
    }
}

// ===================== v3.19.x (strict-fast-eval): fast-tier per-position evaluation =====================
// fast_eval_positions: 快速全图档的「候选池 + 2 轮局域交换 + 并集评分」整体 GPU 化。
// 设计/契约见 docs/planning/strict_fast_eval_gpu_notes.md；描述符见 core/FastEvalGpu.h。
//
// 每个 work-group（local size = FEV_WG = 32）处理一个位置 p（get_group_id(0) == p）：
//   1) 按抽样步长 stride 扫描候选矩形，维护每线程私有 (score DESC, 抽样 flat ASC)
//      top-poolN，随后与 multi_farm_top_candidates 相同的 32 路确定性归并树得到全组
//      top-poolN（= CPU betterSingle：score DESC, nz ASC, nx ASC，因 flat 单调）。
//   2) 局域交换：全部 pick*(poolN-pick) 个 trial 按 (si 主序, ci 次序) 编号 t，
//      由 32 线程并行计算；每线程记录自己负责的「最小且 score>best 的 t」，barrier 后
//      tid0 取全局最小 t 接受（= CPU 的「第一个改进 trial」）。最多 2 轮（CPU for pass<2）。
//   3) 并集评分用容斥：候选窗口在 8 方块子格坐标下是 [nx-16,nx+16)×[nz-16,nz+16) 的
//      32×32 方块；子格权重 = 64*chunkWeight（每子格 64 方块、完全落在一个 chunk 内），
//      子格二维前缀和 P[z*(prefW+1)+x] 给任意子格矩形加权面积 O(1)。
//      score(S) = Σ_{∅≠T⊆S} (-1)^{|T|+1} area(∩_{i∈T} window_i)，与 CPU 掩码 OR 的
//      popcount*weight 逐位相等（pick ≤ 8 → 至多 255 个子集）。
// 全部整数、无原子、确定性；输入输出布局见 GpuSession::fastEvalPositions / FastEvalRequest。
#define FEV_WG 32
#define FEV_MAX_POOL 32
#define FEV_MAX_PICK 8

static inline int fev_better(long as, int ai, long bs, int bi)
{
    if (ai < 0) return 0;            // padding never beats anything
    if (bi < 0) return 1;            // real candidate beats padding
    if (as != bs) return as > bs;    // score DESC
    return ai < bi;                  // sampled flat ASC == (nz ASC, nx ASC)
}

// 容斥并集分：x0s/x1s/z0s/z1s 为 pick 个候选窗口的绝对子格包围盒（[x0,x1)×[z0,z1)）。
// P 指向该位置前缀表（已含 prefOff），pstride = prefW+1。
static inline long fev_union_score(__private const int* x0s, __private const int* x1s,
                                   __private const int* z0s, __private const int* z1s,
                                   const int pick, __global const long* P, const int pstride,
                                   const int baseX, const int baseZ, const int prefW,
                                   const int prefH)
{
    const int total = 1 << pick;
    long score = 0;
    for (int mask = 1; mask < total; ++mask) {
        int x0 = -0x40000000;
        int x1 = 0x40000000;
        int z0 = -0x40000000;
        int z1 = 0x40000000;
        int bits = 0;
        for (int i = 0; i < pick; ++i) {
            if (mask & (1 << i)) {
                if (x0s[i] > x0) x0 = x0s[i];
                if (x1s[i] < x1) x1 = x1s[i];
                if (z0s[i] > z0) z0 = z0s[i];
                if (z1s[i] < z1) z1 = z1s[i];
                ++bits;
            }
        }
        if (x0 >= x1 || z0 >= z1) continue;
        int lx0 = x0 - baseX;
        int lx1 = x1 - baseX;
        int lz0 = z0 - baseZ;
        int lz1 = z1 - baseZ;
        // 几何上恒在 [0,prefW]×[0,prefH] 内；防御性夹取（越界说明调用方几何有误）。
        if (lx0 < 0) lx0 = 0;
        if (lz0 < 0) lz0 = 0;
        if (lx1 > prefW) lx1 = prefW;
        if (lz1 > prefH) lz1 = prefH;
        if (lx0 >= lx1 || lz0 >= lz1) continue;
        const long s = P[(size_t)lz1 * (size_t)pstride + (size_t)lx1] -
                       P[(size_t)lz0 * (size_t)pstride + (size_t)lx1] -
                       P[(size_t)lz1 * (size_t)pstride + (size_t)lx0] +
                       P[(size_t)lz0 * (size_t)pstride + (size_t)lx0];
        if (bits & 1) score += s;
        else score -= s;
    }
    return score;
}

__kernel void fast_eval_positions(__global const long* scores,
                                  __global const long* prefix,
                                  __global const int* meta,
                                  const int positionCount,
                                  const int pickStride,
                                  __global long* outScores,
                                  __global int* outPicks,
                                  __global int* outValid)
{
    __local long lScore[FEV_WG * FEV_MAX_POOL];
    __local int lIdx[FEV_WG * FEV_MAX_POOL];
    __local long poolScore[FEV_MAX_POOL];
    __local int candNx[FEV_MAX_POOL];
    __local int candNz[FEV_MAX_POOL];
    __local int sel[FEV_MAX_PICK];
    __local int nonSel[FEV_MAX_POOL];
    __local int trialBestIdx[FEV_WG];
    __local long trialBestScore[FEV_WG];
    __local long bestLocal;
    __local int selChanged;
    __local int validFlag;

    const int p = (int)get_group_id(0);
    if (p >= positionCount) return;   // uniform per work-group
    const int tid = (int)get_local_id(0);
    __global const int* m = meta + (size_t)p * 17;

    const int nMinX = m[0];
    const int nMaxX = m[1];
    const int nMinZ = m[2];
    const int nMaxZ = m[3];
    const int stride = m[4];
    const int pick = m[5];
    const int poolN = m[6];
    const int scoreOff = m[7];
    const int scoreNxMin = m[8];
    const int scoreNzMin = m[9];
    const int scoreNxCount = m[10];
    const int prefOff = m[11];
    const int prefBaseX = m[12];
    const int prefBaseZ = m[13];
    const int prefW = m[14];
    const int prefH = m[15];

    if (pick <= 0 || pick > FEV_MAX_PICK || poolN <= 0 || poolN > FEV_MAX_POOL || stride <= 0) {
        if (tid == 0) {
            outValid[p] = 0;
            outScores[p] = 0;
        }
        return;
    }

    const int nxCount = nMaxX - nMinX + 1;
    const int nzCount = nMaxZ - nMinZ + 1;
    const int snx = (nxCount - 1) / stride + 1;
    const int snz = (nzCount - 1) / stride + 1;

    // ---- 1) 抽样候选 top-poolN（每线程私有有序表 + 32 路归并） ----
    long pScore[FEV_MAX_POOL];
    int pIdx[FEV_MAX_POOL];
    for (int r = 0; r < FEV_MAX_POOL; ++r) {
        pScore[r] = -1L;
        pIdx[r] = -1;
    }
    int pn = 0;
    for (int iz = 0; iz < snz; ++iz) {
        const int nz = nMinZ + iz * stride;
        const int rowBase = (nz - scoreNzMin) * scoreNxCount;
        for (int ix = tid; ix < snx; ix += FEV_WG) {
            const int nx = nMinX + ix * stride;
            const long s = scores[(size_t)scoreOff + (size_t)(rowBase + (nx - scoreNxMin))];
            const int fi = iz * snx + ix;
            if (pn < poolN) {
                int pos = pn;
                while (pos > 0 && fev_better(s, fi, pScore[pos - 1], pIdx[pos - 1])) {
                    pScore[pos] = pScore[pos - 1];
                    pIdx[pos] = pIdx[pos - 1];
                    --pos;
                }
                pScore[pos] = s;
                pIdx[pos] = fi;
                ++pn;
            } else if (fev_better(s, fi, pScore[poolN - 1], pIdx[poolN - 1])) {
                int pos = poolN - 1;
                while (pos > 0 && fev_better(s, fi, pScore[pos - 1], pIdx[pos - 1])) {
                    pScore[pos] = pScore[pos - 1];
                    pIdx[pos] = pIdx[pos - 1];
                    --pos;
                }
                pScore[pos] = s;
                pIdx[pos] = fi;
            }
        }
    }
    for (int r = 0; r < poolN; ++r) {
        lScore[tid * FEV_MAX_POOL + r] = pScore[r];
        lIdx[tid * FEV_MAX_POOL + r] = pIdx[r];
    }
    barrier(CLK_LOCAL_MEM_FENCE);

    for (int st = FEV_WG / 2; st >= 1; st >>= 1) {
        if (tid < st) {
            int a = 0;
            int b = 0;
            for (int k = 0; k < poolN; ++k) {
                long va = -1L;
                int ia = -1;
                long vb = -1L;
                int ib = -1;
                if (a < poolN) {
                    va = lScore[tid * FEV_MAX_POOL + a];
                    ia = lIdx[tid * FEV_MAX_POOL + a];
                }
                if (b < poolN) {
                    vb = lScore[(tid + st) * FEV_MAX_POOL + b];
                    ib = lIdx[(tid + st) * FEV_MAX_POOL + b];
                }
                if (a < poolN && (b >= poolN || fev_better(va, ia, vb, ib))) {
                    pScore[k] = va;
                    pIdx[k] = ia;
                    ++a;
                } else if (b < poolN) {
                    pScore[k] = vb;
                    pIdx[k] = ib;
                    ++b;
                } else {
                    pScore[k] = -1L;
                    pIdx[k] = -1;
                }
            }
            for (int r = 0; r < poolN; ++r) {
                lScore[tid * FEV_MAX_POOL + r] = pScore[r];
                lIdx[tid * FEV_MAX_POOL + r] = pIdx[r];
            }
        }
        barrier(CLK_LOCAL_MEM_FENCE);
    }

    if (tid == 0) {
        validFlag = 1;
        for (int r = 0; r < poolN; ++r) {
            const int fi = lIdx[r];
            poolScore[r] = lScore[r];
            if (fi < 0) {
                validFlag = 0;
                candNx[r] = 0;
                candNz[r] = 0;
                continue;
            }
            const int ix = fi % snx;
            const int iz = fi / snx;
            candNx[r] = nMinX + ix * stride;
            candNz[r] = nMinZ + iz * stride;
        }
        for (int r = 0; r < pick; ++r) sel[r] = r;
    }
    barrier(CLK_LOCAL_MEM_FENCE);
    if (!validFlag) {
        if (tid == 0) {
            outValid[p] = 0;
            outScores[p] = 0;
        }
        return;
    }

    __global const long* P = prefix + prefOff;
    const int pstride = prefW + 1;

    // 初始 selection = [0..pick-1] 的并集分。
    if (tid == 0) {
        int rx0[FEV_MAX_PICK], rx1[FEV_MAX_PICK], rz0[FEV_MAX_PICK], rz1[FEV_MAX_PICK];
        for (int i = 0; i < pick; ++i) {
            const int c = sel[i];
            rx0[i] = candNx[c] - 16;
            rx1[i] = candNx[c] + 16;
            rz0[i] = candNz[c] - 16;
            rz1[i] = candNz[c] + 16;
        }
        bestLocal = fev_union_score(rx0, rx1, rz0, rz1, pick, P, pstride, prefBaseX, prefBaseZ,
                                    prefW, prefH);
    }
    barrier(CLK_LOCAL_MEM_FENCE);

    // ---- 2) 最多两轮局域交换（每轮并行评估全部 trial，取 (si,ci) 序第一个改进） ----
    const int nonCount = poolN - pick;
    for (int pass = 0; pass < 2; ++pass) {
        if (nonCount <= 0) break;
        if (tid == 0) {
            int nn = 0;
            for (int ci = 0; ci < poolN; ++ci) {
                int in = 0;
                for (int i = 0; i < pick; ++i) {
                    if (sel[i] == ci) {
                        in = 1;
                        break;
                    }
                }
                if (!in) nonSel[nn++] = ci;
            }
        }
        barrier(CLK_LOCAL_MEM_FENCE);
        const int numTrials = pick * nonCount;
        int myBestT = -1;
        long myBestScore = 0;
        for (int t = tid; t < numTrials; t += FEV_WG) {
            const int si = t / nonCount;
            const int k = t - si * nonCount;
            const int ci = nonSel[k];
            int rx0[FEV_MAX_PICK], rx1[FEV_MAX_PICK], rz0[FEV_MAX_PICK], rz1[FEV_MAX_PICK];
            for (int i = 0; i < pick; ++i) {
                const int c = (i == si) ? ci : sel[i];
                rx0[i] = candNx[c] - 16;
                rx1[i] = candNx[c] + 16;
                rz0[i] = candNz[c] - 16;
                rz1[i] = candNz[c] + 16;
            }
            const long v = fev_union_score(rx0, rx1, rz0, rz1, pick, P, pstride, prefBaseX,
                                           prefBaseZ, prefW, prefH);
            if (v > bestLocal && (myBestT < 0 || t < myBestT)) {
                myBestT = t;
                myBestScore = v;
            }
        }
        trialBestIdx[tid] = myBestT;
        trialBestScore[tid] = myBestScore;
        barrier(CLK_LOCAL_MEM_FENCE);
        if (tid == 0) {
            int winT = -1;
            long winScore = 0;
            for (int th = 0; th < FEV_WG; ++th) {
                const int t = trialBestIdx[th];
                if (t >= 0 && (winT < 0 || t < winT)) {
                    winT = t;
                    winScore = trialBestScore[th];
                }
            }
            selChanged = 0;
            if (winT >= 0) {
                const int si = winT / nonCount;
                const int k = winT - si * nonCount;
                sel[si] = nonSel[k];
                bestLocal = winScore;
                selChanged = 1;
            }
        }
        barrier(CLK_LOCAL_MEM_FENCE);
        if (!selChanged) break;
    }

    if (tid == 0) {
        for (int i = 0; i < pick; ++i) {
            const int c = sel[i];
            outPicks[((size_t)p * (size_t)pickStride + (size_t)i) * 2] = candNx[c];
            outPicks[((size_t)p * (size_t)pickStride + (size_t)i) * 2 + 1] = candNz[c];
        }
        outScores[p] = bestLocal;
        outValid[p] = 1;
    }
}

// ===================== v3.19.y (strict-mf-local): multi-farm exact local search =====================
// The CPU exhaustive planner evaluates every small-square position by:
//   1) taking the top-pick lattice candidates from the score table (betterSingle order),
//   2) greedily swapping one selected window with an unselected pool candidate
//      (two passes, si ASC, ci ASC, commit on v > bestLocal only),
//   3) scoring every trial as the exact union of the selected 256x256 windows.
//
// The kernels below move (2)+(3) to the GPU:
//   * multi_farm_micro_prefix_rows / _cols build the 8-block microcell weighted prefix
//     used by the CPU inclusion-exclusion path, with identical integer values:
//       microcell(mx,mz) = 64 * weight[chunk] if slime[chunk] && weight > 0 else 0
//       chunk = (mx>>1, mz>>1); prefix is (2*regionH+1) x (2*regionW+1) int64.
//   * multi_farm_local_search runs the deterministic greedy swap for every position
//     (one work-item per position). Union scores are computed by a sweep line over the
//     x boundaries of the selected windows: the union is decomposed into disjoint
//     rectangles, each evaluated with four prefix reads. This is exact for any K
//     (no 2^K inclusion-exclusion blow-up), so K > 8 works with the same kernel.
//   The greedy loop mirrors the CPU code literally (strict v > best, two passes,
//   selection initialised to pool slots 0..pick-1, first improving (si,ci) commits),
//   so the returned score and selection are bit-identical to the CPU path.
#define MFLS_MAX_PICK 32
#define MFLS_MAX_POOL 64

__kernel void multi_farm_micro_prefix_rows(
    __global const ulong* slimeWords,
    const int wpr,
    __global const long* weights,
    const int regionW,
    const int regionH,
    __global long* pref)
{
    const int gid = (int)get_global_id(0);
    const int stride = 2 * regionW + 1;
    if (gid == 0) {
        for (int x = 0; x <= 2 * regionW; ++x) pref[x] = 0L;
        return;
    }
    const int lz = gid - 1;
    if (lz >= regionH) return;
    const ulong rowBase = (ulong)lz;
    const ulong r1 = (ulong)(2 * lz + 1) * (ulong)stride;
    const ulong r2 = (ulong)(2 * lz + 2) * (ulong)stride;
    pref[r1] = 0L;
    pref[r2] = 0L;
    long running = 0L;
    for (int lx = 0; lx < regionW; ++lx) {
        long v = 0L;
        const ulong word = slimeWords[rowBase * (ulong)wpr + ((ulong)lx >> 6)];
        if (((word >> ((ulong)lx & 63UL)) & 1UL) != 0UL) {
            const long w = weights[rowBase * (ulong)regionW + (ulong)lx];
            if (w > 0L) v = w * 64L;
        }
        // CPU rowPref: col[2*lx+1] = base + v, col[2*lx+2] = base + 2*v;
        // `running` therefore advances by 2*v per chunk (two 8-block micro columns).
        const long base = running;
        running += 2L * v;
        const ulong pfx = 2UL * (ulong)lx + 1UL;
        pref[r1 + pfx] = base + v;
        pref[r1 + pfx + 1UL] = running;
        pref[r2 + pfx] = base + v;
        pref[r2 + pfx + 1UL] = running;
    }
}

__kernel void multi_farm_micro_prefix_cols(
    __global long* pref,
    const int microRows,
    const int stride)
{
    const int x = (int)get_global_id(0);
    if (x >= stride) return;
    long running = 0L;
    for (int z = 0; z <= microRows; ++z) {
        const ulong at = (ulong)z * (ulong)stride + (ulong)x;
        running += pref[at];
        pref[at] = running;
    }
}

static inline long mfls_rect(const __global long* pref, const int stride,
                             const int x0, const int x1, const int z0, const int z1)
{
    const ulong s = (ulong)stride;
    return pref[(ulong)z1 * s + (ulong)x1] - pref[(ulong)z0 * s + (ulong)x1] -
           pref[(ulong)z1 * s + (ulong)x0] + pref[(ulong)z0 * s + (ulong)x0];
}

// Exact weighted union of `pick` selected 256x256 windows (all 8-block aligned).
// Selection slots are indices into the per-position top-K pool; `flat[slot]` is the
// score-table flat index (nx = nxMin + flat % nxCount, nz = nzMin + flat / nxCount).
static inline long mfls_union_score(
    const __global long* pref, const int stride, const int microW, const int microH,
    const int regionMinCX, const int regionMinCZ,
    const int pick, private const int* sel, private const int* flat,
    const int nxMin, const int nzMin, const int nxCount)
{
    int x0s[MFLS_MAX_PICK];
    int x1s[MFLS_MAX_PICK];
    int z0s[MFLS_MAX_PICK];
    int z1s[MFLS_MAX_PICK];
    int xs[2 * MFLS_MAX_PICK];
    int za[MFLS_MAX_PICK];
    int zb[MFLS_MAX_PICK];
    int n = 0;
    for (int i = 0; i < pick; ++i) {
        const int f = flat[sel[i]];
        const int nx = nxMin + f % nxCount;
        const int nz = nzMin + f / nxCount;
        // Window block bounds: [nx*8-128, nx*8+127] -> microcell coordinates relative
        // to the planner grid origin (regionMinCX*16): [nx-16-2*minCX, nx+16-2*minCX).
        int ax0 = nx - 16 - 2 * regionMinCX;
        int ax1 = nx + 16 - 2 * regionMinCX;
        int az0 = nz - 16 - 2 * regionMinCZ;
        int az1 = nz + 16 - 2 * regionMinCZ;
        if (ax0 < 0) ax0 = 0;
        if (az0 < 0) az0 = 0;
        if (ax1 > microW) ax1 = microW;
        if (az1 > microH) az1 = microH;
        if (ax0 >= ax1 || az0 >= az1) continue;   // matches CPU rectScore clipping
        x0s[n] = ax0;
        x1s[n] = ax1;
        z0s[n] = az0;
        z1s[n] = az1;
        xs[2 * n] = ax0;
        xs[2 * n + 1] = ax1;
        ++n;
    }
    if (n == 0) return 0L;
    // Sort + dedup the x boundaries (insertion sort: n <= 32).
    const int xn = 2 * n;
    for (int i = 1; i < xn; ++i) {
        const int v = xs[i];
        int j = i - 1;
        while (j >= 0 && xs[j] > v) {
            xs[j + 1] = xs[j];
            --j;
        }
        xs[j + 1] = v;
    }
    int u = 0;
    for (int i = 0; i < xn; ++i) {
        if (u == 0 || xs[i] != xs[u - 1]) xs[u++] = xs[i];
    }
    long total = 0L;
    for (int t = 0; t + 1 < u; ++t) {
        const int xa = xs[t];
        const int xb = xs[t + 1];
        // Every window boundary is an x boundary, so a window either covers this
        // whole x slab or does not intersect it at all. Union the z intervals.
        int c = 0;
        for (int i = 0; i < n; ++i) {
            if (x0s[i] <= xa && x1s[i] >= xb) {
                za[c] = z0s[i];
                zb[c] = z1s[i];
                ++c;
            }
        }
        if (c == 0) continue;
        for (int i = 1; i < c; ++i) {
            const int a0 = za[i];
            const int b0 = zb[i];
            int j = i - 1;
            while (j >= 0 && (za[j] > a0 || (za[j] == a0 && zb[j] > b0))) {
                za[j + 1] = za[j];
                zb[j + 1] = zb[j];
                --j;
            }
            za[j + 1] = a0;
            zb[j + 1] = b0;
        }
        int cur0 = za[0];
        int cur1 = zb[0];
        for (int i = 1; i < c; ++i) {
            if (za[i] > cur1) {
                total += mfls_rect(pref, stride, xa, xb, cur0, cur1);
                cur0 = za[i];
                cur1 = zb[i];
            } else if (zb[i] > cur1) {
                cur1 = zb[i];
            }
        }
        total += mfls_rect(pref, stride, xa, xb, cur0, cur1);
    }
    return total;
}

// One work-item per small-square position. Mirrors MultiFarmPlanner's CPU greedy
// local swap exactly:
//   selection = 0..pick-1; best = union(selection);
//   for pass in 0..1:
//     for si in 0..pick-1:
//       for ci in 0..poolN-1 (not selected):
//         trial = selection; trial[si] = ci; v = union(trial);
//         if (v > best) { selection = trial; best = v; improved; break; }
//       if improved: break
//     if !improved: break
// Output: outScores[p] = best; outPicks[p*pick + i] = selected pool slot i.
__kernel void multi_farm_local_search(
    __global const long* pref,
    const int stride,
    const int microW,
    const int microH,
    const int regionMinCX,
    const int regionMinCZ,
    __global const int* poolIndices,
    const int nxMin,
    const int nzMin,
    const int nxCount,
    const int positionCount,
    const int pick,
    const int poolN,
    __global long* outScores,
    __global int* outPicks)
{
    const int p = (int)get_global_id(0);
    if (p >= positionCount) return;
    if (pick < 1 || pick > MFLS_MAX_PICK || poolN < pick || poolN > MFLS_MAX_POOL) return;

    int flat[MFLS_MAX_POOL];
    const __global int* row = poolIndices + (ulong)p * (ulong)poolN;
    for (int i = 0; i < poolN; ++i) flat[i] = row[i];

    int sel[MFLS_MAX_PICK];
    for (int i = 0; i < pick; ++i) sel[i] = i;
    long best = mfls_union_score(pref, stride, microW, microH, regionMinCX, regionMinCZ, pick,
                                 sel, flat, nxMin, nzMin, nxCount);
    for (int pass = 0; pass < 2; ++pass) {
        int improved = 0;
        for (int si = 0; si < pick && !improved; ++si) {
            for (int ci = 0; ci < poolN; ++ci) {
                int used = 0;
                for (int j = 0; j < pick; ++j) {
                    if (sel[j] == ci) {
                        used = 1;
                        break;
                    }
                }
                if (used) continue;
                const int old = sel[si];
                sel[si] = ci;
                const long v = mfls_union_score(pref, stride, microW, microH, regionMinCX,
                                                regionMinCZ, pick, sel, flat, nxMin, nzMin,
                                                nxCount);
                if (v > best) {
                    best = v;
                    improved = 1;
                    break;
                }
                sel[si] = old;
            }
        }
        if (!improved) break;
    }
    outScores[p] = best;
    __global int* orow = outPicks + (ulong)p * (ulong)pick;
    for (int i = 0; i < pick; ++i) orow[i] = sel[i];
}
