# Procedural Vine Plugin — 核心逻辑与代码框架

> 目标引擎：Unreal Engine 5.8　|　模块名：`ProceduralVine`　|　插件路径：`Plugins/ProceduralVine`
> 依赖模块：`Core` / `CoreUObject` / `Engine` / `ProceduralMeshComponent`
> 本仓库中的实现已完整落地，可直接用 UE 5.8 打开工程并编译。

---

## 0. 目录结构

```
Plugins/ProceduralVine/
├── ProceduralVine.uplugin
├── Source/ProceduralVine/
│   ├── ProceduralVine.Build.cs
│   ├── Public/
│   │   ├── ProceduralVine.h            # 模块入口
│   │   ├── VineTypes.h                 # FVineNode / FVineGrowthSettings / FVineMeshData
│   │   ├── VineGenerator.h             # UVineGenerator：射线吸附 + 空间殖民
│   │   ├── VineMeshBuilder.h           # FVineMeshBuilder：管状网格（纯数学）
│   │   ├── VineGrowthComponent.h       # UVineGrowthComponent：分帧 + 异步调度
│   │   └── VineGeneratorActor.h        # AVineGeneratorActor：场景摆放入口
│   └── Private/                        # 对应 .cpp 实现
└── Docs/
    ├── ProceduralVine_Framework.md     # 本文档
    └── Vine_Showcase.png               # 宣传图
```

---

## 1. 插件类架构图

### 1.1 类图

```mermaid
classDiagram
    class AVineGeneratorActor {
        +UVineGrowthComponent* VineGrowth
        +bool bRegenerateOnConstruction
        +OnConstruction()
    }

    class UVineGrowthComponent {
        +FVineGrowthSettings Settings
        +UStaticMesh* LeafMesh
        +UMaterialInterface* VineMaterial
        +int32 GeneratedNodeCount
        +RegenerateVine()
        +ClearVine()
        -TickGrowth(DeltaTime) bool
        -RequestMeshBuild()
        -ApplyMeshData()
    }

    class UVineGenerator {
        <<Static / BlueprintFunctionLibrary>>
        +TraceSurface() bool
        +GenerateAttractors()
        +AdvanceGrowth() bool
        +GeneratePathSync()
    }

    class FVineMeshBuilder {
        <<Static>>
        +BuildTubeMesh()
    }

    class FVineNode {
        <<USTRUCT>>
        +FVector Position
        +FVector SurfaceNormal
        +float RadiusScale
        +int32 ParentIndex
        +float Energy
        +bool bAttachedToSurface
    }

    class FVineGrowthSettings {
        <<USTRUCT>>
        +int32 RandomSeed
        +int32 MaxNodes
        +float SegmentLength
        +float AttachTraceRadius
        +float SurfaceOffsetCm
        +float LeafDensity
        ...
    }

    class FVineMeshData {
        <<USTRUCT>>
        +TArray~FVector~ Vertices
        +TArray~int32~ Triangles
        +TArray~FVector~ Normals
        +TArray~FTransform~ LeafTransforms
    }

    class UProceduralMeshComponent {
        <<Engine>>
        +CreateMeshSection()
    }
    class UHierarchicalInstancedStaticMeshComponent {
        <<Engine>>
        +AddInstances()
    }

    AVineGeneratorActor *-- UVineGrowthComponent
    UVineGrowthComponent --> UVineGenerator : 每帧调用 AdvanceGrowth
    UVineGrowthComponent --> FVineMeshBuilder : Async 线程池
    UVineGenerator ..> FVineNode : 写入路径
    UVineGenerator ..> FVineGrowthSettings : 读取参数
    FVineMeshBuilder ..> FVineNode : 读取路径
    FVineMeshBuilder ..> FVineMeshData : 输出
    UVineGrowthComponent --> UProceduralMeshComponent : 写网格
    UVineGrowthComponent --> UHierarchicalInstancedStaticMeshComponent : 写叶片
```

### 1.2 职责表

| 类 / 结构 | 类型 | 职责 |
|---|---|---|
| `AVineGeneratorActor` | `AActor` | 关卡中放置的生成起点。持有组件，提供编辑器预览开关。 |
| `UVineGrowthComponent` | `UActorComponent` | 总调度：分帧推进生长、把网格计算扔进线程池、回主线程写 PMC/HISM、暴露蓝图接口。 |
| `UVineGenerator` | `UBlueprintFunctionLibrary` | 纯算法：球扫射线获取命中点与法线、空间殖民吸引点、Perlin 横向扰动、单步生长。 |
| `FVineMeshBuilder` | 静态类 | 纯数学网格构建：切线/平行移动坐标系、锥形管体三角化、叶片实例变换。可在任意线程。 |
| `FVineNode` | `USTRUCT` | 一个路径节点：世界坐标、表面法线、半径倍率、父索引、能量、是否吸附。 |
| `FVineGrowthSettings` | `USTRUCT` | 全部可调参数（种子、段数、吸附、噪声、网格、叶片）。 |
| `FVineMeshData` | `USTRUCT` | 线程间传递的纯数据：顶点/三角形/法线/UV/顶点色 + 叶片变换数组。 |

### 1.3 数据流与线程模型

```
[游戏线程]  BeginPlay
     └─ RegenerateVine(): 用 Seed 初始化 RandomStream，播撒吸引点，写入根节点
            └─ FTSTicker 每帧 TickGrowth() × NodesPerFrame
                   └─ AdvanceGrowth():
                        ① 空间殖民找最近吸引点
                        ② Perlin 横向扰动方向
                        ③ Sphere Trace 命中 Static/Skeletal Mesh
                        ④ 命中点 + Normal × 3cm  →  新节点（防 Z-fighting）
                        ⑤ 到达吸引点则移除
            └─ 生长结束 → RequestMeshBuild()
                   └─ [线程池] FVineMeshBuilder::BuildTubeMesh()
                         ├─ 平行移动帧 + Taper 半径 → 顶点/法线/索引/UV
                         └─ 概率采样 → 叶片 FTransform 数组
                   └─ [游戏线程] ApplyMeshData()
                         ├─ PMC: CreateMeshSection()
                         └─ HISM: ClearInstances() + AddInstances()
```

> **为什么生长在游戏线程？** `UWorld::SweepSingleByChannel` 不是线程安全的。
> **为什么网格在线程池？** 顶点/索引计算是纯数学，与 UObject 无关，最适合并行。

---

## 2. 核心 C++ 代码片段

### 2.1 射线检测并计算吸附路径

来自 `VineGenerator.cpp`。先用球扫拿到命中点与表面法线，再把落点沿法线偏移生成贴面节点，并把生长方向投影到表面切平面实现"缠绕"。

```cpp
bool UVineGenerator::TraceSurface(
    UObject* WorldContextObject,
    const FVector& Start,
    const FVector& Direction,
    float TraceRadius,
    float TraceDistance,
    TEnumAsByte<ECollisionChannel> Channel,
    const AActor* IgnoreActor,
    FHitResult& OutHit)
{
    UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
    if (!World || TraceRadius <= 0.f || TraceDistance <= 0.f) return false;

    const FVector End = Start + Direction.GetSafeNormal() * TraceDistance;
    const FCollisionShape Sphere = FCollisionShape::MakeSphere(TraceRadius);
    FCollisionQueryParams Params(FName(TEXT("VineSurfaceTrace")), false, IgnoreActor);

    OutHit = FHitResult();
    return World->SweepSingleByChannel(
        OutHit, Start, End, FQuat::Identity, Channel, Sphere, Params);
}

bool UVineGenerator::AdvanceGrowth(
    UWorld* World,
    const FVineGrowthSettings& Settings,
    const AActor* IgnoreActor,
    TArray<FVector>& InOutAttractors,
    TArray<FVineNode>& InOutNodes,
    FRandomStream& Random,
    const FVector& NoiseOffset)
{
    if (InOutNodes.Num() == 0 || InOutNodes.Num() >= Settings.MaxNodes ||
        InOutAttractors.Num() == 0) return false;

    const FVineNode& Last = InOutNodes.Last();

    // ① 空间殖民：找影响半径内最近的吸引点
    int32 BestIndex = INDEX_NONE;
    float BestDistance = MAX_flt;
    for (int32 i = 0; i < InOutAttractors.Num(); ++i)
    {
        const float Distance = FVector::Dist(Last.Position, InOutAttractors[i]);
        if (Distance < BestDistance) { BestDistance = Distance; BestIndex = i; }
    }
    if (BestIndex == INDEX_NONE || BestDistance > Settings.InfluenceRadius) return false;
    const FVector Target = InOutAttractors[BestIndex];

    // ② 朝吸引点前进；若上一节点贴在表面，先投影到切平面实现沿面滑行（缠绕）
    FVector Direction = (Target - Last.Position).GetSafeNormal();
    if (Last.bAttachedToSurface)
    {
        const FVector Tangential = FVector::VectorPlaneProject(Direction, Last.SurfaceNormal);
        if (!Tangential.IsNearlyZero())
            Direction = (Tangential + Last.SurfaceNormal * 0.15f).GetSafeNormal();
    }
    Direction = VineLocal::PerturbByPerlin(Direction, Last.Position, Settings, NoiseOffset);
    const FVector Candidate = Last.Position + Direction * Settings.SegmentLength;

    // ③ 新节点
    FVineNode NewNode;
    NewNode.ParentIndex  = InOutNodes.Num() - 1;
    NewNode.Energy       = FMath::Max(0.1f, Last.Energy * 0.985f);
    NewNode.RadiusScale  = 1.f + Random.FRandRange(-0.12f, 0.12f);
    NewNode.Position     = Candidate;
    NewNode.SurfaceNormal = Last.SurfaceNormal;

    // ④ 球扫吸附 + 法线偏移（核心：避免 Z-fighting）
    FHitResult Hit;
    const FVector TraceStart = Last.Position + Last.SurfaceNormal * Settings.SurfaceOffsetCm;
    if (Settings.bEnableSurfaceWrap &&
        TraceSurface(World, TraceStart, Direction, Settings.AttachTraceRadius,
            Settings.SegmentLength + Settings.AttachDistance,
            Settings.AttachChannel, IgnoreActor, Hit))
    {
        if (FVector::Dist(Hit.ImpactPoint, Candidate) <= Settings.AttachDistance)
        {
            NewNode.Position = Hit.ImpactPoint + Hit.ImpactNormal * Settings.SurfaceOffsetCm; // 2-5cm
            NewNode.SurfaceNormal = Hit.ImpactNormal;
            NewNode.bAttachedToSurface = true;
            // 下一节点会基于本节点法线做切平面投影，从而沿表面缠绕前进
        }
    }

    InOutNodes.Add(NewNode);

    // ⑤ 到达吸引点后移除，继续寻找下一个
    if (FVector::Dist(NewNode.Position, Target) <= Settings.KillDistance)
    {
        InOutAttractors.RemoveAtSwap(BestIndex);
    }
    return true;
}
```

