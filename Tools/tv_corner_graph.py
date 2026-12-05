"""Analyse the Transvoxel tables straight out of the engine header.

Questions answered:
  * transitionVertexData low byte = the two corner indices of the edge the vertex lies on.
    Collecting those pairs over all 512 cases gives the adjacency graph of the 13 corners.
  * transitionCornerData = corner reuse data (Figure 4.18): which table corners coincide.
"""
import itertools
import re
from collections import Counter

SRC = r"D:/Work/World/Plugins/VoxelTerrain/Source/ThirdParty/Transvoxel/Transvoxel.h"


def rows_of(name, limit=None):
    text = open(SRC, "r", encoding="utf-8-sig").read()
    i = text.index(name)
    i = text.index("{", i)
    end = text.index("};", i)
    body = text[i:end + 1]
    return re.findall(r"\{(.*?)\}", body, re.S)


rows = rows_of("transitionVertexData")
print("transitionVertexData rows:", len(rows))

edges = Counter()
maxcorner = 0
for r in rows:
    for tok in re.findall(r"0x[0-9A-Fa-f]+", r):
        v = int(tok, 16)
        a = (v >> 4) & 0xF
        b = v & 0xF
        maxcorner = max(maxcorner, a, b)
        edges[(min(a, b), max(a, b))] += 1
print("max corner index used:", maxcorner)

# adjacency graph of the transition cell corners
adj = {i: set() for i in range(13)}
for (a, b), n in edges.items():
    adj[a].add(b)
    adj[b].add(a)
print("\nadjacency of each table corner (13 corners):")
for i in range(13):
    print("  %2d: %-28s degree %d" % (i, sorted(adj[i]), len(adj[i])))

print("\nall corner pairs seen:", sorted(edges))

corner = [int(t, 16) for t in re.findall(r"0x[0-9A-Fa-f]+", rows_of("transitionCornerData")[0])]
print("\ntransitionCornerData:", [hex(c) for c in corner])

# Figure 4.18 corner reuse: pairs of coincident corners (low nibble == coarse side index).
pairs = []
for i, c in enumerate(corner):
    hi = (c >> 4) & 0xF
    lo = c & 0xF
    pairs.append((i, hi, lo))
print("corner -> (hi nibble, lo nibble):")
for p in pairs:
    print("  corner %2d: hi=%d lo=%d" % p)

print("\nlo-nibble groups:")
g = Counter(p[2] for p in pairs)
for k in sorted(g):
    print("  group %s: %s" % (k, [p[0] for p in pairs if p[2] == k]))
print("\nhi-nibble groups:")
g = Counter(p[1] for p in pairs)
for k in sorted(g):
    print("  group %s: %s" % (k, [p[0] for p in pairs if p[1] == k]))
