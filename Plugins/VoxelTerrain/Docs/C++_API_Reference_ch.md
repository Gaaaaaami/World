# C++ API 参考（C++ API Reference）

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

> 本文是 `C++_API_Reference_en.md` 的中文版本，两文件内容一一对应。代码块保持原文。

模块名：**`VoxelTerrain`** · 导出宏：**`VOXELTERRAIN_API`** · 在你的游戏模块中添加：

```csharp
PublicDependencyModuleNames.AddRange(new string[] { "VoxelTerrain" });
```

头文件（全部位于 `Source/VoxelTerrain/Public/`）：

| 头文件 | 内容 |
|---|---|
| `VoxelTerrain.h` | 模块类 `VoxelTerrainModule`，日志类别 `LogVoxelTerrain` |
| `VoxelTerrainComponent.h` | `FVoxelNoiseLayerInfo`、`FVoxelNoiseLayer3DInfo`、`FVoxelVegetationConfig`、`UVoxelTerrainComponent` |
| `VoxelInteractionActor.h` | `AVoxelInteractionActor` |
| `VoxelGenerator.h` | `FVoxelGeneratorSettings`、`UVoxelGenerator`、`VOXEL_USE_NOISE_TEXTURE` |
| `VoxelSceneProxy.h` | `FVoxelSceneProxy` |
| `VoxelMeshData.h` | `FVoxelMeshData` |
| `VoxelVertexKey.h` | `FVertexPosKey`、`FEdgePosKey` ——网格器焊接时用的、也是各项检查度量时用的那个“位置位模式”同一把尺 |
| `VoxelChunkData.h` | `FVoxelChunkData` |
| `VoxelTypes.h` | `VoxelConfig`、`FChunkKey`、`FVoxel`、`FVoxelWeight`、`FVoxelEditTask`、`FVegetationInstanceData`、`FVoxelModificationMap` |
| `TransvoxelMesher.h` | `FTransvoxelMesher` |
| `ThirdParty/Transvoxel/Transvoxel.h` | MIT 查表数据（不属于插件 API） |

```cpp
#include "VoxelTerrainComponent.h"     // component + config structs
#include "VoxelInteractionActor.h"     // mouse editing actor
#include "VoxelGenerator.h"            // custom generators
#include "VoxelTypes.h"                // chunk key, voxel, constants
```

---

## 1. 线程约定（先读这一节）

| 工作 | 线程 |
|---|---|
| `ApplyEdit`、`StreamTick`、`OnChunkGenerated`、碰撞池调用、所有 `TMap`/`TSet` 成员 | **游戏线程** |
| `UVoxelGenerator::GenerateChunk`、`FTransvoxelMesher::*`、`CalculateVegetationForChunk` | **线程池**（`Async(EAsyncExecution::ThreadPool, …)`） |
| `FVoxelSceneProxy::*_RenderThread`、顶点工厂初始化、`GetDynamicMeshElements` | **渲染线程** |

实现中强制遵守的规则：

* 异步任务只捕获**弱指针**（`TWeakObjectPtr<UVoxelTerrainComponent>`、
  `TWeakObjectPtr<UVoxelGenerator>`）以及**按值 / `TSharedPtr<…, ESPMode::ThreadSafe>`** 的载荷。
  如果组件先被销毁，在途的任务会变成空操作。
* 结果先通过 `AsyncTask(ENamedThreads::GameThread, …)` 回到游戏线程，然后才会触碰
  `ChunkMeshes`、`ChunkVoxelData`、`ChunkVersions` 或场景代理。
* 每个区块都带一个版本号（`ChunkVersions`）；完成时版本已不再匹配的结果会被丢弃，因此在生成过程中
  发生的编辑总是优先。
* **不要**在后台线程里遍历 `ChunkMeshes` 等容器。

---

## 2. `UVoxelTerrainComponent`

```cpp
UCLASS(ClassGroup = Voxel, Blueprintable, meta = (BlueprintSpawnableComponent))
class VOXELTERRAIN_API UVoxelTerrainComponent : public UPrimitiveComponent
```

### 公有函数

| 签名 | 线程 | 说明 |
|---|---|---|
| `UVoxelTerrainComponent()` | 任意（构造） | 设置 `PrimaryComponentTick.bCanEverTick = false`、`CastShadow = true`、`bUseAsOccluder = false`、`VoxelGeneratorClass = UVoxelGenerator::StaticClass()`。 |
| `void ApplyEdit(const FVector& WorldPos, float Radius, bool bIsAdd)` | 游戏 | 球形笔刷。`BlueprintCallable`。把由 SDF 得到的权重写入所有重叠区块的体素缓存，**并对 26 个邻居区块写入 1 体素厚的 halo**，递增它们的版本号，同步重新生成网格（`FTransvoxelMesher::GenerateRegularPartial`），推送到场景代理，并刷新它们的碰撞分段。未加载的区块会被跳过。 |
| `void StreamTick()` | 游戏 | `UFUNCTION(BlueprintNativeEvent)`。流送心跳，由重复的 `FTSTicker` 每 **0.16 秒**调用一次（`TickHandle`）。支持在 Blueprint 里覆写（*Call Parent Function*）。 |
| `FIntVector WorldToBaseChunk(const FVector& WorldPos) const` | 任意 | 每轴执行 `FMath::FloorToInt(WorldPos.轴 / (ChunkSize · VoxelSize))`（即 `/ 6400`）；负坐标也正确。 |
| `void OnChunkGenerated(FChunkKey Key, TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe> Mesh, TSharedPtr<FVoxelChunkData> VoxelData, int32 Version)` | 游戏 | 完成回调。丢弃过期版本，保存网格/体素，扩展 `LocalBounds`，转发给场景代理。`OnChunkGenerated` 还带着 in-place 重网格分支：当这个 key 在 `RemeshingChunks` 里时，它把新生成的体素格子与被它替换的那份逐采样对比（`StreamDiag coverage gaps` 报告其中有多少不同），并从新网格重新 cook 碰撞。为什么这条路径发布是关的，见 `Architecture_and_Performance_ch` §2。 |
| `void SpawnChunkAsyncTask(const FChunkKey& Key, int32 CurrentVersion)` | 游戏 | 把「生成 → 网格化 → 世界偏移/UV/包围盒」派发到线程池。 |
| `void PrewarmCollisionPool(int32 PoolSize)` | 游戏 | 预创建 N 个隐藏 `UProceduralMeshComponent`（`BeginPlay` 默认 256）。 |
| `UProceduralMeshComponent* AcquireCollisionComponent()` | 游戏 | 从池中取一个，启用 `COLLISION_QUERY \| COLLISION_PHYSICS`。池空时返回 `nullptr`。 |
| `void ReturnCollisionComponent(UProceduralMeshComponent* PMC)` | 游戏 | `ClearAllMeshSections()`、关闭碰撞、归还到池。 |
| `void LoadNoiseTextureData()` | 游戏 | 把 `NoiseLayers` / `NoiseLayers3D` 读成 float 数组，并发布到 `UVoxelGenerator::GlobalNoiseLayers` / `GlobalNoiseLayers3D` —— 两半一起发布，经 `VoxelNoiseTables::Publish()`；直接赋值那两个静态变量会与正在采样它们的工作线程竞态（故障排查 §1）。 |
| `virtual FPrimitiveSceneProxy* CreateSceneProxy() override` | 渲染 | 总是返回 `new FVoxelSceneProxy(this, TerrainMaterial)` —— 当前发布的代码里没有预览世界或 `bDisableRender` 的特殊分支。 |
| `virtual FBoxSphereBounds CalcBounds(const FTransform& LocalToWorld) const override` | 渲染/游戏 | 返回 `LocalBounds`；尚未加载任何区块时返回 `FBoxSphereBounds(FBox(FVector(-100000), FVector(100000)))`，避免早期剔除把地形隐藏掉。 |
| `virtual void GetUsedMaterials(TArray<UMaterialInterface*>&, bool bGetDebugMaterials = false) const override` | 游戏/渲染 | 上报 `TerrainMaterial`；未设置时上报引擎默认表面材质 —— 这是让 Cooker 把材质保留在包里所必需的。 |
| `virtual void BeginPlay() override` | 游戏 | 创建生成器、加载噪声/生态贴图、预热两个池（碰撞 256、HISM 256）、安装两个 ticker。 |
| `virtual void EndPlay(const EEndPlayReason::Type) override` | 游戏 | 对两个句柄执行 `FTSTicker::GetCoreTicker().RemoveTicker(...)`，并 `ClearAllCollisions()`。 |