> **可复现性要点**：`FRandomStream` 由 `Settings.RandomSeed` 初始化；Perlin 的采样偏移
> `NoiseOffset` 也从同一个流中取出一次并固定。只要 Seed 与参数不变，路径完全一致。

### 2.2 基于路径点生成 Procedural Mesh（Tube + Taper）

来自 `VineMeshBuilder.cpp`。用平行移动坐标系避免管身扭转，半径从根部到末端平滑收尖。

```cpp
void FVineMeshBuilder::BuildTubeMesh(
    const TArray<FVineNode>& Nodes,
    const FVineGrowthSettings& Settings,
    FRandomStream& Random,
    FVineMeshData& OutData)
{
    OutData = FVineMeshData();
    if (Nodes.Num() < 2 || Settings.RadialSegments < 3) return;

    const int32 NodeCount = Nodes.Num();
    const int32 Rings = Settings.RadialSegments;

    // ① 逐节点切线
    TArray<FVector> Tangents;
    for (int32 i = 0; i < NodeCount; ++i)
    {
        FVector D = (i == 0) ? Nodes[1].Position - Nodes[0].Position
                  : (i == NodeCount - 1) ? Nodes[i].Position - Nodes[i-1].Position
                  : Nodes[i+1].Position - Nodes[i-1].Position;
        Tangents.Add(D.GetSafeNormal());
    }

    // ② 平行移动帧：把上一截面法线投影到当前切平面，避免扭转
    FVector FrameNormal = FVector::VectorPlaneProject(
        FVector::UpVector, Tangents[0]).GetSafeNormal();

    for (int32 i = 0; i < NodeCount; ++i)
    {
        if (i > 0)
        {
            FrameNormal = FVector::VectorPlaneProject(FrameNormal, Tangents[i]).GetSafeNormal();
        }
        const FVector FrameBinormal = FVector::CrossProduct(Tangents[i], FrameNormal).GetSafeNormal();

        // ③ Taper：根部粗 → 末端细（SmoothStep 更自然）
        const float Alpha = float(i) / float(NodeCount - 1);
        const float TaperAlpha = Settings.bSmoothTaper
            ? FMath::SmoothStep(0.f, 1.f, Alpha) : Alpha;
        const float Radius = FMath::Lerp(Settings.RootRadius, Settings.TipRadius, TaperAlpha)
            * FMath::Max(0.05f, Nodes[i].RadiusScale);

        // ④ 环向顶点 + 径向法线 + UV
        for (int32 j = 0; j < Rings; ++j)
        {
            const float Theta = 2.f * PI * float(j) / float(Rings);
            const FVector Radial = FrameNormal * FMath::Cos(Theta)
                                 + FrameBinormal * FMath::Sin(Theta);
            OutData.Vertices.Add(Nodes[i].Position + Radial * Radius);
            OutData.Normals.Add(Radial);
            OutData.UVs.Add(FVector2D(float(j) / float(Rings), AccumulatedLength / 25.f));
            OutData.Colors.Add(FLinearColor(
                FMath::Lerp(110.f/255.f, 45.f/255.f, Alpha),
                FMath::Lerp(80.f/255.f, 150.f/255.f, Alpha),
                FMath::Lerp(45.f/255.f, 60.f/255.f, Alpha), 1.f));
        }
    }

    // ⑤ 相邻环连接为三角形
    for (int32 i = 0; i < NodeCount - 1; ++i)
    {
        for (int32 j = 0; j < Rings; ++j)
        {
            const int32 A = i * Rings + j;
            const int32 B = i * Rings + (j + 1) % Rings;
            const int32 C = (i + 1) * Rings + j;
            const int32 D = (i + 1) * Rings + (j + 1) % Rings;
            OutData.Triangles.Add(A); OutData.Triangles.Add(C); OutData.Triangles.Add(B);
            OutData.Triangles.Add(B); OutData.Triangles.Add(C); OutData.Triangles.Add(D);
        }
    }
}
```

> 生成的 `FVineMeshData` 通过 `Async(EAsyncExecution::ThreadPool, ...)` 得到，
> 再在 `AsyncTask(ENamedThreads::GameThread, ...)` 中调用
> `PMC->CreateMeshSection_LinearColor(0, Vertices, Triangles, Normals, UVs, Colors, Tangents, false, true)`。
> （本工程 UE 5.8 使用带 `bSRGBConversion` 的重载，与 VoxelTerrain 插件写法一致。）

### 2.3 HISM 生成叶子

叶片变换在线程池中随网格一起算好，主线程里一次性提交给 HISM——**1 个 draw call 渲染全部叶片**。

```cpp
// 【线程池】按概率 + 随机角度 + 随机缩放生成叶片变换
for (int32 i = 2; i < NodeCount; ++i)
{
    const FVineNode& Node = Nodes[i];
    if (Random.FRand() > Settings.LeafDensity * Node.Energy) continue;   // 概率 + 能量衰减

    const FVector Up = Node.SurfaceNormal.GetSafeNormal();
    const FVector Jitter(Random.FRandRange(-2.f, 2.f),
                         Random.FRandRange(-2.f, 2.f),
                         Random.FRandRange(-2.f, 2.f));
    const FVector Location = Node.Position + Up * Settings.LeafSurfaceOffsetCm + Jitter;

    const FRotator Rotation(
        Random.FRandRange(-40.f, 40.f),    // Pitch
        Random.FRandRange(0.f, 360.f),     // Yaw：随机朝向
        Random.FRandRange(-40.f, 40.f));   // Roll
    const float Scale = Random.FRandRange(Settings.LeafScaleMin, Settings.LeafScaleMax);

    OutData.LeafTransforms.Add(FTransform(Rotation, Location, FVector(Scale)));
}

// 【游戏线程】写回 HISM
void UVineGrowthComponent::ApplyMeshData(const FVineMeshData& Data)
{
    if (LeafHISM)
    {
        LeafHISM->ClearInstances();
        if (LeafMesh)     LeafHISM->SetStaticMesh(LeafMesh);
        if (LeafMaterial) LeafHISM->SetMaterial(0, LeafMaterial);
        if (Data.LeafTransforms.Num() > 0)
        {
            LeafHISM->AddInstances(Data.LeafTransforms, false); // 批量提交
        }
    }
}
```

---

## 3. 蓝图暴露接口（UPROPERTY）

全部参数集中在 `FVineGrowthSettings`（`UVineGrowthComponent::Settings`）以及组件自身的渲染/性能属性中，均可在 Details 面板调节，绝大多数同时 `BlueprintReadWrite`。

### 3.1 可复现性

| 属性 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `RandomSeed` | int32 | 1337 | **随机种子**。相同种子 + 相同参数 = 完全一致的形态。 |
| `bRandomizeSeed` | bool | false | 每次重新生成是否换种子；正式出图请关闭。 |

### 3.2 生长参数（Space Colonization）

| 属性 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `MaxNodes` | int32 | 140 | 最大路径节点数（决定段数上限）。 |
| `SegmentLength` | float | 12.0 | 每段长度（cm）。 |
| `AttractorCount` | int32 | 70 | 吸引点数量，越多覆盖越密、分枝越多。 |
| `AttractorRadius` | float | 500.0 | 吸引点散布半径（cm）。 |
| `InfluenceRadius` | float | 220.0 | 节点受吸引点牵引的最大距离（cm）。 |
| `KillDistance` | float | 16.0 | 距吸引点小于该值则移除（cm）。 |

### 3.3 吸附与缠绕

| 属性 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `AttachTraceRadius` | float | 4.0 | Sphere Trace 半径（cm）。 |
| `AttachDistance` | float | 60.0 | 命中点偏离候选点的容差（cm）；超出则自由生长。 |
| `SurfaceOffsetCm` | float | 3.0 | **法线偏移（2–5cm）**，防止 Z-fighting。 |
| `AttachChannel` | ECollisionChannel | WorldStatic | 检测通道；Skeletal Mesh 需设为对应通道或 PhysicsAsset。 |
| `bEnableSurfaceWrap` | bool | true | 是否启用表面吸附；关闭则纯自由生长。 |

### 3.4 Perlin 噪声

| 属性 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `NoiseFrequency` | float | 0.02 | 采样频率，越大抖动越碎。 |
| `NoiseAmplitude` | float | 0.45 | 横向扰动强度，0 为笔直。 |

### 3.5 网格（Taper）

| 属性 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `RootRadius` | float | 8.0 | 根部半径（cm）。 |
| `TipRadius` | float | 1.5 | 末端半径（cm）。 |
| `RadialSegments` | int32 | 8 | 管体截面分段数（3–32）。 |
| `bSmoothTaper` | bool | true | 用 SmoothStep 平滑收尖。 |

### 3.6 叶片（HISM）

| 属性 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `LeafDensity` | float | 0.35 | 每个节点生成叶片的概率（还会乘节点 Energy）。 |
| `LeafScaleMin/Max` | float | 0.8 / 1.4 | 叶片随机缩放范围。 |
| `LeafSurfaceOffsetCm` | float | 1.0 | 叶片沿法线额外偏移，避免插进枝干。 |
| `LeafMesh` | UStaticMesh* | — | 叶片 Static Mesh（组件属性）。 |
| `VineMaterial` / `LeafMaterial` | UMaterialInterface* | — | 枝干 / 叶片材质。 |

### 3.7 性能与调试（组件属性）

| 属性 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `bAutoGrowOnBeginPlay` | bool | true | 开始游戏时自动生成。 |
| `bUseAsyncMeshBuild` | bool | true | 网格计算放入线程池。 |
| `NodesPerFrame` | int32 | 6 | 每帧推进的生长步数。 |
| `GeneratedNodeCount` | int32 (只读) | 0 | 已生成节点数，便于调试。 |

### 3.8 蓝图可调用函数

| 函数 | 说明 |
|---|---|
| `RegenerateVine()` | 用当前 Seed 与参数重新生成（形态一致）。 |
| `ClearVine()` | 清空网格与叶片实例。 |
| `GetGeneratedNodes()` | 读取路径点集，可做二次加工。 |
| `UVineGenerator::TraceSurface()` | 手动做一次球扫吸附（静态）。 |
| `UVineGenerator::GeneratePathSync()` | 同步一次性生成整条路径（不分帧，适合编辑器工具）。 |

---

## 4. 使用步骤

