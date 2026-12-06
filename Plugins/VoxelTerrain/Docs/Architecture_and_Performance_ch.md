# 架构与性能（Architecture and Performance）

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

> 本文是 `Architecture_and_Performance_en.md` 的中文版本，两文件内容一一对应。

本文件所有内容描述的都是当前发布代码**实际**的行为（UE 5.8，Win64）。

---

## 1. 管线总览

```
          ┌──────────────────────────── game thread ────────────────────────────┐
          │                                                                     │
FTSTicker 0.16s ──► StreamTick()                                                │
          │            │  collect candidate chunks around the pawn              │
          │            │  sort by distance, dispatch ≤ budget                  │
          │            ▼                                                        │
          │      SpawnChunkAsyncTask(Key, Version)                              │
          │            │  (weak ptrs + by-value payload)                       │
          │            ├──────────────────────► thread pool ────────────────┐   │
          │            │                          GenerateChunk (67³ density)│  │
          │            │                          GenerateRegular (marching) │  │
          │            │                          world offset + planar UV   │  │
          │            │                          bounds                     │  │
          │            │        AsyncTask(GameThread) ◄──────────────────────┘  │
          │            ▼                                                        │
          │      OnChunkGenerated(Key, Mesh, VoxelData, Version)               │
          │            │  version guard → ChunkMeshes / ChunkVoxelData         │
          │            │  LocalBounds += Mesh->Bounds                          │
          │            ▼                                                        │
          │      ENQUEUE_RENDER_COMMAND(AddVoxelChunk)                         │
          │                                                                     │
FTSTicker 0.33s ──► ProcessCollisionQueue()  (pool of UProceduralMeshComponent)│
          │                                                                     │
ApplyEdit() ──► SDF stamp into ChunkVoxelData (+ halo into 26 neighbours)      │
          └───────► GenerateRegularPartial → bounds → ENQUEUE_RENDER_COMMAND   │
                    → CreateMeshSection_LinearColor on the chunk's PMC          │
                                                                                │
          ┌─────────────────────────── render thread ───────────────────────────┘
          │ FVoxelSceneProxy: per-chunk FPositionVertexBuffer / FStaticMeshVertexBuffer
          │                   / FColorVertexBuffer / FRawStaticIndexBuffer / FLocalVertexFactory
          └ GetDynamicMeshElements: 1 FMeshBatch per chunk per visible view
```

流程图对应关系：0.16 秒 ticker 触发 `StreamTick()` 收集 pawn 周围候选区块、按距离排序、在预算内派发
异步任务；线程池完成「密度生成 → marching → 世界偏移与平面 UV → 包围盒」后回到游戏线程的
`OnChunkGenerated()`，做版本校验、写入缓存、扩展包围盒，再通过 `ENQUEUE_RENDER_COMMAND` 把网格交给渲染
线程。0.33 秒 ticker 驱动碰撞池维护；`ApplyEdit()` 则完全走同步路径（写体素 + halo → 局部重网格化 →
推送渲染代理 → 更新该区块的 `UProceduralMeshComponent` 分段）。

**没有逐帧的组件 Tick**：`PrimaryComponentTick.bCanEverTick = false`。流送与碰撞维护都挂在
`FTSTicker::GetCoreTicker()` 的句柄上，并在 `EndPlay()` 中移除。

---

## 2. 流送（`StreamTick_Implementation`）

1. **锚点**：`World->GetFirstPlayerController()` → `GetPawnOrSpectator()` → `GetActorLocation()`。
   没有 pawn 就没有流送（这就是没有 PlayerStart 的空关卡什么都不会出现的原因）。
