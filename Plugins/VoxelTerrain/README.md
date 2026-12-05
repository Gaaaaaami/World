# Voxel Terrain System

**Version:** 1.0
**Engine:** Unreal Engine 5.8 (`"EngineVersion": "5.8.0"` in `VoxelTerrain.uplugin`)
**Supported target platform:** Windows (Win64) — see *Supported platforms* below
**Category:** Programming / World Building
**Copyright:** 2026 GlimmerWorks Studio

A chunked voxel terrain **runtime** for Unreal Engine: it generates voxel terrain from
noise textures, streams chunks around the player, renders them through a custom scene
proxy, lets the player dig and fill the terrain at runtime, and maintains collision with a
pool of `UProceduralMeshComponent`.

---

## 1. Documentation index

Every document below exists in two language versions: English (`<Name>_en.md`) and Chinese
(`<Name>_ch.md`); the two files correspond section by section.

| Document | What it covers | 中文版本 |
|---|---|---|
| `README.md` (this file) | Install, first run, feature list, supported platforms, licenses | — |
| `Docs/Getting_Started_en.md` | Download / install / enable, module dependency, first working terrain, mouse editing | `Docs/Getting_Started_ch.md` |
| `Docs/Configuration_Reference_en.md` | Every editable property: type, default, valid range, recommended value | `Docs/Configuration_Reference_ch.md` |
| `Docs/C++_API_Reference_en.md` | Public C++ API: classes, structs, function signatures, threading contract, engine APIs used | `Docs/C++_API_Reference_ch.md` |
| `Docs/Blueprint_Reference_en.md` | Blueprint-exposed functions/events and how to edit terrain from Blueprint | `Docs/Blueprint_Reference_ch.md` |
| `Docs/Architecture_and_Performance_en.md` | Streaming, async generation, render thread, collision pool, budgets and profiling | `Docs/Architecture_and_Performance_ch.md` |
| `Docs/Troubleshooting_and_Limitations_en.md` | Common problems, known limitations, what the plugin does **not** do | `Docs/Troubleshooting_and_Limitations_ch.md` |
| `Docs/Third_Party_Licenses_en.md` | Transvoxel look-up tables (MIT) — full license text | `Docs/Third_Party_Licenses_ch.md` |
| `Docs/VoxelTerrain_API_Reference.html` | Full browsable API reference (English + 中文 in one file, language switch in the page header), open in a browser | same file |

---

## 2. What the plugin does

* **Chunked voxel terrain** — 64 × 64 × 64 voxels per chunk, 100 cm per voxel (LOD 0), i.e. one chunk = 6400 cm cube.
* **Procedural generation** — density is produced by `UVoxelGenerator` from 2D texture noise (`UTexture2D`),
  3D volume noise (`UVolumeTexture`) and `FMath::PerlinNoise1D/2D/3D` fractal Brownian motion,
  with configurable octaves / lacunarity / persistence / seed, hill height and cave threshold.
* **Chunk streaming** — a repeating core ticker (~0.16 s) requests the chunks around the local pawn,
  generates them on the thread pool, and evicts chunks that left the unload radius.
* **Real-time editing** — `ApplyEdit(WorldPos, Radius, bIsAdd)` stamps a spherical brush into the cached
  voxel data, re-meshes only the touched cells and pushes the result to the render thread.
* **Custom rendering** — `FVoxelSceneProxy` renders all chunks of the component with its own
  vertex factories and index buffers (one render pass per material), instead of one static mesh per chunk.
* **Collision** — a prewarmed pool of `UProceduralMeshComponent` is recycled around the pawn
  (box radius `CollisionRadius` chunks) and rebuilt synchronously after an edit.
* **Interaction helper actor** — `AVoxelInteractionActor` turns left/right mouse into carve/add
  edits through a visibility line trace.
* **Vegetation (experimental)** — biome-texture-driven scatter into pooled
  `UHierarchicalInstancedStaticMeshComponent`. See *Known limitations*.

## 3. Known limitations

* **LOD:** each chunk carries a `LOD` value and voxel size is scaled by `2^LOD`. Streaming requests
  LOD `0 … StreamingMaxLOD` (default 2) and transition stitching **is** implemented: a chunk with
  `LOD > 0` generates transition faces on every side where a finer chunk is resident, so seams
  between LODs are watertight (`VoxelTerrain.SelfTest` measures that edge by edge). What is worth
  knowing is the measurement caveat, not missing stitching: `SelfTest` says
  `RESULT BROKEN (STREAMING NOT SETTLED)` when it runs before the LOD windows are filled, because
  the open edges are then holes in the resident set.