1. 确认 `World.uproject` 已启用 `ProceduralMeshComponent` 插件（当前工程已启用）。
2. 用 UE 5.8 打开 `D:/Work/World/World.uproject`，编译 `ProceduralVine` 模块。
3. 把 `AVineGeneratorActor` 拖入关卡，放在希望藤蔓开始生长的表面附近。
4. 在 Details 面板设置 `LeafMesh`、`VineMaterial`、`LeafMaterial`。
5. 调节 `RandomSeed` / `SegmentLength` / `AttachDistance` / `LeafDensity` 等参数；
   PIE 运行即可看到分帧生长 + 异步建网格的效果。
6. 需要消除闪烁时，把 `SurfaceOffsetCm` 调到 3–5cm；需要更贴面则调到 2cm。

## 5. 注意事项与扩展方向

- **Skeletal Mesh 吸附**：需在角色上配置 PhysicsAsset 并把 `AttachChannel` 设为对应碰撞通道；
  动画中的骨骼移动后藤蔓不会自动跟随，可在 Tick 中重新 `RegenerateVine()`（注意性能）。
- **分枝**：当前 `FVineNode.ParentIndex` 已保留父子关系，可基于 ParentIndex 派生多条子藤蔓；
  空间殖民算法天然支持从同一根节点向多个吸引点分叉。
- **碰撞**：`CreateMeshSection_LinearColor` 的 `bCreateCollision` 参数当前为 `false`（不生成碰撞）；
  需要攀爬交互时改为 `true` 或单独生成简化碰撞体。
- **LOD**：叶片已由 HISM 自动做 LOD；枝干可考虑按 `Energy` 剔除末端细枝以降低三角面。

---

## 6. 编译与功能验证记录（2026-12-11，UE 5.8.4）

插件已在本机完成**真实编译与运行时验证**。环境：UE 5.8.4、VS 2022 (14.44)、Windows 11。

### 6.1 编译

引擎路径：`D:\Program Files\Epic Games\Engine\UE_5.8`，执行 `Engine\Build\BatchFiles\Build.bat`：
`WorldEditor Win64 Development -Project=D:\Work\World\World.uproject -WaitMutex -NoHotReload`

结果：**`Result: Succeeded`**，6 个源文件全部编译通过，`UnrealEditor-ProceduralVine.dll`（229KB）成功链接。
DLL 导出符号含 `AVineGeneratorActor` / `UVineGrowthComponent` / `UVineGenerator` 的 `StaticClass()` 与全部核心函数，反射注册正常。

> 注：本机 UBA 在增量构建时对变更文件会报假失败（手动 cl.exe 编译同一文件成功）。
> 解决办法：源码变更后删除 `Intermediate/Build/Win64/x64/UnrealEditor/Development/ProceduralVine` 再编译，或加 `-NoUBA`。与插件代码无关。

### 6.2 自动化测试（Automation Framework）

测试文件：`Source/ProceduralVine/Private/VineAutomationTests.cpp`，注册两项测试：

| 测试 | 覆盖内容 | 结果 |
|---|---|---|
| `ProceduralVine.Attach.SphereTraceHitsSurface` | 真实碰撞场景中球扫命中立方体、命中点/法线正确、生成吸附节点 | **Success** |
| `ProceduralVine.Mesh.VertexAndLeafGeneration` | 顶点数=节点×环数、三角形/法线/UV/HISM 叶片数量 | **Success** |

运行方式（编辑器 Session Frontend，或命令行 `UnrealEditor-Cmd.exe World.uproject -ExecCmds="Automation RunTests ProceduralVine;Quit" -unattended`）。
`Saved/AutomationReports/index.json`：`succeeded=2, failed=0, errors=0`。

### 6.3 Python 运行时验证

脚本：`Tools/verify_vine.py`（11 项全通过）：

- 路径生成 89 节点（≤ MaxNodes=120）；根节点 z=3.0（法线偏移生效）
- **可复现性**：相同 Seed 两次生成逐点一致（89 vs 89）
- 网格顶点 712 = 89×8；三角形 4224；法线/UV 数量与顶点一致
- **HISM 叶片 17 个**（LeafDensity=0.5，同 Seed 复现一致）
- **Taper**：根半径 8.00 → 末端 1.50

### 6.4 补充说明

- 无渲染 `-nullrhi` commandlet 的编辑器世界不初始化碰撞场景（引擎自带 `line_trace_single` 也返回 None），
  因此真实射线命中使用完整 Automation 测试（编辑器 World）验证，而非 Python commandlet。
- 插件新增 `UVineGenerator::GenerateMeshData()` 蓝图/Python 接口，便于直接在脚本中验证与二次加工网格数据。

---

## 7. 通过 Unreal MCP 在编辑器中布置演示场景（2026-12-11）

UE 5.8 内置 AI Assistant MCP（`http://127.0.0.1:8000/mcp`）在项目启用 `EditorToolset` + `PCGToolset` 后，
会暴露 `editor_toolset.toolsets.*` 一整套可调用工具集。本次用它在实际编辑器中完成了场景布置与验证：

| 使用的工具 | 用途 |
|---|---|
| `scene.SceneTools.add_to_scene_from_class` | 生成 `StaticMeshActor`（缠绕柱）与 10 个 `VineGeneratorActor` |
| `object.ObjectTools.set_properties / get_properties` | 设置 Seed、节点数、吸附半径、Taper、叶片密度、材质等全部参数 |
| `material_instance.MaterialInstanceTools.create/set_vector_parameter` | 创建绿色叶片材质实例 `MI_VineLeaf_Green` |
| `EditorAppToolset.SetCameraTransform / CaptureViewport` | 设置相机并抓取真实视口截图 |
| `EditorAppToolset.StartPIE / StopPIE` | 启动/停止 PIE 触发 `bAutoGrowOnBeginPlay` 生长 |
| `LogsToolset.GetLogEntries` | 排查生长与网格状态 |

**场景布置**（关卡 `/Game/Map/DIM-2`）：
- 1 根 300×300×400 的立方体柱（放在 z=1200 高空，远离 VoxelTerrain 地形干扰；地形 Actor 设为 Hidden）
- 10 个藤蔓 Actor 分布在柱子各面、各高度，不同 Seed；合计生成 **1351 个节点**
- 枝干材质用引擎 `VertexColorMaterial` 显示内建的根棕→端绿顶点色渐变；叶片用绿色材质实例
- 叶片网格用 `/Engine/BasicShapes/Plane`，HISM 实例化

**验证结果**：MCP 直接读到 PIE 世界组件 `generatedNodeCount`、HISM `perInstanceSMData`（叶片实例数），
并抓取真实视口截图，确认枝干吸附贴面、叶片实例化、可视缠绕效果全部正常。

**演示截图**（本目录下）：
- `Vine_InEditor_Showcase.png` — 整根柱子缠绕效果
- `Vine_InEditor_Closeup.png` — 叶片与枝干特写

> 注：以上是最初的多 Actor 演示。单根藤蔓聚集的问题已在后续重构中彻底解决，见第 8 章。

---

## 8. 形态算法重构与单根藤蔓沿表面分布（2026-12-11）

用户反馈初版效果不像真实藤蔓。经资料调研（真实藤蔓的主蔓/侧枝层级、节间、叶序黄金角、
贴面攀援与螺旋缠绕；标准空间殖民算法用"影响半径内吸引点的加权平均方向"而非"最近点"），
对生长算法做了彻底重构，并修复了一系列在真实编辑器中暴露的问题。

### 8.1 调研结论与算法改造

| 问题（初版） | 改造 |
|---|---|
| 球形随机撒吸引点 → 局部聚集 | `GenerateSurfaceAttractors`：沿宿主表面测地线式扩展采样，Poisson 最小间距保证覆盖 |
| 朝"最近吸引点"生长 → 锯齿打结 | 标准空间殖民：朝影响半径内**所有**吸引点的距离加权平均方向生长 |
| 单根链 + 随机撒叶 | 主蔓/侧枝层级（`FVineTip` 多尖端 + `BranchDepth`）、黄金角叶序互生、末端渐细 |
| 无缠绕形态 | 可选螺旋缠绕（绕表面法线正弦摆动，`bEnableTwining`） |
| 种子不受控 | 全部形态随机统一走 `FRandomStream(RandomSeed)`，可复现 |

数据结构扩展：`FVineNode` 增加 `BranchDepth / ArcLength / ParentIndex`；新增 `FVineTip`（多尖端）；
`FVineGrowthSettings` 增加表面采样、分枝、缠绕、叶序等全部参数（见 3.x 节）。

### 8.2 调试中定位并修复的关键 Bug

1. **表面采样只生成 1 个吸引点**：斜向 sweep 的向内分量过大，球扫在离起点约 9cm 处就命中，
   候选点全被 Poisson 间距过滤。改为「切平面目标点 + 垂直下扫」两阶段采样。
2. **320 节点挤在 12cm 范围内（原地打转）**：贴面球扫起点贴表面太近，球心嵌在表面内，
   sweep 立刻命中脚下。同样改为「切向候选 + 垂直下扫」重新捕获表面。修复后节点覆盖整柱
   （X≈153–155，Y≈−141–150，Z≈11–386），叶片 111、生长尖端 8。
3. **网格渲染位置偏移**：生成数据是**世界坐标**，PMC/HISM 用组件局部坐标。
   `ApplyMeshData` 增加组件世界变换逆矩阵转换，保证任意组件变换下都贴合世界表面。
4. **编辑器视口看不到藤蔓**：`OnConstruction` 原来只在游戏世界生成，而视口捕获渲染的是编辑器世界。
   改为编辑器世界也生成（同步网格构建），并设 `bRegenerateOnConstruction=true` 触发。
5. **重开关卡后藤蔓退化成一小段**：关卡刚加载时宿主碰撞未就绪，表面采样扫不到柱子。
   `OnConstruction` 在编辑器世界用 `FTSTicker` 延迟 4 帧再生成，等待场景初始化完成。
6. **展示配色**：枝干引擎 `VertexColorMaterial` 显示异常（白），改用棕色材质实例
   `MI_VineStem_Brown`（棕 0.55/0.38/0.22）；叶片保持 `MI_VineLeaf_Green`，形成棕茎绿叶。

### 8.3 最终展示场景（已保存到 /Game/Map/DIM-2）

- **单根** `VineGeneratorActor`，从柱子 +X 面底部（152,0,30）出发，pitch=−90 使起始法线朝 +X
- 参数：MaxNodes=320、SegmentLength=16、AttractorCount=150、表面采样间距 42、最大分枝深度 1、
  叶序 137.5°、叶密度 0.5、叶片缩放 0.26–0.42、螺旋 pitch=220
- 柱子换浅灰蓝材质 `BasicShapeMaterial` 增强对比；关卡已保存，重新打开后藤蔓完整正确显示
- 重新生成的单根藤蔓：**320 节点 / 3200 顶点 / 18720 三角形 / 约 73 片叶 / 8 生长尖端**

