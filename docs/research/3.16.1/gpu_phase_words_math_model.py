#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""独立数学验证：GPU 相位复用打包字扫描（scan_java_words_phase）公式与旧内核 rare 路径。

纯 Python（CPython 3.8+，无第三方依赖），不依赖 OpenCL/项目构建；用于给
docs/research/3.16.1/gpu_phase_words_prototype.md 的结论提供独立复算：
  1. termX(x) 的 run-length 递推（kernel 内 t1/d/t2 状态）逐位正确；
  2. 相位复用内核公式（2 x 相位 × N z 带、共享 low16 split、旋转一乘测试）
     与 Java nextInt(10) 真值：常规命中零差异；差异只可能是 rare hit（需要 host OR 修正），
     且没有 rare 假阳性；
  3. 旧内核 java_hit_incr 的 rare 重抽状态缺少 cross<<32：在 findJavaRareHits 找出的
     rare hit 上判 0（CPU/Java 真值为 1），补上该项后与 CPU 一致。

来源：相位复用思路来自 li_zi_O_o / SlimeFinder（commit 5dda64d）；本脚本为独立推导实现，
不复制其代码。
"""
import random

MASK32 = (1 << 32) - 1
MASK48 = (1 << 48) - 1
MASK64 = (1 << 64) - 1
M = 0x5DEECE66D
MLO = M & MASK32            # 0xDEECE66D
K = 987234911
C = K ^ M                   # 48-bit
C_LO16 = C & 0xFFFF         # 0xE432
C_HI32 = (C >> 16) & MASK32 # 0x5E434
INV5 = 0xCCCCCCCD
T_MUL = (MLO * INV5) & MASK32  # 0xC62F6149
P = 1 << 17
REJECT = 2147483640
TWO31 = 0x80000000


def s32(v):
    v &= MASK32
    return v - (1 << 32) if v >> 31 else v


def termX(x):
    """64 位二补数 A(x)（等价 kernel java_x_tail / JavaRare::termX）。"""
    a = (x * x * 4987142) & MASK32
    b = (x * 5947611) & MASK32
    return (s32(a) + s32(b)) & MASK64


def rowBase(seed, z):
    """64 位行基座（等价 kernel java_row_base）。"""
    zz = (z * z) & MASK32
    return (seed + s32(zz) * 4392871 + s32((z * 389711) & MASK32)) & MASK64


def bits_of(seed, x, z):
    s = (rowBase(seed, z) + termX(x)) & MASK48
    return (((s ^ C) * M + 11) & MASK48) >> 17


def java_hit(seed, x, z):
    """Java nextInt(10) 真值（含 rare 重抽）。"""
    st = ((rowBase(seed, z) + termX(x)) & MASK48) ^ C
    st &= MASK48
    while True:
        st = (st * M + 11) & MASK48
        b = st >> 17
        v = b % 10
        if b - v + 9 < (1 << 31):
            return v == 0


# ---------------------------------------------------------------- 1) tail 递推
def check_termX_increment():
    rng = random.Random(11)
    bad = 0
    for _ in range(2000):
        x0 = rng.randrange(-2**31, 2**31 - 64)
        t1 = (x0 * x0) * 4987142 & MASK32
        t2 = (x0 * 5947611) & MASK32
        d = (2 * x0 + 1) * 4987142 & MASK32
        for i in range(64):
            lo = (t1 + t2) & MASK32
            carryT = 1 if lo < t1 else 0
            hiTail = carryT - (t1 >> 31) - (t2 >> 31)
            tlo = lo & 0xFFFF
            thi = ((lo >> 16) | ((hiTail & 0xFFFF) << 16)) & MASK32
            T = termX(x0 + i)
            if tlo != (T & 0xFFFF) or thi != ((T >> 16) & MASK32):
                bad += 1
            t1 = (t1 + d) & MASK32
            d = (d + 2 * 4987142) & MASK32
            t2 = (t2 + 5947611) & MASK32
    print("1) termX run-length increment:", "PASS" if bad == 0 else f"FAIL {bad}")
    return bad == 0


# ------------------------------------------------- 2) 相位内核公式（两相位/每 work-item）
def kernel_tile(seed, baseX, baseZ, tileW, tileH, nBand):
    """模型：与 slime_kernel.cl 的 scan_java_words_phase 相同的逐位公式。

    返回 dict[(k, b)] -> 每行 word 列表；word 内 bit i = 基准格 x 偏移 word*64+i。
    """
    wpr = (tileW + 63) // 64
    out = {(k, b): [[0] * wpr for _ in range(tileH)] for k in (0, 1) for b in range(nBand)}
    for row in range(tileH):
        cz = baseZ + row
        zb = [rowBase(seed, cz + b * P) for b in range(nBand)]
        zlo = zb[0] & 0xFFFF
        zhi = [(z >> 16) & MASK32 for z in zb]
        for word in range(wpr):
            for half in (0, 1):
                x0 = baseX + word * 64 + half * 32
                # kernel: java_tail_init(x0) / java_tail_init(x0+P) 的两条递推
                t1a = (x0 * x0) * 4987142 & MASK32
                t2a = (x0 * 5947611) & MASK32
                dda = (2 * x0 + 1) * 4987142 & MASK32
                x1 = x0 + P
                t1b = (x1 * x1) * 4987142 & MASK32
                t2b = (x1 * 5947611) & MASK32
                ddb = (2 * x1 + 1) * 4987142 & MASK32
                acc0 = [0] * nBand
                acc1 = [0] * nBand
                for i in range(32):
                    loA = (t1a + t2a) & MASK32
                    carryTa = 1 if loA < t1a else 0
                    hiTailA = carryTa - (t1a >> 31) - (t2a >> 31)
                    thi0 = (((loA >> 16) | ((hiTailA & 0xFFFF) << 16))) & MASK32
                    tlo = loA & 0xFFFF
                    loB = (t1b + t2b) & MASK32
                    carryTb = 1 if loB < t1b else 0
                    hiTailB = carryTb - (t1b >> 31) - (t2b >> 31)
                    thi1 = (((loB >> 16) | ((hiTailB & 0xFFFF) << 16))) & MASK32
                    summ = tlo + zlo
                    carry = summ >> 16
                    loC = (summ & 0xFFFF) ^ C_LO16
                    lower = (loC * 0xE66D + 11) & MASK32
                    w = (loC * 0xDEEC + (lower >> 16)) & MASK32
                    shiw = (thi0 + zhi[0] + carry + w) & MASK32
                    parity = (shiw >> 1) & 1
                    r0 = shiw & 1
                    bias = ((w - r0) * INV5 + (((loC ^ 0x8000) << 16) & MASK32)) & MASK32
                    maskTo1 = MASK32 if parity else 0
                    maskTo0 = (~maskTo1) & MASK32
                    thiEven = thi1 if parity else thi0
                    thiOdd = thi0 if parity else thi1
                    for b in range(0, nBand, 2):
                        vh = (((thiEven + zhi[b] + carry) & MASK32)) ^ C_HI32
                        rem = (vh * T_MUL + bias) & MASK32
                        bit = 1 if ((rem + TWO31) & MASK32) < 0x33333330 else 0
                        acc0[b] |= (bit << i) & maskTo0
                        acc1[b] |= (bit << i) & maskTo1
                    for b in range(1, nBand, 2):
                        vh = (((thiOdd + zhi[b] + carry) & MASK32)) ^ C_HI32
                        rem = (vh * T_MUL + bias) & MASK32
                        bit = 1 if ((rem + TWO31) & MASK32) < 0x33333330 else 0
                        acc0[b] |= (bit << i) & maskTo1
                        acc1[b] |= (bit << i) & maskTo0
                    t1a = (t1a + dda) & MASK32
                    dda = (dda + 2 * 4987142) & MASK32
                    t2a = (t2a + 5947611) & MASK32
                    t1b = (t1b + ddb) & MASK32
                    ddb = (ddb + 2 * 4987142) & MASK32
                    t2b = (t2b + 5947611) & MASK32
                for b in range(nBand):
                    out[(0, b)][row][word] |= (acc0[b] & MASK32) << (half * 32)
                    out[(1, b)][row][word] |= (acc1[b] & MASK32) << (half * 32)
    return out


def check_kernel_formula():
    rng = random.Random(20261208)
    total = unexpected = false_pos = rare_fn = rare_hits = 0
    for trial in range(6):
        seed = rng.randrange(-2**63, 2**63 - 1)
        baseX = rng.randrange(-2**31, 2**31 - 3 * P)
        baseZ = rng.randrange(-2**31, 2**31 - 15 * P)
        tileW = rng.choice([64, 128, 192])
        tileH = rng.choice([1, 2, 3, 5])
        nBand = rng.choice([4, 8, 15])
        out = kernel_tile(seed, baseX, baseZ, tileW, tileH, nBand)
        for k in (0, 1):
            for b in range(nBand):
                for row in range(tileH):
                    for word in range((tileW + 63) // 64):
                        wv = out[(k, b)][row][word]
                        for i in range(64):
                            if word * 64 + i >= tileW:
                                break
                            x = baseX + word * 64 + i + k * P
                            z = baseZ + row + b * P
                            got = (wv >> i) & 1
                            want = java_hit(seed, x, z)
                            total += 1
                            if got == want:
                                continue
                            bits = bits_of(seed, x, z)
                            common = (bits % 10 == 0) and bits < REJECT
                            if got and not want and not common:
                                false_pos += 1
                            elif not got and want and bits >= REJECT:
                                rare_fn += 1
                                rare_hits += 1
                            else:
                                unexpected += 1
                                if unexpected < 5:
                                    print("  MISMATCH", seed, x, z, hex(bits), got, want)
    ok = unexpected == 0 and false_pos == 0
    print(f"2) 相位内核公式: checked={total} unexpected={unexpected} false_pos={false_pos} "
          f"rare_false_neg={rare_fn} ({'PASS' if ok else 'FAIL'})")
    return ok


# ------------------------------------------- 3) 旧内核 rare 重抽状态错误（生产 bug 复算）
def old_kernel_hit(seed, x, z, fix_cross):
    """复刻 slime_kernel.cl java_hit_incr()；fix_cross=False 复刻现状（a & mask48）。"""
    rb = rowBase(seed, z)
    baseLo, baseHi = rb & MASK32, (rb >> 32) & MASK32
    xu = x & MASK32
    t1 = (xu * xu) * 4987142 & MASK32
    t2 = xu * 5947611 & MASK32
    lo = (t1 + t2) & MASK32
    carryT = 1 if lo < t1 else 0
    hiTail = carryT - (t1 >> 31) - (t2 >> 31)
    sLo = (baseLo + lo) & MASK32
    carry2 = 1 if sLo < baseLo else 0
    lcgLo = sLo ^ (987234911 ^ 0xDEECE66D)
    lcgHi = ((baseHi + hiTail + carry2) ^ 5) & 0xFFFF
    prod = (lcgLo * 0xDEECE66D) & 0xFFFFFFFFFFFFFFFF
    cross = (((lcgLo << 2) & MASK32) + lcgLo + lcgHi * 0xE66D) & 0xFFFF
    a = prod + 11
    bits = (((a & MASK32) >> 17) + (((((a >> 32) & MASK32) + cross) & 0xFFFF) << 15)) & MASK32
    if bits < REJECT:
        return (bits & 1) == 0 and ((bits * INV5) & MASK32) <= 0x33333333
    state = (a + (cross << 32)) & MASK48 if fix_cross else (a & MASK48)
    while True:
        state = (state * M + 11) & MASK48
        b = state >> 17
        v = b % 10
        if b - v + 9 < (1 << 31):
            return v == 0


def check_old_kernel_rare_bug():
    # findJavaRareHits(42, -131072, 131071, 0, 50000) 的 rare hit 候选 + 既有 rare 非命中用例
    cases = [(45652, 33255), (28863, 35516), (188386, 19454)]
    ok = True
    for x, z in cases:
        cpu = java_hit(42, x, z)
        old = old_kernel_hit(42, x, z, fix_cross=False)
        fixed = old_kernel_hit(42, x, z, fix_cross=True)
        print(f"3) seed42 ({x},{z}): cpu={cpu} old_kernel={old} fixed={fixed}")
        if (x, z) != (188386, 19454):
            ok = ok and cpu and (not old) and fixed
        else:  # rare 非命中：三种口径都应为 0
            ok = ok and (not cpu) and (not old) and (not fixed)
    print("3) 旧内核 rare 重抽状态:", "PASS（rare hit 被漏判，补 cross<<32 后修复）" if ok else "FAIL")
    return ok


def main():
    ok = True
    ok &= check_termX_increment()
    ok &= check_kernel_formula()
    ok &= check_old_kernel_rare_bug()
    print("\nOVERALL:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    import sys
    sys.exit(main())
