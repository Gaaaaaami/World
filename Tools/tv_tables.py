"""Parse the Transvoxel lookup tables straight out of Transvoxel.h (single source of truth)."""
import re

HEADER = r"D:/Work/World/Plugins/VoxelTerrain/Source/ThirdParty/Transvoxel/Transvoxel.h"

NUM_RE = re.compile(r"0[xX][0-9a-fA-F]+|\d+")


def _nums(s):
    return [int(x, 0) for x in NUM_RE.findall(s)]


def _block(text, name):
    """Return the text between the braces of `name[...] = { ... }` (braces balanced)."""
    i = text.index(name)
    i = text.index("{", i)
    depth = 0
    for j in range(i, len(text)):
        c = text[j]
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return text[i + 1:j]
    raise ValueError(name)


def _entries(block):
    """Split a brace block into its top-level { ... } entries."""
    out = []
    depth = 0
    start = None
    for i, c in enumerate(block):
        if c == "{":
            if depth == 0:
                start = i + 1
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                out.append(block[start:i])
    return out


def _rows(block, expected):
    """Parse a 2-D table of the form { {...}, {...}, ... } into a list of int lists."""
    nums = [_nums(e) for e in _entries(block)]
    # Empty rows ("{ }") collapse to []; pad when the source omits trailing rows.
    while len(nums) < expected:
        nums.append([])
    return nums[:expected]


def load():
    with open(HEADER, "r", encoding="utf-8-sig") as f:
        text = f.read()

    regular_class = _nums(_block(text, "regularCellClass[256]"))
    assert len(regular_class) == 256

    regular_data = []
    for e in _entries(_block(text, "regularCellData[16]")):
        nums = _nums(e)
        regular_data.append((nums[0], nums[1:]))

    regular_vertex = _rows(_block(text, "regularVertexData[256][12]"), 256)

    trans_class = _nums(_block(text, "transitionCellClass[512]"))
    assert len(trans_class) == 512

    trans_data = []
    for e in _entries(_block(text, "transitionCellData[56]")):
        nums = _nums(e)
        trans_data.append((nums[0], nums[1:]))

    trans_vertex = _rows(_block(text, "transitionVertexData[512][12]"), 512)

    return {
        "regular_class": regular_class,
        "regular_data": regular_data,
        "regular_vertex": regular_vertex,
        "trans_class": trans_class,
        "trans_data": trans_data,
        "trans_vertex": trans_vertex,
    }


if __name__ == "__main__":
    t = load()
    print("rows:", len(t["regular_data"]), len(t["trans_data"]))
    print("regular class[0:8] :", t["regular_class"][:8])
    print("regular vertex[1]  :", [hex(v) for v in t["regular_vertex"][1]])
    print("trans class[0:8]   :", [hex(v) for v in t["trans_class"][:8]])
    print("trans vertex[1]    :", [hex(v) for v in t["trans_vertex"][1]])
    print("trans vertex[511]  :", [hex(v) for v in t["trans_vertex"][511]])
    print("trans vertex row lengths:", sorted({len(r) for r in t["trans_vertex"]}))
    bad = [i for i, r in enumerate(t["trans_vertex"]) if len(r) > 12]
    print("rows longer than 12:", bad)
