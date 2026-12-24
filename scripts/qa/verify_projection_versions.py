#!/usr/bin/env python3
"""Strict Java-version / seed audit for exported Litematica projections.

For every supported Java version this script runs the real export path
(build/slime_tests.exe --projection ...), decompresses the resulting file and
checks that the NBT metadata, format version, base Y and block palette match
the selected version.  It also decodes BlockStates and compares counts with
the description and checks that the recorded seed/placement follow the seed.

Usage (from the repository root, after building slime_tests):
  py -3 scripts/qa/verify_projection_versions.py
"""
from __future__ import annotations

import gzip
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EXE = ROOT / "build" / "slime_tests.exe"

# Keep in sync with kProjectionProfiles in src/core/FarmProjection.cpp.
VERSIONS = [
    ("26.3", 5023, 7, 1, -64),
    ("26.2", 4903, 7, 1, -64),
    ("26.1", 4786, 7, 1, -64),
    ("1.21.11", 4671, 7, 1, -64),
    ("1.21.9", 4554, 7, 1, -64),
    ("1.21.6", 4435, 7, 1, -64),
    ("1.21.5", 4325, 7, 1, -64),
    ("1.21.4", 4189, 7, 1, -64),
    ("1.21.3", 4082, 7, 1, -64),
    ("1.21.1", 3955, 7, 1, -64),
    ("1.20.6", 3839, 7, 1, -64),
    ("1.19.4", 3337, 6, 1, -64),
    ("1.19.2", 3120, 6, 1, -64),
    ("1.18.2", 2975, 6, -1, -64),
    ("1.17.1", 2730, 5, -1, 0),
    ("1.16.5", 2586, 5, -1, 0),
    ("1.16.1", 2567, 5, -1, 0),
    ("1.15.2", 2230, 5, -1, 0),
    ("1.14.4", 1976, 5, -1, 0),
    ("1.13.2", 1631, 5, -1, 0),
    ("1.12.2", 1343, 4, -1, 0),
]

EMPTY = 0


def read_nbt(data: bytes):
    pos = 0

    def u8():
        nonlocal pos
        v = data[pos]
        pos += 1
        return v

    def i16():
        nonlocal pos
        v = struct.unpack_from(">h", data, pos)[0]
        pos += 2
        return v

    def u16():
        nonlocal pos
        v = struct.unpack_from(">H", data, pos)[0]
        pos += 2
        return v

    def i32():
        nonlocal pos
        v = struct.unpack_from(">i", data, pos)[0]
        pos += 4
        return v

    def i64():
        nonlocal pos
        v = struct.unpack_from(">q", data, pos)[0]
        pos += 8
        return v

    def f32():
        nonlocal pos
        v = struct.unpack_from(">f", data, pos)[0]
        pos += 4
        return v

    def f64():
        nonlocal pos
        v = struct.unpack_from(">d", data, pos)[0]
        pos += 8
        return v

    def string():
        nonlocal pos
        n = u16()
        v = data[pos:pos + n].decode("utf-8", "replace")
        pos += n
        return v

    def payload(t):
        nonlocal pos
        if t == 1:
            v = struct.unpack_from(">b", data, pos)[0]; pos += 1; return v
        if t == 2:
            return i16()
        if t == 3:
            return i32()
        if t == 4:
            return i64()
        if t == 5:
            return f32()
        if t == 6:
            return f64()
        if t == 7:
            n = i32(); v = data[pos:pos + n]; pos += n; return v
        if t == 8:
            return string()
        if t == 9:
            et = u8(); n = i32()
            return [payload(et) for _ in range(n)]
        if t == 10:
            d = {}
            while True:
                tt = u8()
                if tt == 0:
                    return d
                name = string()
                d[name] = payload(tt)
        if t == 11:
            n = i32(); v = list(struct.unpack_from(">%di" % n, data, pos)); pos += 4 * n; return v
        if t == 12:
            n = i32(); v = list(struct.unpack_from(">%dQ" % n, data, pos)); pos += 8 * n; return v
        raise ValueError("unknown NBT tag %d at %d" % (t, pos))

    t = u8()
    if t == 0:
        return None, None
    name = string()
    return name, payload(t)


def triple(v):
    if isinstance(v, dict):
        return (v.get("x"), v.get("y"), v.get("z"))
    return tuple(v)


def decode_states(region):
    pal = region["BlockStatePalette"]
    size = triple(region["Size"])
    w, h, d = size
    vol = w * h * d
    bits = 1
    while (1 << bits) < len(pal):
        bits += 1
    longs = region["BlockStates"]
    need_longs = (vol * bits + 63) // 64
    assert len(longs) == need_longs, f"BlockStates longs {len(longs)} != {need_longs}"
    counts = [0] * len(pal)
    mask = (1 << bits) - 1
    for i in range(vol):
        bit = i * bits
        wi = bit >> 6
        sh = bit & 63
        v = (longs[wi] >> sh) & mask
        if sh + bits > 64:
            v |= (longs[wi + 1] << (64 - sh)) & mask
        assert v < len(pal), f"palette index {v} out of range at block {i}"
        counts[v] += 1
    return w, h, d, counts