2. **LOD 窗口**：`VoxelLOD::BuildLODWindows` 按 `LOD0RadiusChunksXY`、`LOD0RadiusChunksZ`、
   `LODShellChunks` 为每一级建立一个半开区间窗口；窗口先平移到 pawn 在该级的区块，再由
   `VoxelLOD::AlignWindowForCoverage` 向外扩大到 `2^(StreamingMaxLOD - LOD)` 的整数倍。这个对齐不是
   装饰：覆盖判定以 LOD0 单位进行，若窗口边界落在某个更粗区块内部，该粗区块就会和它自己的更细子区块
   重复覆盖同一体积。修复前 `VoxelTerrain.OverlapCheck` 统计到 169 个完全冗余、201 个部分重叠的区块，
   `SelfTest` 把这些接缝报成裂缝；窗口对齐后每个粗区块要么被完全覆盖、要么完全在外，LOD0 窗口每轴最多
   只增长 `2^StreamingMaxLOD - 1` 个区块。
3. **候选**：逐级扫描窗口内既不常驻也未请求、且未被更细窗口完全覆盖的区块。若某个更细区块的粗父区块
   已经常驻，它会被优先请求，因为只有它能释放那个父区块。
4. **预算**：`MaxRequestsPerTick` = **12**；pawn 速度 `> 2000 cm/s`（`SpeedSq > 4 000 000`）时为 **24**；
   `> 3162 cm/s`（`SpeedSq > 10 000 000`）时为 **40**。粗壳占预算的三分之一，最细一级占其余部分。
5. **卸载**：三种不同的情形，按这个顺序判定。(a) 被更细窗口完全覆盖、且它的八个更细子区块都已常驻或已
   请求的区块，立即回收。(b) **严格位于**自己窗口之内、并且不在某个仍然常驻的粗区块内部的区块，无条件
   保留。(c) 其余全部——只靠“一格卸载松弛”维持的，或已经超出松弛的——由 `ChunkLastActiveTime` 对比
   `UnloadDelay` 决定，因此松弛是一个有超时的抖动防护，而不是一个永久外壳。回收会释放 CPU 侧网格、体素缓存、
   版本条目、请求标记、碰撞代理（归还池），以及通过 `RemoveChunk_RenderThread` 释放渲染线程缓冲区。

(b)/(c) 就是两个移动相机故障所在的位置。松弛过去会把一个区块永久留住，而只靠松弛留住的区块正是一个粗区块的
孩子、且那个粗区块自己的窗口仍然需要那块体积：移动之后，留下来的那一行 LOD0 区块与它已常驻的 LOD1 父区块
网格化同一片地面（`partially overlapped=68`）；而在最外一层流送 LOD 上，一个没有粗父区块的松弛环每一拍都
活下来，把常驻集的外壳推到所有窗口之外，`SelfTest` 于是把它读成 `cracks=1 311` 而不是被跳过的边界边。
`VoxelTerrain.SelfTest` 现在会打印每级 LOD 常驻区块实际占住的索引盒，与它们被要求填满的窗口并列
（`resident index range …, resident outside its window=N`），使这两种状态不可能被混淆。

固定预算带来的结果：传送之后，地形会在若干拍内**由内向外**逐步补满（每拍最多 `MaxRequestsPerTick` 个区块 /
0.16 秒）。`StreamDiag`（每 15 秒一组）打印每级窗口、对齐值以及 cell / covered-by-finer / resident 计数
——重叠检查报警时先看它。如果 pawn 在区块边界来回移动时出现区块闪烁，请加大 `UnloadDelay`。

### 流送内存护栏（`UpdateStreamingMemoryGuard`）

流送是插件里唯一足迹随世界增长的部分，因此也是唯一会跑出机器能力的部分：每个常驻区块持有它的体素缓存、
一份 CPU 侧网格以及它们的 GPU 拷贝，而配好的窗口静止时落在几千个区块上。机器装不下时，进程不会降级，而是死在
`FMemory::Malloc`（"Ran out of memory allocating N bytes"），通常是在渲染线程上创建某个区块的顶点缓冲时
—— `Saved/Crashes` 下的崩溃报告记的就是这个。

`bStreamingMemoryGuard` 开启时，每一拍 `StreamTick` 都读 `FPlatformMemory::GetStats()` 并只问一个问题：还剩
多少 **commit** 余量（commit = 页面文件上限减去所有进程已 commit 的量，在 Windows 上这正是第一个耗尽的量）。
若它低于 `MemoryGuardReserveMB`，护栏就以更大的设置流送而不是请求更多区块，先放弃最便宜的几何：最外层
LOD 壳层，再下一层，壳层全没了才开始削窗口半径；而且放弃掉的部分当场回收，不走 `UnloadDelay`，因为回收它就是目的。
物理余量与 commit 余量并列打印，但从不参与决策：Windows 上的空闲物理内存包含其他进程可回收的工作集，因此它不是预算。

