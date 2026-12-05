"""Is the visible kink in the transition band forced by watertightness, or a bug?

The rule both implementations use (thesis section 4.4, "primary / secondary position"): a
coarse lattice point is moved inward to the half-resolution plane only when EVERY chunk face
it lies on carries a transition layer.  Where a transitioned face meets a face that is shared
with a same-LOD neighbour, the point keeps its primary position, so the transition layer
*tapers to zero thickness* along that line.  Visually that is a fold/step in the transition
band (1 m at LOD1, 2 m at LOD2).

This script measures the alternative: pull on ANY transitioned face (constant slab thickness).
If that variant breaks the mesh, the fold is not our bug - it is what watertightness demands.
"""

import sys

import tv_lod3 as tv
from tv_lod_open import open_terrain

CONFIGS = [
    ((3, 3, 1), 2, 2),
    ((4, 4, 1), 2, 2),
    ((2, 2, 0), 2, 2),
    ((8, 8, 2), 2, 2),          # the exact engine shape
]

BASE = tv.lattice_point_pos


def variant_any_face(lat, mask, lod):
    """Constant slab thickness: every coarse lattice point on a transitioned face is moved."""
    step = 1 << lod
    width = tv.transition_width(lod)
    pos = []
    for a in range(3):
        v = lat[a] * step
        if lat[a] == 0 and (mask & (2 * a)):
            v = width
        elif lat[a] == tv.CH and (mask & (2 * a + 1)):
            v = tv.CH * step - width
        pos.append(v)
    return pos


def pinch_census(keys, windows, max_lod):
    """Count half-resolution lattice points of every transition layer: pulled vs released."""
    pulled = {}
    released = {}
    mixed_faces = 0
    for key in keys:
        lod = key[3]
        mask = tv.transition_mask(key, set(keys))
        if mask == 0 or lod == 0:
            continue
        step = 1 << lod
        for face in range(6):
            if not (mask & (1 << face)):
                continue
            axis, sign = tv.axis_and_sign(face)
            uax, vax = tv.tangent_axes(face)
            touched_by = 0
            for u in range(tv.CH + 1):
                for v in range(tv.CH + 1):
                    lat = [0, 0, 0]
                    lat[axis] = 0 if sign < 0 else tv.CH
                    lat[uax] = u
                    lat[vax] = v
                    near = []
                    for a in range(3):
                        if lat[a] == 0:
                            near.append(2 * a)
                        if lat[a] == tv.CH:
                            near.append(2 * a + 1)
                    if all(mask & (1 << f) for f in near):
                        pulled[lod] = pulled.get(lod, 0) + 1
                    else:
                        released[lod] = released.get(lod, 0) + 1
                        if len(near) > 1:
                            touched_by += 1
        if bin(mask).count("1") < 3:
            mixed_faces += 1
    return pulled, released, mixed_faces


def main():
    tv.make_terrain = open_terrain

    print("=== A. current rule (pull only when all touching faces are transitioned) ===")
    tv.lattice_point_pos = BASE
    base = {}
    for radius, shell, max_lod in CONFIGS:
        ok, verts, tris, keys, windows = tv.run(
            f"ALL-FACES rule radius={radius} shell={shell} maxlod={max_lod}",
            radius, shell, max_lod)
        base[(radius, shell, max_lod)] = (ok, keys, windows, max_lod)

    print()
    print("=== B. constant slab thickness (pull on any transitioned face) ===")
    tv.lattice_point_pos = variant_any_face
    for radius, shell, max_lod in CONFIGS:
        ok, *_ = tv.run(
            f"ANY-FACE rule radius={radius} shell={shell} maxlod={max_lod}",
            radius, shell, max_lod)

    tv.lattice_point_pos = BASE

    print()
    print("=== C. pinch census with the correct rule (engine shape) ===")
    for cfg, (ok, keys, windows, max_lod) in base.items():
        if cfg[0] != (8, 8, 2):
            continue
        pulled, released, mixed = pinch_census(keys, windows, max_lod)
        print(f"radius={cfg[0]} shell={cfg[1]} maxlod={cfg[2]}  watertight={ok}")
        for lod in sorted(set(list(pulled) + list(released))):
            w = tv.transition_width(lod)
            print(f"  LOD{lod}: half-res lattice points pulled={pulled.get(lod, 0)} "
                  f"released(pinch)={released.get(lod, 0)}  slab width={w} LOD0 voxels "
                  f"= {w * 100} cm")
        print(f"  chunks whose transition mask covers fewer than 3 faces: {mixed}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
