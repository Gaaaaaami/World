# Blueprint Reference

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

How far you can go with the terrain from Blueprint. **Blueprint support is planned and still
partially implemented in this build** — read the support-status table in §1 before planning a
Blueprint-only project.

---

## 1. What is exposed to Blueprint

> **Support status: partial.** Blueprint support is planned but not finished in this build. The
> functions, graph-writable properties and class-default properties listed in this section are
> implemented and usable in the shipped build; everything in the last table is planned but currently
> C++-only (or, for vegetation, not implemented at all). Treat this section as the authoritative
> list of what a Blueprint can do today.

### Functions

| Node | Where | Signature | Notes |
|---|---|---|---|
| **Apply Edit** | `UVoxelTerrainComponent` | `ApplyEdit(WorldPos : Vector, Radius : float, bIsAdd : bool)` | `BlueprintCallable`. Sphere brush. `bIsAdd = true` adds solid material, `false` carves. Game thread, safe to call from any Blueprint that runs on the game thread. |
| **StreamTick** (event) | `UVoxelTerrainComponent` | `StreamTick()` | `BlueprintNativeEvent`: override it in a Blueprint subclass of the component. Call **Call Parent Function** to keep the built-in load/unload logic. Runs every ~0.16 s. |
| inherited **Reregister Component**, **Set Visibility**, **Detach/Attach**, **SetCollisionEnabled**, … | `UPrimitiveComponent` | engine nodes | Useful after changing `TerrainMaterial` at runtime, or when you want to disable collision yourself. |

### Properties readable/writable from a Blueprint graph (`BlueprintReadWrite`)

| Property | Type |
|---|---|
| `TerrainMaterial` | `Material Interface` (call *Reregister Component* after changing it at runtime) |
| `LOD0RadiusChunksXY`, `LOD0RadiusChunksZ` | `int32` |
| `UnloadDelay` | `float` |
| `bGenerateCollision` | `bool` |
| `CollisionRadius` | `IntVector` |
| `VoxelGeneratorClass` | `Class (Child of VoxelGenerator)` |
| `MaxTraceDistance`, `EditRadius`, `EditCooldown` (on `AVoxelInteractionActor`) | `float` |

### Properties that are **class defaults only** (`EditAnywhere`, not graph-writable)

`NoiseLayers`, `NoiseLayers3D`, `BiomeTexture` and `VegetationConfigs`. The noise layers and the
biome texture are converted to CPU float arrays once in `BeginPlay()`, so setting them from a graph
would have no effect — that is why they are not `BlueprintReadWrite`. Set them in the **Class
Defaults** of a Blueprint subclass (see §2) and restart the level / re-register the component if
you change them.

