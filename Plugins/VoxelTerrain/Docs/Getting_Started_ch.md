# 快速上手（Getting Started）

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

> 本文是 `Getting_Started_en.md` 的中文版本，两文件内容一一对应。代码、类名、资产名、菜单项保持英文原文。

适用目标：**Unreal Engine 5.8**、**Win64**，C++ 工程或 Blueprint 工程。

---

## 1. 环境要求

| 项目 | 要求 |
|---|---|
| 引擎版本 | Unreal Engine 5.8（插件 `.uplugin` 中声明 `"EngineVersion": "5.8.0"`） |
| 操作系统 / 目标平台 | Windows 10/11，目标平台 `Win64` |
| 工程类型 | Blueprint 工程或 C++ 工程（**Blueprint 可用功能目前还不完整**，见第 3 节） |
| 需要的引擎插件 | **ProceduralMeshComponent** —— 由 `VoxelTerrain.uplugin` 自动引入，无需手动开启 |
| 硬件 | 任何支持 DX11/DX12 的 Windows PC；插件只使用标准 RHI 接口 |

---

## 2. 下载与安装

### 2.1 从 Fab 安装

1. **Fab → Library → Voxel Terrain System → Add to Project**（选择你的工程）。
2. 启动编辑器。插件默认启用（`"EnabledByDefault": true`）。
3. **仅 C++ 工程：** 右键 `YourProject.uproject` → *Generate Visual Studio project files*，然后重新编译。

### 2.2 手动安装

1. 把整个 `VoxelTerrain` 文件夹复制到 `<YourProject>/Plugins/`。
2. 启动编辑器 → **Edit → Plugins** → *Programming* → **Voxel Terrain System** → *Enabled* → 重启编辑器。
3. **仅 C++ 工程：** 添加模块依赖（第 3 节），并重新生成工程文件。

插件文件夹必须保持名字为 `VoxelTerrain` —— 模块名、`VOXELTERRAIN_API` 导出宏、以及内容挂载路径
`/VoxelTerrain/` 都依赖这个名字。

---

## 3. 添加模块依赖（C++ 工程）

在你的游戏模块 `Source/<YourModule>/<YourModule>.Build.cs` 中：

```csharp
PublicDependencyModuleNames.AddRange(new string[] { "VoxelTerrain" });
```

这一行就够了：`ProceduralMeshComponent` 通过 `VoxelTerrain.uplugin` 中声明的插件依赖被自动带入，
而 `Engine`、`Core`、`CoreUObject`、`RenderCore`、`RHI`、`ImageCore` 本身就是 `VoxelTerrain` 模块的依赖。

然后右键 `.uproject` → **Generate Visual Studio project files**。

### 纯 Blueprint 工程

不需要改 Build.cs，但请注意：**Blueprint 支持属于规划中的功能，当前版本只实现了一部分**：插件会被
编译进编辑器，示例 Blueprint、`BlueprintReadWrite` 属性、`BlueprintCallable` 的 `ApplyEdit` 节点、
`BlueprintNativeEvent` 的 `StreamTick` 覆写现在都可用；但整个功能集合中仍有很大一部分只有 C++ 能用到。
“完整的 Blueprint 支持”是计划中的特性，**不是当前已经保证的能力**。

| 目前 Blueprint 里能做的 | 状态 |
|---|---|
| 放置 / 配置地形（`BP_VoxelTerrain`，或把 `BP_VoxelTerrainComponent` 加到你自己的 actor 上） | ✅ 可用 |
| 调整 `TerrainMaterial`、LOD 半径、`UnloadDelay`、`bGenerateCollision`、`CollisionRadius` | ✅ 可用 |
| 在任意游戏线程 Blueprint 中调用 `ApplyEdit(...)` | ✅ 可用 |
| 覆写 `StreamTick`（勾选 *Call Parent Function* 以保留默认加载/卸载逻辑） | ✅ 可用 |
| 调整生成器的 `Settings`（在 Class Defaults 改，或运行时改） | ✅ 可用 |
| 自定义密度 / 噪声函数（`SampleDensityWithSurface`、`Fbm*` 等） | ❌ 仅 C++（普通 `virtual`，不是 `BlueprintNativeEvent`） |
| 读取流送 / 网格状态（`ChunkMeshes`、`ChunkVoxelData`、`LocalBounds` 等）以及碰撞池 API | ❌ 这些是 C++ 成员，未暴露给 Blueprint |
| 编写带新行为的自定义 `UVoxelGenerator` 子类 | ❌ 仅 C++（Blueprint 子类只能改 `Settings`） |