### 调试与测量入口

这一整块不改变任何玩法行为：它是 `Configuration_Reference_ch.md` §8 里那些控制台命令调的东西，也是
`Architecture_and_Performance_ch.md` §2 / §4 / §5 里那些实测数字可复现（而不是拍脑袋）的原因。

| 签名 | 线程 | 说明 |
|---|---|---|
| `int32 SelfTestWatertight() const` | 游戏 | `UFUNCTION(BlueprintCallable, Category = "Voxel\|Debug")`。对全部常驻区块网格做流形 / 水密检查 —— 与 `Tools/tv_lod3.py` 离线跑的是同一个测试，返回问题边数（0 = 水密）。控制台：`VoxelTerrain.SelfTest`。 |
| `int32 RunWatertightCheck(int32 MaxLODToCheck, int32 MaxDetailReports = 0) const` | 游戏 | 同一检查，只限 `LOD <= MaxLODToCheck` 的区块。边键是 32 位、区域相对的；边数由估算（`1.5 × 三角形`）加上 25 % 预留得出，与预算比较的是这个预留量，而预算是 `commit 余量 − max(256 MiB, MemoryGuardReserveMB)`；装不下时检查收窄到更低的 LOD，并说明它的结论覆盖了哪几层、哪几层没覆盖。填完之后这张表会报告自己真正的成本（预留/已用条目、数组字节、进程 commit 与物理工作集的增量、每条目实测成本对比 48 B/条目的模型）。当未稳定数量能解释时，`BROKEN` 会被标成 `(STREAMING NOT SETTLED)`；问题边会按区块归因，并给出分布直方图与最差的十个区块，每个都带着它的网格是在哪个过渡 mask 下建的。在结论之前它还会跑一次 `SelfTest mask agreement` 普查：把每个常驻 `LOD > 0` 区块存的过渡 mask 与 `TransitionMaskFor(Key)` 相比，不一致时报出区块 key、两个 mask、以及这个 key 是否有任务在飞——这个普查的作用是证明一道坏接缝**不是**一次被忘记的重新 mesh。顶点是否算同一个点由 `SelfTestQuantumPerVoxel` 决定（每个 LOD0 体素的量化步数：`64` ≈ 0.78 cm 是出厂容差，`1024` ≈ 0.049 cm 是严格探针，`-1` 是本检查能表达的最严探针 —— 由区域推导以保证 32 位键仍装得下，并与那些坐标上的 float32 间距一起打印）。 |
| `int64 CountUnsettledChunks(int32 MaxLODToCheck, int64 OutMissing[VoxelLOD::MaxLOD + 1] = nullptr, int64 OutPendingUnload[VoxelLOD::MaxLOD + 1] = nullptr) const` | 游戏 | 以区块数衡量常驻集离“已稳定”还差多少：`Missing` 窗口格（未常驻、未请求、未被更细窗口覆盖）与 `PendingUnload` 常驻（在自己窗口之外再加卸载规则允许的那 1 格 slack，或已被更细窗口覆盖）。两者都按 `UnloadDelay` 保留若干秒。 |
| `int32 RunVolumeOverlapCheck() const` | 游戏 | 结构性重叠检查：常驻区块与更细的常驻区块共享体积。健康结论是 `none`；违规项会带出它的 LOD、是否在自己的窗口内、以及是否只靠卸载 slack 活着。 |
| `void RunNormalCheck(int32 MaxLODToCheck, int32 MaxDetailReports = 0) const` | 游戏 | 着色质量测量，两列互相独立。存储的顶点法线 vs 真正使用它的几何的面积加权法线（绕序为 `Cross(P2 - P0, P1 - P0)`，即指向实体**外侧**的那个顺序），加上共用该顶点的网格边上的二面角跳变；格点对齐法线计数；`slope census`（存储法线的 `Z<=0.5 / Z<=0.25 / Z<=0`）；以及一行 `NormalCheck memory`。因为 `NormalSource 1` 给每个三角形自己的三个顶点，共用顶点那几列在那里按构造就是 0，所以这次检查还会跑一份几何普查：它按端点的**位置位模式**（`FVertexPosKey` / `FEdgePosKey`）配对三角形边，并按二面角分档（`<5 / 5-15 / >=15 deg`、均值），这对任何法线来源都有意义。slope census 只是测量植被过滤器*将来*会剔除多少，植被管线仍未接线。 |
| `void RunSeamCheck(int32 MaxLODToCheck, int32 MaxDetailReports = 8) const` | 游戏 | 接缝普查，回答“两块表面相遇的地方着色连不连续”的那一项。两遍普查，都用位置位模式作键：**顶点**普查（每一个被用不止一次的位置，分为区块内规则层对 slab、同 LOD 区块边界、以及 LOD 交界的 slab 对更细区块；区块内那一类还会按它落在哪个格点平面上再分类——`pulled` 交叉位置还是 `primary`/pinch 位置，容差 1/64 个 LOD0 体素）与**跨网格边**普查，后者把两个面的二面角折角与法线跳变并排报出，因此真正的几何折叠不会被当成着色 bug。每个类别：跳变直方图（`<1 / 1-5 / 5-15 / >=15 deg`、均值、p50/p90/p99、最大值）、位级完全相同的对数，以及 `attribution` 行（`flat geometry`、`crease`、`flat geometry with normals >=15 deg apart`）。位级完全相同的一对被记为恰好 0.0 度，这让 `max` 是一项严格的相等件测试而不是 `acos` 的噪声地板。它还会按 `FVoxelMeshData::NormalSourceUsed` 给常驻网格分类计数，因为混了法线来源的常驻集量的是迁移过程而不是网格器。结论行：`SEAM NORMALS CONTINUOUS` 或 `SEAM NORMALS STEP` 并列出四项验收读数。两遍普查都在进入下一遍之前作用域结束并释放：这项跑在已经把网格持在内存里的已静止世界上，顶点普查、边普查与每类别 601 个桶的直方图是它唯一增加的内存。 |
| `void QueueSeamCheckAfterSelfTest(int32 MaxLODToCheck, int32 DetailReports)` | 游戏 | 排一次接缝普查，在最后一次调度的自检之后跑，与 watertight 结论量的是同一套已稳定的区块。 |
| `int32 RebuildResidentChunks()` | 游戏 | 丢弃并重请求全部常驻区块网格 —— 用于那些只影响“之后才网格化”的区块的改动（`VoxelTerrain.NormalSource` 就是唯一一个）。不能重新请求的区块被留在 `RebuildPendingKeys` 里，由 `ContinueResidentRebuild` 重试。 |
| `int32 ContinueResidentRebuild()` | 游戏 | 对 `RebuildPendingKeys` 跑一遍——那些重建时不能重请求的区块（正在生成中，或粗区块的细体素源尚未常驻）——并在还有区块在等时为它自己调度后续轮（间隔 2 秒，最多 `RebuildRetriesMax` 轮）。故意只动这些待处理的键：重跑整个常驻集会把粗区块赖以建立的细体素数据又请求一遍，于是每一轮都会让它们再次被推迟。 |
| `void ScheduleSelfTest(float DelaySeconds, int32 Runs, int32 MaxLodToCheck, int32 DetailReports = 0)` | 游戏 | `UFUNCTION(BlueprintCallable)`。让自检延迟到 `StreamTick` 里跑，从而落在一个真正已流送好的世界上。`bAutoSelfTest` / `AutoSelfTestDelay` / `AutoSelfTestRuns` 是属性驱动的等价物。 |
| `void QueueNormalCheckAfterSelfTest(int32 MaxLodToCheck, int32 DetailReports)` | 游戏 | 排队一次着色质量测量，在最后一次排定的自检之后跑。 |
| `void QueueDumpAfterSelfTest(const FDumpRequest& Request)` | 游戏 | 排队一次单元 / patch dump，与排定的自检一起跑，即对着自检刚判定过的同一常驻集。 |
| `void AddPendingViewMove(double DueTime, const FVector& Offset)` | 游戏 | 为 `StreamTick` 排一个在 `DueTime` 执行的视角目标移动（即流送锚点跟随的那个 pawn / 观察者）。所有值得关注的流送判定都发生在锚点跨过区块边界的那一刻，而从命令行启动的运行没法移动相机 —— 这就是行走情形能被测出来的方式。控制台：`VoxelTerrain.AutoMoveView`。 |
| `void RunBenchEdit(float RadiusWorldUnits, int32 Iterations)` | 游戏 | 在视角目标旁边刻挖并回填一个球形笔刷，并报告时间去了哪里 —— 数据从 `FTransvoxelMesher::GetPartialTimings()` 读回。 |
| `void ScheduleBenchEdit(double DueTime, float RadiusWorldUnits, int32 Iterations)` | 游戏 | 把 `RunBenchEdit` 推迟到 `DueTime`，以便测量跑在一个已经流送好的世界上，而不是跑在还没有任何区块常驻的启动阶段。 |
| `void ScheduleQuit(double DueTime)` | 游戏 | 在 `DueTime` 结束这次会话（`StreamTick` 调 `GEngine->Exec("Quit")`，并日志 `AutoQuit: ending the session, N resident chunks`）。`-ExecCmds` 只在启动时执行一次，它排下的检查一分半之后才跑，然后进程就一直 tick —— 没有终点线，headless 回归运行只能靠外部计时干掉，结论也就丢了。控制台：`VoxelTerrain.AutoQuit <delaySec>`。 |
| `void DumpTransitionPatch(const FChunkKey& Key, int32 Face, int32 Cu0, int32 Cu1, int32 Cv0, int32 Cv1) const` | 游戏 | 打印某个区块面的 transition 层对它 64×64 个 transition 单元里一段窗口所看到的东西：9 个全分辨率平面权重、9 位 case、表类别、表的边列表，以及每个 crossing 插值出的世界坐标。`RunWatertightCheck` 报出的一条裂缝可以用这份输出在 `Tools/tv_lod3.py` 里复现。 |
| `void DumpChunkCells(const FChunkKey& Key, int32 X0, int32 X1, int32 Y0, int32 Y1, int32 Z0, int32 Z1) const` | 游戏 | 同样针对某区块 regular 单元的一段窗口。 |
| `void WaitForWorkerTasks(int32 TimeoutMs = 15000)` | 游戏，私有 | 拆卸屏障：阻塞直到 `WorkerTasksInFlight` 回到 0，也就是这个组件派发出的每一个 `GenerateChunk` / 植被烘焙都结束了。从 `FWorldDelegates::OnWorldBeginTearDown` 的 lambda 调用（在 `CleanupWorld` 以及那会释放生成器的 GC 之前），并在 `EndPlay` 再调用一次。超时时它会报 `WaitForWorkerTasks: N worker task(s) still running after … s` 并让拆卸继续，而不是挂死。 |
| `void ForgetRequestedChunk(const FChunkKey& Key)` | 游戏，私有 | 清掉一条 worker 在什么都没生成之前就放弃的 `RequestedChunks` 记录，由 worker 用 `AsyncTask(ENamedThreads::GameThread, …)` 投回。没有它的话，一个从未生成的区块再也不会被重新请求，而它的记录会一直吃掉 `MaxConcurrentChunkRequests` 的一个名额。日志级别 `Verbose`。 |

