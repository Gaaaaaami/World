# -*- coding: utf-8 -*-
"""ProceduralVine 插件运行时功能验证脚本（由 UnrealEditor-Cmd 执行）。"""
import unreal

FAIL = []


def check(name, condition, detail=""):
    tag = "PASS" if condition else "FAIL"
    unreal.log(f"[VineVerify] [{tag}] {name} {detail}")
    if not condition:
        FAIL.append(name)


# 1) 构造参数
s = unreal.VineGrowthSettings()
s.set_editor_property('random_seed', 1337)
s.set_editor_property('randomize_seed', False)
s.set_editor_property('max_nodes', 120)
s.set_editor_property('segment_length', 12.0)
s.set_editor_property('attractor_count', 60)
s.set_editor_property('attractor_radius', 400.0)
s.set_editor_property('influence_radius', 220.0)
s.set_editor_property('kill_distance', 16.0)
s.set_editor_property('enable_surface_wrap', False)  # 无目标网格，验证纯生长路径
s.set_editor_property('root_radius', 8.0)
s.set_editor_property('tip_radius', 1.5)
s.set_editor_property('radial_segments', 8)
s.set_editor_property('leaf_density', 0.5)

start = unreal.Vector(0, 0, 0)
normal = unreal.Vector(0, 0, 1)

# 2) 生成路径
nodes_a = unreal.VineGenerator.generate_path_sync(None, s, start, normal)
count_a = len(nodes_a)
check('路径生成: 节点数>1', count_a > 1, f'count={count_a}')
check('路径生成: 节点数<=MaxNodes', count_a <= 120, f'count={count_a}')

# 3) 首节点法线偏移 = SurfaceOffsetCm (默认3)
if count_a > 0:
    p0 = nodes_a[0].get_editor_property('position')
    check('根节点法线偏移(防Z-fighting)', abs(p0.z - 3.0) < 0.01, f'z={p0.z}')

# 4) 可复现性：相同 Seed 再生成一次，逐点比对
nodes_b = unreal.VineGenerator.generate_path_sync(None, s, start, normal)
count_b = len(nodes_b)
same = (count_a == count_b)
if same:
    for i in range(count_a):
        pa = nodes_a[i].get_editor_property('position')
        pb = nodes_b[i].get_editor_property('position')
        if (pa - pb).length() > 0.001:
            same = False
            break
check('可复现性: 相同Seed结果一致', same, f'a={count_a}, b={count_b}')

# 5) 网格生成: 顶点/三角形/法线/UV + 叶片实例
mesh = unreal.VineGenerator.generate_mesh_data(nodes_a, s, 1337)
verts = mesh.get_editor_property('vertices')
tris = mesh.get_editor_property('triangles')
normals = mesh.get_editor_property('normals')
uvs = mesh.get_editor_property('uvs')
leaves = mesh.get_editor_property('leaf_transforms')
rings = 8
# 顶点 = 节点数×环数 + 末端端盖（每个无子节点节点 1 个中心点）
min_verts = count_a * rings
check('网格顶点数 >= 节点数×环数', len(verts) >= min_verts, f'{len(verts)} vs >={min_verts}')
check('网格三角形数 > 0', len(tris) > 0, f'tris={len(tris)}')
check('法线数 = 顶点数', len(normals) == len(verts), f'{len(normals)}')
check('UV数 = 顶点数', len(uvs) == len(verts), f'{len(uvs)}')
check('HISM叶片实例数 > 0', len(leaves) > 0, f'leaves={len(leaves)}')

# 6) Taper 验证: 用同一环上相对两点的距离/2 作为半径，不受贴面抬升影响
if len(verts) >= 16:
    first_center = nodes_a[0].get_editor_property('position')
    last_center = nodes_a[-1].get_editor_property('position')
    r_first = (verts[0] - verts[rings // 2]).length() * 0.5
    base_last = (count_a - 1) * rings
    r_last = (verts[base_last] - verts[base_last + rings // 2]).length() * 0.5
    check('Taper: 根半径>末端半径', r_first > r_last, f'root={r_first:.2f}, tip={r_last:.2f}')

# 7) 网格可复现性
mesh2 = unreal.VineGenerator.generate_mesh_data(nodes_a, s, 1337)
leaves2 = mesh2.get_editor_property('leaf_transforms')
check('叶片生成可复现', len(leaves) == len(leaves2), f'{len(leaves)} vs {len(leaves2)}')

if FAIL:
    unreal.log_error("[VineVerify] ========== FAILURES: " + ", ".join(FAIL))
else:
    unreal.log("[VineVerify] ========== ALL CHECKS PASSED ==========")
