# Vendored cubiomes (SlimeFinder 3.14.1)

This directory is based on the MIT-licensed **xpple/cubiomes** fork because the
upstream `Cubitect/cubiomes` master no longer covers Minecraft versions after
1.21.4.

- Source: https://github.com/xpple/cubiomes
- Pinned commit: `d7321b4892b59efb08a704c233a8e34c44207bc9` (2026-12-03)
- License: MIT, see `LICENSE` (original copyright Cubitect; fork maintains MIT)
- Local patches:
  - `rng.h`: replaced `__builtin_popcountll` with a portable helper so MSVC can
    compile the fork's RNG acceleration header.
  - Only the biome-generation subset is built: biomes, biomenoise, generator,
    layers, noise, util, xrms and the btree tables. Carver/finders/loot/features
    from the fork are not pulled into SlimeFinder's CMake target.
- Supports Minecraft Java 1.0 … 26.4 (`MC_26_4`, including the 26.4.1 hotfix;
  both share the same biome algorithm and are exposed as one app version class
  `26.4`).
- Bedrock biome generation is a separate vendored library
  (`third_party/cubiomes-bedrock`, FragrantResult186/cubiomes-bedrock).
