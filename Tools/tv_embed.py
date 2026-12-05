import re, itertools

PATH = r"D:\Work\World\Plugins\VoxelTerrain\Source\ThirdParty\Transvoxel\Transvoxel.h"
src = open(PATH, "r", encoding="utf-8-sig").read()

def grab(name):
    i = src.index(name); j = src.index("{", i); depth = 0; k = j
    while True:
        c = src[k]
        if c == "{": depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0: break
        k += 1
    return src[j+1:k]

tv_body = grab("transitionVertexData[512][12]")
tv = []
for line in tv_body.split("\n"):
    s = line.strip()
    if s:
        row = [int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]{4})", s)]
        tv.append([(e >> 4) & 0xF for e in row])
tc = [int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", grab("transitionCellClass[512]"))]
td = re.findall(r"\{0x([0-9A-Fa-f]{2}),\s*\{([^}]*)\}\}", grab("transitionCellData[56]"))
cellrows = {int(g, 16) >> 4: ([int(x) for x in tri.split(",") if x.strip()]) for g, tri in td}

EDGES = sorted({(min(a,b), max(a,b)) for row in tv for a,b in row})
signmap = {0:0,1:1,2:2,3:7,4:8,5:3,6:6,7:5,8:4,9:0,10:2,11:6,12:4}

# ---------------------------------------------------------------------------
# Search for a 3D embedding of the 13 corners on a fine lattice [0..2]^3
# such that:
#   * every table edge connects lattice-adjacent points (distance 1 fine unit)
#   * the four corners sharing data with a fine corner (9,10,11,12) share its
#     lattice position (that is where the coarse chunk's data lives)
#   * the two components (grid 0..8 and square 9..12) are not coplanar-degenerate
# ---------------------------------------------------------------------------
pairs = {9:0, 10:2, 11:6, 12:8}   # corner -> fine corner whose data it shares

# The 3x3 grid graph must embed isometrically into the lattice: 9 distinct points
# forming a planar 3x3 square grid. Enumerate all such embeddings.
def grid_embeddings():
    dirs = [(1,0,0),(-1,0,0),(0,1,0),(0,-1,0),(0,0,1),(0,0,-1)]
    embs = []
    for o in itertools.product(range(3), repeat=3):
        for u in dirs:
            for v in dirs:
                if abs(u[0]*v[0]+u[1]*v[1]+u[2]*v[2]) == 1:   # perpendicular
                    continue
                pts = {}
                ok = True
                for r in range(3):
                    for c in range(3):
                        p = (o[0]+r*u[0]+c*v[0], o[1]+r*u[1]+c*v[1], o[2]+r*u[2]+c*v[2])
                        if not (0 <= p[0] <= 2 and 0 <= p[1] <= 2 and 0 <= p[2] <= 2):
                            ok = False
                        pts[r*3+c] = p
                if ok:
                    embs.append(pts)
    # dedupe
    uniq = []
    seen = set()
    for pts in embs:
        key = tuple(pts[i] for i in range(9))
        if key not in seen:
            seen.add(key); uniq.append(pts)
    return uniq

G = grid_embeddings()
print("grid embeddings:", len(G))

# The square 9..12 must also embed isometrically (4-cycle of lattice edges) and
# corner 9+3*k must sit at the same lattice point as fine corner pairs[9+3*k]?
# -> that would make them coplanar, so instead require: corner (9..) sits at a
# lattice point that is a *coarse* position (all coords even) offset from the
# paired fine corner, OR shares the position.
def square_embeddings():
    out = []
    cycle = [(9,10),(9,11),(10,12),(11,12)]
    # enumerate 4-point planar squares on lattice [0..2]^3
    pts_all = [(x,y,z) for x in range(3) for y in range(3) for z in range(3)]
    for quad in itertools.combinations(pts_all, 4):
        # does the induced subgraph contain a 4-cycle matching our cycle?
        p = dict(zip([9,10,11,12], quad))
        ok = True
        for a,b in cycle:
            d = sum(abs(p[a][i]-p[b][i]) for i in range(3))
            if d != 1: ok = False; break
        if ok:
            out.append(p)
    return out

S = square_embeddings()
print("square embeddings:", len(S))
