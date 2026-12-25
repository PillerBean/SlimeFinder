#!/usr/bin/env python3
"""Geometry audit for the round-13 projection rules (incl. 1.14+ piglin columns).

Checks real exported 26.3 projections:
  * Spawn platform strictly inside 24..128 (selected slime chunks only);
    inner24 is fill/magma only; no air holes (d2=24^2 closed).
  * 24 is only an attempt-point check; separately, the 2.08^3 spawn AABB
    (1.20.5+ slime 4x spawn dimensions) is checked for collision blocks.
  * Outer walk apron = 128-sphere cross-section radius + fixed 8, fill only.
  * ONLY the spawn platform gets an 8-neighbour 1-block magma ring; overhanging
    stacked door frames/bottoms get no extra magma layer.
  * Outermost fill ring is ALL fill material; there is no magma without an
    adjacent spawning platform.
  * Outside the hard shell: only fill in the apron, the platform-surround magma,
    the selected-slime-chunk outer-rim magma, and portal structures within +4.
  * Stacked: complete framed doors, portal length15 with shared end frames;
    frames may overrun the cropped platform by <=4; fallback=0; no platform trim.
  * Cut: length-15 strips at t=0..14, support-filtered, zero fallback; all
    platform cells covered. Checker unchanged sparse pattern.
  * Every portal column stands on obsidian or magma (glass-backed removed).
  * Cut doors == portalGroups == 4-connected groups; bbox <= 21.
  * Metadata usableSpawnBlocks equals independent recomputation from decoded blocks.
  * Java 1.14+ trap: 1x1 column (netherrack@F, wither rose@F+1, turtle egg@F+2)
    in non-slime chunks only; 23-block lure coverage of every platform cell.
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
OVERRUN = 4
MULT = 0x5DEECE66D
MASK48 = (1 << 48) - 1


def _i32(v: int) -> int:
    v &= 0xFFFFFFFF
    return v - (1 << 32) if v >= (1 << 31) else v


def is_slime_java(seed: int, cx: int, cz: int) -> bool:
    """Exact Java slime chunk predicate used by SlimeEngine::isSlimeChunkJava."""
    row = (seed + _i32(cz * cz) * 4392871 + _i32(cz * 389711)) & ((1 << 64) - 1)
    t1 = _i32(_i32(cx * cx) * 4987142)
    t2 = _i32(cx * 5947611)
    s = (row + (t1 & ((1 << 64) - 1)) + (t2 & ((1 << 64) - 1))) & ((1 << 64) - 1)
    s = ((s ^ 987234911) ^ MULT) & MASK48
    for _ in range(8):
        s = (s * MULT + 11) & MASK48
        bits = s >> 17
        val = bits % 10
        if bits - val + 9 >= 0:
            return val == 0
    return False


def footprint_of(tx: int, tz: int):
    return [(tx + ox, tz + oz) for ox in (-1, 0, 1) for oz in (-1, 0, 1)]


def export(tmp: Path, name: str, seed: int, afk_x: int, afk_z: int,
           arch: str, axis: str = "z", version: str = "26.3", afk_y: int = -58) -> Path:
    out = tmp / name
    cmd = [str(EXE), "--projection", version, arch, axis, str(afk_y),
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


def in_walk_apron(gx, gz, floor_y, afk_x, afk_y, afk_z):
    dx = gx - afk_x
    dy = (floor_y + 1.0) - afk_y
    dz = gz - afk_z
    hard2 = 128.0 * 128.0 - dy * dy
    if hard2 < 0.0:
        return False
    outer = hard2 ** 0.5 + 8.0
    h2 = dx * dx + dz * dz
    return h2 > hard2 and h2 <= outer * outer


def in_hard_disk(gx, gz, floor_y, afk_x, afk_y, afk_z):
    dx = gx - afk_x
    dy = (floor_y + 1.0) - afk_y
    dz = gz - afk_z
    return dx * dx + dy * dy + dz * dz <= 128.0 * 128.0


def in_inner24(gx, gz, floor_y, afk_x, afk_y, afk_z):
    dx = gx - afk_x
    dy = (floor_y + 1.0) - afk_y
    dz = gz - afk_z
    return dx * dx + dy * dy + dz * dz <= 24.0 * 24.0


def near(p, s, rad=1):
    return any((p[0] + dx, p[1] + dz) in s
               for dx in range(-rad, rad + 1) for dz in range(-rad, rad + 1))


def components(cells):
    seen = set(); out = []
    for p in cells:
        if p in seen: continue
        q = deque([p]); seen.add(p); comp = []
        while q:
            u = q.popleft(); comp.append(u)
            for dx, dz in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                v = (u[0] + dx, u[1] + dz)
                if v in cells and v not in seen:
                    seen.add(v); q.append(v)
        out.append(comp)
    return out


def audit(tmp: Path, label: str, seed: int, afk_x: int, afk_z: int, axis: str,
          version: str = "26.3", afk_y: int = -58):
    errors = []
    files = {}
    for arch in ("regular_stacked", "cut", "checker"):
        files[arch] = export(tmp, f"{label}_{arch}_{axis}.litematic", seed, afk_x, afk_z,
                             arch, axis, version, afk_y)
    data = {a: decode(f) for a, f in files.items()}
    # Cut/checker y=0 obsidian = full hard-shell platform (no door bottoms).
    _, _, _, cW, cH, cD, cpal, cstate = data["checker"]
    c_obs = cpal.index("minecraft:obsidian")
    check_platform = {(x, z) for z in range(cD) for x in range(cW)
                      if cstate(z * cW + x) == c_obs}

    for arch, (root, meta, desc, W, H, D, pal, state) in data.items():
        obs = pal.index("minecraft:obsidian")
        portal = pal.index("minecraft:nether_portal")
        carpet = pal.index("minecraft:white_carpet")
        glass = pal.index("minecraft:white_stained_glass")
        magma = pal.index("minecraft:magma_block")
        wrose = pal.index("minecraft:wither_rose") if "minecraft:wither_rose" in pal else -1
        egg = pal.index("minecraft:turtle_egg") if "minecraft:turtle_egg" in pal else -1
        nether = pal.index("minecraft:netherrack") if "minecraft:netherrack" in pal else -1
        m = re.search(r"afk=(-?\d+),(-?\d+),(-?\d+)", desc)
        ax, ay, az = map(int, m.groups())
        if ay != afk_y:
            errors.append(f"{arch}: afkY {ay} != requested {afk_y} (version {version})")
        m = re.search(r"placement=(-?\d+),(-?\d+),(-?\d+)", desc)
        px, py, pz = map(int, m.groups())
        floor_y = py
        desc_fb = int(re.search(r"fallbackPortals=(\d+)", desc).group(1))
        desc_fbb = int(re.search(r"fallbackBlocks=(\d+)", desc).group(1))
        desc_groups = int(re.search(r"portalGroups=(\d+)", desc).group(1))
        desc_doors = int(re.search(r"; doors=(\d+)", desc).group(1))
        desc_built = int(re.search(r"builtChunks=(\d+)", desc).group(1))
        desc_usable = int(re.search(r"usableSpawnBlocks=(\d+)", desc).group(1))
        desc_usable_pct = float(re.search(r"usableSpawnPercent=([\d.]+)", desc).group(1))
        desc_traps = int(re.search(r"piglinTraps=(\d+)", desc).group(1))
        if desc_traps > 0:
            desc_roses = int(re.search(r"piglinTrapRoses=(\d+)", desc).group(1))
            desc_eggs = int(re.search(r"piglinTrapEggs=(\d+)", desc).group(1))
            m_nether = re.search(r"piglinTrapNetherrack=(\d+)", desc)
            desc_nether = int(m_nether.group(1)) if m_nether else -1
            m = re.search(r"piglinTrapCovered=(\d+)/(\d+)", desc)
            desc_covered, desc_target = map(int, m.groups())
        else:
            desc_roses = desc_eggs = desc_covered = desc_target = desc_nether = 0

        def st(x, z, y):
            return state(y * W * D + z * W + x)

        bm = set()
        apron = set()
        inner = set()
        hard_disk = set()
        for z in range(D):
            for x in range(W):
                if in_true_shell(x + px, z + pz, floor_y, ax, ay, az):
                    bm.add((x, z))
                if in_walk_apron(x + px, z + pz, floor_y, ax, ay, az):
                    apron.add((x, z))
                if in_inner24(x + px, z + pz, floor_y, ax, ay, az):
                    inner.add((x, z))
                if in_hard_disk(x + px, z + pz, floor_y, ax, ay, az):
                    hard_disk.add((x, z))
        # Outer fill ring for the old apron calculation: bm + outer apron.
        env = bm | apron
        outer_disk = {(x, z) for z in range(D) for x in range(W)
                      if in_hard_disk(x + px, z + pz, floor_y, ax, ay, az) or (x, z) in apron}
        platform = {(x, z) for z in range(D) for x in range(W) if st(x, z, 0) == obs}
        portals = {(x, z) for z in range(D) for x in range(W)
                   if any(st(x, z, y) == portal for y in range(H))}

        # 1) outside hard shell: full walk apron (solid fill), plus portal
        #    structures <=4 cells, platform-surround magma, and the all-fill
        #    outermost ring.
        outside = Counter(); bad_out = []; portal_out = []
        out_far = []
        magma_pos = set()
        edge = set()
        for (x, z) in outer_disk:
            if any((x + dx, z + dz) not in outer_disk
                   for dx in (-1, 0, 1) for dz in (-1, 0, 1) if dx or dz):
                edge.add((x, z))
        for (x, z) in edge:
            if st(x, z, 0) != glass:
                errors.append(f"{arch}: outermost fill ring wrong at {(x + px, z + pz)} "
                              f"(got {pal[st(x, z, 0)] if st(x, z, 0) else 'air'})")
                break
        edge_magma = sum(1 for (x, z) in edge if st(x, z, 0) == magma)
        edge_fill = sum(1 for (x, z) in edge if st(x, z, 0) == glass)
        # Round 10: ONLY the actual spawn platform gets the 1-block 8-neighbour
        # magma ring. A neighbour that is y0 obsidian (platform OR door frame /
        # overhanging door bottom) needs no magma; door overhang gets no second
        # magma layer behind its frame row. Normal platform edges stay ringed.
        platform_surround_missing = []
        for (x, z) in check_platform:
            for dx in (-1, 0, 1):
                for dz in (-1, 0, 1):
                    if not (dx or dz): continue
                    nx, nz = x + dx, z + dz
                    if not (0 <= nx < W and 0 <= nz < D): continue
                    if (nx, nz) in platform: continue
                    if st(nx, nz, 0) != magma:
                        platform_surround_missing.append((nx + px, nz + pz, pal[st(nx, nz, 0)] if st(nx, nz, 0) else "air"))
        if platform_surround_missing:
            errors.append(f"{arch}: platform lacks 8-neighbour magma surround at "
                          f"{platform_surround_missing[:4]} ({len(platform_surround_missing)})")
        if edge_magma != 0 or edge_fill != len(edge):
            errors.append(f"{arch}: outer rim must be all fill ({edge_magma} magma / {edge_fill} fill / {len(edge)} total)")
        # Platform must cover every cell of selected slime chunks inside the
        # 24..128 annulus; NO obsidian is allowed inside 24 or beyond 128.
        # check_platform (from checker) is the canonical full annulus platform.
        selected_chunks = {((x + px) // 16, (z + pz) // 16) for (x, z) in check_platform}
        expected_platform = {(x, z) for (x, z) in bm
                             if ((x + px) // 16, (z + pz) // 16) in selected_chunks}
        if check_platform != expected_platform:
            errors.append(f"{arch}: platform does not exactly fill selected slime chunks 24<r<=128 "
                          f"(missing={len(expected_platform - check_platform)}, "
                          f"extra={len(check_platform - expected_platform)})")
        plat_actual = platform & check_platform
        if arch in ("cut", "checker") and platform != expected_platform:
            errors.append(f"{arch}: y0 obsidian platform differs from selected-chunk annulus set")
        if arch == "regular_stacked":
            if plat_actual != expected_platform:
                errors.append("stacked: spawn platform is missing expected annulus cells (must not trim)")
            # Extra y0 obsidian = door bottom frames; their frames are allowed
            # to overrun the cropped platform by <=4 cells.
            if any(not near(p, bm, OVERRUN) for p in (platform - expected_platform)):
                errors.append("stacked: door-frame obsidian farther than 4 outside annulus")
        elif plat_actual != expected_platform:
            errors.append(f"{arch}: actual platform missing expected cells")
        # Portal coverage after support filtering.
        uncovered = [p for p in plat_actual if not near(p, portals, 1)]
        if uncovered:
            errors.append(f"{arch}: platform cells without a portal in 3x3 after filtering: "
                          f"{[(x + px, z + pz) for x, z in uncovered[:5]]} ({len(uncovered)})")
        # Support rule: every portal column must stand on obsidian or magma at y0.
        bad_support = [(x + px, z + pz, pal[st(x, z, 0)] if st(x, z, 0) else "air")
                       for (x, z) in portals if st(x, z, 0) not in (obs, magma)]
        if bad_support:
            errors.append(f"{arch}: portal columns without obsidian/magma support: "
                          f"{bad_support[:5]} ({len(bad_support)})")
        fill_m = re.search(r"fill=([^;]+);", desc)
        fill_name = fill_m.group(1) if fill_m else "minecraft:white_stained_glass"
        # Inner 24 sphere: fill or magma; stacked door frames/bottoms may enter
        # the inner hole (frames are not the spawn platform and are not cropped).
        # No obsidian for cut/checker; no air anywhere. Equality d2=24^2 filled.
        missing_inner = []
        for (x, z) in inner:
            sv = st(x, z, 0)
            nm = pal[sv] if sv else "air"
            allowed_inner = {fill_name, "minecraft:magma_block"}
            if arch == "regular_stacked":
                allowed_inner.add("minecraft:obsidian")
            if nm not in allowed_inner:
                missing_inner.append((x + px, z + pz, nm))
        if missing_inner:
            errors.append(f"{arch}: inner24 must be fill or magma at y0: "
                          f"{missing_inner[:5]} ({len(missing_inner)})")
        holes = [(x + px, z + pz) for (x, z) in outer_disk if st(x, z, 0) == 0]
        if holes:
            errors.append(f"{arch}: unfilled holes inside r<=136 at {holes[:5]} ({len(holes)})")
        for y in range(H):
            for z in range(D):
                for x in range(W):
                    sv = st(x, z, y)
                    if sv == 0: continue
                    if (x, z) in bm: continue
                    if (x, z) in inner: continue
                    nm = pal[sv]; outside[nm] += 1
                    if nm == "minecraft:nether_portal":
                        portal_out.append((x, z))
                        if not near((x, z), bm, OVERRUN):
                            out_far.append((x, z, y, nm))
                    elif nm == "minecraft:magma_block":
                        magma_pos.add((x, z))
                        on_platform_ring = ((x, z) not in platform and
                                            near((x, z), platform, 1))
                        if y != 0 or (x, z) not in env or not on_platform_ring:
                            out_far.append((x, z, y, nm))
                    elif nm in ("minecraft:obsidian", "minecraft:white_carpet") and arch == "regular_stacked":
                        # Door frames are not the spawn platform: they may
                        # overrun the cropped 24..128 platform by <=4 cells.
                        if not near((x, z), bm, OVERRUN):
                            out_far.append((x, z, y, nm))
                    elif nm in ("minecraft:obsidian", "minecraft:white_carpet"):
                        bad_out.append((x, z, y, nm))
                    elif nm == fill_name:
                        if y != 0 or (x, z) not in apron:
                            bad_out.append((x, z, y, nm))
                    elif nm in ("minecraft:wither_rose", "minecraft:turtle_egg",
                                "minecraft:netherrack"):
                        # Piglin-trap columns in the outer band are validated as
                        # complete 3-block sites below.
                        pass
                    else:
                        bad_out.append((x, z, y, nm))
        if bad_out:
            errors.append(f"{arch}: forbidden block outside hard shell: {bad_out[:5]} ({len(bad_out)})")
        if out_far:
            errors.append(f"{arch}: outside-shell block outside its allowed band: {out_far[:4]}")
        # Full outer walk apron must be completely solid: fill or surround magma.
        missing_apron = []
        for (x, z) in apron:
            sv = st(x, z, 0)
            nm = pal[sv] if sv else "air"
            if nm not in (fill_name, "minecraft:magma_block") and not (
                    arch == "regular_stacked" and nm == "minecraft:obsidian"):
                missing_apron.append((x, z, nm))
        if missing_apron:
            errors.append(f"{arch}: walk apron missing fill at {missing_apron[:4]} ({len(missing_apron)})")
        if not magma_pos:
            errors.append(f"{arch}: missing platform-surround magma outside hard shell")
        # Size / placement / apron metadata.
        if (W, D) != (273, 273) or px != ax - 136 or pz != az - 136:
            errors.append(f"{arch}: region/placement mismatch W={W} D={D} place=({px},{pz}) afk=({ax},{az})")
        for key in ("walkApronOuter=8(sphereCrossSection+8);", "inner=24(usableOpen);",
                    "magmaSurround=platformRing;", "portalSupport=obsidianOrMagma;",
                    "outerRim=fill(all);", "inner24=fillOrMagma(noAir);",
                    "platformMask=slimeChunks&24<r<=128(excludesInner24);"):
            if key not in desc:
                errors.append(f"{arch}: missing description key {key}")
        if arch in ("regular_stacked", "cut") and "portalLength=15;" not in desc:
            errors.append(f"{arch}: missing portalLength=15 description")
        if not portal_out and arch != "regular_stacked":
            # main portal pattern reaches boundary; fallback may be zero in easy seeds
            pass

        # 2) coverage + architecture rules
        if arch == "regular_stacked":
            for (x, z) in portals:
                if not (st(x, z, 1) == portal and st(x, z, 2) == portal and st(x, z, 3) == portal
                        and st(x, z, 4) == obs and st(x, z, 5) == carpet):
                    errors.append(f"stacked: portal is not a complete framed door at {(x, z)}")
                    break
            if desc_fb != 0 or desc_fbb != 0:
                errors.append(f"stacked: fallback must be 0 (got count={desc_fb}, blocks={desc_fbb})")
            comps = components(portals)
            if len(comps) != desc_groups:
                errors.append(f"stacked: decoded groups {len(comps)} != desc {desc_groups}")
            merged = 0
        else:
            boundary = {p for p in check_platform
                        if any((p[0] + dx, p[1] + dz) not in bm
                               for dx, dz in ((1, 0), (-1, 0), (0, 1), (0, -1)))}
            if arch == "checker":
                main = set()
                for (x, z) in check_platform:
                    gx, gz = x + px, z + pz
                    phase = (gx - 2 * gz) if axis == "z" else (gz - 2 * gx)
                    if phase % 4 == 0: main.add((x, z))
            else:
                # Cut full-16-row pattern: candidates on every selected-chunk
                # cell, then only obsidian/magma-backed columns survive.
                main = set()
                for (cx, cz) in selected_chunks:
                    for di in (0, 3, 6, 9, 12, 15):
                        for t in range(0, 15):
                            gx = cx * 16 + (di if axis == "z" else t)
                            gz = cz * 16 + (t if axis == "z" else di)
                            x, z = gx - px, gz - pz
                            if not (0 <= x < W and 0 <= z < D): continue
                            if st(x, z, 0) in (obs, magma): main.add((x, z))
            fallback = portals - main
            if len(fallback) != desc_fbb:
                errors.append(f"{arch}: fallback blocks {len(fallback)} != desc {desc_fbb}")
            if desc_fb <= 0 and desc_fbb > 0:
                errors.append(f"{arch}: fallback patches {desc_fb} but blocks {desc_fbb}")
            fb_comps = components(fallback)
            if len(fb_comps) != desc_fb:
                errors.append(f"{arch}: fallback components {len(fb_comps)} != desc {desc_fb}")
            for p in fallback:
                if not near(p, boundary, 2):
                    errors.append(f"{arch}: fallback portal not near shell-boundary platform: {p}")
                    break
            comps = components(portals)
            if len(comps) != desc_groups:
                errors.append(f"{arch}: decoded groups {len(comps)} != desc {desc_groups}")
            if arch == "cut":
                if desc_doors != desc_groups:
                    errors.append(f"cut: doors {desc_doors} != groups {desc_groups}")
                for c in comps:
                    w = max(x for x, z in c) - min(x for x, z in c) + 1
                    h = max(z for x, z in c) - min(z for x, z in c) + 1
                    if max(w, h) > 21:
                        errors.append(f"cut: group bbox {w}x{h} > 21")
                        break
                groups_by = {}
                for x, z in portals:
                    key, val = (x, z) if axis == "z" else (z, x)
                    groups_by.setdefault(key, []).append(val)
                runs = 0
                for vals in groups_by.values():
                    vals = sorted(vals); prev = None
                    for v in vals:
                        if prev is None or v != prev + 1: runs += 1
                        prev = v
                merged = runs - len(comps)
            else:
                merged = 0

        # 2b) Round-13 1x1 piglin trap columns (Java 1.14.4+). Per site:
        #   F   : netherrack (replaces the plain-fill centre cell at base layer);
        #   F+1 : wither rose;
        #   F+2 : turtle egg (eggs=1,hatch=0; no support needed);
        #   F+3..F+5: air.
        # Only the centre cell is used; it must be in a NON-slime chunk. The
        # egg covers every spawn-platform cell within 23 blocks horizontally
        # (Chebyshev square = 47x7x47 detection box).
        if desc_traps > 0:
            if wrose < 0 or egg < 0 or nether < 0:
                errors.append(f"{arch}: piglinTraps>0 but netherrack/rose/egg block missing from palette")
            else:
                nether_cells = {(x, z) for z in range(D) for x in range(W) if st(x, z, 0) == nether}
                rose_cells = {(x, z) for z in range(D) for x in range(W) if st(x, z, 1) == wrose}
                egg_cells = {(x, z) for z in range(D) for x in range(W) if st(x, z, 2) == egg}
                nether_any = [(x, z, y) for y in range(H) for z in range(D) for x in range(W)
                              if st(x, z, y) == nether]
                rose_any = [(x, z, y) for y in range(H) for z in range(D) for x in range(W)
                            if st(x, z, y) == wrose]
                egg_any = [(x, z, y) for y in range(H) for z in range(D) for x in range(W)
                           if st(x, z, y) == egg]
                if len(egg_cells) != desc_traps:
                    errors.append(f"{arch}: egg sites {len(egg_cells)} != desc {desc_traps}")
                if len(rose_cells) != desc_roses or len(rose_cells) != desc_traps:
                    errors.append(f"{arch}: rose blocks {len(rose_cells)} != desc {desc_roses}")
                if len(nether_cells) != desc_traps or desc_nether != desc_traps:
                    errors.append(f"{arch}: netherrack blocks {len(nether_cells)} != desc {desc_nether}")
                if (len(nether_any) != len(nether_cells) or len(rose_any) != len(rose_cells) or
                        len(egg_any) != len(egg_cells)):
                    errors.append(f"{arch}: netherrack/rose/egg exists outside F/F+1/F+2 trap layers")
                if not (nether_cells == rose_cells == egg_cells):
                    errors.append(f"{arch}: trap column layers have different (x,z) sites")
                for (tx, tz) in sorted(egg_cells):
                    bad_site = None
                    gxx, gzz = tx + px, tz + pz
                    hdx, hdz = gxx - ax, gzz - az
                    if not (24 * 24 < hdx * hdx + hdz * hdz <= 128 * 128):
                        bad_site = ("not-in-24..128-annulus", gxx, gzz)
                    elif is_slime_java(seed, gxx // 16, gzz // 16):
                        bad_site = ("slime-chunk", gxx, gzz)
                    elif st(tx, tz, 0) != nether:
                        bad_site = ("netherrack-F", tx, tz, st(tx, tz, 0))
                    elif st(tx, tz, 1) != wrose:
                        bad_site = ("rose-F+1", tx, tz, st(tx, tz, 1))
                    elif st(tx, tz, 2) != egg:
                        bad_site = ("egg-F+2", tx, tz, st(tx, tz, 2))
                    else:
                        for yy in (3, 4, 5):
                            if st(tx, tz, yy) != 0:
                                bad_site = ("air-above-egg", tx, tz, yy); break
                    if bad_site:
                        errors.append(f"{arch}: bad piglin trap at {(tx + px, tz + pz)}: {bad_site}")
                        break
                target = check_platform
                covered = {(x, z) for (x, z) in target
                           if any(abs(x - ex) <= 23 and abs(z - ez) <= 23 for (ex, ez) in egg_cells)}
                if len(target) != desc_target:
                    errors.append(f"{arch}: piglin trap target {len(target)} != desc {desc_target}")
                if len(covered) != desc_covered:
                    errors.append(f"{arch}: piglin trap covered {len(covered)} != desc {desc_covered}")
                if len(covered) != len(target):
                    errors.append(f"{arch}: piglin trap coverage incomplete: {len(covered)}/{len(target)}")
        elif desc_traps == 0 and (wrose >= 0 or egg >= 0 or nether >= 0):
            # 26.3 supports traps, so a zero count would be a planner failure.
            errors.append(f"{arch}: trap palette present but piglinTraps=0")

        # 3) usable spawn blocks: independent recomputation
        usable = 0
        # Actual platform after any stacked trimming: plat_actual is the
        # canonical checker platform intersected with decoded y0 obsidian.
        for (x, z) in plat_actual:
            gx, gz = x + px, z + pz
            dx, dy, dz = gx - ax, (floor_y + 1) - ay, gz - az
            d2 = dx * dx + dy * dy + dz * dz
            if d2 <= 576 or d2 > 16384: continue
            # Portal blocks are valid spawn surface (MC-79212); only collision
            # blocks in the 2.08^3 spawn AABB remove a platform cell.
            collide = False
            for oy in (1, 2, 3):
                for oz in (-1, 0, 1):
                    for ox in (-1, 0, 1):
                        xx, zz = x + ox, z + oz
                        if not (0 <= xx < W and 0 <= zz < D): continue
                        sv = st(xx, zz, oy)
                        if sv == 0 or sv == portal or sv == wrose: continue
                        collide = True; break
                    if collide: break
                if collide: break
            if not collide: usable += 1
        if usable != desc_usable:
            errors.append(f"{arch}: usableSpawnBlocks recomputed {usable} != desc {desc_usable}")
        # built chunks count (platform-bearing chunks) from checker platform
        if arch in ("cut", "checker"):
            built = {((x + px) // 16, (z + pz) // 16) for x, z in check_platform}
            if len(built) != desc_built:
                errors.append(f"{arch}: builtChunks {len(built)} != desc {desc_built}")

        print(f"[{'PASS' if not errors else 'FAIL'}] {label} {arch} {axis}: "
              f"platform={len(platform)} portals={len(portals)} fallback={desc_fb}/{desc_fbb}b "
              f"groups={len(comps)} doors={desc_doors} merged={merged} built={desc_built} "
              f"usable={usable} ({desc_usable_pct:.2f}%) piglinTraps={desc_traps} "
              f"lureCover={desc_covered}/{desc_target} outsidePortal={len(portal_out)} "
              f"magmaOut={len(magma_pos)} badOut={len(bad_out)}")
    if errors:
        for e in errors[:12]:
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
        # v3.18.4: low-world (base Y=0) and H=0/H=5 AFK-reference coverage.
        # 1.14.4/1.17.1 still use world bottom Y=0; their AFK base Y is 1
        # (vs -63 for 1.18+). H=0 => AFK Y=1 (old) / -63 (modern); H=5 =>
        # AFK Y=6 (old) / -58 (modern). Trap columns must sit at F/F+1/F+2.
        failures += audit(tmp, "j1701_h5", 52, 0, 0, "z", "1.17.1", 6)
        failures += audit(tmp, "j1701_h0", 52, 0, 0, "z", "1.17.1", 1)
        failures += audit(tmp, "j1404_h0", 52, 0, 0, "z", "1.14.4", 1)
        failures += audit(tmp, "j263_h0", 52, 0, 0, "z", "26.3", -63)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if failures:
        print("PROJECTION GEOMETRY AUDIT FAILED")
        return 1
    print("PROJECTION GEOMETRY AUDIT PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
