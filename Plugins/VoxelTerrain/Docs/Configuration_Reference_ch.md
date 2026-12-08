# 配置参考（Configuration Reference）

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

> 本文是 `Configuration_Reference_en.md` 的中文版本，两文件内容一一对应。

下列默认值全部取自插件源码（UE 5.8）。每个值都可以在 Details 面板里修改；可用
`BlueprintReadWrite` 的项会特别标注。

单位：除另有说明外，全文统一使用 **Unreal 厘米（cm）**。

---

## 1. 固定的世界常量 —— `VoxelConfig`（`Source/VoxelTerrain/Public/VoxelTypes.h`）

```cpp
namespace VoxelConfig
{
    static constexpr int32 ChunkSize   = 64;      // voxels per chunk edge
    static constexpr int32 ChunkStride = 65;      // sampling points inside a chunk (ChunkSize + 1)
    static constexpr int32 PaddedStride= 67;      // ChunkStride + 2  (one voxel halo on each side)
    static constexpr int32 PaddedOffset= 1;       // index offset of the halo
    static constexpr float VoxelSize   = 100.f;   // cm per LOD0 voxel
}
```

派生尺寸（LOD 0）：

| 量 | 数值 |
|---|---|
| 体素边长 | 100 cm |
| 区块边长 | 64 × 100 cm = **6400 cm**（64 m） |
| 每个区块的采样点（含 halo） | 67 × 67 × 67 |
| 区块 `(x,y,z)` 的世界原点 | `(x·6400, y·6400, z·6400)` cm |
| LOD *n* 的体素边长 | `100 · 2ⁿ` cm |

这些是编译期常量：修改它们需要重新编译。

---

## 2. `UVoxelTerrainComponent` —— 组件属性

