import re
from collections import defaultdict

PATH = r"D:\Work\World\Plugins\VoxelTerrain\Source\ThirdParty\Transvoxel\Transvoxel.h"
src = open(PATH, "r", encoding="utf-8-sig").read()


def grab(name):
    i = src.index(name)
    j = src.index("{", i)
    depth = 0
    k = j
    while True:
        c = src[k]
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                break
        k += 1
    return src[j + 1:k]


tv_body = grab("transitionVertexData[512][12]")
tv = []
for line in tv_body.split("\n"):
    s = line.strip()
    if s:
        row = [int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]{4})", s)]
        tv.append([((e >> 4) & 0xF, e & 0xF) for e in row])

tc = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", grab("transitionCellClass[512]"))]
td = re.findall(r"\{0x([0-9A-Fa-f]{2}),\s*\{([^}]*)\}\}", grab("transitionCellData[56]"))

EDGES = sorted({(min(a, b), max(a, b)) for row in tv for e in row for a, b in [e]})
EIDX = {e: i for i, e in enumerate(EDGES)}

# Hypothesis H: corner sign mapping
sign = {0: 0, 1: 1, 2: 2, 3: 7, 4: 8, 5: 3, 6: 6, 7: 5, 8: 4, 9: 0, 10: 2, 11: 6, 12: 4}
# meaning: sign of corner c == bit sign[corner] of case index

bad = 0
for case in range(512):
    bits = [(case >> b) & 1 for b in range(9)]
    pred = set()
    for (a, b) in EDGES:
        if bits[sign[a]] != bits[sign[b]]:
            pred.add((a, b))
    actual = {(min(a, b), max(a, b)) for a, b in tv[case]}
    if pred != actual:
        bad += 1
        if bad < 5:
            print("case %d mismatch: extra=%s missing=%s" % (case, sorted(pred - actual), sorted(actual - pred)))
print("mismatches under hypothesis H:", bad, "/512")

# Now: for the 12 edges among corners 0..8, is the vertex count per edge always <= 1 across all cases?
for (a, b) in EDGES:
    counts = defaultdict(int)
    for case in range(512):
        n = sum(1 for (x, y) in tv[case] if (min(x, y), max(x, y)) == (a, b))
        counts[n] += 1
    print("edge %-7s occurrences-per-case %s" % ((a, b), dict(counts)))

# Check that vertex count per case equals the table's declared vertex count for its class
cellrows = [(int(g, 16) >> 4, int(g, 16) & 0xF, [int(x) for x in tri.split(",") if x.strip()]) for g, tri in td]
bad2 = []
for case in range(512):
    cls = tc[case] & 0x7F
    nv, nt, _ = cellrows[cls]
    if nv != len(tv[case]):
        bad2.append((case, cls, nv, len(tv[case])))
print("cases whose vertex count != class vertex count:", len(bad2), bad2[:10])

# Check vertex index usage: every index 0..nv-1 used in the triangulation
for cls, (nv, nt, tri) in enumerate(cellrows):
    used = set(tri)
    if used != set(range(nv)):
        print("class", cls, "verts", nv, "tris", nt, "unused/extra", sorted(set(range(nv)) - used), sorted(used - set(range(nv))))
