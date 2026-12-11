# -*- coding: utf-8 -*-
"""验证新增功能：密度多根 / 细分 / 多宿主。"""
import unreal
FAIL=[]
def check(name, cond, detail=""):
    unreal.log(f"[VineNew] [{'PASS' if cond else 'FAIL'}] {name} {detail}")
    if not cond: FAIL.append(name)

def mk(density=0.0, maxroots=8, subdiv=3):
    s=unreal.VineGrowthSettings()
    s.set_editor_property('random_seed',1337)
    s.set_editor_property('randomize_seed',False)
    s.set_editor_property('max_nodes',60)
    s.set_editor_property('segment_length',12.0)
    s.set_editor_property('attractor_count',40)
    s.set_editor_property('attractor_radius',300.0)
    s.set_editor_property('enable_surface_wrap',False)
    s.set_editor_property('root_radius',6.0)
    s.set_editor_property('tip_radius',1.0)
    s.set_editor_property('radial_segments',8)
    s.set_editor_property('leaf_density',0.4)
    s.set_editor_property('vine_density',density)
    s.set_editor_property('max_vine_roots',maxroots)
    s.set_editor_property('subdivision_steps',subdiv)
    return s

start=unreal.Vector(0,0,0); normal=unreal.Vector(0,0,1)

# 1) 密度0 => 1根；密度1 => MaxVineRoots根。根节点 ParentIndex 应为 -1
for density,expect in [(0.0,1),(1.0,8)]:
    s=mk(density=density)
    nodes=unreal.VineGenerator.generate_path_sync(None,s,start,normal)
    roots=[n for n in nodes if n.get_editor_property('parent_index')==-1]
    check(f'密度{density}: 根数={expect}', len(roots)==expect, f'roots={len(roots)}')

# 2) 可复现（多根）
s=mk(density=1.0)
a=unreal.VineGenerator.generate_path_sync(None,s,start,normal)
b=unreal.VineGenerator.generate_path_sync(None,s,start,normal)
same=len(a)==len(b) and all((a[i].get_editor_property('position')-b[i].get_editor_property('position')).length()<0.001 for i in range(len(a)))
check('多根可复现', same, f'a={len(a)},b={len(b)}')

# 3) 细分：steps=0 顶点数 < steps=4 顶点数（同节点集）
s0=mk(subdiv=0); s4=mk(subdiv=4)
n0=unreal.VineGenerator.generate_path_sync(None,s0,start,normal)
n4=unreal.VineGenerator.generate_path_sync(None,s4,start,normal)
# 用相同节点集比较网格
m0=unreal.VineGenerator.generate_mesh_data(n0,s0,1337)
m4=unreal.VineGenerator.generate_mesh_data(n0,s4,1337)
v0=len(m0.get_editor_property('vertices')); v4=len(m4.get_editor_property('vertices'))
check('细分增加顶点(0步<4步)', v4>v0, f'v0={v0},v4={v4}')

# 4) 细分网格三角形数合法且为3倍数
tris=m4.get_editor_property('triangles')
check('细分三角形索引为3倍数', len(tris)%3==0, f'tris={len(tris)}')

if FAIL: unreal.log_error("[VineNew] ========== FAILURES: "+", ".join(FAIL))
else: unreal.log("[VineNew] ========== ALL CHECKS PASSED ==========")