| 属性 | 类型 | 默认值 | 有效 / 推荐范围 | 说明 |
|---|---|---|---|---|
| `TerrainMaterial` | `UMaterialInterface` | `nullptr` | 任意表面材质 | 所有区块都会用到。未设置时使用 `UMaterial::GetDefaultMaterial(MD_Surface)`。必须通过 `GetUsedMaterials()` 上报材质。 |
| `LOD0RadiusChunksXY` | `int32` | `4` | 2 … 16 | 以**区块**为单位的 pawn 周围加载半径（X、Y 方向，方形范围）。默认 4 是测出来的：8 意味着 512-768 m 的 1 m 体素，而它是绘制量里最大的那一项；这个窗口外面的区域由 LOD1/LOD2 覆盖（`8 2 2` / `4 1 2` / `4 1 3` 的实测对比见架构篇 §7）。 |
| `LOD0RadiusChunksZ` | `int32` | `1` | 1 … 6 | 垂直方向加载半径（区块数）。默认 1 是测出来的，它修好了相机往下走时的帧率下降：2 个区块的 slab 恰好把最贵的区块放在地下绘制量最差的地方。 |
| `LODShellChunks` | `int32` | `2` | 1 … 8 | 每一级 LOD 窗口额外增加的厚度，用该窗口自己的区块单位（`BuildLODWindows` 把下一级的窗口减半再加上它）。它是外部视距旋钮，不是水密性旋钮：`4 1 2` 流送最粗的窗口宽 10 块（2 560 m），`4 1 1` 是 8 块（2 048 m）且地表实测 164.3 fps 对 154.2-154.5，`4 1 4` 是 14 块且实测 33.46 M 常驻三角形、101 fps。水密性由 `MinNestingMarginChunks` 保证；壳 1 现在水密，它只是少看一些（架构篇 §7、故障排查 §2.1）。 |
| `MinNestingMarginChunks` | `int32` | `1` | 0 … 4 | 一个 LOD 窗口必须在所有六个方向上、与下一级窗口覆盖范围之间留下的自己单位的区块数（`VoxelLOD::EnsureNestingMargin`，`VoxelLODUtil.h` 第 8 条）。1 是保证每个常驻 LOD-L 区块都有一个 LOD-(L-1) 邻居去缝合 transition 面的最小值，因为覆盖是由更细的窗口决定的：没有这个余量，一个粗区块可能直接面对细两级的几何，`ComputeTransitionMask` 找不到已加载的面邻居，粗的一级要么平平地网格化那个面，要么整个面组被跳过。0 只对齐窗口、不为余量增长它，只为度量这个差别而存在（`VoxelTerrain.NestingMargin 0`）；出厂的壳 2 本来就报 `nesting-margin=2`，所以这个默认值不改变之前出厂的任何行为。 |
| `UnloadDelay` | `float` | `2.0` | 0.5 … 10 秒 | 区块必须在卸载半径外停留多久才会被回收。 |
| `bGenerateCollision` | `bool` | `true` | — | 碰撞池总开关。关掉会释放全部碰撞代理。 |
| `CollisionRadius` | `FIntVector` | `(1,1,1)` | (0,0,0) … (3,3,3) | 以区块为单位、围绕 pawn 保持碰撞的盒子的半尺寸。 |
| `CollisionRebuildsPerTick` | `int32` | `3` | 1 … 64 | 一次编辑每帧允许重 cook 多少个区块的碰撞。编辑只把碰到的区块标脏；`ProcessDirtyCollisionRebuilds()`（自己的 core ticker，每帧一拍）每帧最多重 cook 那么多个，从离观察 pawn 最近的开始。`1-2` 把 cook 摊到最多的帧上，`64` 就是原来在点击那一帧里全部 cook 的行为。碰撞因此最多落后体素数据 `碰到的区块数 / CollisionRebuildsPerTick` 帧，而且无论这个数是多少，每帧的 cook 还有一个 2 ms 上限。实测权衡见架构篇 §5。 |
| `bStreamingMemoryGuard` | `bool` | `true` | 除“固定常驻集”的回归基线外都应开启 | 每一拍 `StreamTick` 都会读操作系统还能给出多少（`FPlatformMemory::GetStats`），当 **commit** 余量低于 `MemoryGuardReserveMB` 时，它以更大的设置不再请求更多区块：先放弃最外层 LOD 壳层，再下一层，壳层全没了才开始削窗口半径；放弃掉的部分立刻回收，不走 `UnloadDelay` 的宽限。没有它，装不下的世界会死在 `FMemory::Malloc`（"Ran out of memory allocating N bytes"），通常是在渲染线程上创建某个区块的顶点缓冲时。只在需要复现固定常驻集时关掉它。 |
| `MemoryGuardReserveMB` | `int32` | `768` | 128 … 16384 MB | 护栏要求地形拿走自己需要的东西之后仍留下的 commit（MB）：编辑器、渲染器、碰撞烘焙、单次区块生成的瞬时峰值、一次诊断遍历全在这块预留里（出厂窗口下 `VoxelTerrain.AutoSelfTest` 握着约 2 200 万条边记录）。水密检查的安全边际也取自同一个数字。与 `VoxelTerrain.MemoryStats` 对照；运行时用 `VoxelTerrain.MemoryReserve` 修改。 |
| `MaxResidentChunks` | `int32` | `0` | 0 = 不设上限 | 与系统报告无关的常驻区块硬上限。一个 LOD0 区块的成本是它的体素缓存（`300 763 × sizeof(FVoxel)`）加上 18 KB 表面网格、CPU 侧网格与它们的 GPU 拷贝。 |
| `MaxConcurrentChunkRequests` | `int32` | `64` | 8 核机器上 8 … 128 | 同时在飞的区块生成任务数。每一个都持有 `300 763` 采样体素网格、在其上构建的网格，以及它对齐接缝所需的更细区块的共享引用，因此这是常驻集之上的瞬时峰值——同时它也是决定**冷加载地形有多快**的阀门：每一流送拍派发的是这个队列还能容纳的量，因此更大的上限能喂养更多核心（提高之前先用 `StreamDiag` 的 `window fully resident` 行测预热时间），而已经饱和的线程池只会把队列填满、速率不变。 |
| `bReplaceChunkMeshInPlace` | `bool` | `false` | 关，直到它的接缝问题被解决 | 在替代方案生成期间保留区块当前的网格，而不是先把区块丢掉。重网格一个常驻区块（因为更细的邻居到达或被卸载而过渡 mask 变了）会在工作任务的整个期间把它的几何拆除——实测每个区块 206–382 ms 的洞，视角移动时每个 5 秒窗口 24–72 个区块。打开后这一列变成 0，而同样多的重网格仍在发生。**但同一个移动视角的运行接着会过不了 watertight 门禁**：LOD≤1 `cracks=7835 overlaps=15`，LOD≤2 `cracks=15996 overlaps=34`，集中在 40 个 LOD1 区块，而拆除路径三次都是 `RESULT WATERTIGHT`。两个能让它安全的解释都被实测排除：存的过渡 mask 全部与邻居一致，而且每一次 in-place 重网格都逐位相同地重生成自己的体素格子（`SelfTest mask agreement`、`StreamDiag coverage gaps` 的格子列）。两次运行与量具都在 Architecture_and_Performance_ch §2。在活动会话里用 `VoxelTerrain.RemeshInPlace` 做 A/B。 |
| `bCoarseCoverFirst` | `bool` | `false` | 除非“远区域出现得太晚”就是你要修的问题 | 让粗区块立刻生成并 mesh，在它更细的邻居还不存在的那些面上不带过渡带，并在那些邻居落地后就地重网格它，而不是等到它本该用来建带的那个邻居常驻。冷加载实测：同时为空的窗口格峰值从 252 降到 174，但预热一点也没变快（`window fully resident` 仍是 5.1 / 5.1 / 10.1 秒，因为工作量搬进了队列：LOD2 的 `queue` 每块 66.7 → 104.4 ms），并且 198 个粗区块被迫重网格，而等待本来避免了这些。这是一种覆盖偏好，不是速度收益。用 `VoxelTerrain.CoarseCoverFirst` 做 A/B。 |
| `NoiseLayers` | `TArray<FVoxelNoiseLayerInfo>` | 空 | 1 … 4 层 | 2D 高度噪声（第 4 节）。 |
| `NoiseLayers3D` | `TArray<FVoxelNoiseLayer3DInfo>` | 空 | 0 … 2 层 | 3D 体积噪声，洞穴系统使用（第 4 节）。 |
| `BiomeTexture` | `UTexture2D` | `nullptr` | 必须方形，R 通道 = biome id | 植被生态图（实验性功能，见限制说明）。 |
| `VegetationConfigs` | `TArray<FVoxelVegetationConfig>` | 空 | — | 植被规则（实验性）。 |
| `VoxelGeneratorClass` | `TSubclassOf<UVoxelGenerator>` | `UVoxelGenerator` | 任意子类 | 在 `BeginPlay()` 中实例化的类；换成你自己的生成器。`EditAnywhere`、`BlueprintReadWrite`、`AllowPrivateAccess`。 |

流送开销随加载盒子的体积增长：候选扫描会访问
`(2·XY + 1)² · (2·Z + 1)` 个区块 —— `8/2` → `17·17·5 = 1445`，`14/4` → `29·29·9 = 7599`。
每拍请求下限是 12 / 24 / 40，取决于 pawn 速度（见 `Architecture_and_Performance_ch.md` §2），但它只是下限：
每一拍真正派发的是 `MaxConcurrentChunkRequests` 还能容纳的量。所以更大的半径主要意味着更长的预热时间和
更多常驻区块，而不是更大的单帧尖峰。

---

## 3. `FVoxelGeneratorSettings` —— 组件上的 `VoxelGenerator.Settings`

