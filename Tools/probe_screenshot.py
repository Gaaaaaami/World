import unreal, os

lines = []
def out(s): lines.append(str(s))

# 探测 AutomationEditorTask 接口
try:
    out("AutomationEditorTask methods: " + str([m for m in dir(unreal.AutomationEditorTask) if not m.startswith('_')]))
except Exception as e:
    out("task dir ERROR " + str(e))

# 探测系统信息
out("EngineDir: " + unreal.Paths.engine_dir())
out("ProjectDir: " + unreal.Paths.project_dir())

# 尝试设置相机到默认关卡并截图（短 delay）
try:
    cam_loc = unreal.Vector(0, 0, 500)
    cam_rot = unreal.Rotator(-45, 0, 0)
    unreal.EditorLevelLibrary.set_level_viewport_camera_info(cam_loc, cam_rot)
    out("camera set OK")
except Exception as e:
    out("camera set ERROR " + str(e))

shot_path = r'D:\Work\World\Saved\Logs\probe_shot.png'
try:
    task = unreal.AutomationLibrary.take_high_res_screenshot(640, 360, shot_path)
    out("screenshot task created: " + str(task))
    out("task methods: " + str([m for m in dir(task) if not m.startswith('_')]))
except Exception as e:
    out("screenshot ERROR " + str(e))

with open(r'D:\Work\World\Saved\Logs\vine_shot_probe.txt', 'w', encoding='utf-8') as f:
    f.write('\n'.join(lines))
print("PROBE_SHOT_DONE")
