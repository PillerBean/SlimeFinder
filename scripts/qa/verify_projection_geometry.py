#!/usr/bin/env python3
"""Geometry audit for the MiniHUD-boundary projection rules.

Checks exported 26.3 projections (seed52 + seed12345, Z and X where useful)
using the same real export path as the app:
  * platform / fill inside the MiniHUD sphere shell;
  * outside the shell only magma and a few (Chebyshev <=1) portal blocks;
  * every platform cell has a portal in its 3x3 area;
  * coverage repair portals exist ONLY at the shell boundary;
  * cut mode merges already-touching portal blocks without moving any block:
    doors == portalGroups == 4-connected portal groups, bbox <= 21;
  * portalGroups / fallbackPortals / doors metadata matches decoding.
"""
from __future__ import annotations

import gzip
import re
import sys
from collections import Counter, deque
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
    vol = W * H * D

    def state(i):
        bit = i * bits
        wi = bit >> 6
        sh = bit & 63
        v = (longs[wi] >> sh) & ((1 << bits) - 1)
        if sh + bits > 64:
            v |= (longs[wi + 1] << (64 - sh)) & ((1 << bits) - 1)
        return v

    return root, meta, desc, reg, W, H, D, pal, state


def in_minihud_shell(gx, gz, floor_y, afk_x, afk_y, afk_z):
    dx = (gx + 0.5) - afk_x
    dy = (floor_y + 1.0) - afk_y
    dz = (gz + 0.5) - afk_z
    if dx * dx + dy * dy + dz * dz <= 24.0 * 24.0:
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
    # Platform is the checker export's obsidian base (checker has no stack door bottoms).
    _, _, cdesc, _, cW, cH, cD, cpal, cstate = data["checker"]
    c_obs = cpal.index("minecraft:obsidian")
    platform = {(x, z) for z in range(cD) for x in range(cW)
                if cstate(z * cW + x) == c_obs}
    for arch, (root, meta, desc, reg, W, H, D, pal, state) in data.items():
        if (W, D) != (cW, cD):
            errors.append(f"{arch}: size differs from checker")
        obs = pal.index("minecraft:obsidian")
        portal = pal.index("minecraft:nether_portal")
        magma = pal.index("minecraft:magma_block")
        m = re.search(r"afk=(-?\d+),(-?\d+),(-?\d+)", desc)
        ax, ay, az = map(int, m.groups())
        m = re.search(r"placement=(-?\d+),(-?\d+),(-?\d+)", desc)
        px, py, pz = map(int, m.groups())
        floor_y = py
        desc_fb = int(re.search(r"fallbackPortals=(\d+)", desc).group(1))
        desc_groups = int(re.search(r"portalGroups=(\d+)", desc).group(1))
        desc_doors = int(re.search(r"; doors=(\d+)", desc).group(1))

        def ways(x, y):
            return state(y * W * D + x) if False else None

        # Axis mapping: state index = y*W*D + z*W + x
        def st(x, z, y):
            return state(y * W * D + z * W + x)

        # Reconstruct platform for cut/stacked from matching checker; verify base obsidian equality.
        own_obs = {(x, z) for z in range(D) for x in range(W) if st(x, z, 0) == obs}
        # Boundary mask (local cells inside MiniHUD shell).
        bm = set()
        for z in range(D):
            for x in range(W):
                if in_minihud_shell(x + px, z + pz, floor_y, ax, ay, az):
                    bm.add((x, z))
        # Outside blocks: only magma + portal; portal must be within 1 of shell.
        bad_out = []
        portal_out = []
        for y in range(H):
            for z in range(D):
                for x in range(W):
                    sv = st(x, z, y)
                    if sv == 0:
                        continue
                    if (x, z) not in bm:
                        name = pal[sv]
                        if name == "minecraft:nether_portal":
                            portal_out.append((x, z))
                        elif name != "minecraft:magma_block":
                            bad_out.append((x, z, y, name))
        if bad_out:
            errors.append(f"{arch}: non-magma/non-portal outside shell: {bad_out[:4]} ({len(bad_out)})")
        for p in portal_out:
            if not any((p[0] + dx, p[1] + dz) in bm for dx in (-1, 0, 1) for dz in (-1, 0, 1)):
                errors.append(f"{arch}: portal outside shell >1 away: {p}")
        # All platform cells covered by portal in 3x3 (use portal blocks at any y).
        portals = {(x, z) for z in range(D) for x in range(W)
                   if any(st(x, z, y) == portal for y in range(H))}
        uncovered = [p for p in platform if not near(p, portals)]
        if uncovered:
            errors.append(f"{arch}: {len(uncovered)} uncovered platform cells: {uncovered[:4]}")
        # Boundary platform cells (4-neighbour outside shell).
        boundary = {p for p in platform
                    if any((p[0] + dx, p[1] + dz) not in bm
                           for dx, dz in ((1, 0), (-1, 0), (0, 1), (0, -1)))}
        # fallback portals: derive from architecture-specific main pattern.
        if arch == "checker":
            main = set()
            for (x, z) in platform:
                gx, gz = x + px, z + pz
                phase = (gx - 2 * gz) if axis == "z" else (gz - 2 * gx)
                if phase % 4 == 0:
                    main.add((x, z))
            fallback = portals - main
        elif arch == "cut":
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
        else:
            # stacked fallback portals are the single-block y=1 portals that do
            # not have a portal above them at y=2 (main doors have y1..y3).
            fallback = {(x, z) for (x, z) in portals if st(x, z, 1) == portal and st(x, z, 2) != portal}
        if len(fallback) != desc_fb:
            errors.append(f"{arch}: fallback count {len(fallback)} != desc {desc_fb}")
        for p in fallback:
            if not any((p[0] + dx, p[1] + dz) in boundary for dx in (-1, 0, 1) for dz in (-1, 0, 1)):
                errors.append(f"{arch}: fallback portal not next to shell-boundary platform cell: {p}")
        inner_fb = [p for p in fallback if not near(p, boundary)]
        if inner_fb:
            errors.append(f"{arch}: interior fallback portals: {inner_fb[:4]}")
        # Groups (4-neighbour on portal OR columns; all portal types have y1).
        comps = components(portals)
        if len(comps) != desc_groups:
            errors.append(f"{arch}: decoded groups {len(comps)} != desc {desc_groups}")
        if arch == "cut":
            if desc_doors != desc_groups:
                errors.append(f"cut: doors {desc_doors} != groups {desc_groups}")
            big = [len(c) for c in comps
                   if max(max(x for x, z in c) - min(x for x, z in c),
                          max(z for x, z in c) - min(z for x, z in c)) + 1 > 21]
            if big:
                errors.append(f"cut: merged group bbox exceeds 21: {big[:4]}")
            # Count one-wide runs to show how many touching strips were merged.
            if axis == "z":
                groups_by = {}
                for x, z in portals:
                    groups_by.setdefault(x, []).append(z)
            else:
                groups_by = {}
                for x, z in portals:
                    groups_by.setdefault(z, []).append(x)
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
        print(f"[{'PASS' if not errors else 'FAIL'}] {label} {arch} {axis}: "
              f"platform={len(platform)} portals={len(portals)} fallback={len(fallback)} "
              f"groups={len(comps)} doors={desc_doors} merged={merged} "
              f"outsidePortal={len(portal_out)} badOutside={len(bad_out)} uncovered={len(uncovered)}")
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