commit 测试本身已经带了“这是地形的错吗”这个问题：余量是在引擎基线与地形各自取完份额之后量到的，所以一个装得下的
地形不会让该测试触发，而由其他东西引起的短缺也不能靠清空世界解决。每隔几秒一个护栏拍会打印状态，其中各部分的成本是量出来的而不是模型出来的：

```
Terrain memory: process physical 8.27 GiB, process commit 12.12 GiB (peak commit 12.12 GiB)
  | system headroom commit 2.77 GiB, physical 3.03 GiB
  | guard on, cut level 0, streaming MaxLOD 2, radius cut 0, reserve 768 MB
```

同一块预留也供水密检查自己的边表：它的预算是 `commit 余量 − max(256 MiB, MemoryGuardReserveMB)`，而且被比较的是
*预留量*（估算 + 25 %）而不是裸估算，因为真正提交数组内存的是 `Reserve()`。装得下的一次通过会报告它真正的成本
（`SelfTest watertight edge table: reserved … used … arrays … GiB, process commit …, physical working set …
-> this pass stayed inside physical memory, against a model of 48.0 B/entry and a budget of … GiB`），
48 B/条目这个模型就是这样被量出来偏乐观 10-15 %（每个已用条目 53-56 B，每个预留条目 42-45 B）。`MaxResidentChunks`
是一条独立的上限，不论余量如何都 gate 请求。属性与控制台命令见 `Configuration_Reference_ch.md` §2 与 §8 的
`VoxelTerrain.MemoryStats / MemoryGuard / MemoryReserve`。

---

## 3. 生成开销（`UVoxelGenerator::GenerateChunk`）

每个区块：**67 × 67 × 67 = 300 763** 次密度求值（64³ 内部 + halo）。

* `TexFbm2D`（高度场）**每列只求值一次**：67 × 67 = 4 489 次。
* 洞穴遮罩每个体素用一次廉价的 `FMath::PerlinNoise3D`；昂贵的 3D 贴图查找（`TexFbm3D`，两次）
  **只在洞穴遮罩激活处**执行。
* 输出是 `int8` 权重网格 —— 没有浮点存储。

每个常驻区块的 CPU 内存：

| 数据 | 大小 |
|---|---|
| 体素缓存 `FVoxelChunkData`（300 763 × `sizeof(FVoxel)` = 2 B） | ≈ 588 KB |
| `SurfaceGrid`（67² × 4 B） | ≈ 18 KB |
| 网格（`FVoxelMeshData`） | 取决于表面积：位置 12 B + 法线 12 B + UV 8 B + 顶点色 4 B，每个索引 4 B |

表面穿过某个区块时通常产生数万三角形；完全空或完全实心的区块一个三角形都不产生（网格化器只输出被
穿越的单元）。每个常驻区块还会在 GPU 上增加约 48 B/顶点（位置 12 + 切线/UV 静态 VB 32 + 颜色 4）以及
4 B/索引。`FVoxelSceneProxy::GetMemoryFootprint()` 报告的量是同样的总和**除去颜色缓冲** —— 它累加的是
`sizeof(*this)` + 位置顶点 12 B + 静态 VB 顶点 32 B + 索引 4 B。

---

## 4. 网格化（`FTransvoxelMesher`，Transvoxel regular cells）

* 每个单元根据其 8 个角权重的符号，被归类到 MIT Transvoxel 查找表（`Source/ThirdParty/Transvoxel/Transvoxel.h`）
  256 个 `regularCellClass` 条目之一；随后由 `regularVertexData` / `regularCellData` 给出该情形的
  边/顶点配置。整块扫描会访问 `64³ = 262 144` 个单元，每个单元只做一次查表而不是逐情形分支。
