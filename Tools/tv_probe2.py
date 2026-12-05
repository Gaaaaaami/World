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
        tv.append([(min((e >> 4) & 0xF, e & 0xF), max((e >> 4) & 0xF, e & 0xF)) for e in row])

tc = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", grab("transitionCellClass[512]"))]
td = re.findall(r"\{0x([0-9A-Fa-f]{2}),\s*\{([^}]*)\}\}", grab("transitionCellData[56]"))
EDGES = sorted({e for row in tv for e in row})
EIDX = {e: i for i, e in enumerate(EDGES)}
ADJ = [[] for _ in range(13)]
for a, b in EDGES:
    ADJ[a].append((b, EIDX[(a, b)]))

def cut_labels(mask, root, base):
    lab = [-1] * 13
    lab[root] = base
    stack = [root]
    while stack:
        u = stack.pop()
        for v, ei in ADJ[u]:
            want = lab[u] ^ ((mask >> ei) & 1)
            if lab[v] == -1:
                lab[v] = want
                stack.append(v)
            elif lab[v] != want:
                return None
    return lab

def emask(case):
    m = 0
    for e in tv[case]:
        m |= 1 << EIDX[e]
    return m

# corner 0..8 -> bits (perimeter cycle + center)
grid_to_bit = {0: 0, 1: 1, 2: 2, 5: 3, 8: 4, 7: 5, 6: 6, 3: 7, 4: 8}
bit_of_corner = [grid_to_bit[c] for c in range(9)]
print("corner->bit for 0..8:", bit_of_corner)

# For component {9,10,11,12}: test hypothesis label9 = f(case) for f in {0,1,bit8}
for name, f in [("const0", lambda c: 0), ("const1", lambda c: 1), ("bit8", lambda c: (c >> 8) & 1),
                ("bit0", lambda c: c & 1), ("xor_all8", lambda c: bin(c & 0xFF).count("1") & 1)]:
    ok = True
    funcs = [[] for _ in range(4)]
    for case in range(512):
        lab = cut_labels(emask(case), 9, f(case))
        if lab is None:
            ok = False
            print("not a cut at case", case)
            break
        for i, c in enumerate((9, 10, 11, 12)):
            funcs[i].append((case, lab[c]))
    if not ok:
        continue
    print("hypothesis", name, "-> consistent cut labelling")
    for i, c in enumerate((9, 10, 11, 12)):
        vals = {lab for (case, lab) in funcs[i]}
        # try to express as function of bits
        exprs = []
        for b in range(9):
            if all(lab == ((case >> b) & 1) for case, lab in funcs[i]):
                exprs.append("bit%d" % b)
            if all(lab == 1 - ((case >> b) & 1) for case, lab in funcs[i]):
                exprs.append("NOT bit%d" % b)
        cnt = sum(lab for _, lab in funcs[i])
        print("   corner %2d: values=%s count1=%d exprs=%s" % (c, sorted(vals), cnt, exprs))

# also check: is the vertex list per case exactly the cut edge set (no duplicates)?
dups = [c for c in range(512) if len(set(tv[c])) != len(tv[c])]
print("cases with duplicate edges in vertex list:", len(dups))

# class 18 cases
print("--- class 18 cases ---")
for case in range(512):
    if (tc[case] & 0x7F) == 18:
        print(case, bin(case), tv[case])
print("tri list class18:", td[18][1])
