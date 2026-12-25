#!/usr/bin/env python3
"""Cross-version audit of the FROZEN round-10 projection standard.

Checks every supported Java version x every architecture (21 x 3 = 63 real
exports) against the frozen geometry/count standard:

  * seed 52, AFK (0, *, 0), H=5 (AFK Y = baseY+6);
  * 273x273x6 region, placement (-136, baseY, -136);
  * stacked: 102 doors / 4374 portal blocks / 102 groups / usable 3160;
  * cut:     102 doors=groups / 1405 portal columns / zero fallback / usable 3846;
  * checker: 967 single portal columns / zero fallback / usable 3846;
  * desc keys for platform annulus, inner24, cross-section+8 apron,
    portalLength=15 (stacked/cut), obsidian/magma portal support and outer rim.

NBT format versions, DataVersions and legacy palettes are covered separately by
verify_projection_versions.py. Run after building slime_tests.
"""
from __future__ import annotations

import gzip
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from verify_projection_versions import VERSIONS, read_nbt  # noqa: E402
from verify_projection_geometry import is_slime_java  # noqa: E402

ROOT = HERE.parents[1]
EXE = ROOT / "build" / "slime_tests.exe"

EXPECTED = {
    "regular_stacked": ("102", "4374", "0", "0", "102", "3160", "66299"),
    "cut": ("102", "1405", "0", "0", "102", "3846", "59394"),
    "checker": ("0", "967", "0", "0", "967", "3846", "58956"),
}
TRAPS_SEED52 = 14  # greedy coverage sites for the 3846-cell seed52 platform
FIRST_TRAP_DV = 1976  # Java 1.14.4: both turtle egg (1.13+) and wither rose (1.14+)


