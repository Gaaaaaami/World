# 故障排查与已知限制（Troubleshooting and Limitations）

Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

> 本文是 `Troubleshooting_and_Limitations_en.md` 的中文版本，两文件内容一一对应。

本文件明确说明当前发布构建**做了什么**、**没做什么** —— 在围绕插件规划玩法之前请先读 **限制** 一节。

---

## 1. 故障排查

### “关卡里什么都没有”

| 原因 | 解决办法 |
|---|---|
| 世界里没有 pawn | 流送的锚点是 `GetFirstPlayerController() → GetPawnOrSpectator()`。请加一个 **PlayerStart** 和一个被控制的 pawn（Game Mode 需带默认 pawn）。 |
| `TerrainMaterial` 未设置 | 代理会退回 `UMaterial::GetDefaultMaterial(MD_Surface)`：几何体存在但看起来发平。请指定一个材质。 |
| 你试图把 `BP_VoxelTerrainComponent` 放进关卡 | 组件不是 Actor —— 既不能拖进关卡，也不会出现在 **Place Actors** 里。请放置 `BP_VoxelTerrain`（示例 Actor），或把 `BP_VoxelTerrainComponent` 加到你自己的某个 actor 上。 |
| 组件被加到了一个不会执行 `BeginPlay` 的 actor 上 | `StreamTick`、两个池以及噪声加载都在 `BeginPlay()` 里启动。组件必须位于一个运行中世界里已注册的 actor 上（不是蓝图预览里）。 |
| 日志里出现关于贴图的 `LogVoxelTerrain: Error/Warning` | 见下面“打包后噪声贴图效果不同”。 |
| 相机离你预期的原点区域太远 | 流送跟随 pawn；区块只存在于 `LOD0RadiusChunksXY/Z` 范围内。移动 pawn 或加大半径。 |

### “我挖的地方和地形对不上 / 编辑落在了错误的位置”

* 地形 Actor 必须保持在 **Location (0, 0, 0)、Rotation (0, 0, 0)、Scale (1, 1, 1)**。区块与体素坐标都是
  绝对世界坐标，但烘进顶点的世界空间坐标仍会被乘以组件的 `LocalToWorld`，而碰撞代理又继承了它
  （`SetupAttachment(this)`）。因此一旦挪动 `BP_VoxelTerrain`，几何体就会相对区块网格偏移，
  `ApplyEdit` 于是写进了错误的区块，`CalcBounds()` 也不再与画面上的地形一致。见
  `Getting_Started_ch.md` §4「位置：地形 Actor 必须放在世界原点」。
* 想挪可玩区域，请改 **PlayerStart / pawn 出生点** —— 区块坐标可以为负数，网格本来就覆盖任意出生点
  周围。

### “地形出现得很慢 / 传送之后还有空洞”

每个流送拍的派发受**在飞队列**限制：每一拍给出的是 `MaxConcurrentChunkRequests`（默认 64）还能容纳的量，
每级窗口另有一个随 pawn 速度变化的下限 12 / 24 / 40；而如果某个更细区块的粗父区块已经常驻，
它会被优先请求，因为只有这样才能释放那个父区块。一个粗区块会被留到它的接缝所需的更细邻区块常驻之后才派发，
所以外围那一圈比 pawn 周围的那块体积更晚出现，而不是同时出现。长距离传送后，最近的区块会先补上：出厂窗口下
3 200 个 LOD0 区块在首个流送拍之后 **15.2 秒** 全部常驻，整个 5 324 块集合在 **20.2 秒** 完成（8 物理核 /
16 逻辑核机器，290–335 区块/秒）。`StreamDiag` 会告诉你被哪一侧限制：每块的 `queue` 很大说明线程池已满
（限制在机器而不是插件），`queue` 接近零而区块零星出现则说明限制在半径、pawn 速度或内存护栏。
注意这一项是墙钟时间的修复，不是帧率的修复：`StreamDiag fps` 在旧固定每拍派发、全部常驻时读
122.5–123.0 fps，在本构建上读 123.0–125.1 fps。
`LOD0RadiusChunksXY/Z` 只调到需要的程度即可 —— LOD0 窗口会向外对齐到 `VoxelLOD::WindowAlign` 的整数倍（两个
区块；`VoxelTerrain.AlignPolicy 1` 对齐到 `2^StreamingMaxLOD`），因此很小的半径也要为这次对齐付出代价；当玩家停在区块边界附近来回抖动时，用 `UnloadDelay`（2…5 秒）
来抑制反复加载/卸载。`StreamDiag` 会显示窗口填到了什么程度，`SelfTest` 在没填满时会给出
`STREAMING NOT SETTLED`。以约 8 m/s 行进时实测（`VoxelTerrain.AutoMoveView 2400 1200 0 20 32 3`，每 3 秒
跳一步），窗口现在在首个流送拍之后 **15.2 秒**（LOD0）与 **20.3 秒**（LOD1/LOD2）就全部常驻——也就是
行进刚开始时就已填满——行进途中发出的检查会报 `Volume overlap: none → RESULT CLEAN`，并在 LOD0、LOD≤1、
LOD≤2 都是 `RESULT WATERTIGHT`。在改成基于队列的派发之前，同一个运行会让 3 200 格的 LOD0 窗口始终差
264 格，每项检查都带 `RESULT BROKEN (STREAMING NOT SETTLED)` 且 `overlaps=0`：那时是流送跑不过相机，
不是接缝缺陷。

**第二类“先空一段时间再创建”是拆除造成的，它只解决了一半。** 一个过渡 mask 变了的常驻区块（它旁边到达了一个
更细的邻居，或者某个邻居被卸载）原本会在替代品生成的整个期间被*移除*几何，因此它整个工作任务期间都是空的。
在视角每 5 秒走一个区块时实测，这个洞是每个区块 206–382 ms，任何时刻有 24–72 个区块处于其中
（`StreamDiag coverage gaps: … 70 chunk(s) had no geometry during a re-mesh (mean 222 ms, max 382 ms)`）。
`Replace Chunk Mesh In Place` 把这一列提掉了——但开了一个更坏的一列：同一个移动视角的运行里常驻集不再
watertight（LOD≤1 `cracks=7835`、LOD≤2 `cracks=15996`，集中在 40 个 LOD1 区块），而拆除路径三次都是
`RESULT WATERTIGHT`。因此它发布是关的，这些洞仍是两个毛病里较轻的那个。`VoxelTerrain.RemeshInPlace 1`
可以把它打开以便去看那道缝；缩小问题范围的量具在 Architecture_and_Performance_ch §2。

`StreamDiag coverage gaps` 就是区分这两种原因的那一行，它同时也把洞与“只是还没被细化”的区域分开：
`open now: 16 demanded cell(s) without geometry of their own, 4 of them still covered by a coarser resident
chunk` 意思是这 16 格里有 4 格仍靠一个更粗的区块画着地形，12 格是真的空着。流送这一侧无法变小的是工作
线程吞吐：出厂窗口下冷加载仍需约 5 秒填 LOD0/LOD1 环、约 10 秒填 LOD2 环，因为每个区块要花
`voxels 24–25 ms` 加 `regular mesh 4–5 ms`。