访问方式：生成器实例（`VoxelGenerator`）是私有的，在 `BeginPlay()` 中由 `VoxelGeneratorClass` 创建，
因此 `Settings` 要通过**生成器类的 Class Defaults** 来编辑：

1. 创建一个 `UVoxelGenerator` 的子类（它带 `Blueprintable`、`BlueprintType`）。
2. 在子类的 **Class Defaults**（Blueprint）或构造函数（C++）里设值。
3. 把地形组件的 `VoxelGeneratorClass` 指到这个子类。

Blueprint 子类只能修改 `Settings`；噪声相关函数
（`SampleDensityWithSurface`、`Fbm`、`Fbm2D`、`TexFbm2D`、`TexFbm3D`）是普通 C++ `virtual`
方法，必须在 C++ 子类里覆写（它们是每个体素都会调用的，因此刻意没有做成 `BlueprintNativeEvent`）。

| 属性 | 类型 | 默认值 | 含义 |
|---|---|---|---|
| `BaseWorldZ` | `float` | `1600` | 地形平均表面所在的世界 Z，单位 cm。 |
| `HillHeight` | `float` | `2000` | 2D 表面噪声的振幅，单位 cm。表面范围 `BaseWorldZ ± HillHeight`。 |
| `NoiseFreq` | `float` | `0.00035` | 基准频率，单位 1/cm。特征尺度 ≈ `1 / NoiseFreq` ≈ 2857 cm。同时也是洞穴噪声（`NoiseFreq · 0.7`）和洞穴遮罩（`NoiseFreq · 0.25`）的缩放基准。 |
| `Octaves` | `int32` | `5` | 分形布朗运动（fBm）的 octave 数（回退路径与洞穴噪声）。 |
| `Lacunarity` | `float` | `2.0` | 每个 octave 的频率倍率。 |
| `Persistence` | `float` | `0.5` | 每个 octave 的振幅倍率。 |
| `Seed` | `int32` | `1337` | 整数种子；会转换成 Perlin 偏移 `(Seed·13.37, Seed·7.77, Seed·3.21)`。 |
| `CaveStrength` | `float` | `600` | 施加到洞穴侵蚀项上的垂直偏移（洞穴可以切多深）。 |
| `CaveThreshold` | `float` | `0.15` | 洞穴遮罩阈值，噪声单位 `[-1, 1]`。越小洞穴体积越多；`1.0` 完全关闭洞穴。 |

### 密度是如何算出来的（`UVoxelGenerator::GenerateChunk`）

```
SurfaceNoise(X,Y) = TexFbm2D(X,Y)                       // in [-1, 1]
SurfaceZ(X,Y)     = BaseWorldZ + SurfaceNoise * HillHeight

density(P)        = SurfaceZ - P.Z                       // > 0 below the surface
caveMask(P)       = smoothstep(CaveThreshold, ±0.1, PerlinNoise3D(P * NoiseFreq * 0.25))
caveDensity(P)    = smoothMax(|A| - r, |B| - r, 0.05) * (1 / (NoiseFreq*0.7)) * 1.2
                    A = TexFbm3D(P * NoiseFreq*0.7), B = TexFbm3D(A + (317,173,97))
                    r = 0.15 * caveMask(P)
density(P)        = min(density(P), caveDensity(P))      // caves erode, only where the mask is on

weight(P)         = clamp(-(density(P)) / 150, -1, 1) * 127   -> int8
```

* `weight < 0`  → **实心**体素（`FVoxel::IsSolid()`）。
* `weight >= 0` → 空气。
* 150 cm 是固定值：从表面到完全实心的密度过渡距离。

2D 表面噪声在**每个 (x, y) 列上只求值一次**，3D 洞穴噪声只在遮罩激活处对每个体素求值两次
—— 这就是 67³ 的区块仍然足够廉价的原因。

---

## 4. 噪声层

### `FVoxelNoiseLayerInfo`（2D）

| 属性 | 类型 | 默认值 | 说明 |
|---|---|---|---|
| `Texture` | `TObjectPtr<UTexture2D>` | `nullptr` | 必须是**方形**且**至少 4×4**。示例资产：`/VoxelTerrain/Textures/T_Perlin_Mask`。 |
| `Frequency` | `float` | `1.0` | 该层采样频率的倍率。 |
| `Amplitude` | `float` | `1.0` | 该层在平均结果中的权重。 |
| `Offset` | `FVector2D` | `(0,0)` | 采样前的纹素偏移；用它可以把同一张贴图的两层去相关。 |

采样方式（每层）：`UV = WorldXY · NoiseFreq · 0.015 · Frequency · Size + Offset`，双线性 + 平铺环绕，
结果从 `0..1` 重映射到 `-1..1`，然后按各层振幅做加权平均。

### `FVoxelNoiseLayer3DInfo`（体积）

| 属性 | 类型 | 默认值 | 说明 |
|---|---|---|---|
| `Texture` | `TObjectPtr<UVolumeTexture>` | `nullptr` | 必须是**立方**（`SizeX == SizeY == SizeZ`）且至少 4³。示例资产：`/VoxelTerrain/Textures/VT_PerlinWorley_Balanced`。 |
| `Frequency` | `float` | `1.0` | 采样频率倍率（注意：3D 路径使用固定的基准尺度 `0.015`，**不是** `NoiseFreq`）。 |
| `Amplitude` | `float` | `1.0` | 层权重。 |
| `Offset` | `FVector` | `(0,0,0)` | 纹素偏移。 |

### 贴图导入要求（打包构建时非常关键）

插件在 **CPU** 上读取噪声贴图：

* 编辑器构建：`UTexture2D::Source.GetMipImage()`（`ERawImageFormat::G8`、`BGRA8`，或
  `CopyTo(BGRA8, Linear)` 回退）。