def prop_name(entry):
    name = entry.get("Name", "")
    props = entry.get("Properties") or {}
    return name, props


def check_file(path: Path, label: str, dv: int, fv: int, sub: int, base_y: int,
               seed: int = 52, axis: str = "z", arch: str = "regular_stacked"):
    raw = path.read_bytes()
    assert raw[:2] == b"\x1f\x8b", f"{label}: not gzip"
    _, root = read_nbt(gzip.decompress(raw))
    errs = []

    def expect(cond, msg):
        if not cond:
            errs.append(msg)

    expect(root.get("MinecraftDataVersion") == dv,
           f"root MinecraftDataVersion={root.get('MinecraftDataVersion')} expected {dv}")
    expect(root.get("Version") == fv, f"root Version={root.get('Version')} expected {fv}")
    if sub >= 0:
        expect(root.get("SubVersion") == sub,
               f"root SubVersion={root.get('SubVersion')} expected {sub}")
    else:
        expect("SubVersion" not in root, "SubVersion must be absent for this format")

    meta = root.get("Metadata", {})
    desc = str(meta.get("Description", ""))
    fmt = f"{fv}.{sub}" if sub >= 0 else str(fv)
    pm = re.search(r"placement=([^;]+);", desc)
    expect(pm is not None and meta.get("Name") == pm.group(1),
           "Metadata.Name must equal the full placement label (x,y,z)")
    arch_short = {"regular_stacked": "堆", "cut": "切", "checker": "棋"}.get(arch, "?")
    expect(meta.get("Author") == f"s{seed} {arch_short} {label}",
           f"compact Metadata.Author mismatch: {meta.get('Author')!r}")
    expect(desc.startswith(f"SlimeFinder Java {label} farm projection"),
           f"description version prefix mismatch: {desc[:80]!r}")
    expect("seed=" + str(seed) + ";" in desc, f"description seed mismatch: {desc[:140]!r}")
    expect("dataVersion=" + str(dv) + ";" in desc, "description dataVersion mismatch")
    expect(desc.endswith("format=" + fmt), f"description format mismatch (want {fmt})")
    expect("localY0=" + str(base_y) + ";" in desc, f"description localY0 mismatch (want {base_y})")
    expect("sphere=minihud-topcentre-feet;" in desc and
           "afkCenter=blockXZ+feetY;" in desc and
           "inner=24(usableOpen);" in desc and
           "outer=128(inclusive);" in desc and
           "walkApronOuter=8(sphereCrossSection+8);" in desc and
           "inner24=fillOrMagma(noAir);" in desc and
           "platformMask=slimeChunks&24<r<=128(excludesInner24);" in desc and
           "magmaSurround=platformRing;" in desc and
           "portalSupport=obsidianOrMagma;" in desc and
           "outerRim=fill(all);" in desc,
           "description must record 24..128 platform + inner fill/magma + cross-section+8 apron + support + fill rim")
    expect("portalAxis=" + axis + ";" in desc, f"description portalAxis mismatch (want {axis})")
    expect("arch=" + arch + ";" in desc, "description arch mismatch")
    if arch in ("regular_stacked", "cut"):
        expect("portalLength=15;" in desc, "description must record portalLength=15")

    regions = root.get("Regions", {})
    expect(list(regions.keys()) == ["slime_farm"], "expected exactly region slime_farm")
    reg = regions.get("slime_farm", {})
    size = triple(reg.get("Size"))
    expect(size == (273, 6, 273), f"region Size {size} != (273,6,273)")
    expect(triple(meta.get("EnclosingSize")) == size, "EnclosingSize != Region Size")
    expect(triple(reg.get("Position")) == (0, 0, 0), "Region Position must be (0,0,0)")

    pal = reg.get("BlockStatePalette", [])
    names = [p.get("Name") for p in pal]
    legacy = fv <= 4
    if legacy:
        expect("minecraft:white_stained_glass" not in names, "legacy palette must not use flattened glass")
        expect("minecraft:stained_glass" in names, "1.12.2 must use minecraft:stained_glass")
        expect("minecraft:magma" in names and "minecraft:magma_block" not in names, "legacy magma mapping")
        expect("minecraft:portal" in names and "minecraft:nether_portal" not in names, "legacy portal mapping")
        expect("minecraft:carpet" in names and "minecraft:white_carpet" not in names, "legacy carpet mapping")
        fill_entry = next(p for p in pal if p.get("Name") == "minecraft:stained_glass")
        expect((fill_entry.get("Properties") or {}).get("color") == "white", "legacy glass must be white")
        portal_entry = next(p for p in pal if p.get("Name") == "minecraft:portal")
        expect(not (portal_entry.get("Properties") or {}), "1.12.2 portal must not carry flattened axis property")
    else:
        expect("minecraft:white_stained_glass" in names, "modern palette must use white_stained_glass")
        expect("minecraft:stained_glass" not in names, "modern palette must not use legacy stained_glass")
        expect("minecraft:magma_block" in names and "minecraft:magma" not in names, "modern magma mapping")
        expect("minecraft:nether_portal" in names and "minecraft:portal" not in names, "modern portal mapping")
        expect("minecraft:white_carpet" in names and "minecraft:carpet" not in names, "modern carpet mapping")
        portal_entry = next(p for p in pal if p.get("Name") == "minecraft:nether_portal")
        expect((portal_entry.get("Properties") or {}).get("axis") == axis,
               f"modern portal axis mismatch (want {axis})")

    w, h, d, counts = decode_states(reg)
    nonair = sum(counts) - counts[names.index("minecraft:air")] if "minecraft:air" in names else sum(counts)
    expect(meta.get("TotalVolume") == w * h * d, "Metadata.TotalVolume mismatch")
    expect(meta.get("TotalBlocks") == nonair, f"Metadata.TotalBlocks={meta.get('TotalBlocks')} != decoded {nonair}")
    # description counts
    for key in ("slimeChunks", "builtChunks", "portalBlocks", "doors"):
        m = re.search(r"; " + key + r"=(\d+);", desc)
        expect(m is not None, f"description missing {key}")
    m = re.search(r"; portalBlocks=(\d+);", desc)
    if m:
        portal_idx = [i for i, n in enumerate(names) if n in ("minecraft:nether_portal", "minecraft:portal")]
        decoded_portal = sum(counts[i] for i in portal_idx)
        expect(decoded_portal == int(m.group(1)), f"portal blocks {decoded_portal} != desc {m.group(1)}")
    fill_name = "minecraft:stained_glass" if legacy else "minecraft:white_stained_glass"
    expect(fill_name in names and counts[names.index(fill_name)] > 0, "fill block missing from output")
    return errs