### “我会从刚挖开的地形里掉下去 / 完全没有碰撞”

* `bGenerateCollision` 必须为 `true`（默认如此）。
* 碰撞只存在于 pawn 周围 `CollisionRadius` 盒子（以区块为单位）之内；盒子之外的区块只有视觉、没有碰撞。
  加大 `CollisionRadius`（实际有用的上限约 (2,2,2)）。
* 池预热了 256 个组件；如果一个场景需要同时有更多的可碰撞区块，自己调用 `PrewarmCollisionPool(N)`
  （C++），或者减小 `CollisionRadius`。
* 碰撞按 **complex** 方式 cook（`bUseComplexAsSimpleCollision = true`），因此它精确贴合挖出的表面，
  但比凸体原语更贵。
* 编辑之后碰撞体是由每帧一次的碰撞 ticker 重建的，而不是在点击那一帧里，所以它可能比你看到的表面慢
  `碰到的区块数 / CollisionRebuildsPerTick` 帧（默认 3、300 cm 笔刷下是 2-3 帧）。如果你挖完马上站到那个
  地表面上，就调大 `CollisionRebuildsPerTick`（`VoxelTerrain.CollisionRebuildsPerTick 16`）；
  `VoxelTerrain.EditStats` 会报编辑调用里有多少是碰撞、ticker 接走了多少。一个区块如果在重建之前流送出去
  或离开了 `CollisionRadius` 盒子，会在它回来时重建。

### “相机往下走（或走到地下）时帧数下降，但左右走不会”

这是绘制量，不是流送，而且它在日志里可测（数字表见架构篇 §7）：

* 看每条 `StreamDiag fps` 的结尾：`resident N chunks, M with geometry, X.XX M triangles`。地下同样的窗口会
  携带更多几何（出厂地图上实测：地表 1 522 个有网格的区块、14.1 M 三角形，-470 m 处 1 994-2 051 个、
  17.3-18.0 M），帧数跟着它走（地表静置 124-126 fps，地下静置 104-110 fps，下降中恰好装着很少几何的窗口
  164-170 fps）。
* 确认它在 GPU：CSV profiler 里 `GPUTime` 与 `Exclusive/RenderThread/EventWait` 上升而 `GameThreadTime` 不升，
  同时 `RHI/PrimitivesDrawn` / `RHI/DrawCalls` 一起上升。
* 有效的：减少相机附近 LOD0 的常驻三角形，这也是发布的默认值现在是 `LOD0RadiusChunksXY 4` 、
  `LOD0RadiusChunksZ 1` 的原因。用 `VoxelTerrain.AutoStreamRadius` 在同一个会话里测（两个窗口配置、
  同一个进程、同一个相机、在地表行走）：`4 1 2` = 常驻 2 004 区块、808 有几何、7.34 M 三角形、145-147 fps；
  `8 2 2` = 常驻 5 324 区块、1 752 有几何、15.84 M 三角形、120-121 fps。常驻区块一半、三角形一半，
  换来 +21% 帧率。两次独立 `-game` 运行的绝对帧数不可比（架构篇 §8 有焦点说明），只有这种同一会话内的
  对比可比。那两个数字是在窗口对齐规则改变之前记录的；在 `VoxelTerrain.AlignPolicy 1` 下它们仍然成立，
  在出厂规则下同样的窗口更小（架构篇 §7 两套都有，也包括地下那一半：-1 600 m 处 `8 2 2` 在旧规则下是
  常驻 5 324 区块 / 14.81 M 三角形 / 123.5-124.0 fps，在新规则下是 4 225 常驻 / 13.48 M 三角形 /
  124.6-125.8 fps；那里 `4 1 2` 是 1 850 常驻 / 10.73 M 三角形 / 124.6-125.8 fps）。
  当前构建上的出厂窗口实测：地表左右行走 1 850 常驻 / 751 有几何 / 6.81 M 三角形，**154.2-154.5 fps**；-1 600 m
  静止 124.6-125.1 fps（`audit_surface.log`、`audit_deep2.log`、`margin_822.log`；架构篇 §7）。把壳削到 1
  （`VoxelTerrain.AutoStreamRadius 4 1 1 2`）实测地表 1 110 / 440 / 3.90 M，**164.3 fps**，-1 600 m 静止
  1 181 / 554 / 4.90 M，**148.9-149.9 fps**，而且它现在也是水密的——但 `StreamDiag` 的窗口行说明这不是免费的：
  它最粗的窗口宽 8 块 LOD2（2 048 m），而 `4 1 2` 流送 10 块（2 560 m）、`8 2 2` 流送 12 块（3 072 m）。壳 1 靠少
  流送世界买到帧，这是一个正当的旋钮而不是白赚的收益（架构篇 §7 有完整对比，包括 `maxLod 3`：1 517 常驻、地下
  131 fps，能到达 4 096 m）。
* 实测无效的：`r.HZBOcclusion 1`（124.5-124.7 fps，且 `DrawCall/BeginOcclusionTests` 始终是 0.00）、
  `r.AmbientOcclusion.Compute 0`（125.1-125.2 fps），以及靠抬高 `LODShellChunks` 保住视距（`4 1 4` 实测
  33.46 M 常驻三角形、101 fps，比默认更差）。拆掉深度预通道也没有用：用 `-cvarsini=` 传一个
  `ConsoleVariables.ini`、在 `[Startup]` 段里写 `r.EarlyZPass 0`（渲染器 cvar 不能用 `-ExecCmds` 设置），
  静止时量到 124.9-125.0 fps，`DrawCall/Prepass` 仍然每帧 424 次提交；再叠加 `r.Nanite 0
  r.VirtualTextures 0` 量到 124.3 fps——`ShouldForceFullDepthPass` 只要 Nanite 开着就强制完整深度通道。
  地形被画了两遍的那个深度预通道是由工程的渲染器设置强制的
  （这里 Lumen 与 Nanite 都开着），不是地形造成的。架构篇 §7 有数字。

### “窗口里什么都没渲染”，但它每帧在画几百万个 basic

区块网格只是实心/空气的边界。把相机放进地下，它周围的每一个面都背对它，于是全被背面剔除：窗口看起来就是
“没有地形”，而渲染器仍在提交周围的区块（实测那种状态下每帧 8.5 M primitives、900 次 draw call）。在这张
发布的地图上，一个把视角目标往下传送 25 × 20 m 的 `-game` 运行停在 Z = -470 m，而 Z = 0 以下的每一步都是
`SOLID rock … weight -127`——以前这里所有“往下走并度量”的运行都在这个状态里，那它们打开的窗口看起来是空的
就不奇怪了。注意上面引用的那些地下帧数是“埋在实心里的相机”的绘制量数字，不是玩家会有的视角。

* `VoxelTerrain.ProbeAt [x y z]` 一行就回答：实心还是空气、体素权重、以及这一列的地表离这个位置多远。
  `VoxelTerrain.AutoMoveView` 现在每次移动后都打印同一句话。