* 打包构建：`UTexture2D::GetPlatformData()->Mips[0]` —— 只有 `PF_G8`、`PF_B8G8R8A8`、
  `PF_R8G8B8A8` 可读。有损压缩（BC 格式）的贴图会被跳过，并打印一条 `LogVoxelTerrain` 警告。

因此，噪声 / 生态贴图请这样设置：

1. **Compression Settings：** `TC_Grayscale` 或 `TC_UNORM`（不要用 BC 压缩）。
2. **sRGB：** 开或关都可以 —— 插件只在贴图被标记为 sRGB 时才做线性化（`SRGBToLinear`），所以编辑器和
   打包结果一致。
3. 尺寸：2 的幂，2D 层为方形、体积层为立方，推荐 4 到 512；更大的贴图只是多耗内存，因为只读 mip 0。
4. 如果某张贴图被跳过，生成器会对该层退回 `FMath::PerlinNoise2D/3D` 分形噪声，地形仍会出现但外观不同。
5. **坑点 —— 同一关卡里有多个地形组件：** 提取出的层数据存放在
   `UVoxelGenerator::GlobalNoiseLayers` / `GlobalNoiseLayers3D`，它们是**静态**的（进程级共享）。
   每个 `UVoxelTerrainComponent::BeginPlay` 都会用自己的 `NoiseLayers` / `NoiseLayers3D` 覆盖它们，
   所以**最后初始化的那个组件决定了关卡里所有地形使用的噪声数据**。
   给每个地形相同的噪声配置，或者把它们放到不同关卡里。

### `VOXEL_USE_NOISE_TEXTURE`

定义在 `Source/VoxelTerrain/Public/VoxelGenerator.h`：

```cpp
#ifndef VOXEL_USE_NOISE_TEXTURE
#define VOXEL_USE_NOISE_TEXTURE 1   // 1 = use the texture layers, 0 = pure Perlin fBm fallback
#endif
```

把它设成 `0`（或在工程范围内定义）就可以完全不使用任何噪声贴图运行插件 —— 用来对比你的贴图和程序化
噪声时很方便。

---

## 5. `FVoxelVegetationConfig`（实验性 —— 见限制说明）

| 属性 | 类型 | 默认值 | 说明 |
|---|---|---|---|
| `MinID` / `MaxID` | `float` | `0` / `130` | 该物种可以生成的 biome id 闭区间（由 `BiomeTexture` 的 R 通道解码得到）。多个配置可以共用同一区间以混合物种。 |
| `Mesh` | `TObjectPtr<UStaticMesh>` | `nullptr` | 通过 `UHierarchicalInstancedStaticMeshComponent` 实例化的网格。 |
| `Density` | `float` | `0.05` | 每个候选顶点的 0..1 概率测试（确定性哈希，因此重复加载结果稳定）。 |
| `PlaceRadius` | `float` | `100` | 两个实例之间的最小距离，单位 cm。 |
| `MinScale` / `MaxScale` | `float` | `0.8` / `1.2` | 每个实例的均匀随机缩放范围。 |

散布规则：只有朝上的网格顶点是候选；生态贴图在顶点 XY 处双线性采样（按贴图覆盖的世界范围）；
重叠剔除使用 200 单位的空间哈希网格。

---

## 6. `AVoxelInteractionActor` 属性

| 属性 | 类型 | 默认值 | 说明 |
|---|---|---|---|
| `MaxTraceDistance` | `float` | `1000` | 相机射线长度，单位 cm。 |
| `EditRadius` | `float` | `150` | 笔刷半径，单位 cm。 |
| `EditCooldown` | `float` | `0.1` | 按住鼠标键时两次编辑之间的最小秒数。 |

三者都是 `EditAnywhere` 且 `BlueprintReadWrite`，位于 **Voxel Interaction** 分类下。

---

## 7. 推荐预设

| 使用场景 | Radius XY / Z | Collision radius | HillHeight | NoiseFreq | CaveThreshold |
|---|---|---|---|---|---|
| 可行走演示 | 8 / 2 | (1,1,1) | 2000 | 0.00035 | 0.15 |
| 飞行穿越 / 大尺度 | 14 / 4 | (2,2,2) | 6000 | 0.00012 | 0.30 |
| 以洞穴为主 | 8 / 3 | (1,1,1) | 1200 | 0.00035 | 0.05 |
| 无洞穴（纯高度图） | 8 / 2 | (1,1,1) | 2000 | 0.00035 | 1.0 |

---

## 8. 控制台变量与控制台命令

以下项都不会改变世界数据，打包正式游戏也不需要设置；它们的存在是为了在开发期度量与 A/B 对比着色、
LOD 拼接和流送。名称以发布的 UE 5.8 构建为准（`Source/VoxelTerrain/Private/VoxelTerrainComponent.cpp`、
`TransvoxelMesher.cpp`）。

