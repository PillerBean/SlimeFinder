# H1 geometry / U-bound simulation (pure CPU, numpy) for the density_stream_h1 kernel.
#
# Purpose: before running the GPU parity test, validate the H1 block arithmetic that is
# independent of the actual OpenCL coding:
#   - tile grid: stride 240 anchors per axis; tiles cover [0,w-g]x[0,h-g] anchors exactly once;
#   - per-block 18x18 superset U computed with the exact 2-group / 18-row ring / slot schedule
#     used in slime_kernel.cl == true U (numpy reference);
#   - "skip block iff U < thr" never drops an anchor whose 15x15 count >= thr;
#   - emitted (cx,cz,count) multiset == baseline (all anchors with count >= thr inside range).
#
# Usage: python h1_geometry_sim.py
import numpy as np

G = 15
STRIDE = 240          # DENS_H1_STRIDE
BLOCKS = 60           # DENS_H1_BLOCKS: 240/4
WU = 18               # DENS_H1_WU = 4 + 15 - 1
WORDS = 8             # DENS_WORDS = 256/32
GROUPS = 4            # DENS_H1_GROUPS
BPG = BLOCKS // GROUPS  # DENS_H1_BPG


def row_words(tile):
    """256 rows x 8 uint32 words (little bit order), as Python ints (bit b = chunk 32*w + b)."""
    packed = np.packbits(tile, axis=1, bitorder="little")  # 256 x 32 bytes
    out = []
    for r in range(256):
        out.append([int.from_bytes(packed[r, 4 * w:4 * w + 4].tobytes(), "little") for w in range(WORDS)])
    return out


def hc18(words, r, word, shift):
    """18-bit horizontal window at row r, matching the guarded kernel read."""
    v = words[r][word] >> shift
    if shift + WU > 32:
        v |= (words[r][word + 1] << (32 - shift)) & 0xFFFFFFFF
    return v & 0x3FFFF

def h1_phase_a(words):
    """Exact replica of the kernel phase A ring schedule (G groups of consecutive block rows)
    -> dict[(q,bx)] = U."""
    U = {}
    for grp in range(GROUPS):
        for bx in range(BLOCKS):
            word = (bx * 4) >> 5
            shift = (bx * 4) & 31
            q0 = grp * BPG
            ring = [0] * WU
            slot = (4 * q0) % WU
            u = 0
            r = 4 * q0
            for _ in range(WU):
                hc = hc18(words, r, word, shift)
                u += bin(hc).count("1")
                ring[slot] = hc
                slot = (slot + 1) % WU
                r += 1
            for k in range(BPG):
                q = q0 + k
                U[(q, bx)] = u
                if k + 1 < BPG:
                    r_add = 4 * q + 18
                    for i in range(4):
                        rn = r_add + i
                        hc = hc18(words, rn, word, shift)
                        old = ring[slot]
                        ring[slot] = hc
                        slot = (slot + 1) % WU
                        u += bin(hc).count("1") - bin(old).count("1")
    return U


def integral(a):
    ii = np.zeros((a.shape[0] + 1, a.shape[1] + 1), dtype=np.int64)
    ii[1:, 1:] = np.cumsum(np.cumsum(a, axis=0), axis=1)
    return ii


def rect_sum(ii, z0, x0, z1, x1):
    return int(ii[z1, x1] - ii[z0, x1] - ii[z1, x0] + ii[z0, x0])


def true_window_sums(bits, g):
    ii = integral(bits.astype(np.int64))
    return np.array([[rect_sum(ii, z, x, z + g, x + g) for x in range(bits.shape[1] - g + 1)]
                     for z in range(bits.shape[0] - g + 1)], dtype=np.int32)


def kernel_tile_bits(bits, w, h, ox, oz):
    """Simulate the OpenCL bitmap fill for one tile (local 256x256 bit matrix, 0 outside domain)."""
    t = np.zeros((256, 256), dtype=np.uint8)
    if ox >= w or oz >= h:
        return t
    nz = min(256, h - oz)
    nx = min(256, w - ox)
    t[:nz, :nx] = bits[oz:oz + nz, ox:ox + nx]
    return t


