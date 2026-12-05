"""Random-field fuzz of the multi-LOD seam (small layouts, many seeds).

Goal: decide whether the engine's remaining cracks (see Saved/Logs/World.log SelfTest dumps)
are a RULE gap in the watertight scheme or a C++ transcription bug.  The engine dumps show the
same signature twice:

  * LOD0 chunk (-8,-7,0) vs LOD1 chunk (-5,-4,0) slab on plane x = -51200
  * LOD1 chunk (-6,7,-2) vs LOD2 chunk (-3,4,-1) slab on plane y = 102400
  -> the coarse slab bridges a plane edge that the fine side subdivides.

Here the field is one function sampled on the LOD0 lattice, so a coarse sample and the fine
sample at the same world point are the *same* value exactly like the engine's chunk data.
Weights are never zero (magnitudes 1..127 with a random sign).
"""

import random
import sys

import tv_lod3 as tv


def random_weight(rng, mag_lo=1, mag_hi=127):
    cache = {}

    def weight(p):
        v = cache.get(p)
        if v is None:
            v = rng.randint(mag_lo, mag_hi)
            if rng.random() < 0.5:
                v = -v
            cache[p] = v
        return v

    return weight


def trial(seed, ch, radius, shell, max_lod, mag_lo=1, mag_hi=127):
    rng = random.Random(seed)
    tv.CH = ch
    tv.make_terrain = lambda: random_weight(rng, mag_lo, mag_hi)
    windows = tv.build_windows(radius, max_lod, shell)
    keys = tv.collect_keys(windows, max_lod, None)
    verts, tris, stats = tv.mesh_all(keys, tv.make_terrain())
    raw = len(tris)
    tris = tv.dedupe(verts, tris)
    outer = [(windows[max_lod][a][0] * tv.CH * (1 << max_lod),
              windows[max_lod][a][1] * tv.CH * (1 << max_lod)) for a in range(3)]
    bad, plain = tv.check(verts, tris, outer)
    trans = sum(bin(tv.transition_mask(k, set(keys))).count("1") for k in keys if k[3])
    return bad, plain, stats, raw - len(tris), trans, len(keys)


def fuzz(label, ch, radius, shell, max_lod, count, start=0):
    broken = 0
    trans_total = 0
    for seed in range(start, start + count):
        bad, plain, stats, dropped, trans, nchunks = trial(seed, ch, radius, shell, max_lod)
        trans_total += trans
        if bad or plain:
            broken += 1
            print(f"  BROKEN seed={seed} ch={ch} radius={radius} shell={shell} maxlod={max_lod}")
            print(f"    chunks={nchunks} transition_faces={trans} tris={dict((k, v) for k, v in stats.items() if isinstance(k, int))}")
            for item in (bad + plain)[:6]:
                print("      ", item)
            if broken >= 6:
                break
    print(f"{label}: {count - broken}/{count} watertight (transition faces seen: {trans_total})")
    return broken


def main():
    total = 0
    total += fuzz("CH=1 radius=(0,1,1) shell=1 maxlod=1", 1, (0, 1, 1), 1, 1, 400)
    total += fuzz("CH=1 radius=(0,1,1) shell=1 maxlod=2", 1, (0, 1, 1), 1, 2, 300)
    total += fuzz("CH=2 radius=(1,1,1) shell=1 maxlod=1", 2, (1, 1, 1), 1, 1, 200)
    total += fuzz("CH=2 radius=(2,1,1) shell=1 maxlod=2", 2, (2, 1, 1), 1, 2, 200)
    print("TOTAL BROKEN:", total)
    return 0 if total == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