| 名称 | 类型 | 作用 |
|---|---|---|
| `VoxelTerrain.NormalSource` | 控制台变量，`int32`，默认 `0` | **新网格化**的区块存储哪一种法线：`0` = 面积加权的面法线，`1` = 每个三角形一条法线（顶点被拆分，硬边着色，顶点数约三倍），`2` = 旧的密度梯度法线，仅保留用于 A/B 对比，`3` = 与 `0` 同样的面积加权面法线，但在一个区块网格内部把重复出现的位置焊接成同一个值（见 `VoxelTerrain.NormalWeld` 与 Architecture_and_Performance 第 4 节）。控制台里用 `VoxelTerrain.NormalSource 2`，命令行用 `-VoxelTerrain.NormalSource=2`。已经常驻的区块网格会保留它们建好时的法线——改完请执行 `VoxelTerrain.RebuildChunks`。 |
| `VoxelTerrain.NormalWeld` | 控制台变量，`int32`，默认 `0` | 只有 `NormalSource 3` 会读它：`0` = 把重复位置哈希成组，`1` = 把顶点槽按位置 key 排序后焊接连续段，`2` = 自行选择。两种方法都按顶点索引递增的顺序累加，并给同一个位置的每个槽写入同一个浮点数，因此二者可以互换、法线不依赖于跑了哪一个；选的是分配方式，不是结果。在同一进程的交替阶段里实测两者一样（`Saved/Logs/gate_weld_ab.log`）：哈希 `5.38` ms/区块，排序也是 `5.38` ms/区块，两者最后都报 `intra-chunk ... bitwise-identical=6053 of 6053, max step 0.0000 deg`。 |
| `VoxelTerrain.RebuildChunks` | 控制台命令 | 丢弃并重新请求这个世界里每个 `UVoxelTerrainComponent` 的全部常驻区块网格，因此改 `NormalSource`（或任何网格化改动）不必重启就能看到效果。流送会在随后几帧把网格重新填满。正在生成中的区块不能被重新请求，而细体素数据尚未常驻的粗区块会保留自己现有的网格而不是留一个空洞；`RebuildChunks` 会每 2 秒重试一次这些区块（最多 5 轮）并逐步报告——要看的行是 `RebuildChunks: every resident chunk is now meshed under normal source N`，只有它出现了，两个法线来源的对比才是两个完整常驻集之间的对比。 |
| `VoxelTerrain.AutoRebuildChunks [delaySec] [normalSource] [weldMethod]` | 控制台命令 | 同一个重建，但延迟执行，并可选择先切换 `VoxelTerrain.NormalSource` 与 `VoxelTerrain.NormalWeld`（`-1` 表示不动该项）。在同一条 `-ExecCmds=` 里写多个，于是一个进程在同一套常驻区块上依次度量每一个网格化设置——`NormalSource 3` 的开销就是这样测的：两个设置交替出现，预热、分配器和不同的常驻集就不会被算到网格器头上。 |
| `VoxelTerrain.StreamRadius <xy区块> [z区块] [壳厚] [maxLod]` | 控制台命令 | 在运行时修改每个 `UVoxelTerrainComponent` 的 `LOD0RadiusChunksXY` / `LOD0RadiusChunksZ` / `LODShellChunks`；给定第四个参数时同时修改 `StreamingMaxLOD`。用于度量流送开销，也用于测试奇数半径——那正是 LOD 窗口对齐要处理的情形。`maxLod 3`（一路流送到 `VoxelLOD::MaxLOD`）自余量规则之后是受支持的：`4 1 1 2 3` 在四级全部水密，能到达 4 096 m，代价是 1 517 常驻区块与地下 131 fps（故障排查 §2.1、架构篇 §7）。 |
| `VoxelTerrain.SelfTest [maxLod] [detail] [quantum]` | 控制台命令 | 对常驻网格做流形/水密检查：公共边两侧的三角形数一致、区块边界上的顶点位置在 `SelfTestQuantumPerVoxel` 内一致（第三个参数就是设它：`64` ≈ 0.78 cm 是出厂回归容差，`1024` ≈ 0.049 cm 是严格探针，`-1` 是本检查能表达的最严探针——在被测量的区域上 32 位边键能装下多少步就取多少步，并与那些坐标上的 float32 间距一起打印）、绕序一致。每条 `SelfTest LOD…` 还会报 `unfilled window cells`（被要求、但既不常驻、也未请求、也没被更细窗口覆盖的区块数）和 `pending-unload resident`；任一计数非零时结论写作 `RESULT BROKEN (STREAMING NOT SETTLED)`，因为那些开边是常驻集里的空洞，而不是网格缺陷。紧随其后的 `SelfTest LOD…: resident index range …, resident outside its window=N` 用于区分另一种流送残留与真正的接缝缺陷：它打印该 LOD 常驻区块实际占住的索引盒，与该 LOD 被要求填满的窗口作对比，并统计落在窗口之外的区块数（计数非零意味着什么见故障排查 §2.1）。 |
| `VoxelTerrain.BenchEdit [radiusCm] [iterations] [delaySec] [spread]` | 控制台命令 | 在观察目标附近刻挖并回填一个球形笔刷，报告一次编辑的真实代价：局部重网格化调用次数、清扫的单元数、保留的三角形、追加的三角形、顶点数，以及时间在“密度过滤 + 重切单元”与“重新推导法线”之间如何分配。`delaySec` 会把测量推迟那么多秒，以便它跑在一个已经流送好的世界上，而不是跑在还没有任何区块常驻的启动阶段。`spread 1` 每个流送拍只打一对编辑而不是一组同步打完——那就是按住鼠标不放时的编辑频率——并报告推迟的碰撞 cook 用了多少帧，所以帧代价要从 `StreamDiag fps` 窗口里读。实测数字见架构篇 §5。 |
| `VoxelTerrain.EditStats`、`VoxelTerrain.EditStats.Reset` | 控制台命令 | 每次编辑的计数器：`EditDiag: N ApplyEdit call(s), M chunk re-mesh(es), K voxel write(s) \| X us per call`，然后是 `EditDiag split (us total)`，分为体素 / 重网格化 / 包围盒 / 渲染拷贝+推送 / 碰撞 / 粗 LOD 作废 / 过渡掩码（碰撞那一列也包含 ticker 在两次编辑之间 cook 的部分），以及 `EditDiag per re-meshed chunk (us)`。`Reset` 清空它们，这是把一次编辑从整个会话里分出来的方法。 |
| `VoxelTerrain.CollisionRebuildsPerTick [n]` | 控制台命令 | 在每个 `UVoxelTerrainComponent` 上设置并报告同名组件属性，同时报当前有多少个区块在等 cook（`… , N chunk(s) waiting for a cook`）。按住鼠标按钮时改它，看帧时间站在权衡的哪一边；无论 `n` 写多少，每帧上限都是 2 ms 的 cook。 |
| `VoxelTerrain.NormalCheck [maxLod] [detail]` | 控制台命令 | 着色质量：存储的顶点法线与其自身三角形面积加权平均之间的平均夹角、“共面但法线差 ≥ 15°”的边占比，以及等于自身面平均的顶点数——最后这项直接证明几何法线 pass 是否真的执行了。它还会打印一行 `slope census`（存储法线中 `Z<=0.5 / Z<=0.25 / Z<=0` 的被剔除比例），那正是 §5 的植被过滤会剔除的样本群——目前只是对输入做度量，并未应用：植被管线仍未接入（故障排查 §2.2）——以及一行 `NormalCheck memory`（`resident meshes`、`verts`、已用物理内存、峰值虚拟内存、可用虚拟内存），这样参数改动会以内存的形式直接可读，而不是等到之后变成一次分配失败。 |
| `VoxelTerrain.SeamCheck [maxLod] [detail]` | 控制台命令 | 接缝普查：它对常驻网格做两遍普查，一遍按**顶点**（每一个出现不止一次的位置，分为*区块内*——同一区块的规则边层与它自己的过渡 slab——*同 LOD 区块边界*、以及*LOD 交界的 slab 对更细区块*），一遍跨网格按**边**，并把两个面的二面角与法线跳变并排报出，这样真正的几何折角就能和纯粹的着色分歧分开。每个类别都打印跳变直方图（`<1 / 1-5 / 5-15 / >=15 deg`、均值、p50/p90/p99、最大值）、有多少对是位级完全相同的，以及一行 `attribution`（`flat geometry (<5 deg fold)`、`crease (>=15 deg fold)`、`flat geometry with normals >=15 deg apart`）。它还会按法线来源报出有多少常驻网格真的是在那个设置下网格化的——混了设置的常驻集会被标成 `MIXED`，因为那种情况下数字描述的是迁移过程而不是网格器。验收行：当跳变均值 < 0.5°、p99 < 2°、≥ 15° 占比 < 0.10 %、区块内最大跳变 < 0.01° 时打 `SEAM NORMALS CONTINUOUS`，否则打 `SEAM NORMALS STEP` 并把四个读数列出。位级完全相同的一对被记为恰好 0°，所以 `max` 列是一项相等件测试，不是 `acos` 的噪声地板。 |
| `VoxelTerrain.AutoSeamCheck [maxLod] [detail]` | 控制台命令 | 在最一次调度的 `VoxelTerrain.AutoSelfTest` 之后跑 `SeamCheck`，因此接缝数字与 watertight 报告量的是同一套已稳定的区块，而且是在 watertight 结果已知之后才量。 |
| `VoxelTerrain.AutoSelfTest <delaySec> [runs] [maxLod] [detail] [quantum]`、`VoxelTerrain.AutoNormalCheck [maxLod] [detail]` | 控制台命令 | 同样的两项检查，改为延迟调度，便于用命令行（`-ExecCmds=…`）在世界流送完成后再触发；调度在最后一次 `AutoMoveView` 之后再过一个稳定余量，否则它量到的是中间的流送状态。本构建里每改一次流送或网格化都要跑的那对回归命令是 `VoxelTerrain.AutoSelfTest 95 2 2 10 64` 加上 `VoxelTerrain.AutoNormalCheck 2 8`；`… 10 1024` 是严格级别，`… 10 -1` 是键能允许的最严探针——出厂的已静止世界在每一个 LOD 上两者都能过（故障排查 §2.1）。`quantum 0` 的意思是“保持当前值”。 |
| `VoxelTerrain.MemoryStats` | 控制台命令 | 打印地形握着什么（常驻体素缓存与网格 footprint，来自 `GetAllocatedBytes()`）、系统还能给出什么（进程物理 / 进程 commit / 峰值 commit，系统 commit 与物理余量），以及护栏当前在哪一层截止上流送——即 `Terrain memory:` 那行，每个护栏拍一条。改流送半径之前先读它。 |
| `VoxelTerrain.MemoryGuard [0\|1]` | 控制台命令 | 开关护栏。`0` 用于复现固定常驻集，Testing_and_QA 里的水密基线就是这样记录的；在一台装不下所配置窗口的机器上关掉它，就是 OOM 回来的方式。 |
| `VoxelTerrain.MemoryReserve <MB>` | 控制台命令 | 运行时修改 `MemoryGuardReserveMB`（限到 128 … 16384），例如在小机器上给诊断遍历留出空间而不改组件。 |
| `VoxelTerrain.AutoQuit [seconds]`（默认 10） | 控制台命令 | 多少秒之后结束这次会话，即给一个脚本化的运行一条终点线：`-ExecCmds` 只在启动时执行一次，它排下的检查一分半之后才落，而游戏否则会永远 tick —— 没有这个，headless 回归只能从外面干掉，结论也就丢了。实现是 `ScheduleQuit()` -> `GEngine->Exec("Quit")`，日志为 `AutoQuit: session ends in N s` 与 `AutoQuit: ending the session, N resident chunks`。把它放在 `-ExecCmds` 列表最后，并给排定的检查留出跑完的时间。 |
| `VoxelTerrain.AutoMoveView <dx> <dy> [dz] [delaySec] [repeat] [stepSec] [sweep] [keepInAir]` | 控制台命令 | 排队一组视角目标移动，由 `StreamTick` 施加，使从命令行启动的运行真的跨过区块边界。难以复现的流送决策全都发生在行进途中——哪个粗区块仍然需要、哪个更细区块接替它、卸载松弛什么时候不再起作用——而命令行运行没有别的办法移动相机。`sweep 0` 是传送而不是行走：行走的相机停在地表，所以 `sweep 1` 的“从空中往下穿地”运行会默默测一个根本没动的相机。`keepInAir`（默认 1）在下一步会把视角目标埋进实心岩石时结束整个序列并打日志。原因是区块网格只存在于实心/空气的边界：埋在地下看得到的周围表面全部背对相机，于是被背面剔除，屏幕看起来就是“没有地形”，而那帧时间属于一个玩家永远不可能有的视角。`keepInAir 0` 则照样往下穿。 |
| `VoxelTerrain.ProbeAt [x y z]` | 控制台命令 | 报告那个世界坐标上到底有什么（默认是 pawn）：那里的 LOD0 体素缓存是实心还是空气、权重多少、这一列的地表在哪个高度。它把“没有地形被渲染”区分为“相机周围什么都没流送”和“相机在实心岩石里”。`AutoMoveView` 每次移动后都打印同一句话。 |
| `VoxelTerrain.AutoStreamRadius <xy区块> [z区块] [壳厚] [delaySec] [maxLod]` | 控制台命令 | 在同一会话里过了这么多秒之后，把每个 `UVoxelTerrainComponent` 切到那个流送窗口，也就是 `VoxelTerrain.StreamRadius` 的 A/B 形式。两次独立的 `-game` 运行不成对比，因为失焦窗口会被门控，而第二个进程也不是同一台机器状态（架构篇 §8）；在同一会话里，两半之间唯一变的就是窗口。`maxLod` 写 -1 或不写就保持当前的 `StreamingMaxLOD`。 |
| `VoxelTerrain.RemeshInPlace [0\|1]` | 控制台命令 | 在每个 `UVoxelTerrainComponent` 上切换 `bReplaceChunkMeshInPlace` 并清空覆盖缺口计数器，以便两条重网格路径在同一个会话里对比。`1` 在替代方案生成期间保留区块的网格，`0`（出厂）先丢掉区块。读 `StreamDiag coverage gaps` 那一行：`0` 时重网格那一列报出每次重网格开的洞，`1` 时它保持 `0`，而下一列统计同样多的重网格——而 `1` 时 watertight 检查接着会报裂缝，这就是为什么出厂的是 `0`。两次运行都在 Architecture_and_Performance_ch §2。 |
| `VoxelTerrain.CoarseCoverFirst [0\|1]` | 控制台命令 | 切换 `bCoarseCoverFirst` 并清空覆盖缺口计数器。`1` 立刻 mesh 粗区块，对着尚不存在的更细邻居不带过渡带，并在它们落地后就地重网格；`0`（发布默认）把它推迟到那个邻居存在。两者都不会让任何东西带着洞被画；它们的区别在于加载期间画的是什么，以及为此丢掉多少 meshing 工作。 |
| `VoxelTerrain.NestingMargin [n]` | 控制台命令 | 在每个 `UVoxelTerrainComponent` 上设定 `MinNestingMarginChunks`（`VoxelTerrain.NestingMargin 0` 重现只对齐全窗口、不保证余量的旧行为，`2` 是壳厚 2 原本保证的厚度；不写参数就打印当前值）。下一个流送 tick 会重建窗口，每条 `StreamDiag LOD<n>: window … nesting-margin=N` 行报告实际算出的余量，为 0 时给警告。正是这个旋钮把 `LODShellChunks 1` 与 `StreamingMaxLOD 3` 从“坏”变成“已实测”（故障排查 §2.1）。 |
| `VoxelTerrain.AlignPolicy [0|1] [delaySec]` | 控制台命令 | 选 `AlignWindowForCoverage` 用哪套舍入：`0`（出厂）是最外一级以外每级两个区块，`1` 是旧的 `2^(MaxLOD-LOD)`。不写参数就打印当前模式，以及两套规则会为当前视角建出的窗口；`delaySec` 在会话里过了这么多秒之后切换，这是在同一进程里度量两套规则的办法。架构篇 §7 给出了实测数字以及为什么每级两个就够。 |
| `VoxelTerrain.OverlapCheck`、`VoxelTerrain.DumpPatch`、`VoxelTerrain.DumpCells`（以及 `Auto*` 变体） | 控制台命令 | LOD 重叠报告，以及逐单元 / 逐面的 transition 数据导出，用于把一次水密失败追溯回网格化的输入。 |

