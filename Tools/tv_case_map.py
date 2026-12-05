"""Validate the transition case index <-> corner mapping used by TransvoxelTransition.cpp.

For every one of the 512 cases: build the 13 corner signs from the 9-bit case index using the
shipped mapping (grid corner -> case bit, coarse corner inherits the grid corner it sits on),
derive which of the 16 transition-cell edges are crossed, and compare with the edge list that
transitionVertexData gives for that case.  A mismatch would mean the corner numbering, the
case bit order or the coarse-corner inheritance is wrong, i.e. the surface would tear.
"""
from collections import Counter

from tv_tables import load

T = load()

GRID_BIT = [0, 1, 2, 7, 8, 3, 6, 5, 4]      # grid corner (row*3+col) -> case bit
COARSE_SRC = [0, 2, 6, 8]                   # table corner 9..12 -> grid corner it inherits
EDGES = [(0, 1), (0, 3), (1, 2), (1, 4), (2, 5), (3, 4), (3, 6), (4, 5), (4, 7), (5, 8),
         (6, 7), (7, 8), (9, 10), (9, 11), (10, 12), (11, 12)]


def crossed_edges(case, grid_bit, coarse_src):
    sign = [bool(case & (1 << grid_bit[k])) for k in range(9)]
    sign += [sign[coarse_src[m]] for m in range(4)]
    return [e for e in EDGES if sign[e[0]] != sign[e[1]]]


def table_edges(case):
    out = []
    for e in T["trans_vertex"][case]:
        if e == 0:
            break
        out.append(((e >> 4) & 0xF, e & 0xF))
    return out


bad = 0
flip_bad = 0
count_bad = 0
for case in range(512):
    mine = sorted(crossed_edges(case, GRID_BIT, COARSE_SRC))
    theirs = sorted(table_edges(case))
    if mine != theirs:
        bad += 1
        if bad <= 5:
            print("case %3d mismatch: mine=%s table=%s" % (case, mine, theirs))

    # equivalence-class vertex count must equal the number of crossed edges
    cls = T["trans_class"][case] & 0x7F
    declared = (T["trans_data"][cls][0] >> 4) & 0x0F
    if declared != len(theirs):
        count_bad += 1

    # the inverse case must reach the same triangulation, the flip bit carrying the winding
    inv = case ^ 511
    ci, ii = T["trans_class"][case], T["trans_class"][inv]
    if (ci & 0x7F) != (ii & 0x7F) or ((ci >> 7) & 1) == ((ii >> 7) & 1):
        flip_bad += 1

print("cases checked: 512")
print("edge-set mismatches :", bad)
print("vertex-count mismatches:", count_bad)
print("class not invariant under inverting the case:", flip_bad)
print("transition cell classes used:", len(set(T["trans_class"][c] & 0x7F for c in range(512))))

# Also confirm the regular-cell tables agree with the same "crossed edge" logic.
REG_EDGES = [(0, 1), (0, 2), (0, 4), (1, 3), (1, 5), (2, 3), (2, 6), (3, 7),
             (4, 5), (4, 6), (5, 7), (6, 7)]
CORNER = [(0, 0, 0), (1, 0, 0), (0, 1, 0), (1, 1, 0), (0, 0, 1), (1, 0, 1), (0, 1, 1), (1, 1, 1)]
reg_bad = 0
for case in range(256):
    sign = [bool(case & (1 << c)) for c in range(8)]
    mine = sorted((CORNER[a], CORNER[b]) for a, b in REG_EDGES if sign[a] != sign[b])
    theirs = []
    for e in T["regular_vertex"][case]:
        if e == 0:
            break
        theirs.append(((e >> 4) & 0xF, e & 0xF))
    theirs = sorted((CORNER[a], CORNER[b]) for a, b in theirs)
    if mine != theirs:
        reg_bad += 1
    cls = T["regular_class"][case]
    declared = (T["regular_data"][cls][0] >> 4) & 0x0F
    if declared != len(theirs):
        reg_bad += 1
print("regular cell mismatches:", reg_bad)
print("RESULT:", "OK" if bad == 0 and count_bad == 0 and flip_bad == 0 and reg_bad == 0 else "FIX NEEDED")