`FVoxelGeneratorSettings` (the generator's `Settings`) is the exception: it **is**
`BlueprintReadWrite` and is re-read for every chunk that gets generated, so changing it from a graph
affects the chunks generated after that moment (already resident chunks are only re-meshed by
`ApplyEdit`).

### Not reachable from Blueprint yet (planned / C++-only)

| Missing from a graph | Why | Workaround |
|---|---|---|
| Custom density & noise functions — `SampleDensityWithSurface`, `Fbm`, `Fbm2D`, `TexFbm2D`, `TexFbm3D` | plain C++ `virtual`, deliberately **not** `BlueprintNativeEvent`: they are called per voxel | Subclass `UVoxelGenerator` in C++, then expose your own `BlueprintCallable` knobs on top of it |
| Streaming / mesh state — `ChunkMeshes`, `ChunkVoxelData`, `ChunkLastActiveTime`, `ChunkVersions`, `RequestedChunks`, `LocalBounds` | plain C++ members (no `UPROPERTY` / `UFUNCTION`), so no Blueprint node exists | Log it from C++, or add an accessor in a C++ subclass of `UVoxelTerrainComponent` |
| Collision-pool control — `PrewarmCollisionPool`, `AcquireCollisionComponent`, `ReturnCollisionComponent` | C++-only methods | Lower `CollisionRadius`, or call the pool from a C++ subclass |
| Swapping noise layers / biome texture at runtime | layers are baked into CPU arrays in `BeginPlay()` | Set them in Class Defaults and restart |
| A Blueprint-only generator (a `UVoxelGenerator` Blueprint subclass with new shape logic) | a Blueprint subclass can only change `Settings`, not the sampling functions | C++ generator subclass |
| Vegetation (even though `BiomeTexture` / `VegetationConfigs` are editable) | the game-thread side that pushes instances into the HISM pool is still empty in this build — nothing is spawned from **either** Blueprint or C++ | Not available from Blueprint; the experimental C++ switch is described in `Troubleshooting_and_Limitations_en.md` §2.2 |

If a design needs anything from that table, plan for a C++ module that wraps the plugin instead of a
Blueprint-only implementation.

---

## 2. Recommended Blueprint setup

### 2.1 Component Blueprint (recommended for gameplay projects)

1. Content Browser → **Add → Blueprint** → *Component* → parent class **`VoxelTerrainComponent`**
   → name it `BP_VoxelTerrainComp`.
2. **Class Defaults**:
   * `Terrain Material` → `/VoxelTerrain/Material/Mat_DefaultDyniamicLandscape_Inst` (or your own)
   * `Noise Layers` → element 0 → `Texture` = `/VoxelTerrain/Textures/T_Perlin_Mask`
   * `Noise Layers 3D` → element 0 → `Texture` = `/VoxelTerrain/Textures/VT_PerlinWorley_Balanced`
   * `Voxel Generator Class` → your own `UVoxelGenerator` subclass, or leave the default `UVoxelGenerator`
3. Open a dedicated **`BP_World` Actor Blueprint** (a Level Blueprint cannot host components) →
    **Add Component** → `BP_VoxelTerrainComp`. Because it is a `UPrimitiveComponent`, it attaches under
    the actor's root component. Place `BP_World` in the level at **Location (0, 0, 0), Rotation
    (0, 0, 0), Scale (1, 1, 1)** — see `Getting_Started_en.md` §4: the chunk/voxel grid and the baked
    vertex positions are absolute world-space, while the renderer still applies the component's
    transform, so the host actor must keep an identity transform.
    **Do not attach the terrain to your pawn** (or to any actor that moves or rotates): the whole
    terrain would be displaced by the host's transform while generation, streaming and `ApplyEdit` keep
    working in absolute world coordinates, which means visibly offset terrain and edits landing in the
    wrong chunks.
4. Compile, run. Terrain streams around the pawn.

The plugin already ships `BP_VoxelTerrainComponent` (a ready-made component Blueprint with the demo
noise textures and material assigned) and `BP_VoxelTerrain` (an Actor that adds that component).
Drag **BP_VoxelTerrain** into a level for an instant test (or open `/VoxelTerrain/Maps/DemoMap`, which
already has everything set up) — the component Blueprint alone cannot be placed in a level, only
attached to an actor.

### 2.2 Adding the mouse editing actor

`AVoxelInteractionActor` is `Blueprintable`:

* **Place Actors → Voxel Interaction → VoxelInteractionActor**, or
* **Add → Blueprint → Actor → parent `VoxelInteractionActor`** (e.g. to also react to gamepad).

Left mouse carves, right mouse adds. Only the terrain hit by the camera trace is edited — the hit
actor must have a `VoxelTerrainComponent` (the collision proxies are attached to it, so traces hit
the terrain actor).

---

## 3. Blueprint examples

### 3.1 Dig where the player looks (custom input instead of the helper actor)

In your Pawn Blueprint, bind action `Dig` →

```
Get Player Controller → Get Player View Point   (Out Location, Out Rotation)
Branch by direction  → Line Trace Single by Channel (Visibility), ignore self
   Found? → As Actor → Find Component by Class (VoxelTerrainComponent)
              → Apply Edit(WorldPos = Hit Location + direction*75, Radius = 200, bIsAdd = false)
```

`bIsAdd = true` on the other action fills the hole again.

### 3.2 Terrain-aware projectile impact

```
On Hit (Event Hit)
  → Does Hit Have Look-Up Info? / cast the hit actor
  → Find Component by Class (VoxelTerrainComponent)
  → Apply Edit(Hit Location, 300, false)        // explosion crater
  → Apply Edit(Hit Location + (0,0,350), 120, true)   // rim
```

### 3.3 Adjust streaming while the player flies

In a tick (or on a state change):

```
Set LOD0 Radius Chunks XY  = 14
Set LOD0 Radius Chunks Z   = 4
Set Collision Radius       = (2, 2, 2)
```

Values are re-read on the next streaming tick (≤ 0.16 s later), so they can be changed at any time.

### 3.4 Override `StreamTick` (debug / custom budget)

In a Blueprint subclass of `VoxelTerrainComponent`, implement the **StreamTick** event:

```
Event StreamTick
  → Print String (a counter you keep yourself)   // optional debug — ChunkMeshes is not exposed to Blueprint
  → Call Parent Function                      // keep load/unload
```

---

## 4. Blueprint-safe API notes

* `ApplyEdit` is synchronous: one call re-meshes the touched chunks on the game thread. Keep the
  radius reasonable (≤ 500 cm) for per-frame calls, or spread the edits over several frames.
* Editing an **unloaded** chunk does nothing (the chunk is not resident). Edit near the player, or
  increase `LOD0RadiusChunksXY/Z` first.
* `UVoxelGenerator` is `Blueprintable`, so you can create a Blueprint subclass and change its
  `Settings` (Class Defaults, or at runtime — `Settings` is `BlueprintReadWrite` and is re-read per
  generated chunk) — but overriding `SampleDensityWithSurface` requires C++ (it is a per-voxel
  virtual call, deliberately not `BlueprintNativeEvent`), so a fully Blueprint-defined custom
  generator is **not** supported yet.
* No deprecated API is used or exposed: collision meshes are built with
  `CreateMeshSection_LinearColor` (the current UE 5.x function), not the deprecated
  `CreateMeshSection` colour variant.

---

## 5. Content assets you can reuse

| Asset | Path | Purpose |
|---|---|---|
| `BP_VoxelTerrain` | `/VoxelTerrain/BP/BP_VoxelTerrain` | Demo **Actor** that adds the terrain component (placeable in a level) |
| `BP_VoxelTerrainComponent` | `/VoxelTerrain/BP/BP_VoxelTerrainComponent` | Preconfigured terrain **component** Blueprint (must be attached to an actor) |
| `Mat_DefaultDyniamicLandscape` (+ `_Inst`) | `/VoxelTerrain/Material/` | Terrain material (uses vertex colour + world position) |
| `Mat_Debug` | `/VoxelTerrain/Material/` | Visualises vertex colour / UV tiling while tuning noise |
| `T_Perlin_Mask` | `/VoxelTerrain/Textures/` | 2D height noise layer |
| `VT_PerlinWorley_Balanced` | `/VoxelTerrain/Textures/` | 3D volume noise layer for caves |
| `Icon128.png` | `/VoxelTerrain/Resources/` | Plugin tile icon |
| `DemoMap` | `/VoxelTerrain/Maps/DemoMap` | Ready-made demo level: `BP_VoxelTerrain` at the origin + `AVoxelInteractionActor` + `DirectionalLight` + `PlayerStart` |
| `WorldAlignedTexture_TextureBombing` | `/VoxelTerrain/Material/MaterialFunction/` | Material function used by `Mat_DefaultDyniamicLandscape` — copy it too if you move the terrain material into your own project |
