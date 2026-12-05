# Technical Information (product listing text)

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

Copy-ready text for the **Technical Information** fields of the Fab listing. Everything below is
verified against the plugin source, `VoxelTerrain.uplugin` and a UE 5.8 Win64 build
(Editor `WorldEditor` Development and Game `World` Development both compile clean).

---

## Features

* Chunked voxel terrain runtime: 64 × 64 × 64 voxels per chunk, 100 cm voxels (64 m chunks).
* Procedural generation from 2D texture noise, 3D volume noise and fractal Perlin noise
  (octaves / lacunarity / persistence / seed), configurable hill height and cave system.
* Automatic chunk streaming around the local pawn with request budget, unload delay and version
  guard against stale async results.
* Real-time terrain editing (dig / fill) with a spherical SDF brush, partial re-meshing of only the
  touched cells and instant collision refresh.
* Custom `FPrimitiveSceneProxy` rendering: per-chunk vertex factories and index buffers on the
  render thread, one draw batch per chunk per view, no per-chunk actors or static mesh assets.
* Pooled `UProceduralMeshComponent` collision (256 prewarmed, recycled around the player).
* `AVoxelInteractionActor`: out-of-the-box mouse digging/filling (left / right button).
* Blueprint and C++ usable, **Blueprint support being completed incrementally**: `BlueprintCallable`
  edit API (`ApplyEdit`), `BlueprintNativeEvent` streaming hook (`StreamTick`), `Blueprintable`
  component / generator / interaction actor and `BlueprintReadWrite` tuning properties. Custom
  density functions, the chunk-state maps and the collision-pool API are C++-only for now — see
  `Blueprint_Reference_en.md` §1 "Not reachable from Blueprint yet".
* Vegetation scatter and a `UHierarchicalInstancedStaticMeshComponent` pool — **experimental, not
  enabled in the shipped build** (see Limitations).

## Supported engines and platforms

| Field | Value |
|---|---|
| Unreal Engine major version | **5.8** (`"EngineVersion": "5.8.0"`) |
| Supported target platforms | **Windows (Win64)** |
| `SupportedTargetPlatforms` in `.uplugin` | `["Win64"]` |
| Module platform restriction | `"PlatformAllowList": ["Win64"]` on the `VoxelTerrain` module and on the `ProceduralMeshComponent` plugin reference |
| Build configurations verified | Win64 Development Editor (`WorldEditor`) and Win64 Development Game (`World`) |
| Editor / packaging | Works in the editor and in packaged (cooked) game builds; noise and biome textures have separate editor (`FImage`) and cooked (`PlatformData`) CPU read paths |
| Rendering API | Any API supported by UE 5.8 on Win64 (D3D11 / D3D12 / Vulkan); the plugin uses only the RHI abstraction |

## Code modules

| Module | Type | Loading phase | Platform allow list |
|---|---|---|---|
| `VoxelTerrain` | Runtime | Default | Win64 |

Source layout: `Source/VoxelTerrain/` (module), `Source/ThirdParty/Transvoxel/` (third-party code).
Public headers: `VoxelTerrainComponent.h`, `VoxelInteractionActor.h`, `VoxelGenerator.h`,
`VoxelSceneProxy.h`, `VoxelMeshData.h`, `VoxelChunkData.h`, `VoxelTypes.h`, `TransvoxelMesher.h`.

## Dependencies

### Engine plugin dependency (must be enabled; the `.uplugin` enables it automatically)

| Plugin | Provided by | Used for |
|---|---|---|
| **ProceduralMeshComponent** | Epic Games (bundled with Unreal Engine 5.8) | `UProceduralMeshComponent` per-chunk collision meshes (`CreateMeshSection_LinearColor`, `ClearAllMeshSections`) |

### Engine modules used by the `VoxelTerrain` module (`VoxelTerrain.Build.cs`)

| Module | Public/private | Used for |
|---|---|---|
| `Core` | Public | `FVector`, `FMath::PerlinNoise2D/3D`, `FTSTicker`, `Async` / `AsyncTask`, containers, `HashCombine`, `FPlatformTime`, logging |
| `CoreUObject` | Public | `UObject` / `UCLASS` / `USTRUCT` reflection |
| `Engine` | Public | `UPrimitiveComponent`, `FPrimitiveSceneProxy`, `UMaterial::GetDefaultMaterial`, `UTexture2D` / `UVolumeTexture` CPU reads, `UHierarchicalInstancedStaticMeshComponent`, line traces, `APlayerController` / `APawn` |
| `RenderCore` | Public | `FMeshElementCollector` and render-thread plumbing of the custom scene proxy |
| `RHI` | Public | `FRHICommandListBase` / `FRHICommandListImmediate`, vertex and index buffer RHI resources |
| `ProceduralMeshComponent` | Public | Collision mesh sections (also declared as a plugin dependency) |
| `ImageCore` | Public | `FImage` for the editor path of noise texture reads |
| `InputCore` | Private | `FKey("LeftMouseButton" / "RightMouseButton")` in `AVoxelInteractionActor` |

No other plugin, module, external library, network service or account is required. No custom target
`*.Target.cs` is shipped. No editor module is shipped (all editor-only code is inside
`#if WITH_EDITORONLY_DATA` blocks of the runtime module).

### Third-party software

| Item | Location | License |
|---|---|---|
| Transvoxel Algorithm data tables (`Transvoxel.h`, © 2009 Eric Lengyel) | `Source/ThirdParty/Transvoxel/` (+ `LICENSE.txt`, `README.md`) | MIT |

Full text in `Docs/Third_Party_Licenses_en.md`.

## Content assets

