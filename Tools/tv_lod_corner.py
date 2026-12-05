# Corner / edge stress for the multi-LOD transition policy.
#
# A naive per-face transition layer double-meshes the lines where two (or three)
# transitioned faces of the same coarse chunk meet. Those lines are NOT the outer
# boundary of the loaded region, so the manifold check must catch them.
import tv_lod3 as L
from fractions import Fraction

CH = L.CH


def run(label, feats, radius=(2, 2, 2), shell=2, maxlod=1):
    weight = lambda p: 4 * min(f(*p) for f in feats) + 1

    win = L.build_windows(radius, maxlod, shell)
    keys = L.collect_keys(win, maxlod, None)
    verts, tris, stats = L.mesh_all(keys, weight)
    nraw = len(tris)
    tris = L.dedupe(verts, tris)
    outer = [(win[maxlod][a][0] * CH * (1 << maxlod),
              win[maxlod][a][1] * CH * (1 << maxlod)) for a in range(3)]
    bad, winding = L.check(verts, tris, outer)
    print("%-30s chunks=%5d tris=%6d (drop %3d) trisL1trans=%5d  %s"
          % (label, len(keys), len(tris), nraw - len(tris), stats[("trans", 1)],
             "WATERTIGHT" if not bad and not winding else "CRACKS/OVERLAP"))
    for item in bad[:4]:
        print("    manifold:", item)
    for item in winding[:4]:
        print("    winding :", item)
    return not bad and not winding


def sphere(cx, cy, cz, r):
    return lambda x, y, z, rr=r: (x - cx) ** 2 + (y - cy) ** 2 + (z - cz) ** 2 - rr * rr


def box(lo, hi):
    """Axis-aligned box SDF-ish; faces land exactly on the given coordinate planes."""
    lox, loy, loz = lo
    hix, hiy, hiz = hi
    return lambda x, y, z: -max(min(x - lox, hix - x),
                                min(y - loy, hiy - y),
                                min(z - loz, hiz - z))


ok = True

# 1) spheres centred exactly on LOD1 chunk corners (multiples of 2*CH = 16 LOD0 voxels)
corners = [sphere(CH * kx, CH * ky, CH * kz, 13)
           for kx in (-2, 0, 2, 4) for ky in (-2, 0, 2, 4) for kz in (-2, 0, 2)]
ok &= run("spheres on chunk corners", corners)

# 2) spheres centred on a single transitioned face plane
face = [sphere(16 * c, 0, 0, 11) for c in (-2, 0, 2, 4)] + \
       [sphere(0, 16 * c, 0, 11) for c in (-2, 0, 2, 4)]
ok &= run("spheres on face planes", face)

# 3) boxes whose faces coincide with LOD1 chunk boundary planes -> surfaces run along
#    the corner lines where three transitioned faces meet
boxes = [box((-6, -6, -6), (16, 16, 8)),
         box((10, 10, -4), (30, 30, 12)),
         box((-20, 8, -12), (-8, 24, 4))]
ok &= run("boxes tangent to corner lines", boxes)

# 4) one huge box: the isosurface contains whole corner lines and outer planes
ok &= run("huge tangent box", [box((-40, -40, -40), (40, 40, 20))])

print("\nCORNER SUITE:", "PASS" if ok else "FAIL")
