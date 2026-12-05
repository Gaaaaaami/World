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
        tv.append([(e >> 4) & 0xF for e in row])

tc = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", grab("transitionCellClass[512]"))]
td = re.findall(r"\{0x([0-9A-Fa-f]{2}),\s*\{([^}]*)\}\}", grab("transitionCellData[56]"))

print("rows:", len(tv), len(tc), len(td))

# ---- brute force corner coordinates ----
# candidates: integer coords, coarse points have parity bits b in {0,2}
fine_cands = [(x, y, z) for x in (0, 1, 2) for y in (0, 1, 2) for z in (0, 1, 2)]
coarse_cands = [(x, y, z) for x in (0, 2) for y in (0, 2) for z in (0, 2)]

def edges_ok(corners):
    for a in range(13):
        for b in range(a + 1, 13):
            ax, ay, az = corners[a]
            bx, by, bz = corners[b]
            d = abs(ax - bx) + abs(ay - by) + abs(az - bz)
            if d == 1:
                return True
    return False

best = []
for coarse in coarse_cands:
    # bit8 corner must be coarse; place it at corner 8 (heuristic: try all 13 slots later)
    for slot8 in range(13):
        rest = [i for i in range(13) if i != slot8]
        # assign 8 fine + 4 coarse-mid to remaining slots: brute force is too big,
        # so instead enumerate multisets: choose 8 fine coords and 4 coarse coords for the 12 slots
        for fine_choice in fine_cands:
            pass
print("brute force skipped")
