"""Full-extent terrain for the engine's window layout.

tv_lod3.make_terrain() only covers the centre of a small layout, so with the engine's
asymmetric windows (LOD0 radius 8x8x2, shell 2, max LOD 2) the coarse shells contain no
surface at all: `transition tris = 0` means the coarse-to-coarse interfaces were never
actually tested.  That is exactly where the engine reports its remaining cracks.

This driver swaps in a terrain that fills the whole loaded region (a staircase heightfield
plus a tiled sphere lattice), so every chunk at every LOD contains surface and every
interface plane - including the outer bounds of each LOD window - is meshed on both sides.
"""

import sys
import time

import tv_lod3 as tv


def open_terrain():
    """Integer field over LOD0 voxel coordinates that covers the entire loaded region.

    Never zero: every sample is 4 * integer + 1, so an isosurface never runs through a
    lattice corner or along a whole lattice edge (same trick as the engine's generator).
    """
    cache = {}

    def height(x, y):
        # Bounded staircase: keeps the surface inside the thin LOD0 window in Z while
        # still varying on both horizontal axes.
        return 6 + ((x * x + y * y) // 400) % 9 + ((x // 9) + (y // 13)) % 4

    def weight(p):
        x, y, z = p
        w = cache.get(p)
        if w is not None:
            return w
        # Tiled blobs: one per 48-voxel column, radius varies per tile so some blobs cross
        # chunk borders and some cross LOD interface planes.
        i, j = (x // 48, y // 48)
        cx, cy = 48 * i + 24, 48 * j + 24
        r = 10 + (i * 7 + j * 13) % 12
        d_blob = (x - cx) ** 2 + (y - cy) ** 2 - r * r
        d_height = (z - height(x, y)) * 6
        w = 4 * min(d_blob, d_height) + 1
        cache[p] = w
        return w

    return weight


CONFIGS = [
    # cheap ones first - same shape as the engine, scaled down
    ((3, 3, 1), 2, 2),
    ((4, 4, 1), 2, 2),
    ((5, 5, 1), 2, 2),
    # single-axis asymmetry
    ((4, 1, 1), 2, 2),
    ((1, 4, 1), 2, 2),
    ((2, 2, 0), 2, 2),
    # the exact engine shape
    ((8, 8, 2), 2, 2),
]


def main():
    argv = sys.argv[1:]
    cfgs = CONFIGS
    if argv:
        cfgs = [eval(a) for a in argv]
    fails = []
    for radius, shell, max_lod in cfgs:
        t0 = time.time()
        ok, verts, tris, keys, windows = tv.run(
            f"OPEN radius={radius} shell={shell} maxlod={max_lod}", radius, shell, max_lod)
        print(f"  time={time.time() - t0:.1f}s")
        if not ok:
            fails.append((radius, shell, max_lod))
    print()
    print(f"OPEN SUITE: {len(cfgs) - len(fails)}/{len(cfgs)} watertight")
    for c in fails:
        print(f"  BROKEN: radius={c[0]} shell={c[1]} maxlod={c[2]}")
    return 0 if not fails else 1


if __name__ == "__main__":
    tv.make_terrain = open_terrain
    sys.exit(main())