| Asset | Path | Notes |
|---|---|---|
| `BP_VoxelTerrain` | `/VoxelTerrain/BP/` | Demo **Actor** (`AActor` child) that adds the terrain component — the only one of the two you can drop into a level |
| `BP_VoxelTerrainComponent` | `/VoxelTerrain/BP/` | Preconfigured terrain **component** Blueprint (noise textures + material assigned); attach it to an actor, it cannot be placed on its own |
| `Mat_DefaultDyniamicLandscape`, `Mat_DefaultDyniamicLandscape_Inst` | `/VoxelTerrain/Material/` | Terrain material (world-aligned texture bombing, vertex colour) |
| `Mat_Debug` | `/VoxelTerrain/Material/` | Debug material for noise/UV tuning |
| `WorldAlignedTexture_TextureBombing` | `/VoxelTerrain/Material/MaterialFunction/` | Material function used by the terrain material |
| `T_Perlin_Mask` | `/VoxelTerrain/Textures/` | 2D height-noise layer |
| `VT_PerlinWorley_Balanced` | `/VoxelTerrain/Textures/` | 3D volume-noise layer (caves) |
| `DemoMap` | `/VoxelTerrain/Maps/` | Demo level: `BP_VoxelTerrain` at the origin + `AVoxelInteractionActor` + `DirectionalLight` + `PlayerStart` |
| `Icon128.png` | `/Resources/` | Plugin tile icon |

**Imported Fab/Megascans demo materials have been removed** (`Content/Fab/` no longer exists) and
`Mat_DefaultDyniamicLandscape` no longer references any Fab/Megascans asset. Megascans content may
**not** be re-distributed, so this cleanup is mandatory before submission; it is done, and no
redirectors remain in `Content/`.

## Limitations stated in the listing (do not overclaim)

* **LOD is stitched - the listing must not claim the opposite.** Streaming requests LOD `0 …
  StreamingMaxLOD` (default 2), one aligned window per level, and `GenerateTransitionFace` runs for
  every face of a coarse chunk that has a finer resident neighbour; `VoxelTerrain.SelfTest` measures
  the seams edge by edge. Wording to use: "multi-LOD streaming with Transvoxel transition stitching",
  "up to `StreamingMaxLOD` levels, default 2". Wording that is now **false** (it described an earlier
  build): "only regular cells are meshed", "transition-cell tables shipped but unused", "streaming only
  requests LOD 0", "no seamless LOD".
* **Vegetation is experimental and disabled** in the shipped build (`DispatchVegetationTask` call is
  commented out).
* **No static lightmaps** on the voxel terrain (dynamic/shadow-relevant proxy only).
* **No navigation rebuild after digging** and **no persistence of edits** across unload/restart.
* Edits are applied on the game thread; keep per-frame edit volume modest.

## Documentation included in the package (free, inside the plugin)

`README.md` plus, for each topic, an English and a Chinese file — `Docs/Getting_Started_en.md` /
`Docs/Getting_Started_ch.md`, `Docs/Configuration_Reference_en.md` / `_ch.md`,
`Docs/C++_API_Reference_en.md` / `_ch.md`, `Docs/Blueprint_Reference_en.md` / `_ch.md`,
`Docs/Architecture_and_Performance_en.md` / `_ch.md`,
`Docs/Troubleshooting_and_Limitations_en.md` / `_ch.md`, `Docs/Third_Party_Licenses_en.md` / `_ch.md`,
`Docs/Technical_Information_en.md` / `_ch.md` — and the browsable bilingual
`Docs/VoxelTerrain_API_Reference.html` (English + 中文). The same HTML reference is also published
online at <https://gaaaaaami.github.io/WebPage/VoxelTerrain_API_Reference.html> (the `DocsURL` of the
`.uplugin`). No purchase, account or external paid service is needed to use the product.

## Size / package notes

| Folder | Size (approx.) |
|---|---|
| `Source/` (module + third-party) | ~250 KB |
| `Content/` | ~14 MB (after the Fab/Megascans removal described above) |
| `Docs/` | ~360 KB (English + 中文 `*_ch.md` markdown, plus the browsable HTML reference) |
| `Intermediate/`, `Binaries/` | build output, not shipped |

## `VoxelTerrain.uplugin` metadata to complete before submission

| Field | Current value | Action |
|---|---|---|
| `DocsURL` | `https://gaaaaaami.github.io/WebPage/VoxelTerrain_API_Reference.html` | **done** — the browsable bilingual API reference is published online; keep it in sync with `Docs/VoxelTerrain_API_Reference.html` |
| `MarketplaceURL` | `""` | Set to the Fab product URL after the product exists |
| `SupportURL` | `""` | Set to the support/contact page |
| `CreatedByURL` | `""` | Set to the developer page |
| `Version` / `VersionName` | `1` / `1.0` | bump per release |

## Pre-submission action list

1. ~~**Remove or replace the Fab/Megascans assets** in `Content/Fab/`~~ — **done**: `Content/Fab/`
   (including the long non-ASCII folder `025_Grass【Material___SeamlessTexture___Instance___Blueprint】`
   that TRC flagged as `INVALID CHARACTER`) has been deleted and `Mat_DefaultDyniamicLandscape` no
   longer references it; no redirectors stay in `Content/`. Keep this checked on every future release:
   re-distribution of Megascans content is not allowed.
2. Fill `MarketplaceURL` / `SupportURL` / `CreatedByURL` (`DocsURL` is already set).
3. Copy the Features / Supported platforms / Dependencies / Limitations tables above into the
   listing's Technical Information fields.
4. Re-run both builds and one packaged test after the content changes.
