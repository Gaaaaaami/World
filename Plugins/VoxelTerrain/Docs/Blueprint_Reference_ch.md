# Blueprint 参考（Blueprint Reference）

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

> 本文是 `Blueprint_Reference_en.md` 的中文版本，两文件内容一一对应。

在 Blueprint 里使用地形能做到什么程度。**Blueprint 支持属于规划中的功能，当前版本只实现了一部分** ——
在决定做纯 Blueprint 项目之前，请先读 §1 的支持状态表。

---

## 1. 暴露给 Blueprint 的内容

> **支持状态：部分可用。** Blueprint 支持已计划但尚未完成。本节列出的函数、可写属性和 Class Defaults
> 属性在当前构建中都已实现、可用；最后那张表里的内容属于计划中、目前只有 C++ 能用（植被则是完全尚未
> 实现）。请把本节当作“Blueprint 今天到底能做什么”的权威清单。

### 函数

| 节点 | 所在类 | 签名 | 说明 |
|---|---|---|---|
| **Apply Edit** | `UVoxelTerrainComponent` | `ApplyEdit(WorldPos : Vector, Radius : float, bIsAdd : bool)` | `BlueprintCallable`。球形笔刷。`bIsAdd = true` 添加实体，`false` 挖除。游戏线程，任何运行在游戏线程上的 Blueprint 都可以安全调用。 |
| **StreamTick**（事件） | `UVoxelTerrainComponent` | `StreamTick()` | `BlueprintNativeEvent`：在该组件的 Blueprint 子类里覆写。勾选 **Call Parent Function** 以保留内置的加载/卸载逻辑。每约 0.16 秒运行一次。 |
| 继承来的 **Reregister Component**、**Set Visibility**、**Detach/Attach**、**SetCollisionEnabled** 等 | `UPrimitiveComponent` | 引擎节点 | 在运行时改 `TerrainMaterial` 之后很有用；或者你想自己关掉碰撞时也会用到。 |

### 可以在 Blueprint 图表里读写的属性（`BlueprintReadWrite`）

| 属性 | 类型 |
|---|---|
| `TerrainMaterial` | `Material Interface`（运行时改完后要调用 *Reregister Component*） |
| `LOD0RadiusChunksXY`、`LOD0RadiusChunksZ` | `int32` |
| `UnloadDelay` | `float` |
| `bGenerateCollision` | `bool` |
| `CollisionRadius` | `IntVector` |
| `VoxelGeneratorClass` | `Class (Child of VoxelGenerator)` |
| `MaxTraceDistance`、`EditRadius`、`EditCooldown`（在 `AVoxelInteractionActor` 上） | `float` |

### 只能在 **Class Defaults** 里设置的属性（`EditAnywhere`，图表不可写）

`NoiseLayers`、`NoiseLayers3D`、`BiomeTexture`、`VegetationConfigs`。噪声层和生态贴图只在
`BeginPlay()` 中被转换一次成 CPU 端 float 数组，所以在图表里设置它们不会有任何效果 —— 这也是它们没有
被标记为 `BlueprintReadWrite` 的原因。请在 Blueprint 子类的 **Class Defaults** 里设置（见 §2），修改后
重启关卡 / 重新注册组件。

例外是 `FVoxelGeneratorSettings`（生成器的 `Settings`）：它**确实是** `BlueprintReadWrite`，并且每生成
一个区块都会重新读取，所以在图表里修改会影响“那一刻之后”生成的区块（已经常驻的区块只会被 `ApplyEdit`
重新生成网格）。

### 目前 Blueprint 还拿不到的功能（计划中 / 仅 C++）