* 顶点位置沿被穿越的边由两个角权重插值得到，顶点色来自 `ComputeColor()`
  （生态/深度混合：森林 / 沙漠 / 土壤 / 岩石）。
* **法线来自几何本身**（`VoxelTerrain.NormalSource`，默认 `0`）。`ApplyFaceNormals` 遍历已生成的
  索引缓冲，把使用某个顶点的每个三角形的面法线按“两倍面积”（叉积的长度）为权重累加，最后归一化；
  只被退化三角形使用的顶点取 `(0,0,1)`。面积权重防止细长三角形倾斜顶点法线；又因为这个和是共享顶点
  的属性，粗区块与拼接它的细区块在公共边上得到同一个法线。`1`（`ApplyFlatFaceNormals`）把每个三角形拆成
  三个顶点，各自带本三角形的法线：完全硬边着色，顶点数约为三倍，跨接缝不再平滑。`2` 恢复旧行为，即在顶点
  位置采样密度梯度——该值被量化到体素格点上（八阶噪声只有六个分量），这正是缓坡上出现条带的原因。
  `VoxelTerrain.NormalCheck` 用来度量二者差多少（见第 8 节）。
* transition 拼块会追加自己的三角形，并且只对这个追加区间做法线处理
  （`ApplyFaceNormals(Mesh, FirstIndexForNormals, FirstVertexForNormals)`），因此拼块与它所拼接的细区块
  在同一条边上使用同一套几何法线。
* `GenerateRegularPartial` 把扫描限制在一个单元范围（`CellMin`…`CellMax`）内，因此半径为 *r* 的编辑只
  重建该区块受影响的外壳，而不是全部 262 144 个单元。
* 每个区块都做 regular 单元；对 `LOD > 0` 且更细邻居已常驻的区块，六个 transition 拼块也会生成
  （`GenerateTransitionFace`，权重通过 `FineFaces` 取自细区块），这就是粗区块与细区块能在公共边上接上的
  原因。`VoxelTerrain.SelfTest` 逐边检查这个结果。

### 法线来源的实测影响

在发布示例世界上跑 `VoxelTerrain.NormalCheck`（LOD ≤ 2），每次都在 `VoxelTerrain.SelfTest` 报出
`RESULT WATERTIGHT` 之后度量全部常驻区块。两次运行常驻的区块集略有不同（网格化速度不同），所以真正
有意义的是比例而不是绝对数量：

| | `2` 密度梯度（旧） | `0` 面积加权面法线（默认） |
|---|---|---|
| 实测常驻集 | 488 / 459 / 605 个区块，7.81 M 顶点（在流送修复之前测得，因此只有比例可以引用） | 646 / 347 / 529 个区块，14.81 M 三角形，7.65 M 顶点 |
| 顶点法线与其自身面之间的平均夹角（LOD0 / LOD1 / LOD2） | 1.54 / 3.69 / 7.72 度 | 0.00 / 0.00 / 0.00 度 |
| 恰好等于自身面平均的顶点 | 0.45 % | 99.99 % |
| 法线完全不匹配几何的区块 | 636（全部） | 0 |
| 与自身几何相差 30° 以上的顶点 | 93 187 | 1 |
| 共面但两端法线差 ≥ 15° 的边对 | 1 029 768 / 15 444 345 = 6.67 % | 625 075 / 15 562 340 = 4.02 % |
| 分量被格点量化的法线 | 69 118 | 20 102 |
| 结论 | `NORMALS DO NOT MATCH GEOMETRY` | `NORMALS ARE GEOMETRY-TRUE` |

`0` 那一列就是发布的回归运行：在默认半径下用 `-ExecCmds="VoxelTerrain.AutoSelfTest 95 2 2 10 64,
VoxelTerrain.AutoNormalCheck 2 8, VoxelTerrain.AutoQuit 185"` —— 最后那条命令就是这次运行能被脚本化、
而不必从外面干掉的原因（Configuration_Reference_ch.md §8）——同一次运行还报了 `Volume overlap: none →
RESULT CLEAN`、在 LOD0 / LOD≤1 / LOD≤2 都是 `RESULT WATERTIGHT`，以及 `NormalCheck memory:
resident meshes=5324 verts=7651024 used 6.97 GiB physical, peak 11.53 GiB virtual`。
内存这一行是一次运行里唯一会变动的数字：同一构建、同一命令行重跑（2026-12-06，
`Saved/Logs/World_verify_64.log`）其他数字逐字相同，而读数本身是 7.00 GiB 物理 / 11.51 GiB 峰值虚拟。