---

## 9. 如何度量一个区块网格

`VoxelTerrain.NormalCheck [maxLod] [detail]` 遍历常驻网格，把存储的 `FVoxelMeshData::Normals` 与网格
自身的三角形做比较。对每个顶点，它累加使用它的每个三角形的面法线（`Cross(P2 - P0, P1 - P0)`，不做归一化，
因此权重是三角形面积的两倍），然后测量该累加值与存储法线之间的夹角，并分入 `<5 / 5-15 / 15-30 / >=30 deg`
四个桶。绕序很关键：因为内部密度为负，相反的顺序指向实体**内部**，早期版本的检查仅因此就报了约 140 度。

第二遍看被两个三角形共用的边，且这两个三角形所在平面相差在 2 度以内（共面），并把该边**两个端点法线**
之间的夹角分桶。它还会统计恰好等于 `(±1,0,0)`、`(0,±1,0)` 或 `(0,0,±1)` 的法线，这是“法线取自体素栅格
而非几何”的指纹。

汇总行区分两类不同的抱怨，因为它们的修法不同：

* `normal-vs-geometry mean`、`geometry-exact normals`、`chunks with no exact normal` 回答“几何法线 pass
  到底有没有跑？”
* `flat edges … >=15` 回答“表面有没有台阶？”。其中几个百分点是体素阶梯本身，任何构建里都会保留。

