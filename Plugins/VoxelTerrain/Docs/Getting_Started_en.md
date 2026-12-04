# Getting Started

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

Target: **Unreal Engine 5.8**, **Win64**, C++ or Blueprint project.

---

## 1. Requirements

| Item | Requirement |
|---|---|
| Engine version | Unreal Engine 5.8 (the plugin declares `"EngineVersion": "5.8.0"`) |
| Operating system / target | Windows 10/11, target platform `Win64` |
| Project type | Blueprint project or C++ project (the Blueprint surface is still partial — see section 3) |
| Required engine plugin | **ProceduralMeshComponent** — pulled in automatically by `VoxelTerrain.uplugin`, no manual step needed |
| Hardware | Any DX11/DX12-capable Windows PC; the plugin uses the standard RHI API only |

---

## 2. Download and install

### 2.1 From Fab

1. **Fab → Library → Voxel Terrain System → Add to Project** (choose your project).
2. Start the editor. The plugin is enabled by default (`"EnabledByDefault": true`).
3. **C++ projects only:** right-click `YourProject.uproject` → *Generate Visual Studio project
   files*, then rebuild.

### 2.2 Manual install

1. Copy the whole `VoxelTerrain` folder into `<YourProject>/Plugins/`.
2. Start the editor → **Edit → Plugins** → *Programming* → **Voxel Terrain System** → *Enabled*
   → restart the editor.
3. **C++ projects only:** add the module dependency (section 3) and regenerate project files.

The plugin folder must stay named `VoxelTerrain` — the module name, the `VOXELTERRAIN_API`
export macro and the content mount path `/VoxelTerrain/` all depend on it.

---

## 3. Add the module dependency (C++ projects)

In your game module's `Source/<YourModule>/<YourModule>.Build.cs`:

```csharp
PublicDependencyModuleNames.AddRange(new string[] { "VoxelTerrain" });
```

That single line is enough: `ProceduralMeshComponent` is pulled in through the plugin
dependency declared in `VoxelTerrain.uplugin`, and `Engine`, `Core`, `CoreUObject`,
`RenderCore`, `RHI` and `ImageCore` are dependencies of the `VoxelTerrain` module itself.

Then right-click the `.uproject` → **Generate Visual Studio project files**.

### Blueprint-only projects

No Build.cs change is needed, but note that **Blueprint support is planned and only partially
implemented in this build**: the plugin is compiled into the editor and the demo Blueprints,
the `BlueprintReadWrite` properties, the `BlueprintCallable` `ApplyEdit` node and the
`BlueprintNativeEvent` `StreamTick` override all work today, but a large part of the feature set is
still C++-only. Full Blueprint support is a planned feature, not a current guarantee.

| From Blueprint today | Status |
|---|---|
| Place / configure the terrain (`BP_VoxelTerrain`, or add `BP_VoxelTerrainComponent` to your own actor) | ✅ works |
| Tune `TerrainMaterial`, LOD radii, `UnloadDelay`, `bGenerateCollision`, `CollisionRadius` | ✅ works |
| `ApplyEdit(...)` from any game-thread Blueprint | ✅ works |
| Override `StreamTick` (with *Call Parent Function*) | ✅ works |
| Tweak a generator's `Settings` (Class Defaults or at runtime) | ✅ works |
| Custom density / noise functions (`SampleDensityWithSurface`, `Fbm*`, …) | ❌ C++ only (plain `virtual`, not `BlueprintNativeEvent`) |
| Read streaming / mesh state (`ChunkMeshes`, `ChunkVoxelData`, `LocalBounds`, …) and the collision-pool API | ❌ C++ members, not exposed to Blueprint |
| Custom `UVoxelGenerator` subclass with new behaviour | ❌ C++ (a Blueprint subclass can only change `Settings`) |

See `Blueprint_Reference_en.md` §1 for the exact, up-to-date Blueprint surface.

---

## 4. First working terrain (5 minutes)

The plugin ships two demo Blueprints, and only one of them can be dropped into a level:

| Asset | Type | What it is |
|---|---|---|
| `BP_VoxelTerrain` | **Actor** (`AActor` child) | Ready-to-drop demo actor. Its *Components* tab already contains a `BP_VoxelTerrainComponent` instance. **This is the asset you place in the level.** |
| `BP_VoxelTerrainComponent` | **Component** (`UVoxelTerrainComponent` child) | Preconfigured terrain component (demo material + noise textures assigned). A component is not an actor: it cannot be dragged into a level by itself and never shows up in **Place Actors** — it must be attached to an actor. |
| `DemoMap` | Level (`/VoxelTerrain/Maps/DemoMap`) | The shipped demo level: `BP_VoxelTerrain` at the origin, an `AVoxelInteractionActor`, a `DirectionalLight` and a `PlayerStart`. Opening it skips steps 1–4 below. |

`UVoxelTerrainComponent` is a `UPrimitiveComponent` (see
`Source/VoxelTerrain/Public/VoxelTerrainComponent.h`): it has no existence of its own, it only runs
as a component of some actor, and its `BeginPlay()` / streaming tickers start with that actor.

1. Open the shipped **`/VoxelTerrain/Maps/DemoMap`** (fastest), or open/create your own level and add
   a **DirectionalLight** and a **SkyLight** so the terrain is visible.