然后故意用同样的方式测了 `1`（`ApplyFlatFaceNormals`），因为它正是那个看起来很便宜、其实不便宜的选项。
几何完全不变——三角形数相同、内部边数相同、`RESULT WATERTIGHT` 也相同——但每个三角形拿到属于自己的三个
顶点，因此在一个固定的 146 个 LOD0 区块集合上，同样的 1 440 332 个三角形从 741 184 个顶点变成 4 320 996 个
（每三角形 3.00 个，对比 0.51），进程从 2.76 GiB 物理 / 3.97 GiB 峰值虚拟变成 3.15 GiB / 4.54 GiB。在出厂
半径下，mode 1 的世界在一台 16 GiB 机器上到了 9.66 GiB 物理与 15.74 GiB 峰值虚拟，连 49 KiB 都分配不出来。
它的法线仍然是几何真的；变的是 `NormalCheck` 哪一列有意义。它的“存储法线步长”几列在那里按构造就是 0（没有任何
顶点被两个面共用，所以两个面不可能不一致），而这次检查同时会跑一份几何普查：按端点的位精确位置配对三角形边，
并按二面角分档（`NormalCheck LOD2: shared edges (keyed on position bits)=8 554 926  dihedral <5=4 805 151
  5-15=2 793 410  >=15=956 365  mean=7.13 deg`），对一种分面着色该读的就是这一列。把它当作一种着色选择保留，而不是默认值。

条带为什么会消失：梯度法线是“相隔一个体素的密度采样”的平均，它的分量会闪到少几个格点值上，并在表面
越过体素边界时跳变——于是一段完全平滑的坡被画成条纹，而且会有两端相差 ≥ 15° 的边对。面法线就是三角形
自己的平面，因此不可能与它们不一致（0.00 度）；被格点量化的法线也缩小到真正位于水平平面上的那约 2 万
个顶点，那里“面的平均”本来就是一个轴方向。

剩下的 4.02 % 不是法线错误，也没有任何法线来源能去掉它：在体素尺度下表面是一个楼梯，所以一个顶点周围的
三角形扇与它的邻居周围的扇形本来就不同，平均自然不同。`2` 的这类边比 `0` 多 1.5 倍，因为它的法线来自八阶
噪声场而不是局部平面。

关于旧数据：这项度量以前算的是 `Cross(P1 - P0, P2 - P0)`，方向指向实体内部，所以任何法线都被读成接近
180° 偏差——当时梯度法线报出 139.83 / 143.46 / 147.23 度，而表面看起来只是“有点平”。绕序修正为
`Cross(P2 - P0, P1 - P0)` 后，同一套网格读出的就是上表的数字。

---

## 5. 编辑（`ApplyEdit`）

1. 搜索范围：`Radius + 150 cm`（`Scale = VoxelSize · 1.5` 就是 SDF 的平滑带宽度）。
2. 访问所有与该盒子重叠的 LOD0 区块；在每个区块内部把体素范围夹到区块内部。
3. 每个体素：计算到笔刷中心的 `Dist` → SDF（添加时 `Dist - Radius`，挖除时 `Radius - Dist`）→
   权重 `clamp(SDF / 150, -1, 1) · 127`，再与已有权重合并（添加取 `min`，挖除取 `max`），因此编辑是
   累积而不是覆盖。
4. 距区块边界 2 个采样点以内的体素权重也会写入相邻区块的 **halo**，这就是编辑后区块边界仍然 watertight
   的原因。
5. 每个被改脏的区块（以及接收到 halo 写入的最多 26 个邻居）加入 `TouchedChunks`，版本号递增，并在
   **游戏线程上同步**用 `GenerateRegularPartial` 重新网格化；包围盒重算，渲染代理与碰撞
   `ProceduralMeshComponent` 分段在同一次调用里更新。

