# 第三方许可证（Third-Party Licenses）

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

> 本文是 `Third_Party_Licenses_en.md` 的中文版本。许可证正文按惯例保留英文原文（具有法律效力的文本以
> 英文为准），中文部分仅为参考译文。

## 1. 概览

| 组件 | 包内位置 | 许可证 | 来源 |
|---|---|---|---|
| **Transvoxel Algorithm 数据表**（`Transvoxel.h`） | `Source/ThirdParty/Transvoxel/` | **MIT License**，© 2009 Eric Lengyel | https://transvoxel.org/ · https://github.com/EricLengyel/Transvoxel |

这是本插件随包的**唯一**第三方组件。MIT 文本发布了两份：`Source/ThirdParty/Transvoxel/LICENSE.txt`
（与代码放在一起，再分发所必需）以及本文下方。

使用方式概述：这些数据表未经修改，是 `FTransvoxelMesher` 用来分类并三角化 marching-cubes 单元的查表
数据；本版本运行时只读取 `regularCellClass`、`regularCellData`、`regularVertexData`（transition 单元表
作为未修改数据集的一部分随包发布，但没有被调用 —— 见 `Troubleshooting_and_Limitations_ch.md` §2.1）。
Transvoxel Algorithm 的作者声明该算法不受专利主张约束。

## 2. MIT 许可证（Transvoxel 数据表）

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

参考译文（非正式，仅供理解）：特此免费授予任何获得本软件及相关文档文件（下称“软件”）副本的人不受限制
地处理软件的权利，包括但不限于使用、复制、修改、合并、发布、分发、再许可及/或销售软件副本的权利，以及
允许获得软件的人这样做，条件如下：上述版权声明和本许可声明必须包含在软件的所有副本或实质部分中。软件按
“现状”提供，不提供任何形式的明示或暗示担保，包括但不限于对适销性、特定用途适用性和不侵权的担保。任何
情况下，作者或版权持有人不对任何主张、损害或其他责任负责，无论其源于与软件或软件的使用或其他交易有关的
何种诉讼形式。

## 3. 保留在源文件中的署名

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

## 4. Unreal Engine 与 Epic 相关技术

本插件面向 **Unreal Engine 5.8** 构建，使用引擎运行时模块以及引擎的
**ProceduralMeshComponent** 插件。这些是随 Unreal Engine 本身提供的 Epic Games 技术，不在本包内再分发。
本插件不随包分发任何示例工程中的 Epic 内容、网格、贴图或音频资产 —— 插件自身的 `Content/` 资产
（示例 Blueprint、示例关卡、材质、噪声贴图）为原创或已获授权给插件作者。

## 5. 插件代码与内容的许可证

除上述第三方组件之外，本插件中的所有源文件和内容资产都按插件自身的版权头授权：

```
// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.
```

购买者获得的是商品列表页所授予的使用权利（Fab 许可条款），适用于其所拥有的工程。