### 公有数据成员（仅游戏线程）

| 成员 | 类型 | 说明 |
|---|---|---|
| `ChunkMeshes` | `TMap<FChunkKey, TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe>>` | 已生成网格的 CPU 侧副本，为编辑而保留。 |
| `ChunkVoxelData` | `TMap<FChunkKey, TSharedPtr<FVoxelChunkData>>` | `ApplyEdit` 读取并重写的密度缓存。 |
| `ChunkLastActiveTime` | `TMap<FChunkKey, double>` | `FPlatformTime::Seconds`，驱动 `UnloadDelay`。 |
| `ChunkVersions` | `TMap<FChunkKey, int32>` | 过期结果防护。 |
| `RequestedChunks` | `TSet<FChunkKey>` | 防止重复的异步请求。 |
| `LocalBounds` | `FBox` | 所有常驻区块包围盒的并集。 |
| `TickHandle`、`CollisionTickHandle` | `FTSTicker::FDelegateHandle` | 0.16 秒流送 / 0.33 秒碰撞两个 ticker。 |
| `CachedWindows` | `TArray<VoxelLOD::FLODWindow>` | 流送上一轮构建的窗口；诊断用的就是同一批窗口。 |
| `ChunkTransitionMasks` | `TMap<FChunkKey, uint8>` | 每个常驻区块当初网格化用的 transition mask；mask 变化会强制重建。 |
| `SelfTestQuantumPerVoxel` | `int32`（默认 `1024`） | 水密检查的顶点同一性容差，单位是每个 LOD0 体素的量化步数；`VoxelTerrain.SelfTest` / `AutoSelfTest` 从控制台设置它（`-1` = 该区域允许的最严，`AutoSelfTest` 里 `0` = 保持当前值）。 |
| `QuitDueTime` | `double` | `ScheduleQuit()` 排下的会话结束时刻；负数表示没有。 |
| `PendingViewMoves` | `TArray<FPendingViewMove>` | `VoxelTerrain.AutoMoveView` 排入的移动，`DueTime` 到期后由 `StreamTick` 执行。 |

