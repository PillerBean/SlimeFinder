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
    if (mode == 0) {
        if (hist) {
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
            if (cxA < cxEnd) bits |= (ulong)(uint)bedrock_is_slime_fast(cxA, cz) << b;
            break;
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