一次健康的回归构建（`VoxelTerrain.NormalSource 0`、`VoxelTerrain.StreamRadius 8 2 2 2`，也就是 `LOD0RadiusChunksXY=8`、`LOD0RadiusChunksZ=2`、`LODShellChunks=2`、`StreamingMaxLOD=2`，已静止，视角目标在 -1 600 m）长下面这样——下列数字就是发布的回归运行（`World_next64_newalign.log`），用 `-ExecCmds="VoxelTerrain.StreamRadius 8 2 2 2, VoxelTerrain.AutoSelfTest 95 2 2 10 64, VoxelTerrain.AutoNormalCheck 2 8, VoxelTerrain.AutoQuit 185"` 取得：

```text
SelfTest  LOD0: resident chunks=439 tris=4365642 requested=0 unfilled window cells=0 pending-unload resident=0
SelfTest  LOD0: resident index range [-8..9)x[-8..9)x[-2..3), resident outside its window=0
SelfTest watertight (LOD<=2, vertex tolerance 1/64 voxel): internal edges=20200921 skipped boundary edges=24022
SelfTest watertight: RESULT WATERTIGHT
Volume overlap: none (resident chunks=4225) -> RESULT CLEAN
NormalCheck LOD0: chunks=439 verts=2246957 tris=4365642 | normal-vs-geometry mean=0.00 deg  <5=2246957  5-15=0  15-30=0  >=30=0
NormalCheck LOD0: geometry-exact normals=2246957  untouched up-vector normals=777  chunks fully exact=439  chunks with no exact normal=0  (normal source = 0: 0 face, 1 flat face, 2 density gradient)
NormalCheck LOD0: flat edges=5313587 (step <5=4363175  5-15=915254  >=15=35158) mean step=3.21 deg  real creases=1171228  lattice-aligned normals=1552
NormalCheck LOD0: slope census of stored normals: rejected Z<=0.5=488686 (21.75%)  Z<=0.25=392252  Z<=0=295086
NormalCheck summary: stored normals vs geometry mean=0.000 deg, 100.00 % of vertices equal their own face average, 0 chunks never touched; surface steps (coplanar faces, >=15 deg normal step)=615564 / 13818334 (4.45 %); lattice-aligned normals=19608 -> RESULT NORMALS ARE GEOMETRY-TRUE
NormalCheck memory: resident meshes=4225  verts=6963617  used 4.72 GiB physical, peak 7.21 GiB virtual, available 4.04 GiB virtual
AutoQuit: ending the session, 4225 resident chunks
Terrain memory: resident 4225 chunks, in flight 0 | voxel cache 1.25 GiB (300763 B voxels + 17956 B surface grid per chunk) | CPU mesh 0.97 GiB | terrain total 2.22 GiB
Terrain memory: process physical 4.73 GiB, process commit 6.20 GiB (peak commit 7.21 GiB) | system headroom commit 4.04 GiB, physical 4.36 GiB | guard on, cut level 0, streaming MaxLOD 2, radius cut 0, reserve 768 MB
```