| 图表里缺什么 | 原因 | 变通做法 |
|---|---|---|
| 自定义密度与噪声函数 —— `SampleDensityWithSurface`、`Fbm`、`Fbm2D`、`TexFbm2D`、`TexFbm3D` | 普通 C++ `virtual`，**刻意没有**做成 `BlueprintNativeEvent`：它们每个体素都会被调用 | 用 C++ 派生 `UVoxelGenerator`，再在其上暴露你自己的 `BlueprintCallable` 参数 |
| 流送 / 网格状态 —— `ChunkMeshes`、`ChunkVoxelData`、`ChunkLastActiveTime`、`ChunkVersions`、`RequestedChunks`、`LocalBounds` | 普通 C++ 成员（没有 `UPROPERTY` / `UFUNCTION`），所以不存在 Blueprint 节点 | 在 C++ 里打日志，或在 `UVoxelTerrainComponent` 的 C++ 子类里加访问器 |
| 碰撞池控制 —— `PrewarmCollisionPool`、`AcquireCollisionComponent`、`ReturnCollisionComponent` | 仅 C++ 方法 | 调小 `CollisionRadius`，或在 C++ 子类里调用池接口 |
| 运行时替换噪声层 / 生态贴图 | 层数据在 `BeginPlay()` 中被烘成 CPU 数组 | 在 Class Defaults 里设好并重启 |
| 纯 Blueprint 的生成器（带新形状逻辑的 `UVoxelGenerator` Blueprint 子类） | Blueprint 子类只能改 `Settings`，不能改采样函数 | 用 C++ 生成器子类 |
| 植被（虽然 `BiomeTexture` / `VegetationConfigs` 是可编辑的） | 把实例推入 HISM 池的游戏线程部分在当前构建里还是空的 —— **Blueprint 和 C++ 都不会生成任何东西** | 当前无法从 Blueprint 使用；实验性的 C++ 开关见 `Troubleshooting_and_Limitations_ch.md` §2.2 |

如果你的设计方案需要上面这张表里的任何一项，请规划一个包装本插件的 C++ 模块，而不是纯 Blueprint 实现。

---

## 2. 推荐的 Blueprint 搭建方式

### 2.1 组件 Blueprint（推荐用于玩法项目）

1. Content Browser → **Add → Blueprint** → *Component* → 父类选 **`VoxelTerrainComponent`**
   → 命名为 `BP_VoxelTerrainComp`。
2. **Class Defaults**：
   * `Terrain Material` → `/VoxelTerrain/Material/Mat_DefaultDyniamicLandscape_Inst`（或你自己的）
   * `Noise Layers` → 元素 0 → `Texture` = `/VoxelTerrain/Textures/T_Perlin_Mask`
   * `Noise Layers 3D` → 元素 0 → `Texture` = `/VoxelTerrain/Textures/VT_PerlinWorley_Balanced`
   * `Voxel Generator Class` → 你自己的 `UVoxelGenerator` 子类，或保留默认的 `UVoxelGenerator`
3. 打开一个专门的 **`BP_World` Actor Blueprint**（**Level Blueprint 不能挂组件**）→ **Add Component**
   → `BP_VoxelTerrainComp`。因为它是 `UPrimitiveComponent`，会附着在该 actor 的根组件之下。把
   `BP_World` 放进关卡时保持在 **Location (0, 0, 0)、Rotation (0, 0, 0)、Scale (1, 1, 1)** ——
   见 `Getting_Started_ch.md` §4：区块 / 体素网格与烘好的顶点坐标都是绝对世界空间量，而渲染时仍会
   应用组件的 transform，所以宿主 actor 必须保持单位 transform。
   **不要把地形挂到你的 pawn 上**（也不要挂到任何会移动或旋转的 actor 上）：整片地形会被宿主的
   transform 平移，而生成、流送和 `ApplyEdit` 仍然按绝对世界坐标工作，结果就是地形看起来整体偏移、
   编辑落在错误的区块里。
4. 编译、运行。地形会在 pawn 周围流式生成。

插件已经自带 `BP_VoxelTerrainComponent`（现成的组件 Blueprint，示例噪声贴图和材质都已赋好）和
`BP_VoxelTerrain`（一个已经加了该组件的 Actor）。想立刻测试就把 **BP_VoxelTerrain** 拖进关卡（或者直接
打开 `/VoxelTerrain/Maps/DemoMap`，里面已经配好了一切）—— 组件 Blueprint 本身不能放进关卡，只能附着到
actor 上。

### 2.2 添加鼠标编辑 Actor

`AVoxelInteractionActor` 带 `Blueprintable`：

* **Place Actors → Voxel Interaction → VoxelInteractionActor**，或者
* **Add → Blueprint → Actor → 父类选 `VoxelInteractionActor`**（例如再加上手柄输入）。

鼠标左键挖、右键填。只有被相机射线命中的地形会被编辑 —— 被命中的 actor 必须带有
`VoxelTerrainComponent`（碰撞代理就附着在它上面，所以射线命中的就是地形 actor）。

---

## 3. Blueprint 示例

### 3.1 在玩家视线处挖掘（用自己的输入替代辅助 Actor）

