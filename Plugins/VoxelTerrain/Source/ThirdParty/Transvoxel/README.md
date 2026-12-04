# Third-Party Software: Transvoxel Algorithm Data Tables

**File:** `Transvoxel.h`
**Licensor:** Eric Lengyel (Terathon Software LLC)
**License:** MIT License (see `LICENSE.txt` in this folder)
**Original source:** https://transvoxel.org/ — https://github.com/EricLengyel/Transvoxel
**Copyright notice in the source file:** `Copyright 2009 by Eric Lengyel`

## What is used

The unmodified look-up tables of the Transvoxel Algorithm:

| Table | Purpose |
|---|---|
| `regularCellClass[256]` / `regularCellData[16]` | Regular (interior) Marching Cubes equivalence classes and triangulation |
| `transitionCellClass[512]` / `transitionCellData[56]` | Transition cell equivalence classes and triangulation used to stitch neighboring LOD chunks |
| `regularVertexData[256][12]` | Edge/vertex placement for regular cells |
| `transitionCornerData[13]` | Corner data for transition cells |
| `transitionVertexData[512][12]` | Vertex placement for transition cells |

The Transvoxel Algorithm itself is free of patent claims (see https://transvoxel.org/).

## Modifications made for this plugin

- The upstream `Transvoxel.cpp` tables were converted into a single header, `Transvoxel.h`, so the tables compile directly into the `VoxelTerrain` module (no separate static library and no `ThirdParty` binary dependency).
- The table data and the upstream comments are unchanged; only the file layout (`#pragma once`, structs + tables) was adapted for use as a header.

`Transvoxel.h` is included only from `Source/VoxelTerrain/Private/VoxelTerrain.cpp` and
`Source/VoxelTerrain/Private/TransvoxelMesher.cpp`. The include path is added in
`Source/VoxelTerrain/VoxelTerrain.Build.cs` (`PrivateIncludePaths`).

## Third Party Software form (Fab)

| Field | Value |
|---|---|
| Third-party component | Transvoxel Algorithm data tables |
| Author / Copyright holder | Eric Lengyel (Terathon Software LLC), 2009 |
| License | MIT License |
| Distribution in the package | Source file (`Source/ThirdParty/Transvoxel/Transvoxel.h`) |
| License text included in package | Yes (`Source/ThirdParty/Transvoxel/LICENSE.txt`) |
| Source URL | https://transvoxel.org/ , https://github.com/EricLengyel/Transvoxel |

No other third-party code, library, or asset is distributed in this plugin.
