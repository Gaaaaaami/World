# 架构与性能（Architecture and Performance）

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

> 本文是 `Architecture_and_Performance_en.md` 的中文版本，两文件内容一一对应。

本文件所有内容描述的都是当前发布代码**实际**的行为（UE 5.8，Win64）。

---

## 1. 管线总览

```
          ┌──────────────────────────── game thread ────────────────────────────┐
          │                                                                     │
FTSTicker 0.16s ──► StreamTick()                                                │
          │            │  collect candidate chunks around the pawn              │
          │            │  sort by distance, dispatch ≤ budget                  │
          │            ▼                                                        │
          │      SpawnChunkAsyncTask(Key, Version)                              │
          │            │  (weak ptrs + by-value payload)                       │
          │            ├──────────────────────► thread pool ────────────────┐   │
          │            │                          GenerateChunk (67³ density)│  │
          │            │                          GenerateRegular (marching) │  │
          │            │                          world offset + planar UV   │  │
          │            │                          bounds                     │  │
          │            │        AsyncTask(GameThread) ◄──────────────────────┘  │
          │            ▼                                                        │
          │      OnChunkGenerated(Key, Mesh, VoxelData, Version)               │
          │            │  version guard → ChunkMeshes / ChunkVoxelData         │
          │            │  LocalBounds += Mesh->Bounds                          │
          │            ▼                                                        │
          │      ENQUEUE_RENDER_COMMAND(AddVoxelChunk)                         │
          │                                                                     │
FTSTicker 0.33s ──► ProcessCollisionQueue()  (pool of UProceduralMeshComponent)│
          │                                                                     │
ApplyEdit() ──► SDF stamp into ChunkVoxelData (+ halo into 26 neighbours)      │
          └───────► GenerateRegularPartial → bounds → ENQUEUE_RENDER_COMMAND   │
                    → CreateMeshSection_LinearColor on the chunk's PMC          │
                                                                                │
          ┌─────────────────────────── render thread ───────────────────────────┘
          │ FVoxelSceneProxy: per-chunk FPositionVertexBuffer / FStaticMeshVertexBuffer
          │                   / FColorVertexBuffer / FRawStaticIndexBuffer / FLocalVertexFactory
          └ GetDynamicMeshElements: 1 FMeshBatch per chunk per visible view
```

流程图对应关系：0.16 秒 ticker 触发 `StreamTick()` 收集 pawn 周围候选区块、按距离排序、在预算内派发
异步任务；线程池完成「密度生成 → marching → 世界偏移与平面 UV → 包围盒」后回到游戏线程的
`OnChunkGenerated()`，做版本校验、写入缓存、扩展包围盒，再通过 `ENQUEUE_RENDER_COMMAND` 把网格交给渲染
线程。0.33 秒 ticker 驱动碰撞池维护；`ApplyEdit()` 则完全走同步路径（写体素 + halo → 局部重网格化 →
推送渲染代理 → 更新该区块的 `UProceduralMeshComponent` 分段）。

**没有逐帧的组件 Tick**：`PrimaryComponentTick.bCanEverTick = false`。流送与碰撞维护都挂在
`FTSTicker::GetCoreTicker()` 的句柄上，并在 `EndPlay()` 中移除。

---

## 2. 流送（`StreamTick_Implementation`）

1. **锚点**：`World->GetFirstPlayerController()` → `GetPawnOrSpectator()` → `GetActorLocation()`。
   没有 pawn 就没有流送（这就是没有 PlayerStart 的空关卡什么都不会出现的原因）。
2. **候选**：在 `±LOD0RadiusChunksXY`（X、Y）与 `±LOD0RadiusChunksZ`（Z）的盒子内，所有既不常驻也
   尚未请求的区块。已经常驻的区块只刷新 `ChunkLastActiveTime`。
3. **预算**：`MaxRequestsPerTick` = **8**；pawn 速度 `> 2000 cm/s`（`SpeedSq > 4 000 000`）时为 **16**；
   `> 3162 cm/s`（`SpeedSq > 10 000 000`）时为 **24**。只有候选数量超过预算时才做距离排序，因此最近的
   空洞优先补上。
4. **卸载**：当区块中心在任一轴上超出 `(radius + 1)` 个区块，**并且**已闲置超过 `UnloadDelay` 秒时，
   该区块被回收。回收会释放 CPU 侧网格、体素缓存、版本条目、请求标记、碰撞代理（归还池），以及通过
   `RemoveChunk_RenderThread` 释放渲染线程缓冲区。