2. **Place Actors → search "VoxelTerrain"** (or Content Browser → **VoxelTerrain → BP →
   BP_VoxelTerrain**) → drag the **BP_VoxelTerrain** actor into the level and leave its
   **Location at (0, 0, 0)** (why: see the note at the end of this section).

   The component instance it carries already sets (defaults inherited from
   `BP_VoxelTerrainComponent`):
   * `TerrainMaterial` = `Mat_DefaultDyniamicLandscape_Inst`
   * `NoiseLayers[0].Texture` = `T_Perlin_Mask`
   * `NoiseLayers3D[0].Texture` = `VT_PerlinWorley_Balanced`

   To put the terrain on your own actor instead, use a dedicated "World" actor that stays at the world
   origin with an identity transform — **not the pawn** (see the note at the end of this section): open
   that actor Blueprint → **Add Component** → `BP_VoxelTerrainComponent` → compile. See
   `Blueprint_Reference_en.md` §2.1 for the recommended component-Blueprint setup.
3. Select the actor, and in the **Details** panel pick the *VoxelTerrainComponent* entry under
   **Components** — every setting from section 6 lives on that component, not on the actor.
4. Make sure the level has a **PlayerStart** and a pawn — streaming follows the local pawn
   (`PlayerController->GetPawnOrSpectator()`), so without a pawn nothing is generated.
5. Press **PIE**. Chunks appear around the pawn within one or two ticks (~0.16 s per tick).

If nothing shows up, see `Troubleshooting_and_Limitations_en.md` — the usual causes are a missing
pawn, `TerrainMaterial` being unset (an unset material falls back to the engine default surface
material, which is visible but unlit-looking in some previews), or having added the terrain
**component** to something that is not a placed, playing actor.

### Position: the terrain actor must stay at the world origin

Place **`BP_VoxelTerrain` at Location (0, 0, 0), Rotation (0, 0, 0), Scale (1, 1, 1)** — the demo
level does exactly this, and there is no setting that makes a relocated terrain actor work.

Why: the voxel grid is a fixed, world-anchored grid. Chunk `(x, y, z)` always covers
`x·6400 … (x+1)·6400` cm, `WorldToBaseChunk()` derives the chunk coordinates by dividing **world**
coordinates by 6400, and the density sampling uses absolute world positions (`BaseWorldZ`, …).
Nothing in the generation or streaming code looks at the terrain actor's own transform. The generated
vertex positions, however, are baked as absolute world-space coordinates and the renderer still
multiplies them by the primitive's `LocalToWorld` (`Element.PrimitiveUniformBuffer = GetUniformBuffer()`
in `FVoxelSceneProxy`), and the collision `UProceduralMeshComponent`s are attached to the terrain
component (`SetupAttachment(this)`) so they inherit the same transform.

With a non-identity actor transform you get:

* the drawn terrain and its collision shifted away from the chunk grid they were generated for,
* `ApplyEdit` writing into the **wrong chunks** — the trace hit belongs to the shifted surface while
  the chunk lookup does not, so digging and filling appear offset from the cursor,
* wrong culling / shadow-cull bounds, because `CalcBounds()` returns the accumulated `LocalBounds` in
  absolute world coordinates.

If you want the playable area somewhere else, **do not move the actor**: the grid extends in every
direction and chunk coordinates may be negative, so put the **PlayerStart / pawn spawn** where you
want to play and use `BaseWorldZ` for the terrain height. `AVoxelInteractionActor` may be placed
freely — it traces from the player's view location, so its own position is irrelevant.

---

## 5. Dig and fill with the mouse

1. **Place Actors → search "VoxelInteractionActor"** (class `AVoxelInteractionActor`, a C++
   actor that is placeable directly) → place it anywhere in the level.
2. Run PIE and click the terrain:

   | Input | Action |
   |---|---|
   | **Left mouse button** (held) | carve material away (`ApplyEdit(..., bIsAdd = false)`) |
   | **Right mouse button** (held) | add solid material (`ApplyEdit(..., bIsAdd = true)`) |

   The actor traces from the player camera view point along the view direction
   (`ECC_Visibility`, the controlled pawn is ignored) and applies the edit at the hit location,
   pushed `max(EditRadius * 0.5, 50)` units further along the view direction so the brush always
   breaks through the old surface.

3. Properties (Details panel):

   | Property | Default | Meaning |
   |---|---|---|
   | `MaxTraceDistance` | `1000.0` | Trace length from the camera, in cm |
   | `EditRadius` | `150.0` | Brush radius, in cm |
   | `EditCooldown` | `0.1` | Seconds between repeated edits while the button is held |

   You do **not** need an input mapping for this: the actor polls the mouse buttons through
   `APlayerController::IsInputKeyDown(FKey("LeftMouseButton" / "RightMouseButton"))`.

---

## 6. Recommended starting values

For a first scene (all values are on `UVoxelTerrainComponent`):

```
TerrainMaterial          = any landscape/terrain material (plugin provides one)
LOD0RadiusChunksXY       = 8      (8 chunks × 6400 cm ≈ 51 m in every horizontal direction)
LOD0RadiusChunksZ        = 2
UnloadDelay              = 2.0
bGenerateCollision       = true
CollisionRadius          = (1, 1, 1)
Generator Settings:
  BaseWorldZ             = 1600
  HillHeight             = 2000
  NoiseFreq              = 0.00035
  Octaves                = 5
  Lacunarity             = 2.0
  Persistence            = 0.5
  Seed                   = 1337
  CaveStrength           = 600
  CaveThreshold          = 0.15
```

Increase `LOD0RadiusChunksXY` for a wider view (cost grows with the cube of the radius) and
decrease `CollisionRadius` if you only need collision near the player.

---

## 7. What to read next

* `Configuration_Reference_en.md` — every property, its type, default and valid range.
* `Blueprint_Reference_en.md` — using the terrain from Blueprint.
* `C++_API_Reference_en.md` — custom generators, reading the generated mesh, threading rules.
* `Architecture_and_Performance_en.md` — how the streaming / render / collision pipelines work.
