# 技术信息（商品详情页文案）（Technical Information）

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

> 本文是 `Technical_Information_en.md` 的中文版本，两文件内容一一对应。Fab 商品页的 Technical
> Information 字段通常需要英文，请以 `Technical_Information_en.md` 作为提交用的权威版本，本中文版供内部
> 理解与中文渠道使用。

以下为 **Fab 商品页 Technical Information** 各字段的可直接复制文案。全部内容已对照插件源码、
`VoxelTerrain.uplugin` 以及 UE 5.8 Win64 构建核实（Editor `WorldEditor` Development 与 Game `World`
Development 均编译通过）。

---

## 特性

* 分块体素地形运行时：每区块 64 × 64 × 64 体素，体素 100 cm（区块 64 m）。
* 由 2D 贴图噪声、3D 体积噪声与分形 Perlin 噪声（octaves / lacunarity / persistence / seed）程序化生成，
  山体高度与洞穴系统可配置。
* 围绕本地 pawn 的自动区块流送，带请求预算、卸载延迟，以及防止过期异步结果的版本防护。
* 实时地形编辑（挖 / 填）：球形 SDF 笔刷，只对受影响的单元做局部重网格化，碰撞即时刷新。
* 自定义 `FPrimitiveSceneProxy` 渲染：渲染线程上的逐区块顶点工厂与索引缓冲，每区块每视角一个 draw
  batch，没有逐区块 actor，也不需要 static mesh 资产。
* 池化的 `UProceduralMeshComponent` 碰撞（预热 256 个，在玩家周围循环复用）。
* `AVoxelInteractionActor`：开箱即用的鼠标挖/填（左键 / 右键）。
* Blueprint 与 C++ 均可使用，**Blueprint 支持正在逐步补全**：`BlueprintCallable` 编辑 API
  （`ApplyEdit`）、`BlueprintNativeEvent` 流送钩子（`StreamTick`）、带 `Blueprintable` 的组件 / 生成器 /
  交互 actor，以及 `BlueprintReadWrite` 调参属性。自定义密度函数、区块状态 map、碰撞池 API 目前仅
  C++ 可用 —— 见 `Blueprint_Reference_ch.md` §1「目前 Blueprint 还拿不到的功能」。
* 植被散布与 `UHierarchicalInstancedStaticMeshComponent` 池 —— **实验性，发布构建中未启用**
  （见限制部分）。

## 支持的引擎与平台

| 项目 | 值 |
|---|---|
| Unreal Engine 主版本 | **5.8**（`"EngineVersion": "5.8.0"`） |
| 支持的目标平台 | **Windows (Win64)** |
| `.uplugin` 中的 `SupportedTargetPlatforms` | `["Win64"]` |
| 模块平台限制 | `VoxelTerrain` 模块以及 `ProceduralMeshComponent` 插件引用上均为 `"PlatformAllowList": ["Win64"]` |
| 已核实的构建配置 | Win64 Development Editor（`WorldEditor`）与 Win64 Development Game（`World`） |
| 编辑器 / 打包 | 在编辑器与已打包（cooked）游戏构建中均可运行；噪声与生态贴图分别有编辑器（`FImage`）和 cooked（`PlatformData`）两条 CPU 读取路径 |
| 渲染 API | UE 5.8 在 Win64 上支持的任意 API（D3D11 / D3D12 / Vulkan）；插件只使用 RHI 抽象 |

## 代码模块

| 模块 | 类型 | 加载阶段 | 平台允许列表 |
|---|---|---|---|
| `VoxelTerrain` | Runtime | Default | Win64 |

源码布局：`Source/VoxelTerrain/`（模块）、`Source/ThirdParty/Transvoxel/`（第三方代码）。
公开头文件：`VoxelTerrainComponent.h`、`VoxelInteractionActor.h`、`VoxelGenerator.h`、
`VoxelSceneProxy.h`、`VoxelMeshData.h`、`VoxelChunkData.h`、`VoxelTypes.h`、`TransvoxelMesher.h`。

## 依赖

### 引擎插件依赖（必须启用；`.uplugin` 已自动启用）