开销增长规律：体素工作量按 `O((Radius + 150)³)` 增长。按示例设置 `EditRadius = 150`，搜索半径是
300 cm，即每次编辑约 `7³ = 343` 个体素采样 —— 便宜到可以按住鼠标不放。600 cm 笔刷搜索 750 cm，
约 `17³ ≈ 4 900` 次采样，还要重网格化一个明显更大的外壳，所以不要从多个来源逐帧调用它。

### 一次编辑的实测代价

`VoxelTerrain.BenchEdit <radiusCm> <iterations> <delaySec>` 在一个已经流送好的世界上、观察目标旁边刻挖并
回填一个球形笔刷，`FTransvoxelMesher::GetPartialTimings()` 把时间拆成“密度过滤 + 重切单元”与“重新推导法线”。
16 次编辑（8 刻挖 + 8 回填）、半径 300 cm，两列用的是同样的位置和同样的常驻集：

| | `0` 面法线 | `1` 平面面法线 |
|---|---|---|
| 局部重网格化调用 / 清扫单元 | 30 / 59 520 | 30 / 59 520 |
| 保留的三角形 / 追加的三角形 | 328 646 / 15 312 | 328 646 / 15 312 |
| 编辑后的顶点数 | 179 450 | 995 000 |
| 过滤 + 重网格化清扫 | 18.9 ms | 32.6 ms |
| 重新推导法线 | 4.2 ms（占重网格化的 18.3 %） | 3.3 ms（9.2 %） |
| 整组编辑 | 62.2 ms（每次编辑 3.9 ms） | 185.4 ms（每次编辑 11.6 ms） |

最后两行要一起读，因为这样测的重点就在那里。`1` 重新着色的部分更*少*——`ApplyFlatFaceNormals` 只动清扫刚
追加的那些三角形，而 `ApplyFaceNormals(InOut, 0, 0)` 会重走笔刷碰到的每个区块的每个三角形，4.2 ms 就在那里。
但它每次编辑仍贵三倍，因为它必须保留的网格是三倍的顶点：清扫要拷贝那些它并不重建的三角形，而在拆分布局里
每个三角形拷贝三份顶点记录。在 mode 1 的世界上做一次编辑，代价相当于在一个表面细节多三倍的世界上做同样的
编辑——这也是为什么该关注的用例是 600 cm 笔刷（本例中它从约 150 万常驻三角形里保留了 328 646 个），而不是
示例里的 150 cm 笔刷。

---

## 6. 碰撞池

* `BeginPlay()` 预热 **256** 个 `UProceduralMeshComponent`：`RF_Transient`，附着到地形组件上，
  `SetHiddenInGame(true)`、`SetVisibility(false)`、`ECC_WorldStatic`、阻挡所有通道、不产生 overlap
  事件、`bUseAsyncCooking = true`、`bUseComplexAsSimpleCollision = true`，初始碰撞为 `NoCollision`。
* `ProcessCollisionQueue()`（0.33 秒 ticker）释放在 `CollisionRadius` 盒子之外的代理，并为盒子内的
  常驻区块创建代理，每个区块一次 `CreateMeshSection_LinearColor(0, …)`。
* 编辑绕过队列：`ApplyEdit` 立刻刷新受影响区块的碰撞分段，所以你不会从刚挖开的洞里掉下去。
* 池耗尽时 `AcquireCollisionComponent()` 返回 `nullptr` —— 该区块这一轮就没有碰撞（下一拍会重试）。
  256 个条目覆盖 `CollisionRadius` = (1,1,1)（27 个区块）还有非常大的余量。

complex-as-simple 碰撞意味着物理场景直接 cook 原始三角网格：有利于精确的挖掘手感，但比凸包更贵。
如果几米之外不需要碰撞，请调小 `CollisionRadius`。

---

## 7. 渲染