完整、最新的 Blueprint 接口清单见 `Blueprint_Reference_ch.md` §1。

---

## 4. 跑出第一个地形（5 分钟）

插件自带两个示例 Blueprint，但**只有一个可以直接放进关卡**：

| 资产 | 类型 | 说明 |
|---|---|---|
| `BP_VoxelTerrain` | **Actor**（`AActor` 子类） | 开箱即用的示例 Actor，它的 *Components* 页里已经带了一个 `BP_VoxelTerrainComponent` 实例。**要放进关卡的就是它。** |
| `BP_VoxelTerrainComponent` | **组件**（`UVoxelTerrainComponent` 子类） | 已配置好的地形组件（示例材质 + 噪声贴图已赋值）。组件不是 Actor：**不能单独拖进关卡，也不会在 Place Actors 里出现**，必须附着到某个 actor 上。 |
| `DemoMap` | 关卡（`/VoxelTerrain/Maps/DemoMap`） | 随包的示例关卡：原点处的 `BP_VoxelTerrain`、一个 `AVoxelInteractionActor`、一个 `DirectionalLight` 和一个 `PlayerStart`。直接打开它就等于完成了下面的第 1–4 步。 |

`UVoxelTerrainComponent` 是一个 `UPrimitiveComponent`（见
`Source/VoxelTerrain/Public/VoxelTerrainComponent.h`）：它没有独立存在的形式，只能作为某个 actor 的
组件运行，它的 `BeginPlay()` / 流送 ticker 也是随该 actor 一起启动的。

1. 打开随包的 **`/VoxelTerrain/Maps/DemoMap`**（最快），或打开/新建自己的关卡，加一个
   **DirectionalLight** 和一个 **SkyLight**，这样地形才看得见。

2. **Place Actors → 搜索 "VoxelTerrain"**（或 Content Browser → **VoxelTerrain → BP →
   BP_VoxelTerrain**）→ 把 **BP_VoxelTerrain** 这个 Actor 拖进关卡，并把它的
   **Location 保持在 (0, 0, 0)**（原因见本节末尾的说明）。

   它自带的那个组件实例已经设好了（默认值继承自组件蓝图 `BP_VoxelTerrainComponent`）：
   * `TerrainMaterial` = `Mat_DefaultDyniamicLandscape_Inst`
   * `NoiseLayers[0].Texture` = `T_Perlin_Mask`
   * `NoiseLayers3D[0].Texture` = `VT_PerlinWorley_Balanced`

   如果你想把地形挂到自己的 actor 上，请用**一个停在世界原点、transform 为单位变换的专用
   “世界” Actor**，而**不是 pawn**（原因见本节末尾的说明）：打开那个 actor 的 Blueprint →
   **Add Component** → `BP_VoxelTerrainComponent` → 编译。推荐的组件蓝图搭建方式见
   `Blueprint_Reference_ch.md` §2.1。
3. 选中这个 actor，在 **Details** 面板的 **Components** 下选中 *VoxelTerrainComponent* 那一项 ——
   第 6 节里的所有参数都在这个组件上，不在 Actor 本身上。
4. 确认关卡里有 **PlayerStart** 和一个 pawn —— 流送跟随本地 pawn
   （`PlayerController->GetPawnOrSpectator()`），没有 pawn 就什么都不会生成。
5. 按 **PIE** 运行。区块会在 pawn 周围出现，通常一两拍内（每拍约 0.16 秒）。

如果什么都没出现，见 `Troubleshooting_and_Limitations_ch.md`：常见原因是没有 pawn、
`TerrainMaterial` 未设置（未设置时会退回引擎默认表面材质，几何体存在但在部分预览下看起来像没有光照），
或者把地形**组件**加到了一个不是“已放进关卡且正在运行”的 actor 上。

### 位置：地形 Actor 必须放在世界原点

**`BP_VoxelTerrain` 必须放在 Location (0, 0, 0)、Rotation (0, 0, 0)、Scale (1, 1, 1)** —— 示例关卡
就是这么做的，而且没有任何开关可以让“被挪过位置”的地形 actor 正常工作。

