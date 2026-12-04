# 故障排查与已知限制（Troubleshooting and Limitations）

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

> 本文是 `Troubleshooting_and_Limitations_en.md` 的中文版本，两文件内容一一对应。

本文件明确说明当前发布构建**做了什么**、**没做什么** —— 在围绕插件规划玩法之前请先读 **限制** 一节。

---

## 1. 故障排查

### “关卡里什么都没有”

| 原因 | 解决办法 |
|---|---|
| 世界里没有 pawn | 流送的锚点是 `GetFirstPlayerController() → GetPawnOrSpectator()`。请加一个 **PlayerStart** 和一个被控制的 pawn（Game Mode 需带默认 pawn）。 |
| `TerrainMaterial` 未设置 | 代理会退回 `UMaterial::GetDefaultMaterial(MD_Surface)`：几何体存在但看起来发平。请指定一个材质。 |
| 你试图把 `BP_VoxelTerrainComponent` 放进关卡 | 组件不是 Actor —— 既不能拖进关卡，也不会出现在 **Place Actors** 里。请放置 `BP_VoxelTerrain`（示例 Actor），或把 `BP_VoxelTerrainComponent` 加到你自己的某个 actor 上。 |
| 组件被加到了一个不会执行 `BeginPlay` 的 actor 上 | `StreamTick`、两个池以及噪声加载都在 `BeginPlay()` 里启动。组件必须位于一个运行中世界里已注册的 actor 上（不是蓝图预览里）。 |
| 日志里出现关于贴图的 `LogVoxelTerrain: Error/Warning` | 见下面“打包后噪声贴图效果不同”。 |
| 相机离你预期的原点区域太远 | 流送跟随 pawn；区块只存在于 `LOD0RadiusChunksXY/Z` 范围内。移动 pawn 或加大半径。 |

### “我挖的地方和地形对不上 / 编辑落在了错误的位置”

* 地形 Actor 必须保持在 **Location (0, 0, 0)、Rotation (0, 0, 0)、Scale (1, 1, 1)**。区块与体素坐标都是
  绝对世界坐标，但烘进顶点的世界空间坐标仍会被乘以组件的 `LocalToWorld`，而碰撞代理又继承了它
  （`SetupAttachment(this)`）。因此一旦挪动 `BP_VoxelTerrain`，几何体就会相对区块网格偏移，
  `ApplyEdit` 于是写进了错误的区块，`CalcBounds()` 也不再与画面上的地形一致。见
  `Getting_Started_ch.md` §4「位置：地形 Actor 必须放在世界原点」。
* 想挪可玩区域，请改 **PlayerStart / pawn 出生点** —— 区块坐标可以为负数，网格本来就覆盖任意出生点
  周围。

### “地形出现得很慢 / 传送之后还有空洞”

每个流送拍的请求预算是固定的（按 pawn 速度为 8、16 或 24）。长距离传送后，最近的区块会先补上。
`LOD0RadiusChunksXY/Z` 只调到需要的程度即可；当玩家停在区块边界附近来回抖动时，用 `UnloadDelay`
（2…5 秒）来抑制反复加载/卸载。

### “我会从刚挖开的地形里掉下去 / 完全没有碰撞”

* `bGenerateCollision` 必须为 `true`（默认如此）。
* 碰撞只存在于 pawn 周围 `CollisionRadius` 盒子（以区块为单位）之内；盒子之外的区块只有视觉、没有碰撞。
  加大 `CollisionRadius`（实际有用的上限约 (2,2,2)）。
* 池预热了 256 个组件；如果一个场景需要同时有更多的可碰撞区块，自己调用 `PrewarmCollisionPool(N)`
  （C++），或者减小 `CollisionRadius`。
* 碰撞按 **complex** 方式 cook（`bUseComplexAsSimpleCollision = true`），因此它精确贴合挖出的表面，
  但比凸体原语更贵。

### “点击地形没有任何反应”

* 必须存在一个 `AVoxelInteractionActor`（或者你自己调用 `ApplyEdit`）。
* 射线只会编辑**被命中 actor** 上的 `UVoxelTerrainComponent`。如果碰撞是关闭的，射线什么都命中不到 →
  不会编辑。如果先命中了别的东西（一面墙、挡住 `ECC_Visibility` 的大型 trigger volume），检查的就是
  那个 actor。
* 编辑点会被推到命中点前方 `max(EditRadius·0.5, 50)` cm 处；如果你自己调用 `ApplyEdit` 并且点恰好在
  表面上，请把它往里推一点，否则 SDF 平滑带可能只产生非常浅的变化。

### “打包后噪声贴图效果不同”

在打包构建中插件读取的是 **已 cook 的** mip 0，它必须是 CPU 可读的：

1. 把贴图的 **Compression Settings** 设为 `TC_Grayscale` 或 `TC_UNORM`（BC 压缩格式会被跳过，并打印
   `LogVoxelTerrain` 警告）。
2. **噪声层**保持**方形**（2D）或**立方**（体积），每条边**至少 4** —— 更小的层会被静默跳过。
   生态贴图只要求方形（没有 4 像素的下限）。
3. sRGB 开或关都可以；当资产被标记为 sRGB 时插件会做线性化，因此编辑器与打包结果一致。

### “打包后材质丢失 / 变粉”

地形由自定义场景代理渲染，因此材质是通过 `GetUsedMaterials()`（已实现）以及 `BeginPlay` 中的
`EnsureIsComplete()` 被引用的。如果你在运行时替换 `TerrainMaterial`，请调用 `ReregisterComponent()`
以创建新的代理。请把材质保留在插件内容里（或另一个会被 cook 的资产里），让 Cooker 能看到它。

### “复制插件之后编译报错”