* **Vegetation:** the biome-texture scatter is implemented and thread-safe, but it is **not yet wired
  into the chunk pipeline** (`DispatchVegetationTask()` is not called), so no plants are spawned.
* **Supported platform:** the plugin is built and shipped for Win64. The source contains no
  platform-specific code, so other platforms only need a rebuild, not a code change.

Details in `Docs/Troubleshooting_and_Limitations_en.md`.

---

## 4. Requirements

| Requirement | Value |
|---|---|
| Unreal Engine | 5.8 (major version 5.8, matches `EngineVersion` in `VoxelTerrain.uplugin`) |
| Project type | C++ or Blueprint project |
| Target platform | Windows (Win64) |
| Engine plugin dependency | **ProceduralMeshComponent** (enabled automatically, declared in `VoxelTerrain.uplugin`) |
| Engine modules used | Core, CoreUObject, Engine, RenderCore, RHI, ImageCore, InputCore (private) |
| Third-party code | Transvoxel Algorithm data tables (MIT License, Eric Lengyel) in `Source/ThirdParty/Transvoxel` |
| Build | Compiles for Editor (`WorldEditor`) and Game (`World`) targets; verified with UE 5.8 Win64 Development |

---

## 5. Installation (short version — full walkthrough in `Docs/Getting_Started_en.md`)

### From Fab

1. **Library → Voxel Terrain System → Add to Project.**
2. Open the project; the plugin is enabled (it declares `"EnabledByDefault": true`).
3. Right-click the `.uproject` → **Generate Visual Studio project files** (C++ projects only).
4. Recompile / open the editor.

### Manual

1. Copy the `VoxelTerrain` folder into `<YourProject>/Plugins/`.
2. `Edit → Plugins → Programming → Voxel Terrain System → Enabled`, restart the editor.
3. C++ projects: add the module dependency in your game module's `*.Build.cs`

   ```csharp
   PublicDependencyModuleNames.AddRange(new string[] { "VoxelTerrain" });
   ```

   then right-click the `.uproject` → **Generate Visual Studio project files**.

### Verify the install

Open `Content/Maps/DemoMap` (or any empty level with a pawn and a light) and place the
**BP_VoxelTerrain** actor at the world origin, then press **PIE**: voxel terrain should appear
around the pawn. `BP_VoxelTerrainComponent` is a *component* Blueprint — attach it to your own
actor instead of dropping it into the level.

---

## 6. Folder layout

```
VoxelTerrain/
├── VoxelTerrain.uplugin
├── README.md
├── Config/FilterPlugin.ini
├── Content/                      # demo Blueprints, demo map, materials, noise textures
│   ├── BP/BP_VoxelTerrain        # demo actor — drop this into a level
│   ├── BP/BP_VoxelTerrainComponent
│   ├── Maps/DemoMap
│   ├── Material/…
│   └── Textures/T_Perlin_Mask, VT_PerlinWorley_Balanced
├── Docs/                         # documentation (this index + API reference)
├── Resources/Icon128.png
└── Source/
    ├── ThirdParty/Transvoxel/    # third-party MIT tables + LICENSE.txt + README.md
    └── VoxelTerrain/
        ├── VoxelTerrain.Build.cs
        ├── Private/
        └── Public/
```

---

## 7. License and third-party software

* Plugin source and content: © 2026 GlimmerWorks Studio, all rights reserved (see the header of every
  source file).
* `Source/ThirdParty/Transvoxel/Transvoxel.h`: **MIT License**, © 2009 Eric Lengyel —
  full text in `Source/ThirdParty/Transvoxel/LICENSE.txt` and `Docs/Third_Party_Licenses_en.md`.
  Source: <https://transvoxel.org/> / <https://github.com/EricLengyel/Transvoxel>.
  The Transvoxel Algorithm is free of patent claims.
* No other third-party code, library or content asset is distributed with this plugin: every
  Blueprint, material, texture and demo map in `Content/` is plugin-owned.

---

## 8. Support

Documentation: the `Docs/` folder of this plugin (free, included in the package), plus the online
API reference <https://gaaaaaami.github.io/WebPage/VoxelTerrain_API_Reference.html>
(`DocsURL` in `VoxelTerrain.uplugin`).
Support: use the support channel listed on the product page
(`SupportURL` in `VoxelTerrain.uplugin`), include the log category `LogVoxelTerrain` output.