### 仅编辑器 / 仅打包 的行为差异

`WITH_EDITORONLY_DATA` 切换噪声与生态贴图的读取方式：

* 编辑器：`UTexture2D::Source.GetMipImage(FImage&, 0)`。
* 打包：`UTexture2D::GetPlatformData()->Mips[0].BulkData`（锁定只读，
  `ForceBulkDataResident()`），仅支持 `PF_G8` / `PF_B8G8R8A8` / `PF_R8G8B8A8`。

保证打包读取可用的导入设置见 `Configuration_Reference_ch.md` §4。

---

## 3. `FVoxelSceneProxy`

```cpp
class VOXELTERRAIN_API FVoxelSceneProxy : public FPrimitiveSceneProxy
```

每个区块对应一个 `FChunkRender`（`FPositionVertexBuffer`、`FStaticMeshVertexBuffer`、
`FColorVertexBuffer`、`FRawStaticIndexBuffer`、`FLocalVertexFactory "FVoxelChunkVF"`、`FBox Bounds`、
`bool bReady`）。

| 函数 | 说明 |
|---|---|
| `FVoxelSceneProxy(const UVoxelTerrainComponent*, UMaterialInterface*)` | 设置 `bWillEverBeLit`、`bCastDynamicShadow`、`bCastShadowAsTwoSided`、`bCastStaticShadow = false`；材质为空时回退到 `UMaterial::GetDefaultMaterial(MD_Surface)`；构建材质渲染代理。 |
| `void CreateRenderThreadResources(FRHICommandListBase& RHICmdList) override` | 在 UE 5.8 中刻意留空：区块资源是在 `AddChunk_RenderThread` 里增量创建的。UE 5.8 要求该函数带 `FRHICommandListBase&` 参数。 |
| `void DestroyRenderThreadResources() override` | 释放所有区块的缓冲区（`ReleaseChunkResources_RenderThread`）。 |
| `void GetDynamicMeshElements(const TArray<const FSceneView*>&, const FSceneViewFamily&, uint32 VisibilityMap, FMeshElementCollector&) const override` | 每个可见视角下、每个就绪区块产生一个 `FMeshBatch`（一个 element，`PT_TriangleList`，`SDPG_World`）；有 `View->GetDynamicMeshElementsShadowCullFrustum()` 时用它做包围盒剔除，否则用 `View->ViewFrustum`；`Element.PrimitiveUniformBuffer = GetUniformBuffer()`。 |
| `FPrimitiveViewRelevance GetViewRelevance(const FSceneView*) const override` | `bDrawRelevance`、`bShadowRelevance`、`bDynamicRelevance`、`bRenderInMainPass`、`bOpaque` 为 true；`bStaticRelevance`、`bUsesLightingChannels`、`bEditorPrimitiveRelevance` 为 false。 |
| `SIZE_T GetTypeHash() const override` | UE 5.8 中 `FPrimitiveSceneProxy` 必需的纯虚函数。 |
| `uint32 GetMemoryFootprint() const override` | `sizeof(*this)` 加上每个常驻区块的缓冲大小逐块累加：位置顶点 12 B + 静态 VB 顶点 32 B + 索引 4 B（颜色顶点缓冲不计入）。 |
| `void AddChunk_RenderThread(FRHICommandListBase&, const FChunkKey&, TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe>)` | **仅渲染线程。** 通过 `ENQUEUE_RENDER_COMMAND(AddVoxelChunk)` 调用。 |
| `void RemoveChunk_RenderThread(FRHICommandListBase&, const FChunkKey&)` | **仅渲染线程。** |

---

## 4. `UVoxelGenerator`

```cpp
UCLASS(Blueprintable, BlueprintType)
class VOXELTERRAIN_API UVoxelGenerator : public UObject
```

| 成员 | 签名 | 说明 |
|---|---|---|
| `Settings` | `FVoxelGeneratorSettings`（`UPROPERTY(EditAnywhere, BlueprintReadWrite)`） | 地形形状参数，见 `Configuration_Reference_ch.md` §3。 |
| `GenerateChunk` | `void GenerateChunk(int32 ChunkX, int32 ChunkY, int32 ChunkZ, int32 LOD, FVoxelChunkData& OutChunk) const` | 从**线程池**调用。填充带 halo 的 67³ 密度网格以及 67² 的 `SurfaceGrid`。 |
| `SampleDensityWithSurface` | `virtual float SampleDensityWithSurface(const FVector& WorldPos, float SurfaceZ) const` | 某世界点的密度；在 C++ 中覆写它来设计你自己的地形（沙丘、洞穴、地层……）。实心侧返回 `> 0`。不是 `BlueprintNativeEvent`（每个体素都会调用）。 |
| `Fbm` / `Fbm2D` | `float Fbm(const FVector&) const`、`float Fbm2D(const FVector2D&) const` | 分形 Perlin（`FMath::PerlinNoise3D/2D`），按振幅总和归一化。 |
| `TexFbm2D` / `TexFbm3D` | `float TexFbm2D(const FVector2D&) const`、`float TexFbm3D(const FVector&) const` | 贴图层采样；没有加载任何层时回退到 `Fbm2D`/`Fbm`。 |
| `GlobalNoiseLayers`、`GlobalNoiseLayers3D` | `static TSharedPtr<TArray<FNoiseLayerData>>`、`static TSharedPtr<TArray<FNoiseLayer3DData>>` | 进程全局，由 `LoadNoiseTextureData()` 按组件发布一次；所有区块共享。要通过 `VoxelNoiseTables::Get()` 读它们（每线程一份快照，`TexFbm2D` / `TexFbm3D` 就是这么做的），并且只用 `VoxelNoiseTables::Publish()` 替换它们——见下面那节。 |
| `FNoiseLayerData`、`FNoiseLayer3DData` | 内部展平的 float 数组 + `Size` | 由组件填充。 |

