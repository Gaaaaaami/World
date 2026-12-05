import tv_mesh
from tv_mesh import axis_and_sign
from tv_lod_policy import (build_windows, fine_chunk_covering_face, same_lod_neighbour,
                           covered, skip_layer_mask)

tv_mesh.CHUNK = 8
windows = build_windows((2, 2, 2), 2, 1)
print("windows:", windows)

for key in [(3, 0, 0, 1), (2, 0, 0, 1), (-3, 0, 0, 1), (0, 0, 3, 1), (-4, -4, -4, 2)]:
    print("\nkey", key, "mask=%d" % skip_layer_mask(key, windows, True))
    for face in range(6):
        fine = fine_chunk_covering_face(key, face, +1)
        inner = fine_chunk_covering_face(key, face, -1)
        print("  face=%d axis=%d sign=%+d  fine(+1)=%s covered=%s | fine(-1)=%s covered=%s | same-LOD nbr %s covered=%s"
              % (face, *axis_and_sign(face), fine, covered(windows, key[3] - 1, fine),
                 inner, covered(windows, key[3] - 1, inner),
                 same_lod_neighbour(key, face), covered(windows, key[3], same_lod_neighbour(key, face))))