| 插件 | 提供方 | 用途 |
|---|---|---|
| **ProceduralMeshComponent** | Epic Games（随 Unreal Engine 5.8 自带） | `UProceduralMeshComponent` 的逐区块碰撞网格（`CreateMeshSection_LinearColor`、`ClearAllMeshSections`） |

### `VoxelTerrain` 模块使用的引擎模块（`VoxelTerrain.Build.cs`）

| 模块 | Public/Private | 用途 |
|---|---|---|
| `Core` | Public | `FVector`、`FMath::PerlinNoise2D/3D`、`FTSTicker`、`Async` / `AsyncTask`、容器、`HashCombine`、`FPlatformTime`、日志 |
| `CoreUObject` | Public | `UObject` / `UCLASS` / `USTRUCT` 反射 |
| `Engine` | Public | `UPrimitiveComponent`、`FPrimitiveSceneProxy`、`UMaterial::GetDefaultMaterial`、`UTexture2D` / `UVolumeTexture` CPU 读取、`UHierarchicalInstancedStaticMeshComponent`、射线检测、`APlayerController` / `APawn` |
| `RenderCore` | Public | `FMeshElementCollector` 以及自定义场景代理的渲染线程相关基础设施 |
| `RHI` | Public | `FRHICommandListBase` / `FRHICommandListImmediate`、顶点与索引缓冲的 RHI 资源 |
| `ProceduralMeshComponent` | Public | 碰撞网格分段（同时也声明为插件依赖） |
| `ImageCore` | Public | 噪声贴图读取的编辑器路径使用 `FImage` |
| `InputCore` | Private | `AVoxelInteractionActor` 中的 `FKey("LeftMouseButton" / "RightMouseButton")` |

不需要任何其他插件、模块、外部库、网络服务或账号。没有随包的自定义 target `*.Target.cs`。没有随包的
编辑器模块（所有仅编辑器代码都在运行时模块的 `#if WITH_EDITORONLY_DATA` 块内）。

### 第三方软件

| 项目 | 位置 | 许可证 |
|---|---|---|
| Transvoxel Algorithm 数据表（`Transvoxel.h`，© 2009 Eric Lengyel） | `Source/ThirdParty/Transvoxel/`（含 `LICENSE.txt`、`README.md`） | MIT |

完整文本见 `Docs/Third_Party_Licenses_ch.md`。

## 内容资产

| 资产 | 路径 | 说明 |
|---|---|---|
| `BP_VoxelTerrain` | `/VoxelTerrain/BP/` | 示例 **Actor**（`AActor` 子类），已带地形组件 —— 两个示例蓝图中**唯一**可以放进关卡的 |
| `BP_VoxelTerrainComponent` | `/VoxelTerrain/BP/` | 已配置好的地形**组件**蓝图（已赋噪声贴图 + 材质）；须附着到 actor 上，不能单独放置 |
| `Mat_DefaultDyniamicLandscape`、`Mat_DefaultDyniamicLandscape_Inst` | `/VoxelTerrain/Material/` | 地形材质（world-aligned texture bombing，顶点色） |
| `Mat_Debug` | `/VoxelTerrain/Material/` | 用于噪声 / UV 调参的调试材质 |
| `WorldAlignedTexture_TextureBombing` | `/VoxelTerrain/Material/MaterialFunction/` | 地形材质使用的材质函数 |
| `T_Perlin_Mask` | `/VoxelTerrain/Textures/` | 2D 高度噪声层 |
| `VT_PerlinWorley_Balanced` | `/VoxelTerrain/Textures/` | 3D 体积噪声层（洞穴） |
| `DemoMap` | `/VoxelTerrain/Maps/` | 示例关卡：原点处的 `BP_VoxelTerrain` + `AVoxelInteractionActor` + `DirectionalLight` + `PlayerStart` |
| `Icon128.png` | `/Resources/` | 插件磁贴图标 |

**曾导入的 Fab/Megascans 示例材质已被移除**（`Content/Fab/` 已不存在），`Mat_DefaultDyniamicLandscape`
不再引用任何 Fab/Megascans 资产。Megascans 内容**不得**再分发，因此这项清理在提交前是强制性的；目前
已完成，`Content/` 中也没有遗留 redirector。

## 商品页中已声明的限制（不得夸大）

