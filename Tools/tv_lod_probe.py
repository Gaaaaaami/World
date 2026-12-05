"""Inspect ONE interface patch, side by side.

Engine detail dump (LOD0/LOD1 interface plane x = -51200, the LOD0 window's low bound):

    LOD1 chunk (-5,-4,0) tri 10000  (transition slab, vertices local to the chunk, L0 voxels)
        A = plane crossing  u=127  v-edge 21->22  (y=-38500, z=2109.4119)
        B = half-res edge crossing                (y=-38600, z=2099.4084, x pulled inward)
        C = plane crossing  u=128  v-edge 20->21  (y=-38400, z=2098.8235)
        -> the slab bridges A-C

    LOD0 chunk (-8,-7,0) tris 143/145  (fine regular boundary layer)
        A' = same A, C' = same C (bit-for-bit identical positions), plus
        D  = plane crossing on the U-edge u 127->128 at v=21 (y=-38411.1094, z=2100)
        -> the fine side subdivides A-D-C

So: same weights (both sides compute identical A and C), different triangulation of the same
plane patch.  This script reproduces that patch exactly (CH=1: one transition block against
one fine cell per 2x2 fine patch) and prints both sides for every sign pattern compatible with
A, C and D existing.
"""

import sys

import tv_lod3 as tv

tv.CH = 1
RADIUS = (0, 1, 1)
SHELL = 1
MAX_LOD = 1

# sign[row u][col v] constraints read off the engine dump:
#   A: crossing on the V-edge at u=1  between v=1 and v=2
#   C: crossing on the V-edge at u=2  between v=0 and v=1
#   D: crossing on the U-edge at v=1  between u=1 and u=2
CONSISTENT = [
    (1, 1, 2),   # (u, v0, v1) -> an edge crossing must exist along V at u between v0,v1
    (2, 0, 1),
]
CONSISTENT_U = [(1, 2, 1)]     # (u0, u1, v) -> a crossing must exist along U at v


def pattern_terrain(pattern):
    mag = [[1 + ((i * 3 + j * 7) % 4) for j in range(3)] for i in range(3)]

    def weight(p):
        x, y, z = p
        i = min(max(y + 2, 0), 2)
        j = min(max(z + 2, 0), 2)
        v = mag[i][j]
        return -v if (pattern >> (i * 3 + j)) & 1 else v

    return weight


def matches(pattern):
    s = [[(pattern >> (i * 3 + j)) & 1 for j in range(3)] for i in range(3)]
    for u, v0, v1 in CONSISTENT:
        if s[u][v0] == s[u][v1]:
            return False
    for u0, u1, v in CONSISTENT_U:
        if s[u0][v] == s[u1][v]:
            return False
    return True


def probe(pattern):
    weight = pattern_terrain(pattern)
    windows = tv.build_windows(RADIUS, MAX_LOD, SHELL)
    keys = tv.collect_keys(windows, MAX_LOD, None)
    loaded = set(keys)

    owners = []
    verts, tris_raw, stats = tv.mesh_all(keys, weight, owners=owners)

    fine, slab = [], []
    for ti, (a, b, c) in enumerate(tris_raw):
        P, Q, R = verts[a], verts[b], verts[c]
        if P == Q or Q == R or P == R:
            continue                      # zero-area, dropped by dedupe
        if not (P[0] == 0 and Q[0] == 0 and R[0] == 0):
            continue                      # not a triangle lying in the interface plane
        key = owners[ti]
        (fine if key[3] == 0 else slab).append((key, (P, Q, R)))
    return verts, tris_raw, fine, slab, keys, loaded


def main():
    shown = 0
    for pattern in range(512):
        if not matches(pattern):
            continue
        shown += 1
        verts, tris, fine, slab, keys, loaded = probe(pattern)
        s = [[(pattern >> (i * 3 + j)) & 1 for j in range(3)] for i in range(3)]

        pe = {}
        for a, b, c in tris:
            for p, q in ((a, b), (b, c), (c, a)):
                P, Q = verts[p], verts[q]
                if P[0] != 0 or Q[0] != 0 or P == Q:
                    continue
                k = (P, Q) if P < Q else (Q, P)
                pe[k] = pe.get(k, 0) + 1
        lonely = sorted(e for e, n in pe.items() if n == 1)

        print(f"pattern={pattern:3d} grid(row=u=y, col=v=z)={s}")
        print(f"  fine plane tris={len(fine)}  slab plane tris={len(slab)}  lonely plane edges={len(lonely)}")
        for tag, group in (("fine", fine), ("slab", slab)):
            for key, tri in group:
                print(f"    {tag} chunk={key}: " + " ".join(f"{p}" for p in tri))
        for e in lonely:
            print(f"    LONELY {e[0]} - {e[1]}")
        if lonely:
            print("    -> MISMATCH")
        print()
    print(f"patterns matching the engine dump: {shown}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