固定预算带来的结果：传送之后，地形会在若干拍内**由内向外**逐步补满（每拍最多 24 个区块 / 0.16 秒）。
如果 pawn 在区块边界来回移动时出现区块闪烁，请加大 `UnloadDelay`。

---

## 3. 生成开销（`UVoxelGenerator::GenerateChunk`）

每个区块：**67 × 67 × 67 = 300 763** 次密度求值（64³ 内部 + halo）。

* `TexFbm2D`（高度场）**每列只求值一次**：67 × 67 = 4 489 次。
* 洞穴遮罩每个体素用一次廉价的 `FMath::PerlinNoise3D`；昂贵的 3D 贴图查找（`TexFbm3D`，两次）
  **只在洞穴遮罩激活处**执行。
* 输出是 `int8` 权重网格 —— 没有浮点存储。

每个常驻区块的 CPU 内存：

| 数据 | 大小 |
|---|---|
| 体素缓存 `FVoxelChunkData`（300 763 × `sizeof(FVoxel)` = 2 B） | ≈ 588 KB |
| `SurfaceGrid`（67² × 4 B） | ≈ 18 KB |
| 网格（`FVoxelMeshData`） | 取决于表面积：位置 12 B + 法线 12 B + UV 8 B + 顶点色 4 B，每个索引 4 B |

表面穿过某个区块时通常产生数万三角形；完全空或完全实心的区块一个三角形都不产生（网格化器只输出被
穿越的单元）。每个常驻区块还会在 GPU 上增加约 48 B/顶点（位置 12 + 切线/UV 静态 VB 32 + 颜色 4）以及
4 B/索引。`FVoxelSceneProxy::GetMemoryFootprint()` 报告的量是同样的总和**除去颜色缓冲** —— 它累加的是
`sizeof(*this)` + 位置顶点 12 B + 静态 VB 顶点 32 B + 索引 4 B。

---

## 4. 网格化（`FTransvoxelMesher`，Transvoxel regular cells）

* 每个单元根据其 8 个角权重的符号，被归类到 MIT Transvoxel 查找表（`Source/ThirdParty/Transvoxel/Transvoxel.h`）
  256 个 `regularCellClass` 条目之一；随后由 `regularVertexData` / `regularCellData` 给出该情形的
  边/顶点配置。整块扫描会访问 `64³ = 262 144` 个单元，每个单元只做一次查表而不是逐情形分支。
* 顶点位置沿被穿越的边由两个角权重插值得到，法线由密度梯度导出，顶点色来自 `ComputeColor()`
  （生态/深度混合：森林 / 沙漠 / 土壤 / 岩石）。
* `GenerateRegularPartial` 把扫描限制在一个单元范围（`CellMin`…`CellMax`）内，因此半径为 *r* 的编辑只
  重建该区块受影响的外壳，而不是全部 262 144 个单元。
* **只生成 regular 单元。** 发布代码从不调用 transition 单元表，因此不做任何 LOD 拼接（见
  `Troubleshooting_and_Limitations_ch.md`）。

---

## 5. 编辑（`ApplyEdit`）

1. 搜索范围：`Radius + 150 cm`（`Scale = VoxelSize · 1.5` 就是 SDF 的平滑带宽度）。
2. 访问所有与该盒子重叠的 LOD0 区块；在每个区块内部把体素范围夹到区块内部。
3. 每个体素：计算到笔刷中心的 `Dist` → SDF（添加时 `Dist - Radius`，挖除时 `Radius - Dist`）→
   权重 `clamp(SDF / 150, -1, 1) · 127`，再与已有权重合并（添加取 `min`，挖除取 `max`），因此编辑是
   累积而不是覆盖。
4. 距区块边界 2 个采样点以内的体素权重也会写入相邻区块的 **halo**，这就是编辑后区块边界仍然 watertight
   的原因。
5. 每个被改脏的区块（以及接收到 halo 写入的最多 26 个邻居）加入 `TouchedChunks`，版本号递增，并在
   **游戏线程上同步**用 `GenerateRegularPartial` 重新网格化；包围盒重算，渲染代理与碰撞
   `ProceduralMeshComponent` 分段在同一次调用里更新。

开销增长规律：体素工作量按 `O((Radius + 150)³)` 增长。按示例设置 `EditRadius = 150`，搜索半径是
300 cm，即每次编辑约 `7³ = 343` 个体素采样 —— 便宜到可以按住鼠标不放。600 cm 笔刷搜索 750 cm，
约 `17³ ≈ 4 900` 次采样，还要重网格化一个明显更大的外壳，所以不要从多个来源逐帧调用它。