* **LOD 是拼接好的——商品页不能反过来写。** 流送请求 LOD `0 … StreamingMaxLOD`（默认 2），每级一个对齐后的
  窗口；对于拥有更细常驻邻居的粗区块，`GenerateTransitionFace` 会在它的每个面上执行；`VoxelTerrain.SelfTest`
  逐边度量接缝。应使用的措辞：“多级 LOD 流送 + Transvoxel transition 拼接”、“最多 `StreamingMaxLOD` 级，
  默认 2”。现在**已经错误**的措辞（它们描述的是早期构建）：“只网格化 regular 单元”、“transition 单元表随包
  发布但未被使用”、“流送只请求 LOD 0”、“没有无缝 LOD”。
* **植被是实验性的且在发布构建中关闭**（`DispatchVegetationTask` 调用被注释掉）。
* 体素地形上**没有静态 lightmap**（只有动态 / 阴影相关的代理）。
* 挖掘后**不重建导航**，编辑在卸载/重启后**不持久**。
* 编辑在游戏线程上执行；请把每帧编辑量控制得较小。

## 包内含文档（免费，随插件）

`README.md`，以及每个主题各有一份英文与一份中文文件 —— `Docs/Getting_Started_en.md` /
`Docs/Getting_Started_ch.md`、`Docs/Configuration_Reference_en.md` / `_ch.md`、
`Docs/C++_API_Reference_en.md` / `_ch.md`、`Docs/Blueprint_Reference_en.md` / `_ch.md`、
`Docs/Architecture_and_Performance_en.md` / `_ch.md`、
`Docs/Troubleshooting_and_Limitations_en.md` / `_ch.md`、`Docs/Third_Party_Licenses_en.md` / `_ch.md`、
`Docs/Technical_Information_en.md` / `_ch.md` —— 以及双语可浏览的
`Docs/VoxelTerrain_API_Reference.html`（English + 中文）。同一份 HTML 参考也在线发布于
<https://gaaaaaami.github.io/WebPage/VoxelTerrain_API_Reference.html>（即 `.uplugin` 的 `DocsURL`）。
使用该产品的文档无需购买、账号或任何外部付费服务。

## 体积 / 打包说明

| 目录 | 大小（约） |
|---|---|
| `Source/`（模块 + 第三方） | ~250 KB |
| `Content/` | ~14 MB（即上文 Fab/Megascans 资产清理之后） |
| `Docs/` | ~360 KB（英文 + 中文 `*_ch.md` markdown，以及可浏览的 HTML 参考） |
| `Intermediate/`、`Binaries/` | 构建产物，不随包发布 |

## 提交前需要补全的 `VoxelTerrain.uplugin` 元数据

| 字段 | 当前值 | 需要做的动作 |
|---|---|---|
| `DocsURL` | `https://gaaaaaami.github.io/WebPage/VoxelTerrain_API_Reference.html` | **已完成** —— 双语可浏览的 API 参考已在线发布，需与 `Docs/VoxelTerrain_API_Reference.html` 保持同步 |
| `MarketplaceURL` | `""` | 商品创建后设为 Fab 商品页 URL |
| `SupportURL` | `""` | 设为支持/联系页 |
| `CreatedByURL` | `""` | 设为开发者主页 |
| `Version` / `VersionName` | `1` / `1.0` | 每次发布递增 |

## 提交前的行动清单

1. ~~移除或替换 `Content/Fab/` 中的 Fab/Megascans 资产~~ —— **已完成**：`Content/Fab/`（包括被 TRC 标记为
   `INVALID CHARACTER` 的那个超长非 ASCII 目录
   `025_Grass【Material___SeamlessTexture___Instance___Blueprint】`）已删除，
   `Mat_DefaultDyniamicLandscape` 不再引用它，`Content/` 中没有遗留 redirector。每次发布都要复查这一项：
   Megascans 内容不得再分发。
2. 填写 `MarketplaceURL` / `SupportURL` / `CreatedByURL`（`DocsURL` 已填写）。
3. 把上面的「特性 / 支持平台 / 依赖 / 限制」表格复制到商品页的 Technical Information 各字段。
4. 内容改动之后，重新跑一次两种构建和一次打包测试。