* `VoxelTerrain.AutoMoveView` 现在会在把视角目标埋进去之前停下来（`keepInAir`，默认 1）并打印为什么停。
  故意要往下穿地就在最后两个参数传 `… <sweep> 0`。
* 玩家挖下去得到的是一个空洞。要度量玩家真的会有的那个地下视角，先挖一个坑（`VoxelTerrain.BenchEdit`），
  再把相机移进去。

### “点击地形没有任何反应”

* 必须存在一个 `AVoxelInteractionActor`（或者你自己调用 `ApplyEdit`）。
* 射线只会编辑**被命中 actor** 上的 `UVoxelTerrainComponent`。如果碰撞是关闭的，射线什么都命中不到 →
  不会编辑。如果先命中了别的东西（一面墙、挡住 `ECC_Visibility` 的大型 trigger volume），检查的就是
  那个 actor。
* 编辑点会被推到命中点前方 `max(EditRadius·0.5, 50)` cm 处；如果你自己调用 `ApplyEdit` 并且点恰好在
  表面上，请把它往里推一点，否则 SDF 平滑带可能只产生非常浅的变化。

### “打包后噪声贴图效果不同”

在打包构建中插件读取的是 **已 cook 的** mip 0，它必须是 CPU 可读的：

1. 把贴图的 **Compression Settings** 设为 `TC_Grayscale` 或 `TC_UNORM`（BC 压缩格式会被跳过，并打印
   `LogVoxelTerrain` 警告）。
2. **噪声层**保持**方形**（2D）或**立方**（体积），每条边**至少 4** —— 更小的层会被静默跳过。
   生态贴图只要求方形（没有 4 像素的下限）。
3. sRGB 开或关都可以；当资产被标记为 sRGB 时插件会做线性化，因此编辑器与打包结果一致。

### “打包后材质丢失 / 变粉”

地形由自定义场景代理渲染，因此材质是通过 `GetUsedMaterials()`（已实现）以及 `BeginPlay` 中的
`EnsureIsComplete()` 被引用的。如果你在运行时替换 `TerrainMaterial`，请调用 `ReregisterComponent()`
以创建新的代理。请把材质保留在插件内容里（或另一个会被 cook 的资产里），让 Cooker 能看到它。

### “复制插件之后编译报错”

* 插件文件夹必须命名为 `VoxelTerrain`（模块名和 `VOXELTERRAIN_API` 都由它派生）。
* C++ 工程：把 `"VoxelTerrain"` 加入 `PublicDependencyModuleNames`，然后重新生成工程文件。
* 如果找不到 `Source/ThirdParty/Transvoxel/Transvoxel.h`，`VoxelTerrain.Build.cs` 必须保留

  ```csharp
  PrivateIncludePaths.Add(Path.Combine(ModuleDirectory, "..", "ThirdParty", "Transvoxel"));
  ```

---

### “平滑的坡上有明暗条纹”

* `VoxelTerrain.NormalSource` 必须是 `0`（面积加权面法线，默认值）。`2` 选择旧的密度梯度法线，它本来
  就会被量化到体素格点值上、把平滑的坡刷成条带 —— 这个选项只为对比而保留。
* 改这个值只影响改完之后**新网格化**的区块。已经常驻的网格请执行 `VoxelTerrain.RebuildChunks` 丢弃重建。
* 用度量而不是猜：`VoxelTerrain.NormalCheck 2` 会打印存储的顶点法线与其自身三角形之间的平均夹角、
  有多少顶点等于自身的面平均（这就是几何法线 pass 确实执行过的证明），以及“共面但两端法线差 ≥ 15°”的
  边占比。正确的构建应该读出 `mean=0.00 deg` 和 `RESULT NORMALS ARE GEOMETRY-TRUE`。
* 这类共面边在任何构建里都会剩下几个百分点：在体素尺度下表面是楼梯，相邻顶点周围的三角形扇本来就
  不同。如果地形必须看起来完全平滑，那是“用更粗的网格或平滑材质”的理由，而不是“换一个法线来源”的理由。

---

### “过渡带与规则表面相接的地方有一道硬边”

* 那道硬边有两个成因，其中只有一个与着色有关。`VoxelTerrain.SeamCheck 2` 把两者分开：它普查每一个被常驻网格用不止一次的位置，分成*区块内*（一个区块的规则边层与它自己的过渡 slab，同一个位置被写了两次）与*跳区块*（同 LOD 的邻居，或粗 slab 遇到更细的区块），并在共用的边上把两个面的二面角折角与法线跳变并排打印。
* 当区块内那一行读到 `bitwise-identical=0` 且最大跳超过 15°，那就是几何连续而着色不连续。`VoxelTerrain.NormalSource 3` 会把它焊接：同一次运行之后读作 `intra-chunk regular<->slab shared verts=7214 bitwise-identical=7214 mean=0.0000 deg max=0.0000 deg`（`Saved/Logs/gate_final.log`），watertight 边计数不变，代价是网格化时间 +10.9 %、已静止帧率 −0.41 %。模式 3 只影响切换**之后**才网格化的区块，因此 `VoxelTerrain.RebuildChunks` 是修复的一部分，要等的行是 `RebuildChunks: every resident chunk is now meshed under normal source 3`——细体素源还在飞的时候粗区块会保留自己的网格，而 `SeamCheck` 会把还迁移了一半的常驻集标成 `MIXED`，而不是报出一堆看起来像网格器结论的数字。
* 模式 3 不改变什么，以及为什么这不是缺陷：在 LOD 交界处，法线跳变与几何折角是同一个读数——LOD2 上 slab 对更细区块，跳变 25.86° 对着折角 24.10°，7 598 条共用边里 4 498 条折了 ≥ 15°。那是真实的折叠，成因是用 4 倍大的格子表示同一个表面；任何法线都不能在不移动顶点的前提下去掉一个折叠，而 watertight 契约禁止移动顶点（见 §2.9）。剩下的纯着色部分是 `attribution` 行 `flat geometry with normals >= 15 deg apart`：LOD0 / LOD1 / LOD2 上 30 / 362 / 1 053 条，共 112 057 条跳区块边。

---

### “停止会话时编辑器崩溃，堆栈停在 `GenerateChunk` 里的工作线程”

* 症状：访问冲突，读取地址 `0xFFFFFFFFFFFFFFFF`，堆栈停在 `UVoxelGenerator::GenerateChunk` ←
  `UVoxelTerrainComponent::SpawnChunkAsyncTask` 的 lambda ← `TAsyncQueuedWork<void>::DoThreadedWork`，而日志里已经
  有 `BeginTearingDown for /Game/Map/UEDPIE_0_…`、`UWorld::CleanupWorld … bSessionEnded=true` 与音频线程退出行。
  崩溃不在地形里：是一个区块工作线程活得比它正在为其生成的那个对象更久。