---

## 6. 碰撞池

* `BeginPlay()` 预热 **256** 个 `UProceduralMeshComponent`：`RF_Transient`，附着到地形组件上，
  `SetHiddenInGame(true)`、`SetVisibility(false)`、`ECC_WorldStatic`、阻挡所有通道、不产生 overlap
  事件、`bUseAsyncCooking = true`、`bUseComplexAsSimpleCollision = true`，初始碰撞为 `NoCollision`。
* `ProcessCollisionQueue()`（0.33 秒 ticker）释放在 `CollisionRadius` 盒子之外的代理，并为盒子内的
  常驻区块创建代理，每个区块一次 `CreateMeshSection_LinearColor(0, …)`。
* 编辑绕过队列：`ApplyEdit` 立刻刷新受影响区块的碰撞分段，所以你不会从刚挖开的洞里掉下去。
* 池耗尽时 `AcquireCollisionComponent()` 返回 `nullptr` —— 该区块这一轮就没有碰撞（下一拍会重试）。
  256 个条目覆盖 `CollisionRadius` = (1,1,1)（27 个区块）还有非常大的余量。

complex-as-simple 碰撞意味着物理场景直接 cook 原始三角网格：有利于精确的挖掘手感，但比凸包更贵。
如果几米之外不需要碰撞，请调小 `CollisionRadius`。

---

## 7. 渲染

* 整个地形只有一个场景代理：没有逐区块的 actor/组件需要注册，没有 static mesh 资产，没有 HLOD。
* 每个区块一套：`FPositionVertexBuffer`、`FStaticMeshVertexBuffer`（1 组 UV，切线由法线生成）、
  `FColorVertexBuffer`、`FRawStaticIndexBuffer`（32 位）、`FLocalVertexFactory`。
* `GetDynamicMeshElements` 在每个可见视角下为每个区块输出一个 `FMeshBatch`；阴影 pass 用阴影剔除视锥
  做包围盒剔除，否则用 `View->ViewFrustum`。
* Relevance：dynamic + shadow + main pass + opaque；`bStaticRelevance = false`、
  `bCastStaticShadow = false`、`bCastDynamicShadow = true` —— 也就是说地形上**没有烘焙的静态光照**；
  请使用动态天空光照或支持它的灯类型。

---

## 8. 度量它（改参数之前先做这一步）

| 问题 | 工具 |
|---|---|
| 帧开销在生成、渲染还是碰撞？ | **Unreal Insights**（trace 游戏线程 + `Async` 线程），或 `stat unit` + `stat scenerendering` |
| 有多少区块常驻？ | `UVoxelTerrainComponent::ChunkMeshes.Num()` —— **仅 C++**：该 map 没有 `UPROPERTY`/`UFUNCTION`，因此没有对应的 Blueprint 节点。在 Blueprint 的 `StreamTick` 覆写里请自己维护一个计数器，或在 C++ 子类里加一个 `BlueprintCallable` 访问器。 |
| 每个区块多少几何量？ | `Mesh->Positions.Num() / Indices.Num()`；`FVoxelSceneProxy::GetMemoryFootprint()` |
| 渲染线程开销 | 对地形的 draw call 用 `ProfileGPU` |
| Cook / 打包行为 | 打包一个含地形的关卡，检查 `LogVoxelTerrain` 关于噪声贴图格式的警告 |

如果帧预算紧张，建议的起手调整：`LOD0RadiusChunksXY` 8 → 6，
`CollisionRadius` (1,1,1) → (1,1,0) 或 (0,0,0)（纯视觉地形），减少 `Octaves`，
`CaveThreshold = 1.0` 完全关闭洞穴路径（它会去掉 3D 贴图查找）。

---

## 9. 扩展插件时需要知道的设计要点

* 区块 key 是 LOD0 整数坐标；`LOD` 是 key 的一部分，所以未来的 LOD 系统可以在同一区域同时保留多个
  分辨率。当前流送代码永远只请求 `LOD = 0`。
* `VoxelConfig::PaddedStride`（±1 的 halo）既是跨边界编辑可行的原因，也是边界网格正确的原因；如果你
  自己写生成器，必须把 halo 也填上，而不只填 64³ 的内部。
* `ChunkVersions` 是判定“结果过期”的唯一依据。你添加的任何自定义异步路径都应照抄这个模式：派发时
  捕获版本，如果版本已经前进就丢弃结果。
* 两个池（碰撞池、HISM 池）都是 `UPROPERTY` 数组，因此在池中被持有的组件不会被 GC 回收。