**最终截图**（本目录下）：
- `Vine_Showcase_Final.png` — 整根柱子单藤蔓缠绕效果（棕茎绿叶）
- `Vine_Showcase_Closeup.png` — 枝干/叶片/分枝特写
- `Vine_Persist_Fixed.png` — 重新打开保存关卡后验证持久化的截图

### 8.4 复验结果（清理诊断日志后的发布版本）

- 编译：`WorldEditor Win64 Development` Result=Succeeded
- 自动化测试：`SphereTraceHitsSurface`、`VertexAndLeafGeneration` 均 Success
- Python 运行时验证：11 项全通过（路径/法线偏移/Seed 可复现/顶点三角形数/叶片/Taper）
- MCP 实测：重开关卡后节点数 320，藤蔓完整贴附柱面，截图确认持久化正常

---

## 9. 穿模与破洞修复：圆滑贴面管状网格（2026-12-11）

用户反馈藤蔓枝条「穿模破洞、不是一根圆滑的枝条」。截图确认：管壁被宿主表面切开呈扁平折叠状，
分叉处有敞开的破口，截面扭转成麻花、步距忽长忽短。定位到四个叠加根因并逐一修复。

### 9.1 根因

| 根因 | 说明 |
|---|---|
| 管心贴面偏移不足 | 管心只偏离表面 `SurfaceOffsetCm=3cm`，而根半径 `RootRadius=8cm`，管壁有约 5cm 插进宿主 |
| 分叉处不闭合 | `BuildChains` 把主蔓/侧枝拆成互不相交的链，链间不连接三角形，侧枝首环悬空成破口 |
| 平行移动帧退化翻转 | 切向急变时 `VectorPlaneProject` 退化重建固定基，相邻截面瞬间旋转 90–180°，管面自交折叠 |
| 步距/半径突变 | 吸附 snap 后节点间距可远小于段长；`RadiusScale` 每节点独立 ±12% 随机，相邻环忽粗忽细 |

### 9.2 修复（`VineMeshBuilder.cpp` 重写）

1. **贴面抬升**：按「截面内最接近宿主的径向」精确计算 `CenterLift`，
   `Lift = max(0, 0.6 − SurfaceOffsetCm + Radius·PlaneCos)`，管外壁贴住宿主而不穿模；
   自由生长节点不抬升。叶片基点同步改用抬起后的茎中心，避免埋进枝干。
2. **按父子关系连接三角形**：彻底放弃按链连接，改为对每个节点连接 `ParentIndex → i` 两环，
   分叉处多个孩子共享父环，天然闭合无破口。
3. **旋转最小化帧**：用 `FQuat::FindBetweenNormals(Tangent[parent], Tangent[i])` 搬运截面基，
   急转弯不退化；并强制相邻截面同向（`dot<0` 取反），杜绝扭转麻花。
4. **半径平滑 + 段长约束**：Taper 按全局弧长收尖（侧枝仅按层级缩一档，分叉不鼓粗瘤），
   抖动改用低频 `PerlinNoise1D`（±5%），且 `Radius ≤ 段长×0.42` 防止相邻截面穿插折叠。
5. **末端端盖**：给所有无子节点的末端补中心顶点封口，避免从端头看进空心洞。

### 9.3 生长侧配套（`VineGenerator.cpp` / `VineTypes.h`）

- 新增 `DirectionInertia`（默认 0.45）：新方向与上一实际步混合，抑制噪声/缠绕叠加的锯齿与回头。
- 吸附最小步距保护：snap 点离上一节点小于 `SegmentLength×0.55` 时放弃吸附，保留切向候选，维持均匀步距。

### 9.4 验证

- 编译：`WorldEditor Win64 Development` 通过（UBA 报错误码 5 为假失败；逐个手动 cl/link 均无真实错误，
  `UnrealEditor-ProceduralVine.dll` 19:07 正常产出）。
- Python 运行时验证脚本 11 项全通过（顶点数含端盖、法线/UV 对齐、Taper、叶片可复现）。
- 验证脚本同步更新：顶点数断言改为 `≥ 节点数×环数`（含端盖），Taper 用同环对径点测量，不受抬升影响。
- MCP 实测（DIM-2，重开关卡后新 DLL 生效，`directionInertia=0.45` 已加载）：
  节点数 320、根半径 12cm、径向段 10，整体视口与近景特写均确认——
  **管壁圆滑连续、无穿模、无破洞、无折叠，分叉处闭合**。
- 修复后截图（本目录下）：
  - `Vine_Fixed_Smooth.png` — 整柱视口：藤蔓管壁圆滑贴面、无破洞
  - `Vine_Fixed_Closeup.png` — 管壁/分叉近景特写，验证闭合与连续


---

## 10. 多宿主 Mesh / 密度 / 曲面细分（2026-12-11）

用户新需求：①多块 Mesh 都能蔓延；②密度参数控制藤蔓多少；③躯干曲面细分消除折角锯齿。

### 10.1 新增参数（`FVineGrowthSettings`）

| 参数 | 默认 | 说明 |
|---|---|---|
| `VineDensity` | 0 | 密度 0-1，越高藤蔓根数越多、覆盖越密 |
| `MaxVineRoots` | 8 | 密度为 1 时的最大藤蔓根数 |
| `bAutoFindHostMeshes` | false | 自动把生长半径内所有 StaticMesh 当宿主 |
| `HostActors` | 空 | 显式宿主列表（优先于自动发现） |
| `SubdivisionSteps` | 3 | 每条骨架边的 Catmull-Rom 细分数（0-8） |

### 10.2 实现

- **多宿主**：`CollectHostSeeds` 取每个宿主包围盒表面作采样种子；`GenerateSurfaceAttractors` 接受种子数组，
  从**每个**宿主表面测地线扩展吸引点，多根藤蔓可跨 Mesh 蔓延。关键修复：始终把"起点吸附点"作为第一个种子，
  否则多宿主模式下根部附近无吸引点，8 个尖端会被全部移除（曾导致只生成 8 节点）。
- **密度多根**：`GetVineRootCount = Lerp(1, MaxVineRoots, Density)`；`GenerateRootTransforms` 沿起点切平面
  散布各根起点（第 0 根恒在原点保证可复现）；组件与 `GeneratePathSync` 为每个根建独立 Tip，共享吸引点竞争养分。
- **曲面细分**：`VineMeshBuilder` 对每条父子边用 Catmull-Rom 位置/切线插值出 `SubdivisionSteps` 个中间环，
  帧沿细分路径旋转最小化搬运，半径/法线/颜色按 T 平滑插值；细分环追加在节点环之后（保持
  `Vertices[i*Rings+j] <-> Nodes[i]` 契约），三角形沿细分环序列连接，分叉仍共享父环闭合。

### 10.3 验证

- 编译通过（手动 cl/link 无真实错误；UBT error 5 仍是 UBA 假失败，DLL 正常产出）。
- `verify_vine.py` 11 项全通过；新增 `verify_vine_new.py` 5 项全通过：
  密度 0→1 根、密度 1→8 根、多根可复现、细分增顶点（0步 484 → 4步 2372）、三角形索引合法。
- MCP 实测（DIM-2，两柱场景）：600 节点达到上限、多根密集覆盖柱面、躯干圆滑无折角、无穿模破洞。
- 截图：`Vine_MultiHost_Density.png`（正面密集覆盖）、`Vine_MultiHost_Oblique.png`（斜角圆滑躯干）。

---

## 11. 躯干平滑度再优化：统一切线场 + 单一帧链 + 路径平滑（2026-12-11）

用户反馈"躯干还不平滑"。截图确认：管壁虽已是圆管，但节点环与细分环用了**两套切线/帧逻辑**，
接缝处截面朝向突变 → 折角与麻花；且原始节点路径本身有锯齿，Catmull-Rom 经过时跟着抖。

### 11.1 根因

| 根因 | 说明 |
|---|---|
| 双切线场 | 节点环用"父→子后向差分"切线，细分环用 Catmull-Rom 导数切线，接缝方向不一致 |
| 双帧链 | 节点帧用 `FindBetweenNormals(Tp,Ti)` 单独算，细分帧用 parallel transport，两条路径结果不同 → 扭转 |
| 路径锯齿 | 贴面 snap / 方向噪声让节点路径有折点，样条经过时保留折角 |
| 截面棱角 | RadialSegments=8 呈八棱柱观感 |

### 11.2 修复（`VineMeshBuilder.cpp`）

1. **统一切线场**：所有节点切线改为**中心差分**（子位置 − 父位置），与 Catmull-Rom 端点导数同向，C1 连续。
2. **单一帧传输链**：从根帧出发，沿每条父子边（含全部细分步）依次旋转最小化搬运，末端结果即子节点帧；
   节点环与细分环共用同一条链，彻底消除"另算节点帧"的扭转。TransportFrame 增加同向强制防 180° 翻转。
3. **节点路径平滑**：网格构建前做 3 次轻量 Laplacian 平滑（沿父子链向邻居中点靠拢，强度递减，根锚定），
   抹掉路径折点后再交给 Catmull-Rom；后续切线/控制点/环心/叶片基点全部用平滑后位置 `WorkPos`。
4. **更圆截面**：RadialSegments 默认 8→12，SubdivisionSteps 默认 3→4。
5. **生长端降抖**：DirectionInertia 0.45→0.72、NoiseAmplitude 0.45→0.20、TwineAmplitude 0.35→0.22，
   抑制急弯折返，走向更连贯。

### 11.3 验证

- 编译通过（手动 cl/link 无真实错误；UBA error 5 仍为假失败，DLL 19:44 正常产出）。
- `verify_vine.py` 11 项 + `verify_vine_new.py` 5 项全通过。
- MCP 实测特写：`Vine_Smooth_v2_Closeup.png`（统一切线/帧前）、`Vine_Smooth_v3_Closeup.png`（+路径平滑）、
  `Vine_Smooth_v4_Closeup.png`（+降抖参数），最终枝条走向平顺、管壁圆滑无折角无麻花。
- 场景 `DIM-2` 已保存（radialSegments=12、subdivisionSteps=5、directionInertia=0.72 等）。

---

## 12. 地板跨 Mesh 蔓延实测（2026-12-11）

用户要求："给它加上一个地板，让藤蔓蔓延过去"。在 `DIM-2` 场景新增地板
`StaticMeshActor_2`（Cube，scale 24×14×0.4，顶面 z=0），验证藤蔓在多块 Mesh 间蔓延。

### 12.1 关键点

