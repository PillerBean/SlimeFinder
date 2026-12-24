#!/usr/bin/env python3
"""Geometry audit for the MiniHUD-boundary projection rules (round 2).

Rules:
  * Sphere centre: AFK block centre X/Z (+0.5), player feet Y.
  * Test point: floor top centre (x+0.5, F+1, z+0.5).
  * Platform/fill: strictly inside hard game shell 24^2 < d^2 <= 128^2.
  * Outside hard shell: only MAGMA (incl. MiniHUD 128+1.5 display margin band)
    and portal blocks that exceed by at most one cell.
  * Stacked: framed doors only; NO single-block portal fallback. Boundary
    platform cells that cannot be covered by a framed door are trimmed.
  * Cut/checker: main pattern on platform; fallback portals ONLY next to
    uncovered shell-boundary platform cells.
  * Cut: doors == connected touching portal groups == portalGroups; bbox <= 21.
"""
from __future__ import annotations

import gzip
import re
import sys
from collections import deque
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from verify_projection_versions import read_nbt  # noqa: E402

ROOT = HERE.parents[1]
EXE = ROOT / "build" / "slime_tests.exe"


def export(tmp: Path, name: str, seed: int, afk_x: int, afk_z: int,
           arch: str, axis: str = "z") -> Path:
    out = tmp / name
    cmd = [str(EXE), "--projection", "26.3", arch, axis, "-58",
           str(seed), str(afk_x), str(afk_z), "minecraft:white_stained_glass", str(out)]
    import subprocess
    p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if p.returncode != 0 or not out.exists():
        raise RuntimeError("export failed: " + " ".join(cmd) + "\n" + p.stdout + p.stderr)
    return out


def decode(path: Path):
    _, root = read_nbt(gzip.decompress(path.read_bytes()))
    meta = root["Metadata"]
    desc = str(meta["Description"])
    reg = root["Regions"]["slime_farm"]
    size = reg["Size"]
    W, H, D = size["x"], size["y"], size["z"]
    pal = [p["Name"] for p in reg["BlockStatePalette"]]
    longs = reg["BlockStates"]
    bits = 1
    while (1 << bits) < len(pal):
        bits += 1

    def state(i):
        bit = i * bits
        wi = bit >> 6
        sh = bit & 63
        v = (longs[wi] >> sh) & ((1 << bits) - 1)
        if sh + bits > 64:
            v |= (longs[wi + 1] << (64 - sh)) & ((1 << bits) - 1)
        return v

    return root, meta, desc, W, H, D, pal, state


def in_true_shell(gx, gz, floor_y, afk_x, afk_y, afk_z):
    dx = gx - afk_x
    dy = (floor_y + 1.0) - afk_y
    dz = gz - afk_z
    d2 = dx * dx + dy * dy + dz * dz
    return 24.0 * 24.0 < d2 <= 128.0 * 128.0


def in_display_outer(gx, gz, floor_y, afk_x, afk_y, afk_z):
    dx = gx - afk_x
    dy = (floor_y + 1.0) - afk_y
    dz = gz - afk_z
    d2 = dx * dx + dy * dy + dz * dz
    if d2 <= 24.0 * 24.0 or d2 <= 128.0 * 128.0:
        return False
    m = 1.5
    cx = max(-m, min(m, dx))
    cz = max(-m, min(m, dz))
    ex, ez = dx - cx, dz - cz
    return ex * ex + dy * dy + ez * ez <= 129.5 * 129.5


def near(p, s):
    return any((p[0] + dx, p[1] + dz) in s for dx in (-1, 0, 1) for dz in (-1, 0, 1))


def components(cells):
    seen = set()
    out = []
    for p in cells:
        if p in seen:
            continue
        q = deque([p]); seen.add(p); comp = []
        while q:
            u = q.popleft(); comp.append(u)
            for dx, dz in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                v = (u[0] + dx, u[1] + dz)
                if v in cells and v not in seen:
                    seen.add(v); q.append(v)
        out.append(comp)
    return out


