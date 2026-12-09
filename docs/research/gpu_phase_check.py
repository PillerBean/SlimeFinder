#!/usr/bin/env python3
"""Independent sanity checks for Java slime chunk periodicity / phase reuse.

This script only uses small integer arithmetic and random samples; it is not
used by the production search path.
"""
MASK32 = 0xFFFFFFFF
MASK48 = (1 << 48) - 1
MULT = 0x5DEECE66D


def s32(v):
    v &= MASK32
    return v - (1 << 32) if v >= (1 << 31) else v


def row_base(seed, cz):
    z = cz & MASK32
    t3 = (z * z) & MASK32
    t4 = (z * 389711) & MASK32
    return (seed + (s32(t3) * 4392871) + s32(t4)) & MASK48


def x_tail(cx):
    x = cx & MASK32
    t1 = ((x * x) & MASK32) * 4987142
    t2 = (x * 5947611) & MASK32
    return (s32(t1 & MASK32) + s32(t2)) & MASK48


def slime(seed, cx, cz):
    s = (row_base(seed, cz) + x_tail(cx)) & MASK48
    s = (s ^ 987234911) & MASK48
    state = (s ^ MULT) & MASK48
    state = (state * MULT + 0xB) & MASK48
    bits = (state >> 17) & 0x7FFFFFFF
    # Java nextInt(10): rejection loop, then bits % 10 == 0.
    while bits >= 2147483640:
        state = (state * MULT + 0xB) & MASK48
        bits = (state >> 17) & 0x7FFFFFFF
        v = bits % 10
        if bits - v + 9 < 0x80000000:
            return v == 0
    return bits % 10 == 0


def phase_mask_32(seed, cz, cx):
    """Return bit i = slime(cx+i,cz) for a 32-chunk word."""
    v = 0
    for i in range(32):
        if slime(seed, cx + i, cz):
            v |= 1 << i
    return v


def main():
    import random
    rng = random.Random(12345)
    seed = 52
    # Phase reuse: the 32-bit word at x+2^17 is the bitwise complement of
    # the word at x for the first draw parity class used by the kernel.
    checked = 0
    for _ in range(200):
        cz = rng.randrange(-1000000, 1000000)
        cx = rng.randrange(-1000000, 1000000)
        a = phase_mask_32(seed, cz, cx)
        b = phase_mask_32(seed, cz, cx + (1 << 17))
        # Exact relation for the kernel's phase decomposition.
        if (a & b) != 0:
            print("phase-overlap", cx, cz, hex(a), hex(b))
            return 1
        if (a | b) != MASK32:
            print("phase-cover-miss", cx, cz)
            return 1
        checked += 1
    print("phase complement/coverage checked:", checked)

    # Full period in x must divide 2^32 by the integer-polynomial argument;
    # verify no phase-like smaller period on random sample windows.
    for t in (1 << 16, 1 << 17, 1 << 18, 1 << 19, 1 << 20):
        same = True
        for _ in range(20):
            cz = rng.randrange(-1000, 1000)
            cx = rng.randrange(-1000, 1000)
            if phase_mask_32(seed, cz, cx) != phase_mask_32(seed, cz, cx + t):
                same = False
                break
        print("period", hex(t), "same_on_sample", same)
    print("OK")


if __name__ == "__main__":
    raise SystemExit(main())