* 整个地形只有一个场景代理：没有逐区块的 actor/组件需要注册，没有 static mesh 资产，没有 HLOD。
* 每个区块一套：`FPositionVertexBuffer`、`FStaticMeshVertexBuffer`（1 组 UV，切线由法线生成）、
  `FColorVertexBuffer`、`FRawStaticIndexBuffer`（32 位）、`FLocalVertexFactory`。
* `GetDynamicMeshElements` 在每个可见视角下为每个区块输出一个 `FMeshBatch`；阴影 pass 用阴影剔除视锥
  做包围盒剔除，否则用 `View->ViewFrustum`。
* Relevance：dynamic + shadow + main pass + opaque；`bStaticRelevance = false`、
  `bCastStaticShadow = false`、`bCastDynamicShadow = true` —— 也就是说地形上**没有烘焙的静态光照**；
  请使用动态天空光照或支持它的灯类型。

---

## 8. 度量它（改参数之前先做这一步）

| 问题 | 工具 |
|---|---|
| 帧开销在生成、渲染还是碰撞？ | **Unreal Insights**（trace 游戏线程 + `Async` 线程），或 `stat unit` + `stat scenerendering` |
| 有多少区块常驻？ | `UVoxelTerrainComponent::ChunkMeshes.Num()` —— **仅 C++**：该 map 没有 `UPROPERTY`/`UFUNCTION`，因此没有对应的 Blueprint 节点。在 Blueprint 的 `StreamTick` 覆写里请自己维护一个计数器，或在 C++ 子类里加一个 `BlueprintCallable` 访问器。 |
| 每个区块多少几何量？ | `Mesh->Positions.Num() / Indices.Num()`；`FVoxelSceneProxy::GetMemoryFootprint()` |
| 存下来的法线是否与三角形一致？ | `VoxelTerrain.NormalCheck <maxLOD>`：顶点法线与其自身面的面积加权平均之间的平均夹角、“两个共面但法线差≥ 15°”的边占比，以及多少个顶点等于其自身面的平均（最后一项直接说明几何法线 pass 到底有没有跑）。在 `NormalSource 1` 下，共用顶点那几列按构造就是 0，所以该读的是几何普查：`shared edges (keyed on position bits)` 与它的二面角分档，它按位精确的端点位置配对三角形，因此对任何法线来源都适用 |
| 一次水密检查本身需要多少内存？ | 它自己的那行日志：`SelfTest watertight edge table: reserved … entries, … used, arrays … GiB, process commit …, physical working set … -> this pass stayed inside physical memory, against a model of 48.0 B/entry and a budget of … GiB`，以及记录两次检查之间流送成本的 `Terrain memory:` 护栏行 |
| 渲染线程开销 | 对地形的 draw call 用 `ProfileGPU` |
| Cook / 打包行为 | 打包一个含地形的关卡，检查 `LogVoxelTerrain` 关于噪声贴图格式的警告 |

如果帧预算紧张，建议的起手调整：`LOD0RadiusChunksXY` 8 → 6，
`CollisionRadius` (1,1,1) → (1,1,0) 或 (0,0,0)（纯视觉地形），减少 `Octaves`，
`CaveThreshold = 1.0` 完全关闭洞穴路径（它会去掉 3D 贴图查找）。

---

## 9. 扩展插件时需要知道的设计要点

* 区块 key 是 LOD0 整数坐标；`LOD` 是 key 的一部分，所以未来的 LOD 系统可以在同一区域同时保留多个
  分辨率，而且流送代码确实用了它：它会请求 LOD `0 … StreamingMaxLOD`（默认 2）。`VoxelLOD::MaxLOD` 是 3，
  即定义了一个层级但默认不流送。
* `VoxelConfig::PaddedStride`（±1 的 halo）既是跨边界编辑可行的原因，也是边界网格正确的原因；如果你
  自己写生成器，必须把 halo 也填上，而不只填 64³ 的内部。
* `ChunkVersions` 是判定“结果过期”的唯一依据。你添加的任何自定义异步路径都应照抄这个模式：派发时
  捕获版本，如果版本已经前进就丢弃结果。
* 两个池（碰撞池、HISM 池）都是 `UPROPERTY` 数组，因此在池中被持有的组件不会被 GC 回收。