* 原因：区块生成是用 `Async(EAsyncExecution::ThreadPool, …)` 派发的，没有任务句柄，所以没有任何东西等它结束。
  worker 在**开始**时校验自己的 `TWeakObjectPtr<UVoxelGenerator>`，然后在 `GenerateChunk` 里待上几十毫秒。停止一个
  PIE 会话会先走 `UWorld::BeginTearingDown`，然后 `CleanupWorld`（`bSessionEnded=true`），然后一次垃圾回收——
  那会在 worker 还在那个调用里的时候把它（生成器，以及这个组件）释放掉。旁边还有第二个竞态：
  `LoadNoiseTextureData()` 在每个组件实例的每次 `BeginPlay` 里都会替换进程全局的
  `UVoxelGenerator::GlobalNoiseLayers` / `GlobalNoiseLayers3D`，于是一个 PIE 实例启动或停止时，会换掉另一个实例的
  worker 正在采样的那些数组——而 `TexFbm2D` / `TexFbm3D` 以前是通过静态变量的*引用*去遍历它们的。
* 修复（两半都要）。（1）`VoxelGenerator.cpp`：采样函数不再碰静态变量。`TexFbm2D` 与 `TexFbm3D` 读的是
  **每线程一份的快照**（`VoxelNoiseTables::Get()`），而替换这些表的唯一入口是 `VoxelNoiseTables::Publish(New2D,
  New3D)`：它在锁里一次性交换两半，并给一个版本号加一，快照就是靠比对这个版本号决定要不要刷新。快照负责让某个
  采样正在遍历的数组活着；每次采样都拷贝一份也能解决问题，但那样每次调用要多两次引用计数操作，而 `TexFbm3D` 在
  洞穴能到达的地方是每个体素调两次。（2）`VoxelTerrainComponent.h/.cpp`：
  `WorkerTasksInFlight`（一个 `TSharedPtr<std::atomic<int32>>`，在每个 worker 函数体最前面声明的 `FWorkerTaskGuard`
  持有它）统计正在 `GenerateChunk` 或植被烘焙里的任务数，`WaitForWorkerTasks()` 阻塞游戏线程直到它回到 0。它从
  `FWorldDelegates::OnWorldBeginTearDown` 调用——这是最早的拆卸信号，由 `UWorld::BeginTearingDown` 广播，在
  `CleanupWorld` 之前、更在那次垃圾回收之前——并且从 `EndPlay` 再调用一次，在碰撞池被销毁之前。等待有上限
  （默认 15 秒），如果 worker 因别的原因卡住，它会报 `WaitForWorkerTasks: N worker task(s) still running after … s`
  而不是挂死。
* 怎么看到它生效：每次拆卸都会打印一行，通常情况是 0 个在飞。一个在 `VoxelTerrain.AutoStreamRadius 8 2 2` 跳变之后
  一秒退出的会话（也就是队列满载的时候）会在 `BeginTearingDown for /Game/Map/DIM-2` 与 `UWorld::CleanupWorld …
  bSessionEnded=true` 之间打印 `StreamDiag teardown: 12 chunk worker task(s) were in flight when DIM-2 began tearing
  down; waited 0.11 s for them (2155 resident chunks left)`，然后正常退出（`Saved/Logs/audit_heavyquit3.log`）。
  空闲时的拆卸会打印 `0 chunk worker task(s) were in flight … waited 0.00 s`（`Saved/Logs/audit_822.log`）——这正是
  这行日志在崩溃报告里有用的原因：它不存在才说明屏障没有跑，而不是“没有东西需要等”。
* worker 在什么都没生成之前就放弃时，会上报而不是留下自己的派发记录：`ForgetRequestedChunk` 在游戏线程上清掉那条
  `RequestedChunks`（级别 `Verbose`）。没有它的话，一个生成器在半途中消失的区块再也不会被重新请求——只有当相机回到
  那个地方时才会出现的洞——而且那条记录会一直吃掉 `MaxConcurrentChunkRequests` 的一个名额，于是这个会话剩下的时间里
  每个窗口都被限流。
* 改了 `UVoxelTerrainComponent`（新增成员）之后，**DebugGame** 目标必须在编辑器关闭的情况下重新构建：Live Coding
  会拒绝（`Unable to build while Live Coding is active`），而且它本来也没法给一个已经在运行编辑器里实例化好的
  对象加上成员。

---

## 2. 已知限制（截至发布的 UE 5.8 构建，描述准确）

### 2.1 LOD —— 流送与 transition 拼接已经实现

* `FChunkKey` 里含 `LOD`。`UVoxelGenerator::GenerateChunk` 把采样步长和区块世界偏移都按 `2^LOD` 缩放，
  而一个区块始终是 `VoxelConfig::ChunkSize`（64）个粗单元宽 —— 因此一个 LOD2 区块每轴覆盖 LOD0 区块的 4 倍体积。
* `StreamTick` 请求 LOD `0 … StreamingMaxLOD`（默认 2），每个 LOD 一个窗口。每个窗口由
  `VoxelLOD::AlignWindowForCoverage` 向外扩大到 `VoxelLOD::CoverageAlignment(LOD, …)` 的整数倍——最外一级
  以外每级两个区块，用的是有效 MaxLOD，也就是内存门控削减之后的值——`VoxelLOD::AlignWindowForCoverage`；
  已经被更细窗口完全覆盖的区块会跳过（`StreamDiag` 日志里的 `covered-by-finer`）。
  `VoxelTerrain.AlignPolicy [0|1] [delaySec]` 在这套规则与旧的 `2^(MaxLOD-LOD)` 舍入之间切换。
* transition 单元**确实会生成**：对于有更细常驻邻居的 `LOD > 0` 区块，`FTransvoxelMesher::GenerateTransitionFace`
  会在它的每个面上执行（`TransitionMaskFor`），并且该区块的边界单元会从细区块取得角权重（`FineFaces`）。
  在负责设置掩码的细邻居常驻之前，粗区块根本不会被网格化（`BuildChunkMeshJob` 返回 false，下一拍重试）。
* `VoxelTerrain.SelfTest [maxLod] [detail] [quantum]` 逐边检查结果（公共边两侧的三角形数一致、区块边界上的顶点位置在
  `SelfTestQuantumPerVoxel` 内一致、绕序一致）。在 -1 600 m 静止的 `8 2 2` 回归量到 LOD0 / LOD1 / LOD2 常驻
  439 / 404 / 529 个非空区块，LOD≤2 共 20 200 921 条内部边、`RESULT WATERTIGHT`，并且
  `Volume overlap: none → RESULT CLEAN`（`World_next64_newalign.log`）。在 `VoxelTerrain.AlignPolicy 1` 下同一个预设是
  646 / 347 / 529 个区块、9 201 020 / 13 555 247 / 22 199 875 条边（`World_next64_oldalign.log`），
  也就是这个项目早先会话引用的那套数字。