def main() -> int:
    tmp = Path(tempfile.mkdtemp(prefix="slime_proj_standard_"))
    errors: list[str] = []
    checked = 0
    try:
        for label, dv, fv, sub, base_y in VERSIONS:
            for arch in ("regular_stacked", "cut", "checker"):
                out = tmp / f"{label}_{arch}.litematic"
                afk_y = -58 if base_y < 0 else 6
                cmd = [str(EXE), "--projection", label, arch, "z", str(afk_y),
                       "52", "0", "0", "minecraft:white_stained_glass", str(out)]
                proc = subprocess.run(cmd, capture_output=True, text=True,
                                      encoding="utf-8", errors="replace")
                if proc.returncode != 0 or not out.exists():
                    errors.append(f"{label}/{arch}: export failed: {proc.stdout}{proc.stderr}")
                    continue
                checked += 1
                _, root = read_nbt(gzip.decompress(out.read_bytes()))
                meta = root["Metadata"]
                desc = str(meta["Description"])
                reg = root["Regions"]["slime_farm"]
                size = (reg["Size"]["x"], reg["Size"]["y"], reg["Size"]["z"])
                W, H, D = size
                pal = [p["Name"] for p in reg["BlockStatePalette"]]
                longs = reg["BlockStates"]
                bits = 1
                while (1 << bits) < len(pal):
                    bits += 1

                def state_at(i: int):
                    bit = i * bits
                    wi = bit >> 6
                    sh = bit & 63
                    v = (longs[wi] >> sh) & ((1 << bits) - 1)
                    if sh + bits > 64:
                        v |= (longs[wi + 1] << (64 - sh)) & ((1 << bits) - 1)
                    return v

                def block_at(x: int, z: int, y: int):
                    return pal[state_at(y * W * D + z * W + x)]

                def g(key: str):
                    m = re.search(r"; " + key + r"=([^;]+)", desc)
                    return m.group(1) if m else None

                got = (g("doors"), g("portalBlocks"), g("fallbackPortals"),
                       g("fallbackBlocks"), g("portalGroups"),
                       g("usableSpawnBlocks"), str(meta.get("TotalBlocks")))
                traps_supported = dv >= FIRST_TRAP_DV
                traps = TRAPS_SEED52 if traps_supported else 0
                exp = list(EXPECTED[arch])
                # 1x1 column: netherrack replaces the centre fill block (+1
                # non-air, same count as the removed fill), plus rose + egg.
                exp[6] = str(int(exp[6]) + traps * 2)
                if got != tuple(exp):
                    errors.append(f"{label}/{arch}: stats {got} != {tuple(exp)} (traps={traps})")
                desc_ok = (
                    (f"piglinTrapSupport={'java1.14+' if traps_supported else 'requiresJava1.14+'};" in desc)
                    and f"piglinTraps={traps};" in desc
                )
                if not desc_ok:
                    errors.append(f"{label}/{arch}: piglin trap desc mismatch (traps={traps})")
                if traps_supported:
                    if (f"piglinTrapCovered=3846/3846;" not in desc or
                            "piglinTrapRoses=14;" not in desc or
                            "piglinTrapEggs=14;" not in desc or
                            "piglinTrapNetherrack=14;" not in desc or
                            "piglinTrapShape=1x1Column(netherrack@F,rose@F+1,egg@F+2);" not in desc or
                            "piglinTrapTerritory=nonSlimeChunksOnly;" not in desc):
                        errors.append(f"{label}/{arch}: piglin trap structure/coverage desc missing")
                    nether = pal.index("minecraft:netherrack") if "minecraft:netherrack" in pal else -1
                    rose = pal.index("minecraft:wither_rose") if "minecraft:wither_rose" in pal else -1
                    egg = pal.index("minecraft:turtle_egg") if "minecraft:turtle_egg" in pal else -1
                    if nether < 0 or rose < 0 or egg < 0:
                        errors.append(f"{label}/{arch}: trap palette incomplete (nether={nether}, rose={rose}, egg={egg})")
                    else:
                        n_nether = n_rose = n_egg = 0
                        n_nether_any = n_rose_any = n_egg_any = 0
                        sites = []
                        for z in range(D):
                            for x in range(W):
                                for y in range(H):
                                    sv = state_at(y * W * D + z * W + x)
                                    if sv == nether:
                                        n_nether_any += 1
                                        if y == 0:
                                            n_nether += 1
                                    if sv == rose:
                                        n_rose_any += 1
                                        if y == 1:
                                            n_rose += 1
                                    if sv == egg:
                                        n_egg_any += 1
                                        if y == 2:
                                            n_egg += 1
                                            sites.append((x, z))
                        if not (n_nether == n_rose == n_egg == traps):
                            errors.append(f"{label}/{arch}: trap layer counts nether={n_nether} rose={n_rose} egg={n_egg} != {traps}")
                        if not (n_nether_any == n_nether and n_rose_any == n_rose and n_egg_any == n_egg):
                            errors.append(f"{label}/{arch}: trap block outside F/F+1/F+2 layers")
                        for x, z in sites:
                            gx, gz = x - 136, z - 136
                            ok_site = (block_at(x, z, 0) == "minecraft:netherrack" and
                                       block_at(x, z, 1) == "minecraft:wither_rose" and
                                       block_at(x, z, 2) == "minecraft:turtle_egg" and
                                       all(block_at(x, z, yy) == "minecraft:air" for yy in (3, 4, 5)) and
                                       not is_slime_java(52, gx // 16, gz // 16))
                            if not ok_site:
                                errors.append(f"{label}/{arch}: bad trap column at local {(x, z)} (world {(gx, gz)})")
                                break
                        # Low-world versions (base Y=0): F=0, so the F-layer
                        # netherrack must occupy the min build height; no trap
                        # block may be negative. Modern: F=-64.
                        if base_y == 0 and traps and (n_nether == 0 or any(
                                block_at(x, z, 0) != "minecraft:netherrack" for x, z in sites)):
                            errors.append(f"{label}/{arch}: baseY=0 trap columns are not rooted at F=0")
                else:
                    if any(n in pal for n in ("minecraft:netherrack", "minecraft:wither_rose",
                                              "minecraft:turtle_egg")):
                        errors.append(f"{label}/{arch}: trap palette present on unsupported version")
                if size != (273, 6, 273):
                    errors.append(f"{label}/{arch}: size {size} != 273x6x273")
                want_afk_y = -58 if base_y < 0 else 6
                if f"afk=0,{want_afk_y},0;" not in desc:
                    errors.append(f"{label}/{arch}: AFK reference Y {want_afk_y} missing (baseY={base_y})")
                want_name = f"-136,{base_y},-136"
                if meta.get("Name") != want_name:
                    errors.append(f"{label}/{arch}: Name {meta.get('Name')!r} != {want_name!r}")
                for key in ("walkApronOuter=8(sphereCrossSection+8);",
                            "inner=24(usableOpen);",
                            "inner24=fillOrMagma(noAir);",
                            "platformMask=slimeChunks&24<r<=128(excludesInner24);",
                            "magmaSurround=platformRing;",
                            "portalSupport=obsidianOrMagma;",
                            "outerRim=fill(all);"):
                    if key not in desc:
                        errors.append(f"{label}/{arch}: missing desc key {key}")
                if arch in ("regular_stacked", "cut") and "portalLength=15;" not in desc:
                    errors.append(f"{label}/{arch}: missing portalLength=15")
        print(f"exports checked: {checked}/63; failures: {len(errors)}")
        for e in errors[:30]:
            print("[FAIL]", e)
        if errors:
            print("ALL-VERSION PROJECTION STANDARD AUDIT FAILED")
            return 1
        print("ALL-VERSION PROJECTION STANDARD AUDIT PASSED (21 versions x 3 architectures)")
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
