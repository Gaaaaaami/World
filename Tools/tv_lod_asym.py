"""Asymmetric window layouts that mirror the engine's current streaming settings.

The engine runs LOD0RadiusChunksXY = 8, LOD0RadiusChunksZ = 2, LODShellChunks = 2,
StreamingMaxLOD = 2. build_windows() reproduces those extents index-for-index, so if a
configuration like this one breaks in the simulator, the rule itself (VoxelLODUtil.h) is
missing something; if it stays watertight, the C++ transcription is what differs.
"""

import sys

import tv_lod3 as tv

CONFIGS = [
    # exactly what the engine is running
    ((8, 8, 2), 2, 2),
    # same shape, thin shell / deeper LOD
    ((8, 8, 2), 1, 2),
    ((8, 8, 2), 2, 3),
    ((8, 8, 2), 1, 3),
    # a flat region: the LOD0 window is only one chunk thick in Z
    ((8, 8, 1), 2, 2),
    ((8, 8, 0), 2, 2),
    # asymmetric in a single horizontal axis
    ((8, 2, 2), 2, 2),
    ((2, 8, 2), 2, 2),
    # small but still asymmetric, cheap enough to debug
    ((3, 3, 1), 2, 2),
    ((3, 1, 1), 2, 2),
    ((1, 1, 0), 2, 2),
    ((2, 2, 1), 2, 3),
]


def main():
    fails = []
    for radius, shell, max_lod in CONFIGS:
        windows = tv.build_windows(radius, max_lod, shell)
        ok, verts, tris, keys, _ = tv.run(
            f"radius={radius} shell={shell} maxlod={max_lod}", radius, shell, max_lod)
        if not ok:
            fails.append((radius, shell, max_lod, windows))

    print()
    print(f"ASYM SUITE: {len(CONFIGS) - len(fails)}/{len(CONFIGS)} watertight")
    for radius, shell, max_lod, windows in fails:
        print(f"  BROKEN: radius={radius} shell={shell} maxlod={max_lod} windows={windows}")
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
