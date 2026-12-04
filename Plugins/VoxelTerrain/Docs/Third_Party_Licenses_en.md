# Third-Party Licenses

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

## 1. Overview

| Component | Location in the package | License | Source |
|---|---|---|---|
| **Transvoxel Algorithm data tables** (`Transvoxel.h`) | `Source/ThirdParty/Transvoxel/` | **MIT License**, © 2009 Eric Lengyel | https://transvoxel.org/ · https://github.com/EricLengyel/Transvoxel |

This is the **only** third-party component shipped with the plugin. The MIT text is published twice:
`Source/ThirdParty/Transvoxel/LICENSE.txt` (kept next to the code, required for redistribution) and
below in this file.

How it is used: the tables are unmodified look-up data used by `FTransvoxelMesher` to classify and
triangulate marching-cubes cells; at runtime only `regularCellClass`, `regularCellData` and
`regularVertexData` are read (the transition-cell tables ship as part of the unmodified data set but
are never called — see `Troubleshooting_and_Limitations_en.md` §2.1). The author of the Transvoxel
Algorithm states that the algorithm is not encumbered by patent claims.

## 2. MIT License (Transvoxel data tables)

```
MIT License

Copyright (c) 2009 Eric Lengyel

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## 3. Attribution kept in the source file

```
// ==============================================
//
// Transvoxel Algorithm Data Tables
// https://transvoxel.org/
//
// Copyright 2009 by Eric Lengyel
//
// ==============================================
```

## 4. Unreal Engine and Epic technologies

The plugin is built against **Unreal Engine 5.8** and uses the engine runtime modules and the
engine's **ProceduralMeshComponent** plugin. Those are Epic Games technologies provided with Unreal
Engine itself and are not redistributed in this package. The plugin does not ship any Epic content,
mesh, texture or audio asset from the sample project — the plugin's own `Content/` assets (demo
Blueprints, demo map, materials, noise textures) are original or licensed to the plugin author.

## 5. License of the plugin code and content

Except for the third-party component above, every source file and content asset of this plugin is
licensed under the plugin's own copyright header:

```
// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.
```

Purchasers receive the usage rights granted by the product listing (Fab license terms) for projects
they own.
