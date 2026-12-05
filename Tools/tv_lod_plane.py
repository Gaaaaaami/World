"""Exhaustive test of ONE LOD interface plane.

The engine's remaining cracks all sit on the outer bound of a LOD window, e.g.

    edge (-51200, -38500, 2109.4119) - (-51200, -38400, 2098.8235): used 1 time
        LOD0 chunk (-8,-7,0) tri 145/143  subdivides the span with (-51200, -38411.1094, 2100)
        LOD1 chunk (-5,-4,0) tri 10000    bridges it directly

so the coarse side's transition slab and the fine side's regular cells triangulate the same
plane patch differently.  This script decides whether that is a rule gap (Python breaks too)
or a C++ transcription bug (Python stays clean): it enumerates ALL 2^9 sign patterns of the
3x3 fine sample grid of one interface plane and meshes the seam for each.

Layout (CH patched to 1 so a chunk is one cell, i.e. one transition block):
  LOD0 window  x [0,2)  y [-2,2)  z [-2,2)   -> the plane x = 0 is the window's low bound
  LOD1 window  x [-2,2) y [-2,2)  z [-2,2)   -> chunk -1 keeps its volume, its +X face is
                                               transitioned (its 4 fine neighbours are loaded)
which is exactly the situation the engine has at X = -51200.

The field is constant along the plane normal, so the seam is a pure 2-D problem and each of
the 512 sign patterns is realised exactly.
"""

import sys

import tv_lod3 as tv

tv.CH = 1        # one cell per chunk == one transition block on the interface plane

RADIUS = (0, 1, 1)
SHELL = 1
MAX_LOD = 1


def pattern_terrain(pattern):
    """Field constant along X whose signs on the plane x=0 are the 3x3 `pattern`."""
    mag = [[1 + ((i * 3 + j * 7) % 4) for j in range(3)] for i in range(3)]

    def weight(p):
        x, y, z = p
        i = min(max(y + 2, 0), 2)     # pattern row, plane spans y = -2..0
        j = min(max(z + 2, 0), 2)     # pattern column, plane spans z = -2..0
        v = mag[i][j]
        return -v if (pattern >> (i * 3 + j)) & 1 else v

    return weight


def probe(pattern):
    tv.make_terrain = lambda: pattern_terrain(pattern)
    windows = tv.build_windows(RADIUS, MAX_LOD, SHELL)
    keys = tv.collect_keys(windows, MAX_LOD, None)
    verts, tris, stats = tv.mesh_all(keys, tv.make_terrain())

    # Only the interface plane matters: keep edges that lie on x = 0.
    trans = 0
    for k in keys:
        if k[3]:
            trans += bin(tv.transition_mask(k, set(keys))).count("1")

    nraw = len(tris)
    tris = tv.dedupe(verts, tris)
    outer = [(windows[MAX_LOD][a][0] * tv.CH * (1 << MAX_LOD),
              windows[MAX_LOD][a][1] * tv.CH * (1 << MAX_LOD)) for a in range(3)]
    bad, plain_bad = tv.check(verts, tris, outer)

    # Report the plane patch itself, so a mismatch is visible even if the manifold test
    # happens to hide it inside an outer-boundary skip.
    plane_edges = {}
    for a, b, c in tris:
        for p, q in ((a, b), (b, c), (c, a)):
            P, Q = verts[p], verts[q]
            if P[0] != 0 or Q[0] != 0 or P == Q:
                continue
            key = (P, Q) if P < Q else (Q, P)
            plane_edges[key] = plane_edges.get(key, 0) + 1
    lonely = [e for e, n in plane_edges.items() if n == 1]
    return bad, plain_bad, lonely, stats, trans, nraw - len(tris)


def main():
    broken = []
    for pattern in range(512):
        bad, plain_bad, lonely, stats, trans, dropped = probe(pattern)
        if bad or plain_bad or lonely:
            broken.append((pattern, bad, plain_bad, lonely, stats, trans))

    print(f"CH={tv.CH} radius={RADIUS} shell={SHELL} maxlod={MAX_LOD}")
    print(f"PLANE SUITE: {512 - len(broken)}/512 watertight")
    for pattern, bad, plain_bad, lonely, stats, trans in broken[:12]:
        bits = format(pattern, "09b")
        grid = [[int(bits[i * 3 + j]) for j in range(3)] for i in range(3)]
        print(f"  BROKEN pattern={pattern} bits={bits} grid(row y, col z)={grid}")
        print(f"    tris={dict((k, v) for k, v in stats.items() if isinstance(k, int))}"
              f" transition_faces={trans}")
        print(f"    manifold={len(bad)} winding={len(plain_bad)} lonely_plane_edges={len(lonely)}")
        for item in (bad or plain_bad or lonely)[:3]:
            print("      ", item)
    return 0 if not broken else 1


if __name__ == "__main__":
    sys.exit(main())