在窗口对齐规则改变之前（架构篇 §7），同一套命令行用的是旧的 `2^(MaxLOD-LOD)` 舍入，报出 646 / 347 / 529 个区块、
`resident chunks=5324`、内部边 22 199 875、`used 6.97 GiB physical, peak 11.53 GiB virtual`（`World_next64_oldalign.log`
逐字重现它，`VoxelTerrain.AlignPolicy 1` 仍然能造出那一套数字）。上面这块除了最后两行内存，从一次运行到下一次
都是逐字可复现的；内存两行是操作系统读数，会差百分之几 GiB：它有意义的是量级与改参数时的趋势，而不是最后一位。

本构建做回归时用的容差级别，全部在出厂窗口上、全部已静止（前三行是在旧的窗口对齐规则下记录的，即
`VoxelTerrain.AlignPolicy 1`；出厂规则在同样半径上量到 6 544 233 / 11 556 293 / 20 200 921，
`World_next64_newalign.log`）：

| 命令 | 内部边数 LOD0 / LOD≤1 / LOD≤2 | 日志 |
|---|---|---|
| `AutoSelfTest 95 2 2 10 64`，`NormalSource 0` | 9 201 020 / 13 555 247 / 22 199 875 | `World_x_m0_64.log` |
| `AutoSelfTest 95 1 2 10 64`，`NormalSource 1` | 9 637 729 / 13 927 544 / 22 446 166 | `World_x_m1_64.log` |
| `AutoSelfTest 95 1 2 10 -1`（键能允许的最严），`NormalSource 0` **与** `NormalSource 1` | 9 201 072 / 13 555 326 / 22 199 935 | `World_x_m0_bit.log`、`World_x_m1_bit.log` |

四次运行全部在 LOD0 / LOD≤1 / LOD≤2 上以 `RESULT CLEAN` 加 `RESULT WATERTIGHT` 结束。mode 1 的 1/64 那一行要小心读：
它的数字更大，是因为那次会话静止在不同的常驻索引窗口（678 / 337 / 529 个区块，对比 646 / 347 / 529），而不是因为
mode 1 网格化方式不同——在两个模式静止到同一个常驻集（5324 个区块）时，最严探针对两者报出相同的数字，这正是
“水密结论不应依赖法线来源”这项检查。最严探针那一行也是过去无法到达的级别：`1/419430` 体素（每 0.000238 cm 一个键）
比旧的 1/1024 上限细约 400 倍。

两个容差也都用“相机在走”的方式跑过，那会换一种顺序网格化这个世界：
`-ExecCmds="VoxelTerrain.AutoMoveView 1200 600 0 12 34 4, VoxelTerrain.AutoSelfTest 175 1 2 10 64,
VoxelTerrain.AutoNormalCheck 2 8, VoxelTerrain.AutoQuit 215"` 与
`-ExecCmds="VoxelTerrain.AutoMoveView 2400 1200 0 12 22 3, VoxelTerrain.AutoSelfTest 95 2 2 10 1024,
VoxelTerrain.AutoQuit 165"`。两者都是 `RESULT CLEAN` 加 LOD0 / LOD≤1 / LOD≤2 三级 `RESULT WATERTIGHT`
（`World_verify_walk64.log`、`World_verify_move_1024.log`）；在移动还在进行中做检查意味着什么，见故障排查 §2.1。