* 插件文件夹必须命名为 `VoxelTerrain`（模块名和 `VOXELTERRAIN_API` 都由它派生）。
* C++ 工程：把 `"VoxelTerrain"` 加入 `PublicDependencyModuleNames`，然后重新生成工程文件。
* 如果找不到 `Source/ThirdParty/Transvoxel/Transvoxel.h`，`VoxelTerrain.Build.cs` 必须保留

  ```csharp
  PrivateIncludePaths.Add(Path.Combine(ModuleDirectory, "..", "ThirdParty", "Transvoxel"));
  ```

---

## 2. 已知限制（截至发布的 UE 5.8 构建，描述准确）

### 2.1 LOD —— 有每区块 LOD 的数据结构，没有无缝拼接

* `FChunkKey` 里含 `LOD`，`UVoxelGenerator::GenerateChunk` 会把采样步长按 `2^LOD` 缩放，区块世界偏移也
  按 `2^LOD` 缩放 —— 但 `FTransvoxelMesher::GenerateRegular` 无论 `LOD` 是多少，都按
  `VoxelConfig::VoxelSize` 网格化单元，而 `StreamTick` 永远只请求 `LOD = 0`。
* 只生成 **regular** Transvoxel 单元。transition 单元表（`transitionCellClass`、`transitionCellData`、
  `transitionCornerData`、`transitionVertexData`）随包发布（它们是 MIT 数据集的一部分，并在
  `VoxelTerrain.cpp` 中用 `static_assert` 校验过），但没有任何网格化代码调用它们。
* **因此：** 当前构建不存在“无缝 LOD”/“无裂缝的 LOD 过渡”行为。多 LOD 地形不可用；唯一受支持的
  配置是相同 LOD 的相邻区块。

### 2.2 植被 —— 已实现但未启用

`OnChunkGenerated` 中的 `DispatchVegetationTask(Key, Mesh)` 调用被**注释掉了**，所以即使设置了
`BiomeTexture` 和 `VegetationConfigs` 也不会生成任何植物。支撑代码（生态贴图 CPU 读取、确定性散布、
预热 256 个组件的 HISM 对象池）都已存在并且可编译。

想自己试（不支持/实验性，改一行，需要 C++ 重新编译）：

```cpp
// VoxelTerrainComponent.cpp, OnChunkGenerated():
DispatchVegetationTask(Key, Mesh);   // was: // DispatchVegetationTask(Key, Mesh);
```

之后你还必须补上游戏线程侧的消费者，把返回的 `FVegetationInstanceData` 列表变成
`AcquireHISM(...)` + `AddInstance(...)` 调用；获取/归还的辅助函数已经存在。请把它当作开发预览，
不要当作已发布特性。

### 2.3 静态光照

`FVoxelSceneProxy` 设置 `bStaticRelevance = false` 和 `bCastStaticShadow = false`；地形不能使用烘焙
lightmap。请使用 SkyLight + DirectionalLight（动态），Lightmass 只用于关卡中其他静态物体。

### 2.4 平台

`VoxelTerrain.uplugin` 声明 `SupportedTargetPlatforms: ["Win64"]`，并且每个模块都有
`PlatformAllowList: ["Win64"]`；发布二进制是 Win64。代码中没有平台专有代码，但其他平台既未测试也
未发布，移植到其他平台需要你自己编译并验证（属于不受官方支持的做法）。

### 2.5 无导航更新，编辑不保存/加载

* 挖过的地形**不会**更新 `ANavMesh` / Detour 导航；AI 寻路不受编辑影响。
* 编辑只存在于内存中的体素缓存。卸载一个区块会丢弃它的编辑，重启关卡会从种子重新生成地形。
  持久化的体素存储尚未实现。

### 2.6 编辑路径是单线程的

`ApplyEdit` 在游戏线程上重新网格化受影响的区块（这正是碰撞能即时更新的原因）。大量同时发生的大编辑
（例如一轮 600 cm 笔刷的霰弹）会造成帧尖峰；请把每帧的编辑量控制得较小，或分摊到多帧。

### 2.7 Blueprint 支持 —— 已暴露，但尚未完成

当前可用的 Blueprint 接口是：示例 `BP_VoxelTerrain` Actor、`BlueprintReadWrite` 的调参属性、
`BlueprintCallable` 的 `ApplyEdit` 节点、`BlueprintNativeEvent` 的 `StreamTick` 覆写、可以对
`UVoxelTerrainComponent` / `UVoxelGenerator` / `AVoxelInteractionActor` 建 Blueprint 子类，以及生成器的
`Settings`。

仍然是仅 C++（已计划、尚未提供 Blueprint 节点）：覆写自定义生成器的密度 / 噪声采样函数、读取区块各
map 和 `LocalBounds`、碰撞池 API、以及运行时替换噪声 / 生态贴图。换句话说：核心 API 对 Blueprint
友好，更深层的控制需要 C++。完整表格见 `Blueprint_Reference_ch.md` §1。

---

## 3. 日志类别

* `LogVoxelTerrain` —— 模块日志类别（`VoxelTerrain.h` 中的 `DECLARE_LOG_CATEGORY_EXTERN`），用于
  噪声/生态贴图问题（Warning/Error）以及模块自检信息。
  在控制台用 `Log VoxelTerrain` 过滤，或在 `DefaultLog.ini` 里写 `LogVoxelTerrain`。
* 区块生成失败是刻意静默的（组件已销毁或版本过期的在途任务会被丢弃）；如果你怀疑有区块缺失，
  打印 `ChunkMeshes.Num()` 和 `RequestedChunks.Num()` —— 注意这两者是 C++ 成员，**只能从 C++**（例如在
  C++ 子类的 `StreamTick` 里）打印，Blueprint 里没有对应节点。
