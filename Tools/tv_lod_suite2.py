"""Harder checks: transition width extremes, deeper LOD chains, tangent isosurface."""
import tv_lod3 as L

def tangent_terrain():
    """Isosurface exactly parallel to (and straddling) the LOD1/LOD0 interface planes."""
    def feats():
        yield lambda x, y, z: z - 16.0     # plane exactly on the LOD1 chunk boundary plane
        yield lambda x, y, z: (x - 16.0)   # plane through a coarse corner, tangent
        yield lambda x, y, z: ((x - 40.0) ** 2 + (y - 24.0) ** 2 + (z - 24.0) ** 2) - 64.0
    return lambda p: 4 * min(f(*p) for f in feats()) + 1

def main():
    total = fails = 0
    cases = []
    for width_mode in ("half", "cell-1", "zero"):
        L.TRANSITION_WIDTH_HALF = width_mode != "zero"
        if width_mode == "zero":
            L.transition_width = lambda lod: 0
        else:
            L.transition_width = lambda lod: (1 << lod) // 2 if L.TRANSITION_WIDTH_HALF else (1 << lod) - 1
        for radius, shell, maxlod in [((2,2,2),1,1), ((2,2,2),2,2), ((3,3,3),2,3), ((4,2,0),1,1), ((5,5,5),1,2)]:
            for label, weight in (("terrain", L.make_terrain()), ("tangent", tangent_terrain())):
                windows = L.build_windows(radius, maxlod, shell)
                keys = L.collect_keys(windows, maxlod, None)
                verts, tris, stats = L.mesh_all(keys, weight)
                tris = L.dedupe(verts, tris)
                outer = [(windows[maxlod][a][0] * L.CH * (1 << maxlod),
                          windows[maxlod][a][1] * L.CH * (1 << maxlod)) for a in range(3)]
                bad, plain = L.check(verts, tris, outer)
                total += 1
                ok = not bad and not plain
                if not ok:
                    fails += 1
                print(f"{'ok  ' if ok else 'FAIL'} width={width_mode:<7} {label:<7} radius={radius} "
                      f"shell={shell} maxlod={maxlod} chunks={len(keys)} tris={len(tris)} "
                      f"bad={len(bad)} winding={len(plain)}")
    print(f"\n{total - fails}/{total} watertight")

if __name__ == "__main__":
    main()