def audit(tmp: Path, label: str, seed: int, afk_x: int, afk_z: int, axis: str):
    errors = []
    files = {}
    for arch in ("regular_stacked", "cut", "checker"):
        files[arch] = export(tmp, f"{label}_{arch}_{axis}.litematic", seed, afk_x, afk_z, arch, axis)
    data = {a: decode(f) for a, f in files.items()}
    # Platform for cut/checker is all obsidian at y=0 (no door bottom frames).
    _, _, _, cW, cH, cD, cpal, cstate = data["checker"]
    c_obs = cpal.index("minecraft:obsidian")
    check_platform = {(x, z) for z in range(cD) for x in range(cW)
                      if cstate(z * cW + x) == c_obs}
    for arch, (root, meta, desc, W, H, D, pal, state) in data.items():
        obs = pal.index("minecraft:obsidian")
        portal = pal.index("minecraft:nether_portal")
        carpet = pal.index("minecraft:white_carpet")
        glass = pal.index("minecraft:white_stained_glass")
        m = re.search(r"afk=(-?\d+),(-?\d+),(-?\d+)", desc)
        ax, ay, az = map(int, m.groups())
        m = re.search(r"placement=(-?\d+),(-?\d+),(-?\d+)", desc)
        px, py, pz = map(int, m.groups())
        floor_y = py
        desc_fb = int(re.search(r"fallbackPortals=(\d+)", desc).group(1))
        desc_groups = int(re.search(r"portalGroups=(\d+)", desc).group(1))
        desc_doors = int(re.search(r"; doors=(\d+)", desc).group(1))
        desc_built = int(re.search(r"builtChunks=(\d+)", desc).group(1))

        def st(x, z, y):
            return state(y * W * D + z * W + x)

        # True shell mask + MiniHUD outer display band.
        bm = set()
        outer_band = set()
        for z in range(D):
            for x in range(W):
                gx, gz = x + px, z + pz
                if in_true_shell(gx, gz, floor_y, ax, ay, az):
                    bm.add((x, z))
                elif in_display_outer(gx, gz, floor_y, ax, ay, az):
                    outer_band.add((x, z))

        platform = {(x, z) for z in range(D) for x in range(W) if st(x, z, 0) == obs}
        portals = {(x, z) for z in range(D) for x in range(W)
                   if any(st(x, z, y) == portal for y in range(H))}

        # 1) Platform / fill strictly inside the hard shell. No non-magma/non-portal outside.
        bad_out = []
        portal_out = []
        for y in range(H):
            for z in range(D):
                for x in range(W):
                    sv = st(x, z, y)
                    if sv == 0:
                        continue
                    name = pal[sv]
                    if (x, z) not in bm:
                        if name == "minecraft:nether_portal":
                            portal_out.append((x, z))
                        elif name != "minecraft:magma_block":
                            bad_out.append((x, z, y, name))
        if bad_out:
            errors.append(f"{arch}: non-magma/non-portal outside hard shell: {bad_out[:4]} ({len(bad_out)})")
        for p in portal_out:
            if not any((p[0] + dx, p[1] + dz) in bm for dx in (-1, 0, 1) for dz in (-1, 0, 1)):
                errors.append(f"{arch}: portal outside hard shell >1 away: {p}")
        # Any non-magma at y=0 in the outer band?
        for (x, z) in outer_band:
            if st(x, z, 0) != 0 and pal[st(x, z, 0)] != "minecraft:magma_block":
                errors.append(f"{arch}: outer display band cell is not magma at y0: {(x, z, pal[st(x, z, 0)])}")
                break
        # At least some outer-band cells exist (MiniHUD margin band present).
        if not outer_band:
            errors.append(f"{arch}: outer display band is empty")

        # 2) Coverage + architecture-specific rules.
        if arch == "regular_stacked":
            # Every portal must be part of a framed 3-high door; no single-block fallback.
            for (x, z) in portals:
                if st(x, z, 1) != portal or st(x, z, 2) != portal or st(x, z, 3) != portal:
                    errors.append(f"stacked: portal is not a 3-high door column at {(x, z)}")
                    break
                if st(x, z, 4) != obs or st(x, z, 5) != carpet:
                    errors.append(f"stacked: portal column lacks top frame/carpet at {(x, z)}")
                    break
            if desc_fb != 0:
                errors.append(f"stacked: fallbackPortals must be 0, got {desc_fb}")
            uncovered = [p for p in platform if not near(p, portals)]
            if uncovered:
                errors.append(f"stacked: {len(uncovered)} uncovered solid/base cells: {uncovered[:5]}")
            # builtChunks must count chunks that still have platform/solid cells.
            built_set = set()
            for (x, z) in platform:
                built_set.add(((x + px) // 16, (z + pz) // 16))
            if len(built_set) != desc_built:
                errors.append(f"stacked: builtChunks {len(built_set)} != desc {desc_built}")
            merged = 0
        else:
            if len(covered := [p for p in platform if not near(p, portals)]) != 0:
                errors.append(f"{arch}: {len(covered)} uncovered platform cells: {covered[:4]}")
            boundary = {p for p in platform
                        if any((p[0] + dx, p[1] + dz) not in bm
                               for dx, dz in ((1, 0), (-1, 0), (0, 1), (0, -1)))}
            if arch == "checker":
                main = set()
                for (x, z) in platform:
                    gx, gz = x + px, z + pz
                    phase = (gx - 2 * gz) if axis == "z" else (gz - 2 * gx)
                    if phase % 4 == 0:
                        main.add((x, z))
            else:
                main = set()
                for (x, z) in platform:
                    gx, gz = x + px, z + pz
                    lx = gx - (gx // 16) * 16
                    lz = gz - (gz // 16) * 16
                    if axis == "z":
                        if lx in (0, 3, 6, 9, 12, 15) and 1 <= lz <= 14:
                            main.add((x, z))
                    else:
                        if lz in (0, 3, 6, 9, 12, 15) and 1 <= lx <= 14:
                            main.add((x, z))
            fallback = portals - main
            if len(fallback) != desc_fb:
                errors.append(f"{arch}: fallback count {len(fallback)} != desc {desc_fb}")
            for p in fallback:
                if not any((p[0] + dx, p[1] + dz) in boundary for dx in (-1, 0, 1) for dz in (-1, 0, 1)):
                    errors.append(f"{arch}: fallback portal not next to shell-boundary platform cell: {p}")
            if arch == "cut":
                comps = components(portals)
                if len(comps) != desc_groups:
                    errors.append(f"cut: decoded groups {len(comps)} != desc {desc_groups}")
                if desc_doors != desc_groups:
                    errors.append(f"cut: doors {desc_doors} != groups {desc_groups}")
                for c in comps:
                    w = max(x for x, z in c) - min(x for x, z in c) + 1
                    h = max(z for x, z in c) - min(z for x, z in c) + 1
                    if max(w, h) > 21:
                        errors.append(f"cut: portal group bbox {w}x{h} exceeds 21")
                        break
                groups_by = {}
                for x, z in portals:
                    key, val = (x, z) if axis == "z" else (z, x)
                    groups_by.setdefault(key, []).append(val)
                runs = 0
                for vals in groups_by.values():
                    vals = sorted(vals); prev = None
                    for v in vals:
                        if prev is None or v != prev + 1:
                            runs += 1
                        prev = v
                merged = runs - len(comps)
            else:
                merged = 0
        if arch != "regular_stacked":
            comps_all = components(portals)
            if arch == "checker" and len(comps_all) != desc_groups:
                errors.append(f"checker: decoded portal groups {len(comps_all)} != desc {desc_groups}")
        print(f"[{'PASS' if not errors else 'FAIL'}] {label} {arch} {axis}: "
              f"platform={len(platform)} portals={len(portals)} fallback={desc_fb} "
              f"groups={desc_groups} doors={desc_doors} merged={merged} "
              f"built={desc_built} outsidePortal={len(portal_out)} badOutside={len(bad_out)} "
              f"outerBand={len(outer_band)}")
    if errors:
        for e in errors[:10]:
            print("   ERR:", e)
    return errors


def main() -> int:
    if not EXE.exists():
        print(f"missing {EXE}; build slime_tests first", file=sys.stderr)
        return 2
    import tempfile, shutil
    tmp = Path(tempfile.mkdtemp(prefix="slime_proj_geom_"))
    failures = []
    try:
        for label, seed, ax, az in [("seed52", 52, 0, 0), ("seed12345", 12345, -136, -24)]:
            failures += audit(tmp, label, seed, ax, az, "z")
        failures += audit(tmp, "seed52", 52, 0, 0, "x")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if failures:
        print("PROJECTION GEOMETRY AUDIT FAILED")
        return 1
    print("PROJECTION GEOMETRY AUDIT PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
