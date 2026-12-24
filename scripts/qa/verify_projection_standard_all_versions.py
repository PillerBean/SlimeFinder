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

                def g(key: str):
                    m = re.search(r"; " + key + r"=([^;]+)", desc)
                    return m.group(1) if m else None

                got = (g("doors"), g("portalBlocks"), g("fallbackPortals"),
                       g("fallbackBlocks"), g("portalGroups"),
                       g("usableSpawnBlocks"), str(meta.get("TotalBlocks")))
                traps_supported = dv >= FIRST_TRAP_DV
                traps = TRAPS_SEED52 if traps_supported else 0
                exp = list(EXPECTED[arch])
                exp[6] = str(int(exp[6]) + traps * 9)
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
                            "piglinTrapRoses=112;" not in desc or
                            "piglinTrapEggs=14;" not in desc or
                            "piglinTrapShape=3x3(roseRing@F+1,egg@F+2);" not in desc or
                            "piglinTrapTerritory=nonSlimeChunksOnly;" not in desc):
                        errors.append(f"{label}/{arch}: piglin trap structure/coverage desc missing")
                if size != (273, 6, 273):
                    errors.append(f"{label}/{arch}: size {size} != 273x6x273")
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
