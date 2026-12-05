"""Fit the engine's transitionCornerData bytes to a 13-point geometry.

transitionCornerData is Lengyel's "corner reuse data" (Figure 4.18).  The natural reading is
a per-axis bitmask over the three axes of a 2x2x2 block of fine cells: a lattice point
(a, b, c), a,b,c in {0,1,2}, touches the fine cells  (a-1 or a) x (b-1 or b) x (c-1 or c),
and a bitmask bit i = 1 means axis i touches BOTH cells along that axis (coordinate 1).
We brute-force the axis permutation, the sign of each axis and the point order, and require
the fitted points to reproduce the corner adjacency graph implied by transitionVertexData.
"""
import itertools
import re
from collections import Counter

SRC = r"D:/Work/World/Plugins/VoxelTerrain/Source/ThirdParty/Transvoxel/Transvoxel.h"


def raw(name):
    text = open(SRC, "r", encoding="utf-8-sig").read()
    i = text.index(name)
    i = text.index("{", i)
    end = text.index("};", i)
    return text[i + 1:end]


corner_bytes = [int(t, 16) for t in re.findall(r"0x[0-9A-Fa-f]+", raw("transitionCornerData"))]

edges = set()
for tok in re.findall(r"0x[0-9A-Fa-f]+", raw("transitionVertexData")):
    v = int(tok, 16)
    a = (v >> 4) & 0xF
    b = v & 0xF
    edges.add((min(a, b), max(a, b)))

print("corner bytes:", [hex(c) for c in corner_bytes])
print("table edges (%d):" % len(edges), sorted(edges))


def axis_mask(v):
    """bitmask of fine cells touched along one axis for a 2x2x2 block: coord 0 -> {0}."""
    if v == 0:
        return 0b01
    if v == 1:
        return 0b11
    return 0b10


def full_mask(p):
    return axis_mask(p[0]) | (axis_mask(p[1]) << 2) | (axis_mask(p[2]) << 4)


def dist(p, q):
    return sum((p[i] - q[i]) ** 2 for i in range(3))


def fit(points, allow_diag):
    """points[i] = 3d coordinate of table corner i; check it explains the edge set."""
    want = set()
    for a, b in edges:
        d = dist(points[a], points[b])
        if d != 1 and not (allow_diag and d in (1, 4)):
            return False
        want.add((min(a, b), max(a, b)))
    return want == edges


solutions = []
for perm in itertools.permutations(range(13)):
    for axes in itertools.permutations(range(3)):
        for signs in itertools.product((0, 2), repeat=3):
            pts = []
            ok = True
            for k in range(13):
                b = corner_bytes[perm[k]]
                p = [0, 0, 0]
                for i in range(3):
                    m = (b >> (2 * i)) & 0x3
                    if m == 1:
                        p[axes[i]] = 0
                    elif m == 2:
                        p[axes[i]] = 2
                    elif m == 3:
                        p[axes[i]] = 1
                    else:
                        ok = False
                        break
                if not ok:
                    break
                pts.append(tuple(p))
            if not ok:
                continue
            if len(set(pts)) != 13:
                continue
            for allow_diag in (False, True):
                if fit(pts, allow_diag):
                    solutions.append((perm, axes, pts, allow_diag))
        if solutions:
            break
    if solutions:
        break

if not solutions:
    print("\nno fit with a pure 2-bit-per-axis bitmask; trying split-byte encodings")
    # hi nibble = 3 bits (axis bitmask) + spare, lo nibble = depth code
    for axes in itertools.permutations(range(3)):
        for depthmap in itertools.permutations(sorted(set(c & 0xF for c in corner_bytes))):
            depths = dict(zip(sorted(set(c & 0xF for c in corner_bytes)), depthmap))
            pts = []
            for k in range(13):
                b = corner_bytes[k]
                h = (b >> 4) & 0xF
                p = [0, 0, 0]
                for i in range(3):
                    p[axes[i]] = 0 if (h & (1 << i)) else 2
                # depth axis handled separately below
                pts.append(tuple(p))
            if len(set(pts)) == 13:
                print("hi nibble alone gives 13 distinct points:", pts[:4], "...")
                break
else:
    perm, axes, pts, diag = solutions[0]
    print("\nFIT (order permutation found):", perm)
    print("axis mapping:", axes, "allow diagonal edges:", diag)
    for k in range(13):
        print("  table corner %2d -> %s" % (k, pts[k]))
