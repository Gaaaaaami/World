import re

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

EDGES = sorted({(min(a, b), max(a, b)) for row in tv for (a, b) in row})
EIDX = {e: i for i, e in enumerate(EDGES)}
print("num corners:", max(max(a, b) for a, b in EDGES) + 1)
print("edges:", EDGES)

# 1) is the edge set of every case a cut of the graph?
import itertools
N = 13
adjmask = [0] * N
for a, b in EDGES:
    adjmask[a] |= 1 << b
    adjmask[b] |= 1 << a

def is_cut(mask):
    # mask: bitmask over edges; a cut iff every cycle has even parity.
    # Equivalently: there exists a vertex labeling producing mask.
    # Solve by BFS over the (connected) graph: choose label of root = 0, propagate.
    labels = [-1] * N
    labels[0] = 0
    stack = [0]
    while stack:
        u = stack.pop()
        for v in range(N):
            if not (adjmask[u] >> v) & 1:
                continue
            e = (min(u, v), max(u, v))
            bit = (mask >> EIDX[e]) & 1
            want = labels[u] ^ bit
            if labels[v] == -1:
                labels[v] = want
                stack.append(v)
            elif labels[v] != want:
                return None
    return labels

bad = []
labels_of_case = {}
for case in range(512):
    mask = 0
    for (a, b) in tv[case]:
        mask |= 1 << EIDX[(min(a, b), max(a, b))]
    lab = is_cut(mask)
    if lab is None:
        bad.append(case)
    else:
        labels_of_case[case] = lab
print("cases whose edge-set is not a cut:", len(bad), bad[:20])

# 2) relate corner labels to case bits
if not bad:
    from collections import defaultdict
    rel = defaultdict(list)
    ok = True
    for case in range(512):
        lab = labels_of_case[case]
        bits = [(case >> i) & 1 for i in range(9)]
        for c in range(N):
            rel[c].append((bits, lab[c]))
    # try to find, for each corner, an affine function bits XOR const, or a bit index
    for c in range(N):
        cands = []
        for b in range(9):
            if all(lab == bits[b] for bits, lab in rel[c]):
                cands.append(("bit%d" % b, "direct"))
            if all(lab == 1 - bits[b] for bits, lab in rel[c]):
                cands.append(("bit%d" % b, "inverted"))
        if not cands:
            # try pair XOR
            for b1 in range(9):
                for b2 in range(b1 + 1, 9):
                    if all(lab == (bits[b1] ^ bits[b2]) for bits, lab in rel[c]):
                        cands.append(("bit%d^bit%d" % (b1, b2), "xor"))
                    if all(lab == 1 - (bits[b1] ^ bits[b2]) for bits, lab in rel[c]):
                        cands.append(("bit%d^bit%d" % (b1, b2), "xor-inverted"))
        print("corner %2d -> %s" % (c, cands))