### `VoxelNoiseTables`（在 `VoxelGenerator.h`）—— 那两个静态变量的生命周期规则

```cpp
namespace VoxelNoiseTables
{
    VOXELTERRAIN_API void Publish(
        TSharedPtr<TArray<UVoxelGenerator::FNoiseLayerData>> Layers2D,
        TSharedPtr<TArray<UVoxelGenerator::FNoiseLayer3DData>> Layers3D);
}
```

| 函数 | 线程 | 说明 |
|---|---|---|
| `Publish(Layers2D, Layers3D)` | 游戏 | 替换这些表的唯一受支持入口：在锁里交换两半，并给一个版本号加一。每个 `UVoxelTerrainComponent::BeginPlay` 都会发布新的一组，所以第二个地形组件（或第二个 PIE 实例）会在其他线程还在采样上一组的时候重新发布。 |
| `Get()` | 任意 | 定义在 `VoxelGenerator.cpp` 里，因此不能从另一个 translation unit 调用——它是插件自己的采样函数在用。对自定义生成器意味着：通过 `TexFbm2D` / `TexFbm3D` 去碰这些层（它们已经在读快照），而不是直接碰静态变量。它返回本线程自己的快照（`Layers2D`、`Layers3D`），只在已发布版本号变了时刷新——每次调用一个 relaxed 的 `std::atomic` 读取，采样路径里没有引用计数——而快照自己的那份引用就是让某个采样正在遍历的数组活着的东西。不可重入：拿着返回引用的调用者在用它之前不能再调 `Get()`（采样函数不会递归）。 |

### 自定义生成器示例

```cpp
// MyDuneGenerator.h
#pragma once
#include "VoxelGenerator.h"
#include "MyDuneGenerator.generated.h"

UCLASS()
class UMyDuneGenerator : public UVoxelGenerator
{
    GENERATED_BODY()
public:
    UMyDuneGenerator() { Settings.HillHeight = 900.f; Settings.NoiseFreq = 0.0006f; }

    virtual float SampleDensityWithSurface(const FVector& WorldPos, float SurfaceZ) const override
    {
        // Dunes: ridged noise instead of the built-in cave erosion.
        const float N = FMath::Abs(Fbm2D(FVector2D(WorldPos.X, WorldPos.Y) * Settings.NoiseFreq * 3.f));
        return (SurfaceZ + N * Settings.HillHeight) - WorldPos.Z;
    }
};
```

在组件上设置 `VoxelGeneratorClass = MyDuneGenerator`。`Settings` 是公开的
`UPROPERTY(EditAnywhere)`，所以子类可以通过自己的属性或默认值把它暴露出来。

---

## 5. 网格 / 体素数据类型

### `FVoxelMeshData`

```cpp
struct FVoxelMeshData
{
    TArray<FVector3f> Positions;   // already in world space
    TArray<FVector3f> Normals;   // 来源可选：VoxelTerrain.NormalSource（见 FTransvoxelMesher）
    TArray<FVector2f> UVs;         // planar UV, world XY / 400
    TArray<FColor>    Colors;      // vertex colours written by the mesher (biome / depth blend)
    TArray<uint32>    Indices;     // triangles, 3 indices each
    FBox              Bounds;      // computed on the worker thread
    uint8             NormalSourceUsed; // which NormalSource meshed this chunk, recorded at mesh time
    void Reset();
    int32 NumTriangles() const;    // Indices.Num() / 3
};
```

字段含义：`Positions` 已经是世界空间坐标；`UVs` 是平面 UV（世界 XY / 400）；`Colors` 是网格化器写入的
顶点色（生态 / 深度混合）；`Bounds` 在工作线程上计算。`NormalSourceUsed` 由当时网格化这个区块的那一方写入，因此一份报告能说出一个常驻集实际上是按哪些设置建的，而不是从变量的当前值去猜。

### `VoxelVertexKey.h` —— 所有基于位置的 pass 共用的同一把“同一个顶点”的尺

```cpp
struct FVertexPosKey   // bit pattern of a stored vertex position: uint32 X, Y, Z = AsUInt(float)
{
    static FVertexPosKey From(const FVector3f& P);
    bool operator==(const FVertexPosKey&) const;
    bool operator<(const FVertexPosKey&) const;   // canonical order, also the weld grouping order
    friend uint32 GetTypeHash(const FVertexPosKey&);  // each component scrambled before HashCombine
};

struct FEdgePosKey     // an undirected triangle edge: its two endpoint positions, canonically ordered
{
    FVertexPosKey A, B;
    bool operator==(const FEdgePosKey&) const;
    friend uint32 GetTypeHash(const FEdgePosKey&);
};
```

三个 pass 需要同一个“同一个顶点”的定义，它们现在共用它：`ApplyFaceNormalsWelded`（把要焊接的槽分组）、`RunSeamCheck`（普查常驻集里用不止一次的位置，并跨网格配对三角形的边）以及 `RunWatertightCheck` / `RunNormalCheck` 的几何普查。同一性用的是位置的**位模式**，而不是带容差的比较：一个区块与它的邻居各自把同一个 double 的一次舍入写进自己的顶点池，因此在这里“位相等”就是 watertight 的意思，而差一个 float ulp 的两个位置是两个 key——那就是裂缝的定义。`GetTypeHash` 先每个分量各自扰动再过 `HashCombine`，因为位级相同的格点位置差异在高位尾数、低位常常是零，而 `HashCombine` 主要混合低位。这些 key 原本待在 `VoxelTerrainComponent.cpp` 的匿名命名空间里（`RunWatertightCheck` 的），直到网格化器需要同一个同一性才移出来；它们是文件作用域而不是嵌套类，因为 MSVC 不允许从一个局部类解析另一个局部类里声明的 `friend GetTypeHash`（C4813 / C2689）。

### `FVoxelChunkData`

