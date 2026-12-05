"""Validation suite for tv_lod3.py (the multi-LOD Transvoxel reference simulator)."""
import itertools
import tv_lod3 as L

CONFIGS = [
    ((2, 2, 2), 1, 1),
    ((2, 2, 2), 1, 2),
    ((2, 2, 2), 1, 0),
    ((3, 3, 1), 1, 1),
    ((1, 3, 1), 1, 1),
    ((4, 2, 0), 1, 1),
    ((2, 2, 2), 2, 1),
    ((2, 2, 2), 2, 2),
    ((5, 5, 5), 2, 1),
    ((1, 1, 1), 2, 1),
    ((3, 3, 3), 3, 1),
    ((6, 2, 2), 3, 2),
    ((0, 0, 0), 2, 1),
    ((2, 5, 1), 2, 1),
]

WIDTHS = {"half cell": True, "cell-1": False}

def main():
    total = fails = 0
    for name, half in WIDTHS.items():
        L.TRANSITION_WIDTH_HALF = half
        for radius, shell, maxlod in CONFIGS:
            windows = L.build_windows(radius, maxlod, shell)
            weight = L.make_terrain()
            keys = L.collect_keys(windows, maxlod, None)
            verts, tris, stats = L.mesh_all(keys, weight)
            tris = L.dedupe(verts, tris)
            outer = [(windows[maxlod][a][0] * L.CH * (1 << maxlod),
                      windows[maxlod][a][1] * L.CH * (1 << maxlod)) for a in range(3)]
            bad, plain = L.check(verts, tris, outer)
            ntrans = sum(stats[("trans", l)] for l in range(maxlod + 1))
            total += 1
            tag = "ok  " if not bad and not plain else "FAIL"
            if bad or plain:
                fails += 1
            print(f"{tag} width={name:<9} radius={radius} shell={shell} maxlod={maxlod} "
                  f"chunks={len(keys)} tris={len(tris)} transtris={ntrans} "
                  f"bad={len(bad)} winding={len(plain)}")
    print(f"\n{total - fails}/{total} configurations watertight")

if __name__ == "__main__":
    main()