def run_case(name, w, h, thr, seed):
    rng = np.random.default_rng(seed)
    bits = (rng.random((h, w)) < 0.10).astype(np.uint8)
    sums = true_window_sums(bits, G)
    anchor_h, anchor_w = sums.shape

    ref_idx = np.argwhere(sums >= thr)
    ref = {(int(ax), int(az)): int(sums[az, ax]) for az, ax in ref_idx}

    tiles_x = (w - G + STRIDE) // STRIDE
    anchor_rows = h - G + 1
    total_tiles_z = (anchor_rows + STRIDE - 1) // STRIDE
    emitted = {}
    covered = np.zeros((anchor_h, anchor_w), dtype=np.int32)
    u_errors = 0
    skip_errors = 0
    for tz in range(total_tiles_z):
        oz = tz * STRIDE
        for tx in range(tiles_x):
            ox = tx * STRIDE
            t = kernel_tile_bits(bits, w, h, ox, oz)
            words = row_words(t)
            U = h1_phase_a(words)
            # true superset sums per block from the tile itself (same domain masking as kernel)
            ii = integral(t.astype(np.int64))
            for q in range(BLOCKS):
                for bx in range(BLOCKS):
                    z0, x0 = 4 * q, 4 * bx
                    true_u = rect_sum(ii, z0, x0, z0 + WU, x0 + WU)
                    if true_u != U[(q, bx)]:
                        u_errors += 1
                    if U[(q, bx)] < thr:
                        # certified skip: no anchor in this block may be a hit
                        az0, ax0 = oz + z0, ox + x0
                        for dz in range(4):
                            az = az0 + dz
                            if az >= anchor_h:
                                continue
                            for dx in range(4):
                                ax = ax0 + dx
                                if ax >= anchor_w:
                                    continue
                                if sums[az, ax] >= thr:
                                    skip_errors += 1
            # phase B: passing blocks -> exact counts from the reference sums, range filter
            for q in range(BLOCKS):
                az0 = oz + 4 * q
                for bx in range(BLOCKS):
                    ax0 = ox + 4 * bx
                    # coverage: every in-range anchor belongs to exactly one tile/block
                    for dz in range(4):
                        az = az0 + dz
                        if az >= anchor_h:
                            continue
                        for dx in range(4):
                            ax = ax0 + dx
                            if ax < anchor_w:
                                covered[az, ax] += 1
                    if U[(q, bx)] < thr:
                        continue
                    for dz in range(4):
                        az = az0 + dz
                        if az >= anchor_h:
                            continue
                        for dx in range(4):
                            ax = ax0 + dx
                            if ax >= anchor_w:
                                continue
                            cnt = int(sums[az, ax])
                            if cnt >= thr:
                                key = (ax, az)
                                if key in emitted:
                                    raise SystemExit(f"{name}: duplicate emit {key}")
                                emitted[key] = cnt

    if covered.min() < 1 or covered.max() > 1:
        raise SystemExit(f"{name}: coverage broken min={covered.min()} max={covered.max()}")
    if u_errors:
        raise SystemExit(f"{name}: U mismatch count={u_errors}")
    if skip_errors:
        raise SystemExit(f"{name}: certified-skip dropped a hit ({skip_errors})")
    if emitted != ref:
        miss = len(set(ref) - set(emitted))
        extra = len(set(emitted) - set(ref))
        raise SystemExit(f"{name}: emit set mismatch miss={miss} extra={extra}")
    print(f"  [PASS] {name}: w={w} h={h} thr={thr} tiles={tiles_x}x{total_tiles_z} "
          f"anchors={anchor_w}x{anchor_h} hits={len(ref)}")


def main():
    print("H1 geometry/U simulation vs baseline window sums (g=15, stride=240)")
    cases = [
        ("full tiles + partial tail", 1237, 1013, 45, 1),
        ("exact multiple of 240", 240 + 15, 240 + 15, 45, 2),
        ("one anchor per axis", 15, 15, 45, 3),
        ("small region partial tiles", 701, 531, 45, 4),
        ("low threshold (many blocks pass)", 617, 449, 12, 5),
        ("threshold 225 (near all-slime window)", 333, 267, 225, 6),
        ("two-tile z band, odd tail", 500, 500, 30, 7),
    ]
    for c in cases:
        run_case(*c)
    print("ALL PASS")


if __name__ == "__main__":
    main()



