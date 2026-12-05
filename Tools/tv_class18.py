import re
from collections import defaultdict

path = r"D:\Work\World\Plugins\VoxelTerrain\Source\ThirdParty\Transvoxel\Transvoxel.h"
src = open(path, "r", encoding="utf-8-sig").read()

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
        tv.append([(int(v, 16) >> 4) & 0xF for v in re.findall(r"0x([0-9A-Fa-f]{4})", s)])

tc = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", grab("transitionCellClass[512]"))]
td = re.findall(r"\{0x([0-9A-Fa-f]{2}),\s*\{([^}]*)\}\}", grab("transitionCellData[56]"))

print("rows:", len(tv), len(tc), len(td))

print("=== cases mapped to class 18 ===")
for case in range(1, 512):
    base = tc[case] & 0x7F
    if base == 18:
        print("case %3d 0x%03X verts=%s bit8=%d" % (case, case, tv[case], (case >> 8) & 1))
print("class 18 tri list:", td[18][1])

print("")
print("=== per class stats ===")
percls = defaultdict(list)
for case in range(512):
    base = tc[case] & 0x7F
    percls[base].append((case, len(tv[case])))
for c in sorted(percls):
    lst = percls[c]
    print("class %2d cases=%3d vertexcount %d..%d table_verts=%d table_tris=%d" %
          (c, len(lst), min(x[1] for x in lst), max(x[1] for x in lst),
           int(td[c][0], 16) >> 4, int(td[c][0], 16) & 0xF)