* crossing 算在哪里，本身就是水密契约的一部分。`VoxelLOD::LatticeCrossPoint` 一步完成密度穿越的求解与缩放
  （它取代了原来的 `VoxelLOD::CrossingT` + `VoxelLOD::LatticeLerp`），两条网格化路径送给它的端点都已经抬进
  共享的 LOD0 格点空间（`VoxelLOD::L0OriginVector` + `L0Global`，见 `C++_API_Reference_ch.md` §8）：区块原点是在插值*之前*进去的，结果只向 float 舍入一次，
  而且是在它的最终量级上。以前每条路径按区块局部坐标插值，然后由流送任务在后面加上一个 float 区块偏移 ——
  那是第二次舍入。在出厂的 1/64 体素容差下什么都没变（前后都是 9 201 020 / 13 555 247 / 22 199 875 条内部边，
  都是 `RESULT WATERTIGHT`），这正是残留看不出来的原因；严格的 1/1024 体素探针在 LOD≤1 报了 `cracks=4`
  （1 个问题区块）、在 LOD≤2 报了 `cracks=48`（9 个问题区块），位置在 (74 100, −51 200, −18 000) 附近：
  区块 (11,−8,−3) LOD0 把一条接缝边的 crossing 存成 (74 104.3516, −51 200.0000, −18 000.0000)，而区块
  (5,−5,−2) LOD1 把同一个 crossing 存成 (74 104.3438, …) —— 相差 0.0078 cm，在那个量级上就是一个 float ulp，
  足够落到 0.0488 cm 量化格线的两侧。那是容差伪像，不是拓扑缺陷，但它让严格级别变得不可用。改用共享格点
  空间后，同一个世界在严格探针下于 LOD0 / LOD≤1 / LOD≤2 都是 `RESULT WATERTIGHT`（9 201 072 / 13 555 326 /
  22 199 935 条内部边），于是 `quantum 1024` 现在是一个回归级别，而不是一个已知失败项。容差下面的残留也
  一并消失了：crossing 参数以前是从两个端点权重解出来再套用 `PA + t·(PB − PA)`，所以同一条边从另一端走过来时
  算的是 `-WB/(WA-WB)` 而不是 `-WA/(WB-WA)`，两者差大约一个 ulp 的 `t` —— 约 1e-6 cm，出厂容差永远看不见它。
  `VoxelLOD::LatticeCrossPoint` 直接把 crossing 点写成与方向无关的加权平均 `(WB·PA − WA·PB) / (WB − WA)`，
  在 `(PA, WA) ↔ (PB, WB)` 交换下是反对称的，因此从两端算出来经 round-to-nearest 后逐位相同；权重为 0 时
  原样返回那个端点（正好落在格点上的 crossing 若漂了一个 ulp 就会变成裂缝），权重相等时返回对称中点。这才让
  更严的探针有了意义，而 `SelfTestQuantumPerVoxel = -1` 要的就是本检查能表达的最严探针：在被测量的区域上，
  32 位边键能装下多少步就取多少步，并把结果与那些坐标上的 float32 间距一起打印出来（`1/419430 体素`
  = 每 0.000238 cm 一个键，而 float32 间距至多 0.009155 cm，所以相差一个比特的两个存储位置会落到不同的键上）。
  在这个探针下，一次已稳定的运行于 LOD0 / LOD≤1 / LOD≤2 都是 `RESULT WATERTIGHT`，内部边为
  9 201 072 / 13 555 326 / 22 199 935（`Saved/Logs/World_x_m0_bit.log`）—— 与 1/1024 探针给出的数字完全一致，
  这就是要点：键能允许的最严探针与严格探针结论一致，且 `NormalSource 0` 与 `NormalSource 1` 都如此
  （`Saved/Logs/World_x_m1_bit.log`），也就是说已经没有可供掩盖的舍入残留。
* 检查自己的 skin 过滤器有一个是量纲错误，读 `skipped boundary edges` 时值得知道：把区域角点附近一圈当作
  “采样区域的切割边界”而不是裂缝的那条带，宽度以前写的是 `Quantum * 2` —— 在每体素 1024 步下那是几百 cm，
  宽到会把 LOD 皮层吞进去，而那恰恰是粗/细接缝所在的位置。现在它是两个量化步（`2.0 / Quantum`）。
* 以前不可靠的那个接缝 bug 已修复。窗口过去只在自己单位下对齐到 2，因此一个奇数边界会把一个 LOD1 / LOD2
  区块剖成两半：半覆盖的粗区块并不算“被覆盖”，于是它继续常驻并网格化它的更细子区块也覆盖的那个表面。
  处于这种状态的运行（常驻 5 379 个区块）报了 `fully redundant=169, partially overlapped=201`、370 个被更细
  区块重复的粗区块，以及 `cracks=22 911  overlaps=41 664 → RESULT BROKEN`（LOD≤2）—— 而同一时 `NormalCheck`
  仍报法线正确，因为问题从来不在法线上。窗口对齐后，同一个世界在出厂半径（8 / 2）和奇数测试半径（5 / 1）
  下都是既无重叠也无裂缝。
* 仍然存在的度量陷阱：在窗口还在填充时做检查，报的裂缝是常驻集里的空洞。`SelfTest` 现在会区分两者 ——
  每条 `SelfTest LOD…` 都带 `unfilled window cells`，而当被要求的区块既不常驻、也未请求、也没被更细窗口覆盖时，
  结论变成 `RESULT BROKEN (STREAMING NOT SETTLED)`。在 LOD0 窗口只填到 2 232 / 3 200 时每 ~6 秒强制一次检查，
  裂缝最多到 10 132 且 `overlaps=0`，并带该标签；同一个世界一旦稳定就是 0。
  相机还在移动时同一条规则也适用，而移动中的世界值得查，因为那时区块的网格化顺序与静止时不同。
  把检查排在行走结束之后，两个容差都是绿的：`VoxelTerrain.AutoMoveView 1200 600 0 12 34 4` 配 175 秒的
  检查，得到 `Volume overlap: none → RESULT CLEAN` 与 9 248 332 / 14 111 903 / 22 535 858 条内部边（1/64，
  `Saved/Logs/World_verify_walk64.log`）；`AutoMoveView 2400 1200 0 12 22 3` 配 95 秒的检查，同样是 CLEAN，
  并在严格的 1/1024 探针下得到 9 924 224 / 14 999 526 / 23 286 230 条内部边
  （`Saved/Logs/World_verify_move_1024.log`）——走过一段之后常驻的是另一批区块，所以这些数字与静止时不同，
  但同一次运行的两轮 SelfTest 仍然逐位一致。反过来，在移动还在进行中做检查，会得到
  `fully redundant=0, partially overlapped=0, stuck under finer window=108 → RESULT OVERLAP` 与
  `cracks=3 344 / 6 802 → RESULT BROKEN (STREAMING NOT SETTLED)`，而 LOD0 本身仍是 `RESULT WATERTIGHT`：
  靠卸载松弛活着的区块，加一个正在更新中的常驻集。修复前同一段行走的归档运行形状完全相同
  （108 / 5 230 / 9 078），所以那个结论说的是流送状态，不是接缝缺陷。把 `AutoSelfTest` 排在最后一个
  `AutoMoveView` 步之后、再留一点稳定时间。