原因：体素网格是一套固定的、以世界为锚的网格。区块 `(x, y, z)` 永远覆盖
`x·6400 … (x+1)·6400` cm，`WorldToBaseChunk()` 是用**世界**坐标除以 6400 算出区块坐标的，
密度采样用的也是绝对世界坐标（`BaseWorldZ` 等）。生成与流送的代码完全不看地形 actor 自己的 transform。
但生成出来的顶点位置是以绝对世界坐标烘进顶点里的，渲染时仍会乘上该 primitive 的 `LocalToWorld`
（`FVoxelSceneProxy` 里的 `Element.PrimitiveUniformBuffer = GetUniformBuffer()`）；碰撞用的
`UProceduralMeshComponent` 又是附着在地形组件上的（`SetupAttachment(this)`），会继承同一个 transform。

所以只要 actor 的 transform 不是单位变换，就会出现：

* 画出来的地形以及它的碰撞，整体偏离了它们赖以生成的那套区块网格；
* `ApplyEdit` 写进了**错误的区块** —— 射线命中点属于被平移后的表面，而区块查找不属于它，
  于是挖掘/填充看起来总是偏离鼠标位置；
* 剔除 / 阴影剔除的包围盒不对，因为 `CalcBounds()` 返回的是累加出来的 `LocalBounds`，用的是绝对世界坐标。

如果你想把可玩区域放在别处，**不要移动这个 actor**：网格在各个方向都是延伸的，区块坐标可以是负数，
所以只要把 **PlayerStart / pawn 出生点**放到你想玩的地方，再用 `BaseWorldZ` 调地形高度即可。
`AVoxelInteractionActor` 可以随意摆放 —— 它是从玩家视点射线的，它自己的位置无关紧要。

---

## 5. 用鼠标挖 / 填

1. **Place Actors → 搜索 "VoxelInteractionActor"**（类 `AVoxelInteractionActor`，一个可直接放置的
   C++ Actor）→ 放到关卡里任意位置。
2. 运行 PIE 并点击地形：

   | 输入 | 行为 |
   |---|---|
   | **鼠标左键**（按住） | 挖掉实体（`ApplyEdit(..., bIsAdd = false)`） |
   | **鼠标右键**（按住） | 添加实体（`ApplyEdit(..., bIsAdd = true)`） |

   该 Actor 从玩家相机视点沿视线方向做射线检测（`ECC_Visibility`，忽略受控 pawn），并在命中点应用
   编辑，命中点会沿视线再推进 `max(EditRadius * 0.5, 50)` 个单位，确保笔刷一定能击穿原有表面。

3. 属性（Details 面板）：

   | 属性 | 默认值 | 含义 |
   |---|---|---|
   | `MaxTraceDistance` | `1000.0` | 从相机出发的射线长度，单位 cm |
   | `EditRadius` | `150.0` | 笔刷半径，单位 cm |
   | `EditCooldown` | `0.1` | 按住按键时两次编辑之间的最小间隔秒数 |

   这里**不需要**配置输入映射：该 Actor 通过
   `APlayerController::IsInputKeyDown(FKey("LeftMouseButton" / "RightMouseButton"))` 直接轮询鼠标按键。

---

## 6. 推荐的起始数值

用于第一个场景（以下数值都在 `UVoxelTerrainComponent` 上）：

```
TerrainMaterial          = 任意景观/地形材质（插件自带一个）
LOD0RadiusChunksXY       = 8      (8 个区块 × 6400 cm ≈ 每个水平方向 51 m)
LOD0RadiusChunksZ        = 2
UnloadDelay              = 2.0
bGenerateCollision       = true
CollisionRadius          = (1, 1, 1)
Generator Settings:
  BaseWorldZ             = 1600
  HillHeight             = 2000
  NoiseFreq              = 0.00035
  Octaves                = 5
  Lacunarity             = 2.0
  Persistence            = 0.5
  Seed                   = 1337
  CaveStrength           = 600
  CaveThreshold          = 0.15
```

想看更远就加大 `LOD0RadiusChunksXY`（开销随半径的立方增长）；只在玩家近处需要碰撞就调小
`CollisionRadius`。

---

## 7. 接下来读什么

* `Configuration_Reference_ch.md` —— 每个属性的类型、默认值、有效范围。
* `Blueprint_Reference_ch.md` —— 在 Blueprint 里使用地形。
* `C++_API_Reference_ch.md` —— 自定义生成器、读取生成的网格、线程规则。
* `Architecture_and_Performance_ch.md` —— 流送 / 渲染 / 碰撞管线是如何工作的。