- **起点法线朝向决定贴附宿主**：起点在柱面且法线水平时，表面采样沿柱面切平面扩展，采不到地板；
  起点法线朝上（pitch=0）时才会采样地板表面。
- **宿主选择**：
  - 显式 `HostActors=[地板]` + `bAutoFindHostMeshes=false` → 藤蔓纯铺在地板上（避开柱子）。
  - `bAutoFindHostMeshes=true`（柱+地板都是宿主）+ 起点放柱脚交界 (155,0,3) →
    藤蔓一部分爬柱、一部分铺地板，在柱脚自然衔接，呈现"从地面爬上支撑物"的真实形态。
- **采样参数**：`SurfaceSampleSpacing` 越小越蜿蜒茂密（70 会变直变稀，40 更好）；
  `AttractorRadius=900`、`AttractorCount=320`、`InfluenceRadius=260`、`MaxNodes=700` 支撑大面积覆盖。

### 12.2 最终效果

- 最终配置：自动发现宿主、起点柱脚、700 节点。
- 截图：`Vine_FloorSpread_AutoHost.png`（柱+地板连续蔓延，最佳）、
  `Vine_FloorSpread_Final.png`（俯视地板铺开）、`Vine_FloorSpread_FloorOnly.png`（仅地板宿主）。
- 场景 `DIM-2` 已保存。

---

## 13. 两块 Cube + 地面全部蔓延（2026-12-11）

用户要求："把那两块 cube 和地面全部蔓延"。旧行为把全部 8 个根放在生长原点切平面上，
因此第二块柱子和地板中心基本采不到藤蔓。本次修正三处：

1. **根分发到所有宿主**（新增 `bDistributeRootsAcrossHosts`，默认 true）：
   `CollectHostSeeds` 为每块 Mesh 采集包围盒面种子（并补顶面中心点，避免大地板中心漏采），
   `GenerateRootTransforms` 把其余根均匀分配到这些种子上，每块宿主都有自己的生长起点。
2. **吸引点按宿主轮询扩展**：`GenerateSurfaceAttractors` 的 Frontier 由随机选取改为轮询选取，
   大地板不再抢占全部预算；多宿主时吸引点只要落在任意种子覆盖半径内即保留。
3. **跨面球扫吸附**：缠绕后保留少量法向分量；当前法线下扫失败时沿实际前进方向做一次球扫，
   藤蔓可从地面自然爬上柱侧面，也可从柱侧面回铺到地面。

场景 `DIM-2` 最终配置为两块 Cube（y=0 / y=240）+ 大地板，自动发现宿主、12 根、
高节点预算，截图见 `Vine_AllHosts_Spread.png`。

---

## 14. 半径域覆盖 + 跨 Mesh 建桥 + 距离衰减（2026-12-11，算法换轨）

用户提出换一种做法：*"设定一个范围（半径），藤蔓会在这个半径所有 mesh 表面蔓延；
如果两个 mesh 之间没有碰到，藤蔓就建桥过去；越远离半径藤蔓就越弱或者越靠近越弱（越细）。"*
据此把生长模型从"空间殖民逐点生长"改成**半径域覆盖生长**，新增/改动如下。

### 14.1 新参数（`FVineGrowthSettings`，Category `Vine|Volume`）

| 参数 | 默认 | 含义 |
| --- | --- | --- |
| `GrowthRadius` | 900 | 以生成器为球心的生长半径；只对球内宿主表面铺吸引点 |
| `bBridgeGaps` | true | 尖端附近无可追点时，向远处未覆盖表面建桥 |
| `BridgeSearchRadius` | 600 | 建桥搜索半径 |
| `BridgeSag` | 12 | 桥段重力下垂量（sin 曲线，两端为 0） |
| `bFalloffNearCenter` | false | false=越靠半径边界越细；true=越靠球心越细 |
| `EdgeRadiusScale` | 0.2 | 半径边界处的半径倍率（中心线 → 边界从 1 衰减到该值） |

### 14.2 核心实现

1. **`UVineGenerator::GenerateVolumeAttractors`（新增）**：遍历每块宿主 Mesh 的包围盒，
   对顶面做 XY 网格下扫、四周侧面做水平网格扫描，Poisson 去重后只保留落在生长球内的表面点。
   结果打乱写入吸引点数组 —— 覆盖半径内所有 Mesh 的全部可见表面，而非沿单条路径殖民。
2. **跨 Mesh 建桥**：`FVineTip` 新增 `BridgeStart/BridgeTarget/BridgeSteps/BridgeTotalSteps`。
   尖端在 `InfluenceRadius` 内无吸引点、但 `BridgeSearchRadius` 内有远处未覆盖点时发起建桥，
   沿起点→目标的插值路径逐帧推进，叠加 `BridgeSag * sin(πt)` 下垂，到达后回到贴面生长。
   Mesh 表面相连（如柱子立在地板上）时无需建桥，只有真正断开才生成悬空桥段。
3. **距离衰减**：`AdvanceGrowth` 用节点到生长球心的距离 `t = dist/GrowthRadius`，
   把 `RadiusScale` 从 1 线性插值到 `EdgeRadiusScale`（`bFalloffNearCenter` 反向）；
   网格构建器本就消费 `RadiusScale`，无需改动。贴面段叠加自然抖动，桥段中段额外收细。

### 14.3 验证与场景

- 手动 cl/link 编译通过，新参数均已写入 DLL（UHT 反射字段确认）。
- 场景 `DIM-2` 改为**单个**生成器（删掉第 13 章 workaround 的多余两个）：
  球心 (150,120,30)、`GrowthRadius=950`、显式三块宿主、12 根、3000 节点预算。
- 生成结果：节点 x -154~1044 / y -522~755 / z 3~404，最远距球心 897 < 半径；
  两块柱子分别 1242 / 1622 节点、地板 x>300 有 500、x>700 有 259；
  `RadiusScale` 0.30~1.06，距离衰减生效。
- 建桥能力单独验证：把第二块柱子抬离地面、关闭根分发（根集中在球心）时，
  出现 4 个跨越空气间隙的悬空桥节点，证明 Mesh 断开时能建桥（截图 `Vine_Bridge_Forced.png`）。
- 最终效果截图：`Vine_Volume_wide.png` / `Vine_Volume_top.png` / `Vine_Volume_close.png`。
- 场景 `DIM-2` 已保存。

---

## 15. 修复：藤蔓躯干断面 / 一截截短棒

### 15.1 现象

半径域方案在柱面/地板上出现"一截截短棒"：段与段之间有斜切断面和空隙，
藤蔓躯干不连续。

### 15.2 根因（三处叠加）

1. **中心线错位（主因）**：`BuildTubeMesh` 中节点环中心 = `WorkPos + NodeLift`，
   其中自由节点 `NodeLift=0`、贴面节点 `NodeLift≈Radius`。而相邻细分环此前用
   条件判断：只要父或子任一贴面就用 `ComputeCenterLift(...)`（≈Radius），
   否则才用 `Lerp(NodeLift[P],NodeLift[i],T)`。于是跨在"贴面↔自由"节点之间的边，
   细分环中心被抬高几厘米、末端节点环却在表面 —— 管壁在边上撕裂成可见断面。
2. **平切端盖**：末端节点用单个中心点直接封口，藤蔓终止处露出硬断面。
3. **桥节点法线错误**：`AdvanceGrowth` 建桥时把"桥的前进方向"当成 `SurfaceNormal`，
   桥结束后尖端用这个水平法线下扫，永远命中不了表面，在桥末端断头。

### 15.3 修复

1. 细分环 lift 统一走 `Lerp(NodeLift[P],NodeLift[i],SmoothStep(T))`，
   与两端节点环严格共用同一条插值链，端点自然对齐，消除中心线错位。
2. 端盖改为**半球形收尖**（`CapSegments=3` 个递减半径环 + 顶点），
   藤蔓终止处自然收成圆头，不再露硬断面。
3. 桥节点 `SurfaceNormal` 继承上一个贴面节点的法线（不再用桥方向），
   桥结束后能正确下扫吸附回宿主表面。

### 15.4 验证

- 手动 cl/link 增量编译通过（`VineMeshBuilder.cpp`、`VineGenerator.cpp`）。
- 重开编辑器后单生成器重建：3000 节点、12 根、父子链 0 断裂索引。
- 截图 `Vine_DiagFix_Close.png` / `Vine_DiagFix_Oblique.png` / `Vine_DiagFix_Pillar.png`
  / `Vine_DiagFix_Top.png`：躯干连续圆滑、末端圆头收尖，断面消失。

---

## 16. 修复：cube 顶面藤蔓各长一段 / 整株不相连

### 16.1 现象

第 15 章修掉几何断面后，用户进一步反馈"cube 顶上的藤蔓要相连，藤蔓不能有任何断开的迹象"。
俯视图可见地板/柱面上是多段**互不相接**的独立藤蔓，另有一些"细如发丝的浅色线圈"。

### 16.2 根因（两个层面）

1. **拓扑断开**：`vineDensity=1 / maxVineRoots=12` 生成 12 个根，
   每个根各自长成一棵树，`ParentIndex` 互不相连 —— 并查集实测 12 个连通分量。
   建桥只在"附近无吸引点"时跨 mesh 空隙，不会主动连接两株已长成的藤蔓。
2. **细丝圈**：`NodeRadius` 下限仅 0.25cm，`Taper` 收尖叠加距离衰减
   （`EdgeRadiusScale=0.25`）后，大量节点半径被压到接近 0，绕成头发丝般的细圈，
   视觉上像断开的线。

### 16.3 修复

1. **`UVineGenerator::StitchComponents`（新增，VineGenerator.h/.cpp）**：
   生长结束后用并查集归并连通分量；反复取"主分量最近节点 ↔ 其它分量根"，
   生成一段贴着宿主表面（下扫吸附，失败则悬空+下垂）的缝合节点链，
   把其它分量的根挂到缝合链末端，整棵子树随之并入；
   最后按 `ParentIndex` 做拓扑重排（DFS），保证 `ParentIndex < i`
   （网格构建器硬约束）。`GeneratePathSync` 与 `UVineGrowthComponent::TickGrowth`
   均在生长结束时调用它。
2. **可见粗度下限**：`VineMeshBuilder` 把节点环与细分环的半径下限统一为
   `MinVisibleRadius = max(1.2, TipRadius*0.55)`，段长防折叠约束不再把半径压到下限以下，
   `RadiusScale` 下限从 0.4 提到 0.55 —— 细丝圈消失，粗细均匀。

### 16.4 验证

- 手动 cl/link 编译通过（缝合算法用到 `TArray::Pop`，UE5.8 起参数为
  `EAllowShrinking::No` 而非 bool，已适配）。
- 重开编辑器后：3063 节点、**1 个连通分量、1 个根**（修复前 12 个），
  缝合新增约 60 个节点。