在你的 Pawn Blueprint 里，绑定动作 `Dig` →

```
Get Player Controller → Get Player View Point   (Out Location, Out Rotation)
Branch by direction  → Line Trace Single by Channel (Visibility), ignore self
   Found? → As Actor → Find Component by Class (VoxelTerrainComponent)
              → Apply Edit(WorldPos = Hit Location + direction*75, Radius = 200, bIsAdd = false)
```

另一个动作把 `bIsAdd = true`，就能把挖开的洞填回去。

### 3.2 支持地形的投射物命中

```
On Hit (Event Hit)
  → Does Hit Have Look-Up Info? / cast the hit actor
  → Find Component by Class (VoxelTerrainComponent)
  → Apply Edit(Hit Location, 300, false)        // explosion crater
  → Apply Edit(Hit Location + (0,0,350), 120, true)   // rim
```

### 3.3 玩家飞行时调整流送

在 Tick 里（或在状态切换时）：

```
Set LOD0 Radius Chunks XY  = 14
Set LOD0 Radius Chunks Z   = 4
Set Collision Radius       = (2, 2, 2)
```

这些值会在下一次流送拍（≤ 0.16 秒后）被重新读取，所以随时都可以改。

### 3.4 覆写 `StreamTick`（调试 / 自定义预算）

在 `VoxelTerrainComponent` 的 Blueprint 子类里实现 **StreamTick** 事件：

```
Event StreamTick
  → 自己维护一个计数器 / Print String        // 可选的调试（注意 ChunkMeshes 未暴露给 Blueprint）
  → Call Parent Function                      // 保留加载/卸载逻辑
```

---

## 4. 在 Blueprint 中安全使用 API 的注意事项

* `ApplyEdit` 是同步的：一次调用就会在游戏线程上重新生成受影响区块的网格。逐帧调用时半径要克制
  （≤ 500 cm），或者把编辑拆到若干帧上执行。
* 编辑**未加载**的区块不会产生任何效果（该区块不常驻）。请在玩家附近编辑，或先加大
  `LOD0RadiusChunksXY/Z`。
* `UVoxelGenerator` 带 `Blueprintable`，所以你可以建一个 Blueprint 子类并修改它的 `Settings`
  （在 Class Defaults 改，或运行时改 —— `Settings` 是 `BlueprintReadWrite`，且每个区块生成时都会重新
  读取）；但覆写 `SampleDensityWithSurface` 需要 C++（它是每个体素都会调用的虚函数，刻意没有做成
  `BlueprintNativeEvent`），因此**完全由 Blueprint 定义的自定义生成器目前不受支持**。
* 未使用也未暴露任何过时 API：碰撞网格用当前 UE 5.x 的
  `CreateMeshSection_LinearColor` 构建，而不是已被取代的 `CreateMeshSection` 颜色版本。

---

## 5. 可复用的内容资产

| 资产 | 路径 | 用途 |
|---|---|---|
| `BP_VoxelTerrain` | `/VoxelTerrain/BP/BP_VoxelTerrain` | 示例 **Actor**，已带地形组件（可放进关卡） |
| `BP_VoxelTerrainComponent` | `/VoxelTerrain/BP/BP_VoxelTerrainComponent` | 已配置好的地形**组件**蓝图（须附着到 actor） |
| `Mat_DefaultDyniamicLandscape`（及 `_Inst`） | `/VoxelTerrain/Material/` | 地形材质（使用顶点色 + 世界位置） |
| `Mat_Debug` | `/VoxelTerrain/Material/` | 调噪声 / UV 平铺时可视化顶点色与 UV |
| `T_Perlin_Mask` | `/VoxelTerrain/Textures/` | 2D 高度噪声层 |
| `VT_PerlinWorley_Balanced` | `/VoxelTerrain/Textures/` | 用于洞穴的 3D 体积噪声层 |
| `Icon128.png` | `/VoxelTerrain/Resources/` | 插件磁贴图标 |
| `DemoMap` | `/VoxelTerrain/Maps/DemoMap` | 现成的示例关卡：原点处的 `BP_VoxelTerrain` + `AVoxelInteractionActor` + `DirectionalLight` + `PlayerStart` |
| `WorldAlignedTexture_TextureBombing` | `/VoxelTerrain/Material/MaterialFunction/` | `Mat_DefaultDyniamicLandscape` 使用的材质函数 —— 要把地形材质拷到自己的工程里时，需要一并拷 |