def run_export(tmp: Path, out_name: str, version: str, base_y: int, seed: int,
               axis: str = "z", arch: str = "regular_stacked",
               afk_x: int = 0, afk_z: int = 0) -> Path:
    out = tmp / out_name
    afk_y = -58 if base_y < 0 else 6
    cmd = [str(EXE), "--projection", version, arch, axis, str(afk_y),
           str(seed), str(afk_x), str(afk_z), "minecraft:white_stained_glass", str(out)]
    p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if p.returncode != 0 or not out.exists():
        raise RuntimeError(f"export failed: {' '.join(cmd)}\n{p.stdout}\n{p.stderr}")
    return out


def main() -> int:
    if not EXE.exists():
        print(f"missing {EXE}; build slime_tests first", file=sys.stderr)
        return 2
    tmp = Path(tempfile.mkdtemp(prefix="slime_proj_versions_"))
    failures = []
    checks = 0
    try:
        for label, dv, fv, sub, base_y in VERSIONS:
            out = run_export(tmp, f"proj_{label}.litematic", label, base_y, 52)
            errs = check_file(out, label, dv, fv, sub, base_y, seed=52, axis="z", arch="regular_stacked")
            checks += 1
            if errs:
                failures.append((label, errs))
                print(f"[FAIL] {label}: " + "; ".join(errs[:5]))
            else:
                print(f"[PASS] {label}: DataVersion={dv}, Version={fv}{'.' + str(sub) if sub >= 0 else ''}, baseY={base_y}")
        # Axis X: modern gets axis=x on the portal state; 1.12.2 stays axis-less.
        for label, dv, fv, sub, base_y in [("26.3", 5023, 7, 1, -64), ("1.12.2", 1343, 4, -1, 0)]:
            out = run_export(tmp, f"proj_{label}_axis_x.litematic", label, base_y, 52, axis="x")
            errs = check_file(out, label, dv, fv, sub, base_y, seed=52, axis="x", arch="regular_stacked")
            checks += 1
            if errs:
                failures.append((label + " axis x", errs))
                print(f"[FAIL] {label} axis x: " + "; ".join(errs[:5]))
            else:
                print(f"[PASS] {label} axis x: portal axis checks passed")
        # Seed 12345: metadata, placement and block counts must follow the seed.
        out = run_export(tmp, "proj_26.3_seed12345.litematic", "26.3", -64, 12345,
                         afk_x=-136, afk_z=-24)
        errs = check_file(out, "26.3", 5023, 7, 1, -64, seed=12345)
        desc = str(read_nbt(gzip.decompress(out.read_bytes()))[1]["Metadata"]["Description"])
        if "afk=-136,-58,-24;" not in desc or "placement=-272,-64,-160;" not in desc or "builtChunks=27;" not in desc:
            errs.append("seed12345 AFK/placement/builtChunks metadata mismatch")
        checks += 1
        if errs:
            failures.append(("seed12345", errs))
            print("[FAIL] seed12345: " + "; ".join(errs[:5]))
        else:
            print("[PASS] seed12345: metadata follows seed (placement -272,-64,-160, built 27)")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    print(f"\ntotal checks: {checks}, failures: {len(failures)}")
    if failures:
        print("PROJECTION VERSION AUDIT FAILED")
        return 1
    print("PROJECTION VERSION AUDIT PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