```cpp
struct FVoxelChunkData
{
    TArray<FVoxel> Voxels;         // PaddedStride^3 = 67^3
    TArray<float>  SurfaceGrid;    // PaddedStride^2 surface Z per column

    int32   Index(int32 x, int32 y, int32 z) const;  // chunk-local coords, range -1..65
    FVoxel& At(int32 x, int32 y, int32 z);
    const FVoxel& At(int32 x, int32 y, int32 z) const;
    float&  SurfaceAt(int32 ix, int32 iy);            // 0..66
};
```

### `VoxelTypes.h`

```cpp
namespace VoxelConfig { ChunkSize 64; ChunkStride 65; PaddedStride 67; PaddedOffset 1; VoxelSize 100.f; }

struct FChunkKey { int32 X, Y, Z, LOD;            // LOD0 integer position + LOD
                   FChunkKey(int32 X, int32 Y, int32 Z, int32 LOD = 0);
                   bool operator==(const FChunkKey&) const; };
FORCEINLINE uint32 GetTypeHash(const FChunkKey&);  // HashCombine chain, so TMap/TSet<FChunkKey> work

using FVoxelWeight = int8;
struct FVoxel { FVoxelWeight Weight = 0; uint8 Material = 0;
                bool IsSolid() const; };          // Weight < 0 -> solid

struct FVoxelEditTask { FVector WorldPos; float Radius; bool bIsAdd; };   // + GetTypeHash

struct FVegetationInstanceData { FVector Location; FRotator Rotation; FVector Scale; int32 PlantId; };

using FVoxelModificationMap = TMap<FIntVector, FVoxelWeight>;  // chunk-local coord -> new weight
                                 // helper type kept for extension; the shipped edit path works on
                                 // voxel ranges and cell ranges instead of a recorded map
```

### `FTransvoxelMesher`

```cpp
class VOXELTERRAIN_API FTransvoxelMesher
{
public:
    // Normal source used by every following meshing call; the value is the console variable
    // VoxelTerrain.NormalSource (0 face / 1 flat face / 2 density gradient / 3 welded face).
    static EVoxelNormalSource GetNormalSource();
    static void SetNormalSource(EVoxelNormalSource InSource);

    // How mode 3 finds the duplicate positions (VoxelTerrain.NormalWeld: 0 hash / 1 sort / 2 auto).
    static EVoxelNormalWeldMethod GetNormalWeldMethod();

    // Full chunk (sweep over every regular cell of the padded grid) - used by streaming.
    // TransitionMask: one bit per face that has a finer resident neighbour; FineFaces: the
    // high-resolution samples of those faces (nullptr at LOD0). ChunkOriginL0: this chunk's corner
    // in the shared LOD0 lattice (VoxelLOD::L0OriginVector), folded into every vertex - Out is in
    // the component's space, the caller must not add the chunk origin afterwards.
    static void GenerateRegular(const FVoxelChunkData& Chunk, float VoxelSize, int32 LOD,
                               uint8 TransitionMask, const VoxelLOD::FTransitionFaceData* FineFaces,
                               const FIntVector& ChunkOriginL0, FVoxelMeshData& Out);

    // Transition slab covering face Face of a LOD > 0 chunk (Transvoxel 4.2 - 4.5). Appends to the
    // vertex pool GenerateRegular already filled, so the slab shares the chunk's vertices.
    static void GenerateTransitionFace(const FVoxelChunkData& Chunk,
                                      const VoxelLOD::FTransitionFaceData& FineFaces, int32 Face,
                                      uint8 TransitionMask, float VoxelSize, int32 LOD,
                                      const FIntVector& ChunkOriginL0, FVoxelMeshData& Out);

    // Only the cells inside [CellMin, CellMax] (chunk-local cell coordinates) - used after an edit.
    // Triangles outside the range are kept and the indices are remapped onto the kept vertices.
    // ChunkWorldOrigin (cm) maps the stored world-space vertices back to cell indices; ChunkOriginL0
    // puts the new crossings through the same arithmetic an untouched neighbour used for its half of
    // the shared edge.
    static void GenerateRegularPartial(const FVoxelChunkData& Chunk, float VoxelSize,
                                      const FVector3f& ChunkWorldOrigin, const FIntVector& ChunkOriginL0,
                                      const FIntVector& CellMin, const FIntVector& CellMax,
                                      FVoxelMeshData& InOut);

    // Normal passes over a range: FirstIndex / FirstVertex let a caller cover the whole mesh, only
    // an appended transition slab, or only the triangles a partial rebuild appended.
    static void ApplyFaceNormals(FVoxelMeshData& Mesh, int32 FirstIndex, int32 FirstVertex);
    static void ApplyFlatFaceNormals(FVoxelMeshData& Mesh, int32 FirstIndex);

    // Mode 3. Same votes as ApplyFaceNormals - the accumulation helper is shared, so the two passes
    // start from bitwise the same numbers - but every vertex slot whose position is bitwise equal to
    // another's gets the sum of all of them, written to each slot. Positions are grouped by
    // FVertexPosKey (VoxelVertexKey.h); the scratch is static thread_local because meshing runs on the
    // thread pool. FirstVertex / FirstIndex bound the range, so a caller can weld a whole chunk after
    // its slabs were appended rather than welding one face at a time.
    static void ApplyFaceNormalsWelded(FVoxelMeshData& Mesh, int32 FirstIndex, int32 FirstVertex,
                                       EVoxelNormalWeldMethod Method = EVoxelNormalWeldMethod::Auto);

    // Cost counters for the editing path, summed over every GenerateRegularPartial call since the
    // last reset. Edits run on the game thread, so these are plain fields, not atomics.
    struct FPartialTimings
    {
        int32   Calls = 0;
        double  SweepMs = 0.0;      // filter kept triangles + re-mesh of the edited cell box
        double  ShadingMs = 0.0;    // the ApplyFaceNormals / ApplyFlatFaceNormals pass
        int64   CellsSwept = 0;
        int64   KeptTris = 0;
        int64   NewTris = 0;
        int64   Verts = 0;
    };

    static FPartialTimings GetPartialTimings();
    static void ResetPartialTimings();
};
```

`GenerateRegular` / `GenerateRegularPartial` 使用 Transvoxel 的 regular 单元表，而
`GenerateTransitionFace` 对有细常驻邻居的 `LOD > 0` 区块使用 transition 单元表 —— 这正是多 LOD 区块边界能
无缝衔接的原因（见 `Troubleshooting_and_Limitations_ch.md` §2.1 与 `VoxelTerrain.SelfTest`）。