* 对齐的代价：最细一级的窗口每轴最多增长 `VoxelLOD::WindowAlign - 1` = 1 个区块；旧规则（`AlignPolicy 1`）在同一个
  `8 2 2` 运行里把 LOD0 窗口从 1 944 个 cell 变成 3 200 个，这就是它要多花将近一倍 LOD0 区块数的地方。`VoxelTerrain.StreamRadius
  <xy> [z] [shell] [maxLod]` 可以在运行时改变半径，奇数组偶校验就是用它验证的。
* `LODShellChunks 1` 与 `StreamingMaxLOD 3` 不再坏掉了；两者过去都坏在两个 LOD 窗口结束于同一平面的地方，而修的是
  一条窗口规则。这段历史值得留着，因为症状一直在误导人。第一个故障是停滞：-1 600 m 处 `4 1 1 2` 要求的 224 个
  LOD2 格里缺 9 个（mode 0）或 141 个里缺 15 个（mode 1），`requested=0`，常驻数在移动停止 50 秒后仍然冻结，
  `AutoSelfTest` 读成 `RESULT BROKEN (STREAMING NOT SETTLED)`，裂缝 2 310 / 811 条。把那个等待改成覆盖 aware
  （在 `BuildChunkMeshJob` 里加 `&& !VoxelLOD::IsCoveredByFiner(Fine[i], CachedWindows)`）确实消除了停滞——窗口全部
  填满（224/224，`requested=0`，162.3-162.8 fps）——而它一直藏着的东西这才露出来：`cracks=1983`，落在五个 `mask=0`
  的 LOD2 区块上，全都在 LOD0 窗口结束的那个平面。那条线底下叠着两个缺陷：`AlignWindowForCoverage` 只舍入下界、
  由一个对齐过的*尺寸*推出上界，那是平移窗口而不是撑大窗口；而单靠对齐本身无法保证一个层级界面存在，因为覆盖由
  *更细*的窗口决定。`VoxelLOD::EnsureNestingMargin`（`VoxelLODUtil.h` 第 8 条）现在会把每一级较粗的窗口增长到它与
  下一级窗口的覆盖范围之间、在所有六个方向上都留下至少一个属于它自己的整块；`MinNestingMarginChunks`（默认 1）设定
  它，控制台命令 `VoxelTerrain.NestingMargin <n>` 在运行时改它，每条 `StreamDiag LOD<n>` 行报告算出的值
  （`nesting-margin=N`，为 0 时有警告）。修好之后，-1 600 m 那个 `4 1 1 2` 行走是 `RESULT CLEAN` 且 LOD0 / LOD≤1 /
  LOD≤2 三处 `RESULT WATERTIGHT`（内部边 1 684 902 / 3 869 620 / 7 707 591，跳过边界边 6 666 / 7 558 / 13 323），
  常驻 1 181、有几何 554、4.90 M 三角形、148.9-149.9 fps、0 个 churn、physical 3.22 GiB / commit 4.09 GiB（峰值
  4.49），闸门开启停在 cut level 0；地表同一个窗口同样水密（1 110 常驻、3.90 M 三角形、164.3 fps），而在带余量规则
  之前的构建上那里是 1 040 常驻、1 396 条裂缝。`maxLod 3` 在两个高度都通过（`margin_lod3_deep.log` 常驻 1 517、
  四级全部水密、131.1-131.5 fps、峰值 commit 5.59 GiB；`margin_lod3_surface.log` 常驻 1 110、6.02 M 三角形、
  143.2-144.2 fps、峰值 commit 4.76 GiB）。带这条规则 `8 2 2` 逐字不变——壳 2 本来就报 `nesting-margin=2`——所以
  之前出厂的一切行为都没变。壳 1 真正改变的是视距：见上面那段实测与架构篇 §7。
* 只靠“一格卸载松弛”留下的区块过去会被永久保留，而两个移动相机的故障都源于此。视角移动后，留在松弛里的那一行 LOD0 区块会继续网格化它已常驻的 LOD1 父区块覆盖的地面（`fully redundant=0,
  partially overlapped=68`）；而在最外一层流送 LOD 上，一个没有粗父区块交接体积的松弛环每一拍都活下来，
  把常驻集的外壳推到所有窗口之外，于是流送区域边缘的开边被计为 `cracks=1 311`。两者都已消除：松弛不能比
  常驻父区块活得更久（LOD0 也一样），而仅靠松弛维持的常驻现在会随 `UnloadDelay` 过期。修好后的同一次运行
  （`VoxelTerrain.AutoMoveView 2400 1200 0 12 22 3`，在最后一次移动 20 秒后才做检查）：三个 LOD 都是
  `resident outside its window=0`、`unfilled window cells=0`、`pending-unload resident=0`，无重叠，
  三层全是 `RESULT WATERTIGHT`。
* `VoxelTerrain.NormalSource 1`（平面面法线）是量出来的，不是猜的，而且它不是出厂默认（默认是 `0`）。
  几何完全相同 —— 三角形数相同、`RESULT WATERTIGHT` 相同、内部边数相同 —— 但每个三角形拿到属于自己的
  三个顶点。在一个 146 个 LOD0 区块的集合上，同样的 1 440 332 个三角形从 741 184 个顶点变成 4 320 996 个
  （每三角形 3.00 个顶点，对比共享布局的 0.51），进程从 2.76 GiB 物理 / 3.97 GiB 峰值虚拟变成 3.15 GiB /
  4.54 GiB。在出厂半径下，mode 1 的世界在一台 16 GiB 机器上到了 9.66 GiB 物理与 15.74 GiB 峰值虚拟，
  然后死在一次 49 KiB 的分配上，`页面文件太小`。编辑因此慢三倍（§5：每次编辑 11.6 ms 对比 3.9 ms），
  因为清扫要拷贝三倍的顶点数据。`NormalCheck` 现在在那里也能读出东西了，只是读法不同：它的“存储法线步长”
  一列按构造就是 0（没有任何顶点被两个面共用，所以两个面不可能不一致），因此它打的是
  `0 / 15 563 653 (0.00 %)` 而不是以前那个没有意义的 `0 / 0`。对模式 1真正适用的度量是按位共用边普查：
  它按顶点的 *位置位模式*而不是顶点索引来配对三角形，因此仍然看得见接缝（`NormalCheck LOD2: shared edges
  (keyed on position bits)=8 554 926  dihedral <5=4 805 151  5-15=2 793 410  >=15=956 365  mean=7.13 deg`）。