- 截图 `Vine_Final_Connect_{Top,Oblique,Close}.png`：cube 顶面与地板上的藤蔓
  连成连续一张网，粗细均匀、末端圆头收尖，细丝圈与断面均消失。
- 场景 `DIM-2` 已保存。

---

## 17. 加密度 / 加叶子 / 包裹单块 Mesh

### 17.1 需求
用户要求"密度高一点、叶子多一点，把一块全部包裹起来的感觉"。

### 17.2 参数调整（纯参数，场景生成器）
| 参数 | 旧 | 新 | 作用 |
|---|---|---|---|
| surfaceSampleSpacing | 34 | 18 | 表面吸引点采样间距，降到下限使表面点最密 |
| attractorCount | 1000 | 3200 | 保留的表面吸引点上限 |
| maxNodes | 3000 | 9000 | 藤蔓节点总量 |
| maxVineRoots | 12 | 20 | 并发根数 |
| leafDensity | 0.26 | 0.52 | 每节点叶片概率翻倍 |
| killDistance | 16 | 11 | 吸引点更快消耗，覆盖更均匀 |
| influenceRadius | 260 | 200 | 更贴局部表面点 |
| branchChance / branchSpacing | 0.30 / 95 | 0.45 / 70 | 侧枝更多更频繁 |
| maxBranchDepth | 1 | 2 | 放开二级侧枝 |

### 17.3 代码改动（关键瓶颈）
`VineGenerator.cpp` 侧枝逻辑里活跃尖端数硬编码上限 8（`InOutTips.Num() < 8`），
导致无论密度多高，同时只有 8 条藤蔓铺开，藤蔓只走"最短树"的几条线，无法包裹整个表面。
改为 `MaxActiveTips = max(8, GetVineRootCount(Settings)*2)`，高密度时允许约 40 个活跃尖端并行铺开。
手动 cl/link 编译通过。

### 17.4 验证
- 重开编辑器后 **9055 节点、1 个连通分量、1 个根**，缝合仍有效。
- 柱面高区节点从 1457 → 2413（+65%），cube 顶面与侧面被藤蔓+叶子密集包裹。
- 截图 `Vine_Final_{Top,Oblique,Close}.png`（另有中间迭代 `Vine_Dense_*`、`Vine_Wrap_*`）。
- 场景 `DIM-2` 已保存（425MB；9000+ 节点序列化大，MCP 默认 30s 超时不够，
  需自定义 180s 超时客户端 `C:/tmp/save_long.py`）。

---

## 18. 视觉效果：从 Fab 下载并应用 PBR 材质

### 18.1 短板
藤蔓躯干与叶片此前都用 `/Engine/BasicShapes/BasicShapeMaterial` 纯色实例：
`MI_VineStem_Brown`（纯棕）、`MI_VineLeaf_Green`（纯荧光绿），叶片网格是引擎 Plane 方块。
插件自身 Content 目录为空，没有专属材质资产。

### 18.2 Fab 资源获取（UE5.8 内置 Fab 工具集）
- 发现 UE5.8 自带官方 `FabToolset.FabToolset`，通过 MCP 可调用：
  `SearchFabListings` / `SearchFabMyLibrary` / `GetFabListingDetails` / `InstallFabListing` / `FabSignIn`。
- 免费资源**无需手动登录**（编辑器已有 Epic 登录态）：
  `InstallFabListing` 传 `ListingId/AssetFormat=unreal-engine/EngineVersion=UE_5.8/DistributionMethod=asset_pack`
  即返回 `handed-to-editor`，分块下载到 `C:/Users/Administrator/AppData/Local/Temp/FabLibrary`，
  下载完自动导入项目 Content。
- 注意：`EngineVersion` / `DistributionMethod` 必须原样取自 search 结果的 `installOptions`，不能自造。
- 推荐工具集搜索比 WebFetch 抓网页更准（直接拿到 listingId / installOptions / engineVersions）。

### 18.3 下载并应用的资源
1. **Tree Bark Material Pack**（listing `4524ac14-...`，免费，9 组 PBR）：
   导入到 `/Game/Materials_TreeBark/`，含 4K BaseColor/Normal/ORMH 贴图 +
   `M_MasterBase` + 9 个 `MI_TreeBark_0X`。
   应用：`VineGrowth.VineMaterial = MI_TreeBark_01`。
   网格 UV 为 `U=j/Rings`、`V=ArcLength/25`，树皮沿藤蔓每 25cm 平铺，效果自然。
2. **Cozy Nature – Foliage Pack**（listing `d6f25a58-...`，免费）：
   导入到 `/Game/CozyNature/`，叶片材质 `M_Leafs`（BLEND_Masked / TwoSided /
   TwoSidedFoliage / 支持 HISM）+ `MI_LeafsOak`（三色渐变深绿）+ `T_Leaf_A` alpha 贴图。
   应用：`VineGrowth.LeafMaterial = MI_LeafsOak`。

### 18.4 关键坑：叶片放大才显形
刚换上 `MI_LeafsOak` 时叶片显示成**灰色碎块**——因为原 `leafScaleMin/Max=0.2/0.34`
太小，alpha 遮罩在这个尺度下混叠成一团。把叶片放大到 `0.9/1.5` 后，
椭圆叶片轮廓与深绿三色渐变正常显示；最终定稿 `0.7/1.1`（比例协调）。
Plane 网格保留即可（Masked 材质会把 Plane 裁成叶片形）。

### 18.5 验证
- 重开/重建后 9058 节点、**1 连通分量、1 根**（材质改动不影响拓扑）。
- 截图 `Vine_Visual_Final_{Close,Oblique}.png`：树皮纹理清晰、叶片为自然绿色椭圆、
  成簇分布，cube 包裹效果真实；中间过程图 `Vine_Bark_Test_*`、`Vine_LeafScale_*`。
- 场景 `DIM-2` 已保存（425MB）。

---

## 19. 写实风格叶片：Fab 照片级常春藤 + 自建 Masked/TwoSidedFoliage 材质

### 19.1 需求
用户反馈第 18 章的 `MI_LeafsOak` 叶片是**卡通纯色椭圆片**，要求改成写实风格。
诊断：`MI_LeafsOak` 无贴图参数，颜色全靠 `Color_01/02/03` 三个 Vector 参数程序化混合，
`M_Leafs` 只用一张 alpha 遮罩裁形 → 必然是纯色卡通感。必须换成带真实纹理的叶片贴图。

### 19.2 Fab 资源筛选（Ivy Plane）
- 搜索关键词用**单词**（`ivy`/`leaf`/`foliage`）；多词组合（`realistic leaves` 等）在
  Fab 搜索里返回 0。`call()` 复用 session 有时返回空，命令行每次新 session 更稳。
- 候选：`Ivy Plane`（listing `f33b8606-9ad8-4b5b-9329-314886e562a3`，免费 CC-BY）：
  照片级写实常春藤，含 opacity / Albedo / Normal / Roughness，契合藤蔓主题。
- 安装坑：只有 `converted-files` 格式，`installOptions` 无 engineVersion/distributionMethod；
  该 listing 有多个文件（zip + glb），首次调用返回 `choose-file`，需带上所选文件的 `fileId`
  （选 `ivy_plane.glb`）再次调用才 `handed-to-editor`。下载到 FabLibrary 后**不自动导入**。

### 19.3 提取内嵌贴图
glb 是二进制容器：12 字节头 + JSON chunk + BIN chunk。用 Python `struct` 解析：
- JSON 里 `images[].bufferView` 指向 BIN 偏移，直接切出 PNG。
- 得到 3 张 4K PNG：`ivy_basecolor`（RGBA，BaseColor+alpha，写实常春藤簇）、
  `ivy_tex2`（切线空间法线）、`ivy_mr`（MetalRough）。
- BaseColor 是**整簇**常春藤（Non-透明背景 RGBA），贴到单个 Plane 上即为一小丛叶子。

### 19.4 导入贴图 + 自建材质（关键工具链）
MCP 的 `EditorToolset.*` 没有通用 Python 执行；但 `editor_toolset.toolsets` 提供完整材质工具：
- `TextureTools.import_file(folder_path, asset_name, source_file)` 导入 PNG → Texture2D。
- `MaterialTools.create_material` / `add_expression` / `connect_expressions` /
  `connect_to_output` / `recompile`；`list_expression_classes` 查节点类。
- `MaterialInstanceTools.create/set_*_parameter`；`ObjectTools.set_properties` 设材质/贴图属性。
新建 `/Game/VineRealistic/Materials/M_IvyLeafRealistic`：
- 属性：`BlendMode=BLEND_Masked`、`TwoSided=true`、
  `ShadingModel=MSM_TwoSidedFoliage`、`bUsedWithInstancedStaticMeshes=true`。
- 三个 `MaterialExpressionTextureSampleParameter2D` 节点：
  `T_IvyLeaf_BC`→RGB 接 BaseColor、A 接 OpacityMask（兼 SubsurfaceColor 做透光）；
  `T_IvyLeaf_N`→RGB 接 Normal；`T_IvyLeaf_MR`→G 接 Roughness、R 接 AmbientOcclusion。
- **采样器类型坑**：MR 设为 `TC_Masks` 会报 "Sampler type is Color, should be Masks"；
  `TC_Default`+sRGB=false 报 "should be Linear Color"。解法：贴图保持 `TC_Default`/sRGB=false，
  把采样节点的 `SamplerType` 显式设为 `SAMPLERTYPE_LinearColor` 即编译通过。
  法线图 UE 自动识别为 `TC_Normalmap`/sRGB=false，节点 SamplerType 自动为 Normal。

### 19.5 场景应用与调参
- `VineGrowth.LeafMaterial = M_IvyLeafRealistic`（可直接用 Material，非实例也行）。
- 叶片整簇贴图比原卡通片小：`leafScaleMin/Max` 从 `0.7/1.1` 放大到 `1.3/1.9`，
  叶簇更饱满清晰；`leafDensity` 保持 `0.52`。
- 触发重建技巧：`set_properties` 改参数后须调 `ActorTools.set_actor_transform`（xform 参数）
  微调位置触发 OnConstruction，且 z 值要与上次**不同**（如 30→30.02）才会真正重建；
  重建须重设 `NodesPerFrame=2048`（重建会把它重置回 10，否则长得极慢）。

### 19.6 验证
- 重建后 9067 节点；截图 `Vine_RealLeaf_Final_{Close,Oblique}.png`：
  叶片为照片级写实常春藤（有叶脉/自然色变/透光与真实投影），无卡通纯色片、
  无方块、无透明孔洞；cube 被写实叶簇包裹，树皮躯干保留。
