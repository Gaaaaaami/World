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
| `LOD0RadiusChunksXY` | `int32` | `8` | 2 … 16 | 以**区块**为单位的 pawn 周围加载半径（X、Y 方向，方形范围）。 |
| `LOD0RadiusChunksZ` | `int32` | `2` | 1 … 6 | 垂直方向加载半径（区块数）。 |
| `UnloadDelay` | `float` | `2.0` | 0.5 … 10 秒 | 区块必须在卸载半径外停留多久才会被回收。 |
| `bGenerateCollision` | `bool` | `true` | — | 碰撞池总开关。关掉会释放全部碰撞代理。 |
| `CollisionRadius` | `FIntVector` | `(1,1,1)` | (0,0,0) … (3,3,3) | 以区块为单位、围绕 pawn 保持碰撞的盒子的半尺寸。 |
| `NoiseLayers` | `TArray<FVoxelNoiseLayerInfo>` | 空 | 1 … 4 层 | 2D 高度噪声（第 4 节）。 |
| `NoiseLayers3D` | `TArray<FVoxelNoiseLayer3DInfo>` | 空 | 0 … 2 层 | 3D 体积噪声，洞穴系统使用（第 4 节）。 |
| `BiomeTexture` | `UTexture2D` | `nullptr` | 必须方形，R 通道 = biome id | 植被生态图（实验性功能，见限制说明）。 |
| `VegetationConfigs` | `TArray<FVoxelVegetationConfig>` | 空 | — | 植被规则（实验性）。 |
| `VoxelGeneratorClass` | `TSubclassOf<UVoxelGenerator>` | `UVoxelGenerator` | 任意子类 | 在 `BeginPlay()` 中实例化的类；换成你自己的生成器。`EditAnywhere`、`BlueprintReadWrite`、`AllowPrivateAccess`。 |

流送开销随加载盒子的体积增长：候选扫描会访问
`(2·XY + 1)² · (2·Z + 1)` 个区块 —— `8/2` → `17·17·5 = 1445`，`14/4` → `29·29·9 = 7599`。
每拍请求预算是固定的（8 / 16 / 24 个请求，见 `Architecture_and_Performance_ch.md` §2），所以更大的
半径主要意味着更长的预热时间和更多常驻区块，而不是更大的单帧尖峰。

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