* 水密检查自己的边表是一次检查里内存最重的部分，现在它既经预算、经预留、也会自我度量。边键是相对区域
  原点的 32 位坐标而不是 64 位绝对坐标（围绕 `Region.Min` 的 `Quantize` / `UnQuantize`），当区域展开宽度装不进
  32 位键时量子会被收窄（或者当 `quantum -1` 要求最严探针时由区域推导出来），边数由三角形数推算
  （`internal edges ≈ 1.5 × 三角形`）并在上面再加 25 % 的预留，因为真正提交数组内存的是 `Reserve()`。预算是
  `commit 余量 − 安全边际`，其中边际为 `max(256 MiB, MemoryGuardReserveMB)`，于是一次检查不能悄悄拿走流送护栏
  留下的那块内存；装不下时，检查会收窄到更低的 LOD 并说明它的结论覆盖了哪几层、哪几层没覆盖。填完之后它
  会报告这张表真正花了多少：`SelfTest watertight edge table: reserved 27 764 932 entries, 22 199 935 used,
  arrays 1.10 GiB, process commit +1.11 GiB (42.8 B per entry reserved, 53.6 B per entry used), physical
  working set +1.10 GiB -> this pass stayed inside physical memory, against a model of 48.0 B/entry and a
  budget of 3.04 GiB`。实测的含开销成本是每个已用条目 53-56 B，而模型是 48 B/条目，即模型偏乐观 10-15 %，
  预留的那 25 % 刚好覆盖这个偏差。有了这个预算，mode 1 在出厂半径下现在能拿到完整的 LOD≤2 结论
  （22 199 935 条内部边、`RESULT WATERTIGHT`、`Saved/Logs/World_x_m1_bit.log`）；以前收窄到 LOD≤1 是预算少留了，
  不是机器的硬限制。
* 检查里那条“会换页”的警告在相信它之前值得先弄明白：它把边表与*空闲物理*内存相比，而允许这次通过的预算是
  *空闲 commit* 内存减去边际，并且在这台机器上，每一次量测里 commit 都是更紧的那一个（`system headroom
  commit 2.77 GiB, physical 3.03 GiB`，`Saved/Logs/World_x_m1_bit.log`），所以任何预算允许的表也装得进空闲内存，
  那条警告触发不了。它在页面文件比空闲内存大得多的机器上是可到达的（commit 余量比物理余量多出边际以上）；
  在这台机器上可观察到的是填完之后的那行度量，它说的是这次有没有待在物理内存里，而这一轮所有运行都是待在里面的。
  历史上的失败模式是 commit 耗尽（`页面文件太小`），不是换页。流送本身另有一套治理 —— 见
  `Configuration_Reference_ch.md` §6（`bStreamingMemoryGuard`、`MemoryGuardReserveMB`、`MaxResidentChunks`、
  `VoxelTerrain.MemoryGuard / MemoryReserve / MemoryStats` 以及每拍的 `Terrain memory:` 那行）。
* 流送全部四级 LOD（`VoxelLOD::MaxLOD` 是 3，`StreamingMaxLOD = 3`，例如
  `VoxelTerrain.StreamRadius 4 2 2 3`）**当前的窗口与 transition 规则并不支持**。窗口只有在
  `StreamingMaxLOD = 2` 及以下才保持同心；四级时 LOD0 窗口长到壳厚的两倍，并在 Z 上向下偏移四个区块
  （`zChunks=2` 时是 `[-8..8)x[-8..8)x[-8..0)` 而不是 `[-4..4)`），于是部分 LOD0 区块的邻居是粗两级的
  区块，而一块 Transvoxel transition 板无法表达这种关系。在半径 4 / 2 实测：流送完全稳定（`requested=0`、
  `unfilled window cells=0`、`resident outside its window=0`、`Volume overlap: none`）且 LOD0 与 LOD≤1 仍然
  `RESULT WATERTIGHT`，但 LOD≤2 报 `cracks=5 770`、LOD≤3 报 `cracks=5 774`，开边集中在区块
  `(-3, 0, -1)` LOD2 的 `x = -51200` 面，以及被偏移窗口底部那些 `mask=0` 的 LOD0 区块上。它的代价也很直接：
  半径 4 时常驻 4 300 个区块，对比 `StreamingMaxLOD=2` 的 2 694 个；半径 8 时常驻集到 7 286 个区块，95 秒时
  LOD0 窗口仍未填满（`resident=3 978 / 4 608`，`requested=698`），而 LOD≤1 的边表要 858 MiB，机器已经给不出。
  在窗口构建器能让每一级都围绕锚点保持同心、并且覆盖规则拒绝两级跳邻居之前，请保持 `StreamingMaxLOD = 2`。

### 2.2 植被 —— 已实现但未启用

`OnChunkGenerated` 中的 `DispatchVegetationTask(Key, Mesh)` 调用被**注释掉了**，所以即使设置了
`BiomeTexture` 和 `VegetationConfigs` 也不会生成任何植物。支撑代码（生态贴图 CPU 读取、确定性散布、
预热 256 个组件的 HISM 对象池）都已存在并且可编译。

想自己试（不支持/实验性，改一行，需要 C++ 重新编译）：

```cpp
// VoxelTerrainComponent.cpp, OnChunkGenerated():
DispatchVegetationTask(Key, Mesh);   // was: // DispatchVegetationTask(Key, Mesh);
```

之后你还必须补上游戏线程侧的消费者，把返回的 `FVegetationInstanceData` 列表变成
`AcquireHISM(...)` + `AddInstance(...)` 调用；获取/归还的辅助函数已经存在。请把它当作开发预览，
不要当作已发布特性。

坡度过滤今天看到的东西是可以量出来的（`VoxelTerrain.NormalSource 0`，出厂半径、已静止），由
`NormalCheck … slope census` 这一行统计存储法线中会被 `Normals[i].Z <= 0.5f` 剔除的比例：LOD0 为
3 159 748 个顶点中的 867 600 个（27.46 %），其中 691 429 个在 0.25 以下、538 438 个朝侧面或朝下。
这些数字描述的是过滤的输入，不是发布构建的任何行为：`CalculateVegetationForChunk` 里有这个判定，但它的
调用点就是被注释掉的 `DispatchVegetationTask`，所以什么都没被过滤，也什么都没生成。

### 2.3 静态光照

`FVoxelSceneProxy` 设置 `bStaticRelevance = false` 和 `bCastStaticShadow = false`；地形不能使用烘焙
lightmap。请使用 SkyLight + DirectionalLight（动态），Lightmass 只用于关卡中其他静态物体。

### 2.4 平台

`VoxelTerrain.uplugin` 声明 `SupportedTargetPlatforms: ["Win64"]`，并且每个模块都有
`PlatformAllowList: ["Win64"]`；发布二进制是 Win64。代码中没有平台专有代码，但其他平台既未测试也
未发布，移植到其他平台需要你自己编译并验证（属于不受官方支持的做法）。

### 2.5 无导航更新，编辑不保存/加载

* 挖过的地形**不会**更新 `ANavMesh` / Detour 导航；AI 寻路不受编辑影响。
* 编辑只存在于内存中的体素缓存。卸载一个区块会丢弃它的编辑，重启关卡会从种子重新生成地形。
  持久化的体素存储尚未实现。

### 2.6 编辑路径是单线程的