- 新资产 `/Game/VineRealistic/`（材质 + 3 贴图）与 `DIM-2` 均已保存。

---

## 20. 修复关卡文件膨胀：Transient 化生成数据

### 20.1 问题
高密度场景（9000 节点）保存后 `DIM-2.umap` 从 ~70KB 膨胀到 **407MB**。
根因：组件里生成的数据被序列化进关卡包——
① `GeneratedNodes`（9000 个 FVineNode）与 `Attractors` 调试数组；
② 真正的大头：`VineMesh`（ProceduralMeshComponent）经 Catmull-Rom 细分后的海量顶点/三角形，
   以及 `LeafHISM` 的数千叶片实例变换。

### 20.2 修复
`VineGrowthComponent.h/.cpp`：
- `GeneratedNodes`、`Attractors` 的 UPROPERTY 加 `Transient`。
- `VineMesh`、`LeafHISM` 的 UPROPERTY 加 `Transient`，且 `CreateDefaultSubobject(..., true)`
  把组件对象本身也标为 Transient（仅加属性标记不够，组件对象仍会被写入）。
- 依据：关卡 `bRegenerateOnConstruction=true`，打开时 OnConstruction 延迟几帧自动重建这些数据，
  完全无需持久化。

### 20.3 编译
UBT 增量构建再次触发 UBA 假失败（error 9666/5，NoUba 重试也报 5），
改用手动编译：`cd Engine/Source` 后用 `cl.exe @*.obj.rsp` 编译
VineGrowthComponent.cpp / VineGeneratorActor.cpp / Module.ProceduralVine.cpp，
再 `link.exe @UnrealEditor-ProceduralVine.dll.rsp`。
UHT 已由 UBT 先行刷新（gen.cpp 时间晚于源码），属性标志含 CPF_Transient(0x8)。

### 20.4 清除旧数据 + 验证
旧的 407MB 数据已写进文件，Transient 不会自动删除，需重新序列化：
用 `AssetTools.duplicate` 把 DIM-2 复制为 DIM-2_Clean（引擎重新序列化，丢弃 Transient 数据），
保存后新文件仅 **79KB**；关闭编辑器，用 Clean 文件覆盖 DIM-2.umap，删除临时副本。
重开验证：关卡路径 `/Game/Map/DIM-2` 正确、自动重建 9061 节点、写实叶片材质保留、
截图 `Vine_RealLeaf_Verify_Clean.png` 视觉无丢失。再次 save 后仍为 79KB（不再膨胀）。

---

## 21. 修复"中心点拖远仍强制绑定 cube"

### 21.1 现象
把生成器 Actor（生长中心）从 cube 附近拖到 x=1440（cube 在 x=0，GrowthRadius=950），
藤蔓仍长在 cube 上，并有一条长藤蔓把 cube 强行连回右侧生长区。
复现截图 `Vine_BindBug_Top.png`；修复后 `Vine_BindFix_Dragged_Top.png`（cube 干净、无长藤蔓）。

### 21.2 根因（两处都违反半径域约束）
1. **根种子收集** `CollectHostSeeds`：宿主距离过滤用 `max(AttractorRadius*2, 1200)=1900cm`，
   cube 距球心 1440cm < 1900 → 仍被当作宿主种子来源 → cube 上照样分到生长根。
2. **拓扑缝合** `StitchComponents`：缝合距离上限 `max(GrowthRadius*2.5, 2400)=2400cm`，
   且没有检查端点是否落在球内 → 把球外 cube 的藤蔓分量强行缝到主网。

### 21.3 修复
- `CollectHostSeeds`：宿主过滤距离改用 **GrowthRadius**，并用"包围盒最近点到球心的距离"
  而非包围盒中心距离判断——大地板中心虽远但覆盖球心，应保留；远处 cube 最近点在球外，剔除。
- `StitchComponents`：缝合距离上限改为 **GrowthRadius**；候选两端点用
  `DistSquared(P, InCenter) > RadiusSq` 过滤，球外分量不参与缝合。
- 两个入口（组件分帧 `TickGrowth` 与蓝图 `GeneratePathSync`）都复用这两个函数，自动生效。

### 21.4 验证
- 拖远到 x=1440 后重建：9002 节点，到球心最大平面距离 955cm（边界采样容差），
  仅 4 个节点 >950cm，**无跨越 cube 的长藤蔓**；俯视图确认 cube 上藤蔓完全消失。
- 恢复中心点到 x=150 回归：9078 节点，cube 重新被完整包裹（`Vine_BindFix_Restored.png`），
  与修复前视觉一致。场景已保存（80KB，无膨胀）。

---

## 22. 烘焙：把程序化藤蔓固化为 StaticMesh

### 22.1 用途
程序化藤蔓依赖生成器 Actor 实时采样/生长/构建网格（高密度场景可达上万节点、上百万三角形），
运行期开销与编辑器重建时间都较大。烘焙功能把当前生成结果一次性固化为普通 `UStaticMesh` 资产，
此后可像普通静态网格一样使用（摆放、合批、Nanite、Lightmap、打包发布），无需保留生成器。

### 22.2 使用方式（编辑器按钮）
选中场景里的 `VineGeneratorActor`，在 Details 面板 **`Vine|Bake`** 分类下设置：

| 设置项 | 默认 | 说明 |
|---|---|---|
| `Bake Asset Name` | `SM_VineBaked` | 生成的 StaticMesh 资产名 |
| `Bake Folder` | `/Game/VineBaked` | 资产保存目录（Content 下） |
| `Bake Include Leaves` | `true` | 是否把 HISM 叶片实例展开并一起写入网格 |
| `Bake Spawn Actor` | `true` | 烘焙后是否在生成器位置生成一个显示用 `StaticMeshActor` |

点击 **[Bake To Static Mesh]** 按钮（`UFUNCTION(CallInEditor)`）即执行。
也可在蓝图 / Python 调用 `UVineGrowthComponent::BakeToStaticMesh(...)`。

### 22.3 实现（`FVineBaker`，VineBaker.h/.cpp）
纯 C++ 烘焙器，输入为已生成的几何（世界坐标），输出 StaticMesh 资产：
1. **枝干**：从 `UProceduralMeshComponent` 的 Section 读出顶点/三角形/法线/UV0/顶点色，
   顶点减 Pivot（生成器位置）转局部坐标；逐三角形角创建 VertexInstance 保留 UV/法线接缝，
   并写入正交切线避免 MikkTSpace 退化切线警告。
2. **叶片**：读 `LeafMesh` 的 LOD0 `FMeshDescription`，按三角形角展开成扁平角数组，
   对每个 HISM 实例的世界变换做仿射变换（位置/法线/切线）后追加，顶点不共享以避免实例缩放导致 UV 错乱。
3. **双材质槽**：PolygonGroup 0 = `VineStem`（枝干材质），1 = `VineLeaves`（叶片材质），
   与 `VineMaterial` / `LeafMaterial` 一一对应，写实叶片贴图/透光/投影完整保留。
4. **资产构建**：`SetNumSourceModels(1)` → `CreateMeshDescription(0)` → `CommitMeshDescription(0)`
   → `Build()` → `FAssetRegistryModule::AssetCreated` → `EditorAssetLibrary::SaveAsset`。
   - **关键坑**：新建 `UStaticMesh` 的 SourceModels 为空，必须先 `SetNumSourceModels(1)`，
     否则 `CreateMeshDescription(0, MD)` 返回 nullptr、`CommitMeshDescription` 断言
     `IsSourceModelValid(LodIndex)` 崩溃；且应直接用 `CreateMeshDescription(0)` 返回的指针填充 MD。
   - UE5.8 `FString::TrimStart` 不接受参数、`TArray::SetNum(n, value)` 第二参不是填充值、
     `FMeshDescriptionBuilder` 无 `ReserveNewVertexInstances/ReserveNewPolygons`（在 `FMeshDescription` 上）。

### 22.4 模块依赖
Build.cs 新增 `MeshConversion` / `StaticMeshDescription` / `MeshDescription`（Runtime，网格构建）；
Editor-only 依赖 `AssetRegistry` / `EditorScriptingUtilities` / `UnrealEd`（资产创建与保存），
烘焙实现整体包在 `#if WITH_EDITOR` 内，Game target 提供空实现桩。

### 22.5 验证
- Automation 测试（commandlet，`-nullrhi`）：
  - `ProceduralVine.Bake.GeneratesStaticMesh`：合成网格 → 1928 三角形 StaticMesh、双材质槽、LOD0 渲染数据，Success。
  - `ProceduralVine.Bake.ExpandsLeaves`：Plane 叶片源 + 5 实例 → 叶片被展开进网格，Success。
- **端到端**（真实编辑器 + DIM-2 场景，Python `gen.bake_to_static_mesh()` 触发按钮）：
  9061 节点 → `/Game/VineBaked/SM_VineBaked`（约 26MB），**1,307,916 枝干三角形 + 1,401 叶片实例**，
  场景生成 `SM_VineBaked_Baked` StaticMeshActor；截图 `Vine_Baked_StaticMesh.png` 确认树皮枝干 +
  写实常春藤叶完整保留、无灰块/丢材质。
- 注意：高密度场景烘焙后三角形数达百万级、资产数十 MB，属预期；如不需要叶片可关闭
  `Bake Include Leaves` 大幅减小资产。

### 22.6 与 Transient 的关系
生成数据（GeneratedNodes / VineMesh / LeafHISM）仍是 Transient、不写入关卡；烘焙是把它们的
"快照"写入独立 StaticMesh 资产，二者互不冲突：关卡保持 79KB 轻量，烘焙资产按需生成。

---

## 23. 叶片贴面修正：拐角/轮廓处紧贴宿主

### 23.1 问题
叶片在藤蔓节点上按「藤蔓中心 + 法线抬起 + 随机抖动」放置，叶面几乎平行于宿主表面。
但叶片 mesh 自身有尺寸（写实常春藤是一簇叶子，scale 1.3~1.9 后更大）。
在 cube 的棱边/凸角处，叶片平面会跨越两个面，一部分伸出模型轮廓悬空，视觉上"叶片超过模型、不贴"。

### 23.2 实现（`UVineGrowthComponent::ConformLeavesToSurface`，游戏线程）
网格构建器在线程池、无 World 不能射线；贴面后处理放在游戏线程的 `ApplyMeshData`，
写入 HISM 之前对每片叶子的世界变换做修正。烘焙读取的正是 HISM 实例变换，因此烘焙自动得到同一份贴合数据。

