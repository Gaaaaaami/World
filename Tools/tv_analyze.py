import re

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
    return src[j+1:k]

def rows_of(body):
    out = []
    for line in body.split("\n"):
        s = line.strip()
        if not s:
            continue
        vals = [int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]{4})", s)]
        out.append(vals)
    return out

tv = rows_of(grab("transitionVertexData[512][12]"))
print("transitionVertexData rows:", len(tv))
print("row0:", tv[0], "row1:", tv[1], "row2:", tv[2], "row3:", tv[3])

allEp = set(); edges = set(); maxv = 0
for ci, row in enumerate(tv):
    maxv = max(maxv, len(row))
    for e in row:
        A = (e >> 4) & 0xF
        B = e & 0xF
        allEp.add(A); allEp.add(B)
        edges.add((min(A, B), max(A, B)))
print("max vertices per case:", maxv)
print("endpoints used:", sorted(allEp))
print("distinct edges:", len(edges))
print(sorted(edges))

tc_body = grab("transitionCellClass[512]")
classes = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", tc_body)]
print("class count:", len(classes))

td_body = grab("transitionCellData[56]")
cellrows = re.findall(r"\{0x([0-9A-Fa-f]{2}),\s*\{([^}]*)\}\}", td_body)
print("cell data rows:", len(cellrows))
for idx, (gc, tri) in enumerate(cellrows):
    g = int(gc, 16)
    print("class %2d verts=%2d tris=%2d" % (idx, g >> 4, g & 0xF))
