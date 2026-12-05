from tv_tables import load
T = load()
# corner adjacency in the transition table's own numbering
FULL = sorted(set([(min(a,b),max(a,b)) for a,b in
        [(0,1),(1,2),(3,4),(4,5),(6,7),(7,8),(0,3),(3,6),(1,4),(4,7),(2,5),(5,8)]]))
HALF = {0: [(9,10),(9,11)], 2: [(9,10),(10,12)], 6: [(9,11),(11,12)], 8: [(11,12),(10,12)]}
def edges_of_corner(k):
    e = set()
    for (a,b) in FULL:
        if a == k or b == k:
            e.add((a,b))
    e.update(HALF.get(k, []))
    return frozenset(e)
pat = {k: edges_of_corner(k) for k in range(9)}
# For each single-bit case, collect used edges from table and match to corner pattern
def used_edges(case):
    s = set()
    for e in T['trans_vertex'][case]:
        if e == 0: break
        a, b = (e >> 4) & 0xF, e & 0xF
        s.add((min(a,b), max(a,b)))
    return frozenset(s)
print("full-res edges in table:", len(FULL), FULL)
result = {}
for b in range(9):
    ue = used_edges(1 << b)
    hits = [k for k in range(9) if ue == pat[k]]
    print("bit", b, "case", 1 << b, "edges", sorted(ue), "-> corner", hits)
    if len(hits) == 1:
        result[hits[0]] = b
print("GRID_BIT (corner -> bit):", [result.get(k) for k in range(9)])
