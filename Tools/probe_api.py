import unreal

lines = []
def out(s):
    lines.append(str(s))

# 探测场景搭建相关 API
checks = [
    ("EditorLevelLibrary.spawn_actor_from_class", lambda: hasattr(unreal.EditorLevelLibrary, 'spawn_actor_from_class')),
    ("EditorAssetLibrary.load_asset", lambda: hasattr(unreal.EditorAssetLibrary, 'load_asset')),
    ("EditorLevelLibrary.new_level", lambda: hasattr(unreal.EditorLevelLibrary, 'new_level')),
    ("EditorLevelLibrary.save_current_level", lambda: hasattr(unreal.EditorLevelLibrary, 'save_current_level')),
    ("EditorLevelLibrary.set_level_viewport_camera_info", lambda: hasattr(unreal.EditorLevelLibrary, 'set_level_viewport_camera_info')),
    ("AutomationLibrary.take_high_res_screenshot", lambda: hasattr(unreal.AutomationLibrary, 'take_high_res_screenshot')),
    ("SystemLibrary.execute_console_command", lambda: hasattr(unreal.SystemLibrary, 'execute_console_command')),
    ("VineGeneratorActor class", lambda: hasattr(unreal, 'VineGeneratorActor')),
    ("VineGrowthComponent class", lambda: hasattr(unreal, 'VineGrowthComponent')),
    ("VineGenerator class", lambda: hasattr(unreal, 'VineGenerator')),
]
for name, fn in checks:
    try:
        out(f"CHECK {name} = {fn()}")
    except Exception as e:
        out(f"CHECK {name} ERROR {e}")

# 探测静态网格资源
for path in ['/Engine/BasicShapes/Cube', '/Engine/BasicShapes/Plane', '/Engine/BasicShapes/Cylinder']:
    try:
        a = unreal.EditorAssetLibrary.load_asset(path)
        out(f"MESH {path} = {a is not None}")
    except Exception as e:
        out(f"MESH {path} ERROR {e}")

# 探测截图函数文档
try:
    out("DOC take_high_res_screenshot: " + str(unreal.AutomationLibrary.take_high_res_screenshot.__doc__)[:1200])
except Exception as e:
    out("DOC screenshot ERROR " + str(e))

try:
    out("DOC set_level_viewport_camera_info: " + str(unreal.EditorLevelLibrary.set_level_viewport_camera_info.__doc__)[:800])
except Exception as e:
    out("DOC camera ERROR " + str(e))

with open(r'D:\Work\World\Saved\Logs\vine_api_probe.txt', 'w', encoding='utf-8') as f:
    f.write('\n'.join(lines))

print("PROBE_API_DONE")