`ApplyEdit` 在游戏线程上写体素、重新网格化受影响的区块并更新渲染代理；这些区块的碰撞分段随后由每帧一拍的
碰撞 ticker 重建，每帧 `CollisionRebuildsPerTick` 个（两种做法的实测代价见架构篇 §5）。大量同时发生的大编辑
（例如一轮 600 cm 笔刷的霰弹）仍会造成帧尖峰：同步的部分是重网格化，而碰撞 cook 无论 `CollisionRebuildsPerTick`
写多少，每帧上限都是 2 ms。请把每帧的编辑量控制得较小，或分摊到多帧。

因此一次编辑和一个正在工作线程上网格化的粗区块会碰到同一个 `FVoxelChunkData`：`ApplyEdit` 就地写体素值，而
`BuildChunkMeshJob` 会把常驻的细区块作为来源交给 worker。这是一个无害的竞态，不是崩溃，而且它没有被修是因为
便宜修不存在：`FVoxelChunkData` 一次性分配 `VoxelConfig::PaddedStride`³ 个采样且从不重新大小（`FVoxel` 就是一个
权重），所以 worker 正在读的那个数组不可能在它脚下移动或被释放——最多是一个 transition 面上的一个边界体素在半写
状态下被读到，而那次编辑已经改了那个区块的 `ChunkVersions`，于是网格下一拍就会重建。在网格化里加锁或加原子拷贝
是为了一个常见情况之外的东西给每个区块付钱。

### 2.7 Blueprint 支持 —— 已暴露，但尚未完成

当前可用的 Blueprint 接口是：示例 `BP_VoxelTerrain` Actor、`BlueprintReadWrite` 的调参属性、
`BlueprintCallable` 的 `ApplyEdit` 节点、`BlueprintNativeEvent` 的 `StreamTick` 覆写、可以对
`UVoxelTerrainComponent` / `UVoxelGenerator` / `AVoxelInteractionActor` 建 Blueprint 子类，以及生成器的
`Settings`。

仍然是仅 C++（已计划、尚未提供 Blueprint 节点）：覆写自定义生成器的密度 / 噪声采样函数、读取区块各
map 和 `LocalBounds`、碰撞池 API、以及运行时替换噪声 / 生态贴图。换句话说：核心 API 对 Blueprint
友好，更深层的控制需要 C++。完整表格见 `Blueprint_Reference_ch.md` §1。

### 2.8 重建的 scene proxy 不会把已经常驻的区块重新上传

`CreateSceneProxy()` 返回一个空的 `FVoxelSceneProxy`：它不会把 `ChunkMeshes` 重放到新 proxy 里。如果渲染 proxy
真的被重建——在 Details 面板里换了 `TerrainMaterial`、组件先反注册再注册、或者一个 level-streaming 单元被重新
加载——地形就什么都不画，直到那些区块被重新网格化，而它们的 CPU mesh 与体素缓存白白常驻着。今天插件和示例关卡
里没有任何东西会触发重建（没有 `MarkRenderStateDirty`、`RecreateSceneProxy` 或可见性开关被调用在这个组件上），
所以这是一个潜在缺口而不是可复现的 bug；列出它是因为“地形不见了但内存统计仍说 1 850 个常驻区块带几何体”就是它
的样子。

重新上传属于 `FVoxelSceneProxy::CreateRenderThreadResources` —— 渲染线程上 `GetScene()` 有效的那个点，也是
`AddChunk_RenderThread` 读 feature level 的地方——而不是 `CreateSceneProxy`，后者在游戏线程上跑、在 proxy 进入场景
之前，而且需要先把常驻 mesh 拷到 proxy 里。

### 2.9 区块边界两侧的法线各自只平均了自己那一侧

`VoxelTerrain.NormalSource 3` 焊接的是**一个区块网格内部**的重复位置，也就是那一部分没有几何成因的群体（一个区块的规则边层对着它自己的过渡 slab）。它不焊接区块边界，而且无法在不高成本、不担风险的前提下做到，有两个原因，它们是这个网格器的属性而不是未完成的活：

* 在 **LOD 交界**处，法线跳变等于几何折角（LOD2 slab 对更细区块：跳变 25.86°、二面角 24.10°、7 598 条边里 4 498 条折了 ≥ 15°）。粗的一侧用 4 倍大的格子表示这个表面；让它的着色与细的一侧一致，意味着移动或重新切分顶点，而 watertight 契约禁止（`Positions` 与 `Indices` 是回归锁定的）。
* 在**同 LOD 边界**处，两侧在一个确实平坦的地方相遇，却仍然不一致，因为每个区块只平均它自己的三角形：共用边界顶点周围的那一圈面被两个区块分到各自一半，谁也看不到对方的那一半。这个群体很小——`flat geometry with normals >= 15 deg apart`：LOD0 / LOD1 / LOD2 上 30 / 362 / 1 053 条，共 112 057 条跳区块边——而且那里的平均跳变（4.85° / 6.10° / 9.14°）主体就是体素楼梯，它在任何构建里都会剩下。

要关掉它需要一条单一归属规则：对一个落在 LOD 交界或区块边界上的位置，由一侧从**两边**的入射三角形算出法线，另一侧采用同一个数字。这个规则的两种实现都是网格化开销上的决定而不是着色选项——要么在一个并不拥有那些格子的区块里生成一层只投票不建几何的邻居边界壳，要么把一个区块邻居的接缝法线交给它，而后者需要一个次序保证（从“用上一个设置网格化的邻居”读到的值是一轮之前的，两边又会不一致）以及一份共享缓存，而流送设计故意没有这种东西。`SeamCheck` 就是为了让这个决定可以被度量而写的：它把可修的那部分群体与几何成因的那部分分开报，而在一个实现了其中任何一种变体的构建上，它不用改动就能重跑。

---

## 3. 日志类别

* `LogVoxelTerrain` —— 模块日志类别（`VoxelTerrain.h` 中的 `DECLARE_LOG_CATEGORY_EXTERN`），用于
  噪声/生态贴图问题（Warning/Error）以及模块自检信息。
  在控制台用 `Log VoxelTerrain` 过滤，或在 `DefaultLog.ini` 里写 `LogVoxelTerrain`。
* 区块生成失败是刻意静默的（组件已销毁或版本过期的在途任务会被丢弃）；如果你怀疑有区块缺失，
  打印 `ChunkMeshes.Num()` 和 `RequestedChunks.Num()` —— 注意这两者是 C++ 成员，**只能从 C++**（例如在
  C++ 子类的 `StreamTick` 里）打印，Blueprint 里没有对应节点。
* 每次世界拆卸都会打印一行 `StreamDiag teardown: N chunk worker task(s) were in flight when <world> began tearing
  down; waited X s for them (M resident chunks left)`，包括正常的 `0 … 0.00 s` 情况——这行日志证明了什么、以及它
  缺失意味着什么，见 §1。
* 有两份报告是 `Verbose` 级别，默认过滤器下看不到：`ForgetRequestedChunk: chunk (x, y, z) LOD n - its generation
  task gave up before producing a result` 和 `OnChunkGenerated: dropped the result for chunk …, it is no longer
  requested`。当某个窗口填得慢或者留着一个洞时，提高过滤器（`Log VoxelTerrain Verbose`）。