每片叶子（**关键原则：叶柄落点固定在藤蔓躯干上，修正只改"朝向 + 尺寸"，绝不移动叶片、绝不剔除**）：
1. **探测表面法线（仅取法线，不移动位置）**：从叶片几何中心沿 -叶面法线做球扫，命中宿主表面只取命中法线
   作为"转向目标"；**叶片位置仍留在原藤蔓躯干上**，不放回命中表面（早期版本把叶片吸附到模型表面，
   导致叶片被压到藤蔓躯干下面，已废弃）。
2. **拐角顺面转向**：把叶片 Z 轴对齐命中法线（切向尽量保留原 X），让叶片在棱边/拐角处顺着宿主表面转折。
3. **边缘收缩（不剔除、不移动）**：用叶片包围盒 0.65 倍有效半径取四角采样点，围绕"叶柄原点 + 新旋转后的
   局部中心"展开；从各点下扫验证是否仍在同一面上、距表面是否在容差内；越过轮廓/拐角就逐级缩小叶片，
   缩放围绕叶柄原点进行（叶片朝藤蔓躯干收拢，而非压向模型面）。缩到 `LeafConformMinScale`（下限 0.55）即止，
   **不删除叶片**——高密度场景必须保住覆盖率。
4. **容错**：中心下方无表面（跨 cube 的桥接藤蔓、叶片贴在藤蔓上而非宿主上）时保留原变换，不做处理。

### 23.3 设置项（Vine|Leaf 分类）
| 设置 | 默认 | 说明 |
|---|---|---|
| `bConformLeavesToSurface` | true | 是否启用贴面修正 |
| `LeafConformProbeLift` | 12 | 射线起点沿法线抬起，避免打到枝干自身 |
| `LeafConformMaxDrop` | 28 | 向下探测最大距离，超出视为悬空 |
| `LeafConformEdgeTolerance` | 5 | 边缘点到表面的贴合容差（实际判定放宽 3 倍） |
| `LeafConformShrinkStep` | 0.75 | 超出轮廓时每级缩小比例 |
| `LeafConformMinScale` | 0.4 | 缩小下限（代码强制 ≥0.55，保证密度） |

### 23.4 验证
- 编译：UBT + 手动 cl/link，DLL 429KB。
- 场景：DIM-2，9061 节点，生成正常，无断言/错误。
- 视觉：`Vine_LeafConform_Top.png`（俯视）、`Vine_LeafConform_CornerCloseup.png`（顶角特写）确认——
  叶片紧贴 cube 顶面与侧面、沿棱边转折自然，顶角处无大片伸出轮廓悬空；顶面/侧面绿色覆盖茂密，
  高密度包裹效果未被破坏。

## 24. 躯干密度与叶子密度分离、默认高密度（2026-12-12）

### 24.1 需求与语义澄清
用户指出叶子偏稀，并明确两个密度各自的含义：
- **躯干密度** = 生成多少条藤蔓（藤蔓条数），与叶子多少无关。
- **叶子密度** = 在这些藤蔓上生成多少叶子。
两者相互独立、都可调，默认都取高密度。

### 24.2 两条独立链路
| 密度 | 设置项 | 作用链路 |
|---|---|---|
| 躯干密度 | `VineDensity`(默认 1.0) + `MaxVineRoots`(默认 12) | 根数 = `Lerp(1, MaxVineRoots, VineDensity)`；同时决定活跃尖端上限 `max(8, 根数*2)` |
| 叶子密度 | `LeafDensity`(默认 0.9) | `VineMeshBuilder` 每节点出叶概率；末端靠 `SizeFalloff` 缩小收尾 |

### 24.3 改动的三个根因
1. **代码默认值偏低**：`VineDensity` 0→1.0、`MaxVineRoots` 8→12、`LeafDensity` 0.35→0.9。
2. **出叶被二次压制**：旧逻辑 `FRand() > LeafDensity * Node.Energy`，末端 Energy 低导致叶片大片缺失。
   改为 `LeafDensity * Lerp(0.85, 1.0, Energy)` —— 密度直接主导，只在末端极轻微渐稀。
3. **场景 Actor 覆盖了默认值**：DIM-2 的 `VineGeneratorActor_0` 上显式存着 `leafDensity=0.52`，
   改 C++ 默认值不影响已保存实例，必须通过 ObjectTools.set_properties 重设场景值为 0.95 并重建。

### 24.4 场景最终参数
- `vineDensity=1.0`、`maxVineRoots=20`、`leafDensity=0.95`
- 其余沿用高密度包裹参数：maxNodes=9000、surfaceSampleSpacing=18、attractorCount=3200、leafScale 1.3~1.9。
- 重建后 9067 节点，save_assets 持久化，重开复核值不丢失。

### 24.5 验证
- 编译：UBT 本次直接 Succeeded（DLL 430080B，00:22）。
- 视觉：`Vine_LeafDense_Top.png` / `Corner.png` —— cube 顶面、侧面与地面绿色连续覆盖、
  叶片成簇茂密附着、沿棱边转折自然、无大片悬空或压到躯干下方。较上一版明显更密。

## 25. 性能优化：热点循环去开方 + O(n²) 去重网格化（2026-12-12）

### 25.1 背景
高密度默认配置后场景约 9000 节点、3200 吸引点、数千叶片，生成耗时值得优化。定位到三个 CPU 热点。

### 25.2 优化项
1. **吸引点去重 O(n²) → 空间哈希网格**（`GenerateVolumeAttractors::TryAddSample`）：
   原逻辑每接受一个采样点线性扫描整个 `Accepted` 数组判重（采样候选上万时是平方级）。
   改为 `TMap<FIntVector, TArray<int32>>` 网格（cell = 去重半径），只查 3×3×3 相邻 27 格，
   逻辑等价、复杂度降到近 O(n)。
2. **生长热点循环消除开方**（`AdvanceGrowth`）：
   - 清理阶段每步遍历「所有尖端 × 所有吸引点」判影响半径，原用 `FVector::Dist`（含 sqrt），
     约 9000 步 × 数十尖端 × 3200 点 = 上亿次调用；改用预计算 `InfluenceSq` + `DistSquared`。
   - 加权方向循环先用 `SizeSquared` 剔除半径外点，仅邻域内才 `Sqrt`（绝大多数点被无开方跳过）。
   - 养分消耗、桥接消耗吸引点同样改 `DistSquared`。
3. 全部为纯加速改动，算法与视觉结果不变（优化前后截图 `Vine_LeafDense_*` 与 `Vine_LeafOpt_*` 一致，节点数 ~9067）。

### 25.3 测试修复
`ProceduralVine.Mesh.VertexAndLeafGeneration` 断言写死「顶点数 = 节点数 × 环数」，
在启用 `SubdivisionSteps=4`（躯干平滑细分）后顶点数增加导致误报失败。改为「顶点数 >= 节点数 × 环数」
的范围断言（细分/端盖会插入额外顶点），符合真实语义。

### 25.4 验证
- 编译：手动 cl/link 通过（DLL 436224B）。
- 自动化测试：`UnrealEditor-Cmd -ExecCmds="Automation RunTests ProceduralVine"` 4/4 Success
  （Attach.SphereTraceHitsSurface / Mesh.VertexAndLeafGeneration / Bake.GeneratesStaticMesh / Bake.ExpandsLeaves）。
- 场景：DIM-2 9082 节点、截图视觉与优化前一致、无断裂/穿模/叶片异常。
- 生成耗时（改 seed 重建，含 MCP 轮询开销）：优化后均值 ~2.86s（3 次：2.84/2.85/2.88）。

## 26. 躯干高密度缠绕 + 攀爬高度限制（2026-12-12）

### 26.1 需求
1. 叶子高密度已满意，但藤蔓躯干太少、缺少"一层层缠绕包裹"的感觉；要求 VineDensity=1 时半径域内躯干爬满、无明显空隙。
2. 新增功能：限制藤蔓能爬多高，以 Actor Location 为原点（相对 Z 高度上限）。

### 26.2 根因与改动
**躯干条数受限**：`GetVineRootCount()` 把根数 clamp 到 24（场景此前设 20），`MaxVineRoots` 默认仅 12。
- clamp 上限 24→128、默认值 12→64；场景设 `vineDensity=1, maxVineRoots=64`。
- 覆盖预算同步提高：`maxNodes=26000`、`attractorCount=7000`、`surfaceSampleSpacing=16`。

**层层缠绕**：新增 `StemLayers`(默认3) + `StemLayerSpacing`(默认6cm)，给每个生长尖端 `FVineTip.SurfaceLift` 字段，
根按 `r % Layers` 循环分配到不同贴面高度层，侧枝继承父层；吸附高度 = SurfaceOffsetCm + SurfaceLift。
- 关键教训：初版层间距 22cm 导致藤蔓中心离表面约 47cm，加粗半径后变成悬空粗绳（见 StemsOnly_Pillar.png）。
  层间距降到 6cm 后藤蔓紧贴表面分层交织；"缠绕感"主要来自多根路径交织，而非大幅抬高。
- 枝条粗细：场景 `rootRadius 14→5, tipRadius 1.5`，细藤更易形成密织网（Stems_Thin_* / Vine_Thin_Leaf_Pillar.png 验证，柱面几乎全绿）。

**攀爬高度限制**：新增 `MaxClimbHeight`(默认0=不限制)，统一工具 `VineLocal::ClimbCeilingZ/AboveCeiling`，以原点(Actor Location).Z + 值为世界 Z 上限。贯穿：
- 吸引点采样（GenerateVolumeAttractors / GenerateSurfaceAttractors / GenerateAttractors 退化球形）超高表面不铺点；
- 根位置（GenerateRootTransforms 两处分支）超高钳制；
- 逐节点生长（AdvanceGrowth）：接近上限时按余量压平向上方向、超上限则投影到水平面；Candidate/两处吸附点/桥段节点全部钳制到 CeilingZ；
- 缝合（StitchComponents）节点同样钳制。

### 26.3 验证
- 编译：UBT 曾假失败(OtherCompilationError)，手动 cl/link 通过（DLL 441344B）。
- 高度限制**精确验证**（读取 GeneratedNodes 最大 Z，Actor Z=30）：
  - 无限制 maxZ=432.8；
  - MaxClimbHeight=180（上限 z=210）→ 实测 maxZ=210.0 ✓；
  - MaxClimbHeight=60（上限 z=90）→ 实测 maxZ=90.0 ✓；节点数基本不变（压平后水平蔓延而非消失）。
- 视觉：细藤带叶柱面层层包裹、几乎全绿、无悬空穿模（Vine_Thin_Leaf_Pillar.png）。
- 自动化测试：`UnrealEditor-Cmd -ExecCmds="Automation RunTests ProceduralVine"` 4/4 Success。
- 场景 DIM-2 已保存（约 26k 节点）。
- 文档：可搜索 HTML 75 项（新增 MaxClimbHeight/StemLayers/StemLayerSpacing）。