三个函数输出的坐标都是组件自身空间里的绝对坐标。每个 crossing 都由 `VoxelLOD::LatticeCrossPoint` 一步
求解：端点先用该区块的 `ChunkOriginL0` 经 `VoxelLOD::L0Global` 抬进共享的 LOD0 格点空间，然后在同一个
double 表达式里算出穿越点、缩放到 cm，并只舍入到 float 一次。以前是先按区块局部
坐标网格化、再由调用方加上一个 float 区块偏移 —— 那是第二次舍入：在出厂的 1/64 体素容差下接缝两侧仍
落进同一个量化格，但在严格的 1/1024 探针下，距原点约 740 m 处一个粗区块顶点与它的细区块孪生顶点会落在
容差格线的两侧，读出来就是一条裂缝（Troubleshooting §2.1，以及下面 §8 的 `VoxelLODUtil.h`）。

`GetPartialTimings()` 是把编辑代价归因而不是猜测的办法。真正要紧的拆分是 `SweepMs` 对 `ShadingMs`：
扫描正比于被编辑的单元盒，而着色那一趟正比于整个区块网格 —— 因为局部重建已经删掉了三角形，它留下的
顶点所携带的法线因此是陈旧的。一个会重算区块里每一个顶点的法线源，会让一次编辑贵得像把那个区块整个
重新网格化：出厂半径下实测，16 次 300 cm 笔刷编辑在 `NormalSource 0` 上是 62.2 ms（其中 4.2 ms 在着色），
在 `NormalSource 1` 上是 185.4 ms（着色只 3.3 ms，但要复制的顶点是三倍）。完整表格，以及为什么 `1` 着色更
便宜而每次编辑仍贵三倍：`Architecture_and_Performance_ch.md` §5。`VoxelTerrain.BenchEdit` 读的就是这些计数器。

---

## 6. `AVoxelInteractionActor`

```cpp
UCLASS(ClassGroup = Voxel, Blueprintable)
class VOXELTERRAIN_API AVoxelInteractionActor : public AActor
```

| 成员 | 签名 | 说明 |
|---|---|---|
| — | | 该 Actor **不持有**任何组件引用：`HandleMouseClick()` 从玩家视点做射线检测，并编辑**被命中 actor** 上的 `UVoxelTerrainComponent`（`Hit.GetActor()->FindComponentByClass<UVoxelTerrainComponent>()`）。射线通道是 `ECC_Visibility`，忽略受控 pawn，编辑点会沿视线再推进 `max(EditRadius·0.5, 50)` cm。 |
| `MaxTraceDistance` / `EditRadius` / `EditCooldown` | `float`（`EditAnywhere`、`BlueprintReadWrite`） | `1000` / `150` / `0.1` |
| 鼠标轮询 | `Tick()` 内的局部 `FKey` 值 | `"LeftMouseButton"` 挖、`"RightMouseButton"` 填，用 `APlayerController::IsInputKeyDown` 轮询（不需要输入映射） |
| `CachedPC` | `TObjectPtr<APlayerController>`（私有） | 在 `BeginPlay()` 中用 `UGameplayStatics::GetPlayerController(this, 0)` 填充 |
| `virtual void Tick(float DeltaTime) override` | | `PrimaryActorTick.bCanEverTick = true` |

想由别的东西驱动编辑（武器命中、法术、采矿机器人），直接调用组件即可：

```cpp
TerrainComponent->ApplyEdit(HitLocation, 250.f, /*bIsAdd=*/false);
```

---

## 7. 本插件用到的引擎 API（已对照 UE 5.8 源码树核实）

| API | 引擎头文件（UE 5.8） | 用途 |
|---|---|---|
| `UPrimitiveComponent::CreateSceneProxy` | `Runtime/Engine/Classes/Components/PrimitiveComponent.h` | 自定义渲染路径 |
| `FPrimitiveSceneProxy`（`GetTypeHash`、`CreateRenderThreadResources(FRHICommandListBase&)`、`DestroyRenderThreadResources`、`GetDynamicMeshElements`、`GetViewRelevance`、`GetMemoryFootprint`） | `Runtime/Engine/Public/PrimitiveSceneProxy.h` | 渲染线程上的区块存储 |
| `FLocalVertexFactory`（`FDataType`、`BindPositionVertexBuffer`、`BindTangentVertexBuffer`、`BindPackedTexCoordVertexBuffer`、`BindColorVertexBuffer`、`SetData`、`InitResource`、`ReleaseResource`）、`FPositionVertexBuffer::Init(NumVerts)`、`FStaticMeshVertexBuffer::Init(NumVerts, 1)`（`SetVertexTangents`、`SetVertexUV`）、`FColorVertexBuffer::Init(NumVerts)`、`FRawStaticIndexBuffer::SetIndices(TArray<uint32>, EIndexBufferStride::Force32Bit)` | `Runtime/Engine/Public/LocalVertexFactory.h`、`Runtime/Engine/Public/Rendering/*.h`、`Runtime/Engine/Public/RawIndexBuffer.h` | 区块几何数据上传 |
| `UMaterial::GetDefaultMaterial(MD_Surface)` | `Runtime/Engine/Public/Materials/Material.h` | 材质回退 |
| `UTexture::GetMipImage`、`FTexturePlatformData`、`FTexture2DMipMap::BulkData` | `Runtime/Engine/Classes/Engine/Texture.h`、`VolumeTexture.h` | CPU 噪声读取 |
| `UProceduralMeshComponent::CreateMeshSection_LinearColor(int32, const TArray<FVector>&, const TArray<int32>&, const TArray<FVector>& Normals, const TArray<FVector2D>& UV0, const TArray<FLinearColor>&, const TArray<FProcMeshTangent>&, bool bCreateCollision, bool bSRGBConversion)`、`ClearAllMeshSections` | `Engine/Plugins/Runtime/ProceduralMeshComponent/Source/ProceduralMeshComponent/Public/ProceduralMeshComponent.h` | 碰撞 |
| `UInstancedStaticMeshComponent::AddInstance(const FTransform&, bool bWorldSpace)`、`ClearInstances`、`UHierarchicalInstancedStaticMeshComponent` | `Runtime/Engine/Classes/Components/InstancedStaticMeshComponent.h`、`HierarchicalInstancedStaticMeshComponent.h` | 植被 |
| `FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate, float)`、`RemoveTicker(FDelegateHandle)` | `Runtime/Core/Public/Containers/Ticker.h` | 流送 / 碰撞 tick |
| `Async(EAsyncExecution::ThreadPool, lambda)`、`AsyncTask(ENamedThreads::GameThread, lambda)` | `Runtime/Core/Public/Async/Async.h` | 区块生成 |
| `FMath::PerlinNoise1D/2D/3D`、`FMath::Clamp/Lerp/SmoothStep/IsNearlyEqual`、`HashCombine`、`FPlatformTime::Seconds` | `Runtime/Core/Public/Math/*.h`、`Runtime/Core/Public/HAL/PlatformTime.h` | 噪声、确定性散布、卸载计时 |
| `APlayerController::IsInputKeyDown(FKey)`、`FKey`、`FCollisionQueryParams`、`FHitResult` | `Runtime/Engine/Classes/GameFramework/PlayerController.h`、`Runtime/InputCore/…`、`Runtime/Engine/Public/CollisionQueryParams.h` | 编辑 |

