# -*- coding: utf-8 -*-
"""在带窗口的 UE 编辑器中搭建藤蔓展示场景并截图。
由 UnrealEditor.exe -ExecutePythonScript 启动，用逐帧状态机驱动生长与截图。
用 unreal 模块上的全局标志防止 new_level 重新触发启动脚本导致状态机重复初始化。
"""
import unreal
import os
import math

LOG = r'D:\Work\World\Saved\Logs\vine_scene_log.txt'
MARKER = r'D:\Work\World\Saved\Logs\vine_scene_done.txt'
SHOT = r'D:\Work\World\Saved\Screenshots\Vine_Showcase.png'

def wlog(msg):
    text = str(msg)
    unreal.log('[VineScene] ' + text)
    try:
        with open(LOG, 'a', encoding='utf-8') as f:
            f.write(text + '\n')
    except Exception:
        pass

def set_done(text):
    try:
        with open(MARKER, 'w', encoding='utf-8') as f:
            f.write(text)
    except Exception:
        pass

# 全局守卫：脚本可能被重复执行，第二次直接退出
if getattr(unreal, '_vine_scene_started', False):
    wlog('SKIP: already started')
else:
    unreal._vine_scene_started = True

    for p in (LOG, MARKER):
        try:
            if os.path.exists(p):
                os.remove(p)
        except Exception:
            pass
    try:
        os.makedirs(os.path.dirname(SHOT), exist_ok=True)
    except Exception:
        pass

    STATE = {'phase': 0, 'ticks': 0, 'actors': []}

    def make_simple_material(asset_name, folder, color=None, vertex_color=False):
        try:
            tools = unreal.AssetToolsHelpers.get_asset_tools()
            unreal.EditorAssetLibrary.make_directory(folder)
            path = folder + '/' + asset_name
            existing = unreal.EditorAssetLibrary.load_asset(path)
            if existing:
                return existing
            mat = tools.create_asset(asset_name, folder, unreal.Material, unreal.MaterialFactoryNew())
            if vertex_color:
                expr = unreal.MaterialExpressionVertexColor(mat)
                unreal.MaterialEditingLibrary.connect_material_property(
                    expr, 'RGB', unreal.MaterialProperty.MP_BASE_COLOR)
            else:
                expr = unreal.MaterialExpressionConstant3Vector(mat)
                expr.set_editor_property('constant', unreal.LinearColor(color[0], color[1], color[2], 1.0))
                unreal.MaterialEditingLibrary.connect_material_property(
                    expr, '', unreal.MaterialProperty.MP_BASE_COLOR)
            unreal.MaterialEditingLibrary.recompile_material(mat)
            return mat
        except Exception as e:
            wlog('make_simple_material ERROR ' + repr(e))
            return None

    def spawn_cube(location, scale, label, mat):
        a = unreal.EditorLevelLibrary.spawn_actor_from_class(
            unreal.StaticMeshActor, unreal.Vector(*location), unreal.Rotator(0, 0, 0))
        if not a:
            return None
        a.set_actor_label(label)
        comp = a.get_editor_property('static_mesh_component')
        mesh = unreal.EditorAssetLibrary.load_asset('/Engine/BasicShapes/Cube')
        comp.set_static_mesh(mesh)
        a.set_actor_scale3d(unreal.Vector(*scale))
        if mat:
            try:
                comp.set_material(0, mat)
            except Exception:
                pass
        return a

    def make_settings(seed):
        s = unreal.VineGrowthSettings()
        s.set_editor_property('random_seed', seed)
        s.set_editor_property('randomize_seed', False)
        s.set_editor_property('max_nodes', 160)
        s.set_editor_property('segment_length', 14.0)
        s.set_editor_property('attractor_count', 90)
        s.set_editor_property('attractor_radius', 520.0)
        s.set_editor_property('influence_radius', 240.0)
        s.set_editor_property('kill_distance', 18.0)
        s.set_editor_property('attach_trace_radius', 5.0)
        s.set_editor_property('attach_distance', 70.0)
        s.set_editor_property('surface_offset_cm', 3.0)
        s.set_editor_property('enable_surface_wrap', True)
        s.set_editor_property('noise_frequency', 0.018)
        s.set_editor_property('noise_amplitude', 0.5)
        s.set_editor_property('root_radius', 9.0)
        s.set_editor_property('tip_radius', 1.6)
        s.set_editor_property('radial_segments', 8)
        s.set_editor_property('smooth_taper', True)
        s.set_editor_property('leaf_density', 0.45)
        s.set_editor_property('leaf_scale_min', 0.9)
        s.set_editor_property('leaf_scale_max', 1.6)
        s.set_editor_property('leaf_surface_offset_cm', 2.0)
        return s

    def build_scene():
        wlog('phase0: build scene (new level)')
        try:
            unreal.EditorLevelLibrary.new_level('/Game/Map/Vine_Showcase')
            wlog('new_level OK')
        except Exception as e:
            wlog('new_level ERROR ' + repr(e))
            # 回退：清空当前关卡
            try:
                actors = unreal.EditorLevelLibrary.get_all_level_actors()
                for a in actors:
                    a.destroy_actor()
                wlog('fallback cleared actors: %d' % len(actors))
            except Exception as e2:
                wlog('fallback clear ERROR ' + repr(e2))

        vine_mat = make_simple_material('M_VineVine', '/Game/VineShowcase', vertex_color=True)
        leaf_mat = make_simple_material('M_VineLeaf', '/Game/VineShowcase', color=(0.12, 0.45, 0.10))
        wall_mat = make_simple_material('M_VineWall', '/Game/VineShowcase', color=(0.30, 0.29, 0.27))
        wlog('materials: vine=%s leaf=%s wall=%s' % (
            vine_mat is not None, leaf_mat is not None, wall_mat is not None))

        structures = [
            ((0, 0, -10), (16, 16, 1), 'Ground'),
            ((0, 380, 180), (16, 1, 7), 'BackWall'),
            ((-380, 0, 180), (1, 16, 7), 'LeftWall'),
            ((380, 0, 180), (1, 16, 7), 'RightWall'),
            ((-230, 380, 160), (2, 2, 6), 'Pillar_L'),
            ((230, 380, 160), (2, 2, 6), 'Pillar_R'),
        ]
        for loc, scale, label in structures:
            spawn_cube(loc, scale, label, wall_mat)
        wlog('house built: %d cubes' % len(structures))

        leaf_mesh = unreal.EditorAssetLibrary.load_asset('/Engine/BasicShapes/Plane')

        vines = [
            ((-360, 340, 20), (1, 0, 0), 1337),
            ((-360, -320, 20), (1, 0, 0), 2048),
            ((360, 320, 20), (-1, 0, 0), 777),
            ((-330, 360, 300), (0, -1, 0), 4096),
            ((330, 360, 300), (0, -1, 0), 9021),
            ((-360, 0, 20), (1, 0, 0), 555),
        ]
        actors = []
        for loc, normal, seed in vines:
            a = unreal.EditorLevelLibrary.spawn_actor_from_class(
                unreal.VineGeneratorActor, unreal.Vector(*loc), unreal.Rotator(0, 0, 0))
            if not a:
                continue
            try:
                comp = a.get_editor_property('vine_growth')
                comp.set_editor_property('settings', make_settings(seed))
                if leaf_mesh:
                    comp.set_editor_property('leaf_mesh', leaf_mesh)
                if vine_mat:
                    comp.set_editor_property('vine_material', vine_mat)
                if leaf_mat:
                    comp.set_editor_property('leaf_material', leaf_mat)
                comp.set_editor_property('use_async_mesh_build', False)
                comp.set_editor_property('nodes_per_frame', 60)
            except Exception as e:
                wlog('config vine ERROR ' + repr(e))
            try:
                n = unreal.Vector(*normal)
                a.set_actor_rotation(n.rotation(), False)
            except Exception:
                pass
            a.set_actor_label('Vine_%d' % seed)
            actors.append(a)
        STATE['actors'] = actors
        wlog('vine actors: %d' % len(actors))

    def look_at_rot(loc, target):
        d = unreal.Vector(target[0] - loc[0], target[1] - loc[1], target[2] - loc[2])
        yaw = math.degrees(math.atan2(d.y, d.x))
        pitch = math.degrees(math.atan2(d.z, math.sqrt(d.x * d.x + d.y * d.y)))
        return unreal.Rotator(pitch, yaw, 0.0)

    def tick(delta_time):
        s = STATE
        s['ticks'] += 1
        try:
            if s['phase'] == 0:
                build_scene()
                s['phase'] = 1
                s['ticks'] = 0

            elif s['phase'] == 1 and s['ticks'] >= 3:
                wlog('phase1: regenerate vines')
                for a in s['actors']:
                    try:
                        comp = a.get_editor_property('vine_growth')
                        comp.regenerate_vine()
                    except Exception as e:
                        wlog('regenerate ERROR ' + repr(e))
                s['phase'] = 2
                s['ticks'] = 0

            elif s['phase'] == 2 and s['ticks'] >= 180:
                counts = []
                for a in s['actors']:
                    try:
                        comp = a.get_editor_property('vine_growth')
                        counts.append(comp.get_editor_property('generated_node_count'))
                    except Exception:
                        counts.append(-1)
                wlog('phase2: node counts = %s' % counts)
                cam_loc = (950, -1000, 650)
                cam_rot = look_at_rot(cam_loc, (0, 150, 200))
                unreal.EditorLevelLibrary.set_level_viewport_camera_info(
                    unreal.Vector(*cam_loc), cam_rot)
                try:
                    unreal.AutomationLibrary.take_high_res_screenshot(
                        1600, 900, SHOT, force_game_view=False)
                    wlog('screenshot requested')
                except Exception as e:
                    wlog('screenshot ERROR ' + repr(e))
                s['phase'] = 3
                s['ticks'] = 0

            elif s['phase'] == 3 and s['ticks'] >= 100:
                wlog('phase3: save level')
                try:
                    unreal.EditorLevelLibrary.save_current_level()
                    wlog('level saved')
                except Exception as e:
                    wlog('save ERROR ' + repr(e))
                shot_ok = os.path.exists(SHOT)
                wlog('shot exists=%s size=%s' % (
                    shot_ok, os.path.getsize(SHOT) if shot_ok else 0))
                set_done('DONE shot=%s' % shot_ok)
                return False  # 注销回调
        except Exception as e:
            wlog('TICK FATAL ' + repr(e))
            set_done('ERROR ' + repr(e))
            return False
        return True

    unreal.register_slate_post_tick_callback(tick)
    wlog('STATE MACHINE REGISTERED')
