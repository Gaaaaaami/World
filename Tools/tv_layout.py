"""Brute-force search for the transition-cell corner layout used by
transitionVertexData / transitionCellClass in Transvoxel.h.

Facts already verified (tv_verify.py):
  * the 16 distinct edges form a 3x3 grid graph on corners 0..8 plus a 4-cycle on 9..12
  * an exhaustive consistent "corner -> case bit" assignment exists:
        corner : bit   0 1 2 3 4 5 6 7 8 | 9 10 11 12
        bit    : 0 1 2 7 8 3 6 5 4 | 0  2  6  4
    i.e. the 9 independent samples are the 3x3 high-res grid and corners 9..12
    reuse the values of the four grid corners 0,2,6,8.

This script searches the possible 3D embeddings of that 13-corner arrangement.
"""
import re, itertools

PATH = r"D:\Work\World\Plugins\VoxelTerrain\Source\ThirdParty\Transvoxel\Transvoxel.h"
src = open(PATH, "r", encoding="utf-8-sig").read()


def grab(name):
    i = src.index(name); j = src.index("{", i); d = 0; k = j
    while True:
        c = src[k]
        if c == "{": d += 1
        elif c == "}":
            d -= 1
            if d == 0: break
        k += 1
    return src[j + 1:k]


tv_raw = []
for line in grab("transitionVertexData[512][12]").split("\n"):
    s = line.strip()
    if s:
        tv_raw.append([int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]{4})", s)])
tv = [[((e >> 4) & 0xF, e & 0xF) for e in row] for row in tv_raw]
tc = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", grab("transitionCellClass[512]"))]

EDGES = sorted({(min(a, b), max(a, b)) for row in tv for a, b in row})
GRID = [(0,1),(0,3),(1,2),(1,4),(2,5),(3,4),(3,6),(4,5),(4,7),(5,8),(6,7),(7,8)]
SQR = [(9,10),(9,11),(10,12),(11,12)]
SHARE = {9: 0, 10: 2, 11: 6, 12: 8}          # coarse corner -> fine corner it reads
BIT = {0:0,1:1,2:2,3:7,4:8,5:3,6:6,7:5,8:4,9:0,10:2,11:6,12:4}

print("edges:", EDGES)

# ---------------------------------------------------------------------------
# 1. Every lattice embedding of the 3x3 grid graph on a unit cubic lattice.
#    Constraint used: the boundary plane is x = 0, the coarse chunk lies at
#    x > 0, the fine chunk at x < 0.  A 3x3 grid of fine samples on the
#    boundary plane is the natural candidate; allow bent embeddings too.
# ---------------------------------------------------------------------------
DIRS = [(1,0,0),(-1,0,0),(0,1,0),(0,-1,0),(0,0,1),(0,0,-1)]

def embed_grid():
    out = []
    seen = set()
    # grid node -> lattice point, built by walking the graph with unit steps
    # neighbours in the grid graph:
    nbr = {0:[1,3], 1:[0,2,4], 2:[1,5], 3:[0,4,6], 4:[1,3,5,7], 5:[2,4,8],
           6:[3,7], 7:[4,6,8], 8:[5,7]}
    def place(u, p, used, pos):
        if len(pos) == 9:
            key = tuple(pos[i] for i in range(9))
            if key not in seen:
                seen.add(key); out.append(dict(pos))
            return
        for v in nbr[u]:
            if v in used: continue
            for dx, dy, dz in DIRS:
                q = (p[0]+dx, p[1]+dy, p[2]+dz)
                if q in used.values(): continue
                if q[1] not in (-1,0,1) or q[2] not in (-1,0,1): continue  # keep it compact
                pos[v] = q; used[v] = q
                place(v, q, used, pos)
                del pos[v]; del used[v]
    place(0, (0,0,0), {0:(0,0,0)}, {0:(0,0,0)})
    return out

grids = embed_grid()
print("grid embeddings:", len(grids))

def classify(g):
    xs = sorted({g[i][0] for i in range(9)})
    return xs

from collections import Counter
print(Counter(tuple(classify(g)) for g in grids).most_common(8))

# ---------------------------------------------------------------------------
# 2. For each grid embedding, find positions of corners 9..12 that
#    (a) are lattice points reachable by unit steps along the 4 square edges,
#    (b) sit strictly on the coarse side (x > 0) or coincide with the grid,
#    (c) keep every square edge at distance 2 (coarse spacing) or 1.
# ---------------------------------------------------------------------------
def square_positions(g):
    res = []
    allpts = {(x,y,z) for x in (-1,0,1,2,3) for y in (-2,-1,0,1,2) for z in (-2,-1,0,1,2)}
    for p9 in allpts:
        # 9-10 and 9-11 are the two edges out of 9; 12 is the opposite corner
        for d1 in DIRS:
            p10 = (p9[0]+d1[0], p9[1]+d1[1], p9[2]+d1[2])
            for d2 in DIRS:
                if abs(d1[0]*d2[0]+d1[1]*d2[1]+d1[2]*d2[2]) == 1: continue
                p11 = (p9[0]+d2[0], p9[1]+d2[1], p9[2]+d2[2])
                p12 = (p10[0]+d2[0], p10[1]+d2[1], p10[2]+d2[2])
                cand = {9:p9, 10:p10, 11:p11, 12:p12}
                if len(set(cand.values())) < 4: continue
                # pairing must be geometrically sensible: each coarse corner is
                # the coarse-resolution sample of the same column as its fine corner
                ok = True
                for c, f in SHARE.items():
                    fp = g[f]; cp = cand[c]
                    # same column in yz (the boundary plane axes), different or equal x
                    if (cp[1], cp[2]) != (fp[1], fp[2]): ok = False; break
                    if cp[0] < fp[0]: ok = False; break
                if ok:
                    res.append(cand)
    return res

total = 0
samples = []
for g in grids:
    sq = square_positions(g)
    total += len(sq)
    if sq:
        samples.append((g, sq[:2]))
print("total square placements:", total)