---

## 8. 格点算术 —— `VoxelLODUtil.h`（`namespace VoxelLOD`）

这个头文件里全是关于 **LOD0 格点空间**的纯算术：每一个坐标都是「多少个 LOD0 体素」的整数（"L0 units"），
一个 LOD 就是一次位移，里面没有任何函数碰 `FVector3f`、区块映射或组件。它是 `Tools/tv_lod3.py` 的 C++
镜像 —— 那个模拟器用精确有理算术网格化整片多 LOD 地形；在这里改一条规则，就得重跑一次模拟器。

头文件开头列着网格化必须遵守的七条 **水密规则**（粗区块只有在被更细窗口完全覆盖时才丢弃；一个面只有当
它对面四个更细区块都常驻时才有 transition 层；缩放是按格点做的、绝不按区块或按轴；transition 平面上的值
取自细区块采样；一个 transition 单元有 13 个表角但只有 9 个独立采样；退化零面积三角形被丢弃）。下面的函数
就是这些规则的代码化。

| 函数 | 回答什么问题 |
|---|---|
| `Step(LOD)`、`CoveredBaseChunks(LOD)`、`ChunkWorldSize(LOD)`、`VoxelWorldSize(LOD)` | 尺寸：一个 LOD L 区块装 64 个边长为 `2^L` 个 L0 体素的单元，每轴覆盖 `2^L` 个 LOD0 区块；后两个给的是 cm。 |
| `AxisIndex/AxisBegin/AxisEnd(Key, Axis)`、`L0Origin(Key, Axis)`、`L0End(Key, Axis)`、`WorldOrigin(Key)` | 一个区块 key 寻址哪一段 L0 区块区间。key 寻址的是它自己的 LOD，所以一个格点坐标只有在双方都换算成 L0 单位之后才能和另一个区块的比较。 |
| `LatticeLocalL0(I, J, K, Mask, LOD, Out[3])` | 规则 4：区块局部粗格点索引的 L0 位置。边界点只有当**所有**经过它的面都被 transition 时才向内挪到半分辨率平面上；只要有一个面是与同 LOD 邻居共享的，它就保持主位置 —— 这正是两个区块在这些点上达成一致的原因。`LOD == 0` 时原样返回 `I * S`。 |
| `TransitionWidthL0(LOD)` | 这次向内挪动的 L0 深度 —— `Step(LOD) >> 1`，即一层一个单元厚的 transition 板；这也正是让半分辨率面正好落在粗格点平面上的那个量。 |
| `LatticeCrossPoint(const double A[3], const double B[3], int32 WA, int32 WB, double Scale = 1.0)` | 两个格点端点之间的密度穿过零时的那个点，一步算完：逐分量 `(WB·A[i] − WA·B[i]) / (WB − WA) · Scale`，`WA`/`WB` 分别是 `A`/`B` 处的密度（权重始终跟着自己的端点）。在 double 里计算，`Scale`（要 cm 就传 `VoxelSize`，要格点位置就传 `1.0`）也在 double 里施加，并且只舍入到 `float` 一次。**每条网格化路径 —— 常规与 transition —— 都在这里、而不是在别处求值 crossing**，这就是接缝两侧存下相同位模式的原因：该形式在 `(A, WA) ↔ (B, WB)` 交换下是反对称的，所以从任一端走这条边都得到同一个 double、同一个 float。退化情形是精确的而不是近似地：`WA == 0` 返回 `A`，`WB == 0` 返回 `B`（落在格点上的 crossing 不能漂一个 ulp），权重相等的一对返回对称中点 `(A + B) · 0.5 · Scale`，零面积过滤器随后会把它移除。 |
| `L0OriginVector(const FChunkKey& Key)` → `FIntVector`、`L0Global(const int32 Local[3], const FIntVector& Origin, double Out[3])` | 区块角点在共享 LOD0 格点空间里的位置，以及把区块局部的 L0 索引抬进那个空间。两条网格化路径都在插值**之前**做这件事，于是一条接缝被算成一个 double、只舍入一次。 |
| `FineFaceChunks(Key, Face, Out[4])`、`ComputeTransitionMask(Key, IsLoaded)`、`BuildFineFace(Key, Face, Fine[4], Out)`、`PlaneWeight(Data, Lat, Mask, LOD, OutWeight)`、`FTransitionFaceData` / `FTransitionFineFace` | 一个粗面需要哪四个更细的区块、这四个是否都常驻（即那个 mask 位）、网格化从哪儿读边界权重（那张 129×129 的细格点重采样），以及从一个粗格点索引取出一个平面样本。 |
| `CoarseNeighbour(Key, Face, OutKey)`、`BuildLODWindows`、`CoverageAlignment`、`AlignWindowForCoverage`、`WindowNestingMargin`、`EnsureNestingMargin`、`IsCoveredByFiner`、`FLODWindow`、`AxisAndSign`、`TangentAxes`、`FloorDiv/CeilDiv/AlignDown/AlignUp` | 流送那一侧：窗口在每个 LOD 自己的区块单位里对齐到 `2`、保持粗窗口是细窗口整数倍的 Growth、粗窗口必须压在下一级窗口覆盖范围之上的那个余量（`EnsureNestingMargin` 按对齐步长增长它，`WindowNestingMargin` 报告它）、一个粗区块是否被更细窗口覆盖，以及这些判定需要的整数算术。与流送规则一起写在 `Architecture_and_Performance_ch.md` §2，实测在 §7。 |

为什么 `LatticeCrossPoint` 与 `L0Global` 是一条规则而不是两条：在一条 LOD 接缝处相遇的两个区块，会把同一个世界点
写成**不同的**区块局部数字，所以共用同一个求解函数只解决了一半问题。抬进 L0 单位之后，端点变成相同的整数，
权重变成相同的 `int8` 值（规则 5：一个被 transition 的平面在两侧都取自细区块），于是两侧算的是同一个 double、
存的也是同一个 float。另一半是求解函数不能在乎它从哪一端开始：以前的 `t = -WA / (WB - WA)` 再套
`A + t·(B - A)` 对参数不对称，两个方向相差一个 ulp 的 `t`，约 1e-6 cm。实测效果见 Troubleshooting §2.1 ——
出厂的 1/64 结论不变（9 201 020 / 13 555 247 / 22 199 875 条内部边），1/1024 的结论也不变
（9 201 072 / 13 555 326 / 22 199 935），而 32 位键能允许的最严探针（`SelfTestQuantumPerVoxel = -1`，
1/419430 体素）现在给出与 1/1024 相同的水密数字。
