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
线程。0.33 秒 ticker 驱动碰撞池维护；`ApplyEdit()` 走同步路径（写体素 + halo → 局部重网格化 →
推送渲染代理 → 把受影响区块标记为碰撞待重建），碰撞分段的 cook 由每帧一次的
`ProcessDirtyCollisionRebuilds()` 完成（见 §5、§6）。

**没有逐帧的组件 Tick**：`PrimaryComponentTick.bCanEverTick = false`。流送与碰撞维护都挂在
`FTSTicker::GetCoreTicker()` 的句柄上，并在 `EndPlay()` 中移除。

---

## 2. 流送（`StreamTick_Implementation`）

1. **锚点**：`World->GetFirstPlayerController()` → `GetPawnOrSpectator()` → `GetActorLocation()`。
   没有 pawn 就没有流送（这就是没有 PlayerStart 的空关卡什么都不会出现的原因）。
2. **LOD 窗口**：`VoxelLOD::BuildLODWindows` 按 `LOD0RadiusChunksXY`、`LOD0RadiusChunksZ`、
   `LODShellChunks` 为每一级建立一个半开区间窗口；窗口先平移到 pawn 在该级的区块，再由
   `VoxelLOD::AlignWindowForCoverage` 向外扩大到 `VoxelLOD::CoverageAlignment(LOD, …)` 的整数倍——最外一级
   以外每级两个区块，这是现在出厂的规则；§7 给出这套规则、实测数字以及 `VoxelTerrain.AlignPolicy`。这个对齐不是
   装饰：覆盖判定以 LOD0 单位进行，若窗口边界落在某个更粗区块内部，该粗区块就会和它自己的更细子区块
   重复覆盖同一体积。修复前 `VoxelTerrain.OverlapCheck` 统计到 169 个完全冗余、201 个部分重叠的区块，
   `SelfTest` 把这些接缝报成裂缝；窗口对齐后每个粗区块要么被完全覆盖、要么完全在外，LOD0 窗口每轴最多
   只增长 `VoxelLOD::WindowAlign - 1` = 1 个区块（旧的规则作为 `AlignPolicy 1` 保留，它最多增长
   `2^StreamingMaxLOD - 1` 个区块）。
3. **候选**：逐级扫描窗口内既不常驻也未请求、且未被更细窗口完全覆盖的区块。若某个更细区块的粗父区块
   已经常驻，它会被优先请求，因为只有它能释放那个父区块。
4. **预算**：请求的门是**在飞队列**，不是每拍计数。每个窗口能拿到 `MaxConcurrentChunkRequests`（默认
   **64**）还能容纳的量（减去已经在飞的区块，并为还在排队的更粗窗口留出预留）。每个窗口同时有一个随
   pawn 速度缩放的**下限**——**12**，超过 2000 cm/s（`SpeedSq > 4 000 000`）时 **24**，超过 3162 cm/s
   （`SpeedSq > 10 000 000`）时 **40**，粗壳的下限不低于 8——所以粗壳不会被 LOD0 饿死。下限是保证，不是
   上限：冷加载会把整个队列问满，而线程池饱和时会把队列余量压回零，于是派发速率恰好等于池能完成的速率。
   某个粗区块所需的更细邻区块已被窗口要求但尚未常驻时，这一拍完全不派发它，下一拍重试：在一块还不存在的
   几何旁边网格化粗面，得到的接缝只会在邻区块到达时被丢弃并重建。内存护栏停止请求时，任何一级都不派发——
   停止是绝对的，下限也不例外。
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

由此带来的结果：冷加载受线程池限制，而不是受每拍计数限制。在测量时作为默认值的那套窗口（`8/2`，shell 2，流送 MaxLOD 2 →
3200 个 LOD0 + 1168 个 LOD1 + 956 个 LOD2 = 5324 个区块，在旧的窗口舍入规则下记录；出厂舍入在同样半径上量到
1 944 + 1 325 + 956 = 4 225）上，一台 8 物理核 / 16 逻辑核的机器测得：LOD0
在首个流送拍之后 **15.2 秒** 全部常驻，整组在 **20.3 秒** 完成，290–335 区块/秒，每块约 20-22 ms 体素采样
加 ~4 ms 网格。在同一构建族、同一地图、同一相机下只把派发退回固定每拍预算做 A/B：LOD0 **45.5 秒**、
LOD1 **50.6 秒**、LOD2 **60.7 秒**、78–132 区块/秒，而且每次报表都读到“in flight 0”而此刻还缺一千多个区块——线程池是被
派发饿死的，不是被机器填满的。两种方式的峰值 commit 完全相同（6.92 GiB），所以更快的预热并不额外消耗内存。

更快的预热**不能**换来帧率。`StreamDiag fps`（用引擎自己的游戏线程帧计数器 `GFrameCounter` 除以同一个报表
窗口）在固定预算构建上、5324 块全部常驻时读 **122.5–123.0 fps**，在本构建上读 **123.0–125.1 fps**：
常驻后的帧率相同，因为常驻后的渲染内容相同。加载期间在相同常驻块数下本构建反而略低（3200 块时 147.9 对
约 153，旧策略 3019 块时 155.3 / 3552 块时 150.7 插值），因为它刻意把约 7 个物理核填满而不是约 3 个——省下的是处于这种状态的 25 秒墙钟时间，不是帧。
游戏线程从来就不是成本所在：`streaming scan+dispatch 1.03 ms` 每 0.16 秒一拍，在 120 fps 下约每帧 0.17 ms，
`chunk accept` 是 0.01 ms/块，`collision queue` 是 0.01 ms/次。
`StreamDiag`（每 5 秒一组）打印每级窗口、对齐值以及 cell /
covered-by-finer / resident 计数，每级一条 `window fully resident (N chunks) T s after the first streaming
tick`，各阶段的工作线程耗时，以及 fps 与该窗口完成区块数那一行——重叠检查报警或预热看起来太慢时先看这些行。如果 pawn 在区块边界来回移动时出现区块闪烁，
请加大 `UnloadDelay`。

`StreamDiag coverage gaps` 那一行量的是本节讲的东西：窗口要求覆盖的一片区域里，有多长时间什么也没画出来，
并按原因分开。

```
StreamDiag coverage gaps: 170 chunk(s) demanded before they existed (mean 266 ms, max 5 602 ms)
  | 70 chunk(s) had no geometry during a re-mesh (mean 222 ms, max 382 ms)
  | 0 chunk(s) re-meshed with the old mesh kept
  | open now: 16 demanded cell(s) without geometry of their own, 4 of them still covered by a
    coarser resident chunk, oldest 0.49 s
```

第一列是一个从未存在过的区块的生成延迟（工作线程加队列的成本，插件无法把它压得比工作本身更小）。
第二列是流送能控制的那部分：一个本来有几何的区块，在它的替代品生成期间失去了几何。第四列把世界里的洞
与一块只是等着被细化的区域分开——一个仍被更粗的常驻区块覆盖的窗口格是画得出地形来的。

### 重网格的洞，以及为什么修它的开关发布是关

重网格一个区块是一次拆除。`RequeueChunk` 会先释放 CPU 网格、体素缓存、过渡 mask、碰撞代理和渲染线程
上的区块，然后才派发替代品。在那个工作任务期间，这个区块从屏幕上消失了，而流送对此无能为力：这个区块是
被需要的，它刚刚还常驻，而它现在是空的。在视角每 5 秒走一个区块的运行里
（`VoxelTerrain.AutoMoveView 3200 0 0 20 14 5`，`Saved/Logs/watertight_inplace0.log`），每个移动窗口都会拆除
24–72 个过渡 mask 刚变过的粗区块，量具报出 `24 chunk(s) had no geometry during a re-mesh
(mean 206 ms, max 248 ms)` 与 `70 chunk(s) … (mean 222 ms, max 382 ms)`——每个区块四分之一秒的洞，每个窗口
几十个，这正是玩家看到的“区块先空一段时间、然后才被创建出来”。

`bReplaceChunkMeshInPlace`（`VoxelTerrain.RemeshInPlace [0|1]`）是直觉上的答案，而且它确实把这一列提掉了：
`RemeshResidentChunkInPlace` 派发替代任务、把 key 记进 `RemeshingChunks`，结果落地时 `OnChunkGenerated` 一次性
交换网格、渲染条目与碰撞记账。同一个移动运行于是报 `0 chunk(s) had no geometry during a re-mesh`，而
`24`、`27`、`45 chunk(s) re-meshed with the old mesh kept` 说明工作照旧在发生。

**它发布是关的，因为在同一个场景里它把 watertight 弄坏了。** `NormalSource 3` 加 12 次移动
（`Saved/Logs/diag_gate_mode1.log`，`VoxelTerrain.RemeshInPlace 1, VoxelTerrain.AutoMoveView 3200 0 0 20 12 5 0 1,
VoxelTerrain.AutoSelfTest 95 1 2 10 64`）：LOD≤1 `cracks=7835 overlaps=15`，LOD≤2 `cracks=15996 overlaps=34`，
集中在 40 个区块——其中 33 个问题边超过 100 条，全是 `mask=0`、`mask=1` 或 `mask=2` 的 LOD1 区块——而完全相同的
运行里 `VoxelTerrain.RemeshInPlace 0` 在 LOD0、LOD≤1、LOD≤2 都是 `RESULT WATERTIGHT`
（`Saved/Logs/diag_gate_mode0.log`）。

三个新量具说明它**不是**什么，这才是这个发现的有用部分：

* **不是过渡 mask 过期。** `SelfTest mask agreement` 把每个常驻粗网格存的 mask 与它邻居现在要求的值相比：
  失败那次运行里是 `1590 coarse resident meshes all match their neighbours' mask`。没有任何区块在等一次
  mask 扫描忘记安排的重新 mesh。
* **不是体素数据过期。** 每一次被接受的 in-place 重网格都会把新生成的格子与它替换掉的那份相比：那个运行
  500 多次 in-place 重网格里，覆盖行读的是 `0 of them changed the lattice a coarser chunk is meshed against`
  ——生成是逐位可复现的，所以被重网格区块上方的粗过渡带读的不是变了样的采样。
* **不是流送未静止。** 检查报的是 `requested=0`、`unfilled window cells=0`、`pending-unload resident=0`、
  `resident outside its window=0`，而之前的 `StreamDiag churn` 窗口里是 `0 coarse chunk(s) re-meshed by a mask change`。

剩下的就是那个令人不舒服的结论：保留旧网格时，某个粗区块最终会对看一个它并未对着 mesh 的细邻居，而 mask 和
体素数据都看不见这件事。拆除路径从结构上避免了它——接缝已过期的那个区块在被修好之前不在屏幕上。所以出厂
默认是拆除路径，watertight 门禁就是强制这一点的机制：

| | `RemeshInPlace 0`（出厂） | `RemeshInPlace 1` |
|---|---|---|
| 重网格期间的洞 | 每 5 秒窗口 24–72 个区块，每个 206–382 ms | 0 |
| 视角移动时的 watertight | `RESULT WATERTIGHT` ×3 | `cracks=7835`（LOD≤1）、`cracks=15996`（LOD≤2） |
| 体积重叠 | `RESULT CLEAN` | `RESULT CLEAN` |

接下去的人应该从这三个量具开始，而不是从裂缝列表开始：开出来的那道缝，在现有记账里被描述成正确的，所以下一个
问题是“一份被保留的网格记得什么，而 mask 与格子记不住”。

拆除路径也修不了第一列。填满一个还什么都没有的窗口是工作线程吐量问题：出厂窗口下冷加载每个区块需要
`voxels 24–25 ms` 加 `regular mesh 4–5 ms`，所以 1 850 个区块在 LOD0/LOD1 需要约 5 秒、在 LOD2 约 10 秒
（`window fully resident` 为 5.1 / 5.1 / 10.1 秒），量具峰值是 250–260 个窗口格完全没有自己的几何。
要让这一步更快意味着让 `UVoxelGenerator::GenerateChunk` 更便宜，而不是重排流送。

有一种重排被试过并实测过，发布状态也是关：`bCoarseCoverFirst`（`VoxelTerrain.CoarseCoverFirst`）让粗区块立刻
生成并 mesh，在它更细的邻居还不存在的那些面上不带过渡带，而不是等待它本该用来建带的那个邻居。冷加载下
（`Saved/Logs/coverfirst_0.log` / `coverfirst_1.log`）同时为空的窗口格峰值从 252 降到 174，但预热一点也没有
变快——`window fully resident` 仍是 5.1 / 5.1 / 10.1 秒，因为工作量只是搬进了队列（LOD2 的 `queue` 从每块
66.7 ms 升到 104.4 ms）——同时 198 个粗区块被迫重网格，而等待本来避免了这些，LOD2 窗口的 `regular mesh`
从 700 次区块 mesh 升到 713+117。两种设置下 watertight 与体积重叠都仍然干净。粗先因此是一种覆盖偏好而不是
速度收益：它用被丢掉的一次 meshing 换取远区域更早被覆盖。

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

### 焊接面法线（`3`）：一个区块自己关不上的那道缝

`0` 把使用某个顶点的三角形加起来取平均。而在一个区块网格内部，边界上的位置被用了两次：规则边层写了一次，这个区块自己的过渡 slab 又写了一次——两者是位级完全相同的浮点数，这也正是 `VoxelTerrain.SelfTest` 能过的原因——然后两边各自平均两个不同的三角形扇。过渡带跨处的几何是连续的，着色不是，这就是那道带上出现的硬边。`VoxelTerrain.NormalSource 3`（`ApplyFaceNormalsWelded`）保留 `0` 的全部选票——同一个累加 helper、同一个面积权重、同一个顶点周围全是退化三角形时的 `(0,0,1)` 兜底——然后把这个位置的每一个槽都改成它们所有选票之和。

什么算“同一个位置”：三个浮点数的位模式（`FVertexPosKey`，`Source/VoxelTerrain/Public/VoxelVertexKey.h`，网格器、`SeamCheck` 与 `NormalCheck` 共用，三者对同一件事用同一把尺）。两个槽焊接当且仅当它们的位置每一位都相等。差一个 ulp 的位置**故意不焊**：那是一条裂缝，而 watertight 度量的就是这些位；一条暗中把它们合并的着色规则会把一个几何 bug 藏在平滑的光照下面。`VoxelTerrain.NormalWeld` 选的是分组的方式（哈希，还是排序后扫描连续段）；两者都按顶点索引递增的顺序累加，因为浮点加法不满足结合律，结果不能取决于跑了哪一个方法。

这个 pass 每区块只跑一次，在最后一块过渡 slab 已经追入同一个顶点池之后；`GenerateRegularPartial` 则在存活的缓冲区上跑（一次编辑删掉了三角形，生成 pass 存下的法线那时已经作废）。它不逐面跑：逐面生成时就地着色本来就是造成分歧的原因。因此在模式 3 下 `GenerateRegular` 故意不管法线，不去算一份即将被全区块 pass 替换掉的值。

在同一进程里两个设置交替、常驻区块集相同的情况下实测（`8 2 2` 半径，`-ExecCmds="VoxelTerrain.AutoRebuildChunks 60 0 0, … 130 3 0, … 200 0 0, … 270 3 0, … 340 0 0, … 410 3 0, VoxelTerrain.AutoSelfTest 470 1 2 10 64, VoxelTerrain.AutoSeamCheck 2 8, VoxelTerrain.AutoQuit 520"`，`Saved/Logs/gate_final.log`）：

| | `0` 面法线（默认） | `3` 焊接面法线 |
|---|---|---|
| 区块内共用位置（LOD1 + LOD2） | 6 060，其中位级完全相同 **0** 个，跳变均值 29.24°，最大 129.15° | 7 214，其中 **7 214** 个完全相同，均值 0.0000°，最大 0.0000° |
| watertight 内部边数，LOD0 / LOD≤1 / LOD≤2 | 2 158 256 / 5 069 949 / 10 656 151 | 2 158 256 / 5 069 949 / 10 656 151（`Saved/Logs/seam_src3_hash.log`，同一套已静止的常驻集） |
| 网格化开销 | 5.038 ms/区块（规则 + 过渡 + uv） | 5.587 ms/区块，**+10.90 %** |
| 帧率，已静止的窗口 | 144.8 fps | 144.2 fps，**−0.41 %** |
| 地形内存 | CPU 网格 0.45 GiB，地形合计 1.00 GiB | CPU 网格 0.45 GiB，地形合计 1.00 GiB |
| 跨区块共用顶点 | 均值 9.02°，15.88 % ≥ 15° | 均值 9.18°，16.18 % ≥ 15°——没有变化，而这句是对几何说的 |

几何不变量是这项练习的重点：模式 3 不动顶点数、索引数、也不动一个区块的内部边计数，只改 `Normals`，而 watertight 普查出来的数字与之前一模一样。焊接用的草稿是每网格化线程一份的 `static thread_local`（一张位置→和的表，容量按该线程网格过的最大区块长，几兆字节），因此区块之间不共享任何状态，流送路径仍然是线程安全的。

为什么跨区块那一列不动，以及为什么这才是诚实的结果：`SeamCheck` 会把共用边上两个面的二面角与法线跳变并排报出，而在 LOD 交界处两者几乎完全跟踪彼此——LOD2 上 slab 对更细区块，二面角均值 24.10° 对着法线跳变均值 25.86°，7 598 条边里 4 498 条折了 ≥ 15°。那是表面上真实的折叠，原因是把同一个表面用 4 倍大的格子表示了一次；法线不能在不移动顶点的前提下去掉一个折叠，而 watertight 的契约禁止移动顶点。焊接*理论上*还能去掉的那部分在 `attribution` 列的 `flat geometry with normals >= 15 deg apart` 里：LOD0 上 30 条、LOD1 上 362 条、LOD2 上 1 053 条，共 112 057 条跨区块边——两个同 LOD 区块各自只把共用边界顶点周围圆环里自己那一侧的三角形平均了。要关掉它需要一个单一归属规则（一侧从*两边*的入射三角形算出接缝顶点法线，另一侧采用同一个数字），而那就意味着在一个并不拥有那个邻居的区块里生成一层只投票不建几何的邻居边界壳——这本身就是一个网格化开销上的决定，不在本构建里。模式 3 修的是那个本来就没有几何成因的不连续：区块内部的、它的规则壳与它自己的过渡 slab 之间的那一处，也就是上报的过渡带硬边所在的位置。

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

### 编辑的另一半开销原本是物理 cook

上面的表测的是*网格*。一次点击在帧层面的代价原本更大，因为 `ApplyEdit` 还会在点击那一帧里重 cook 每个
受影响区块的碰撞 `ProceduralMeshComponent` 分段，用的是 `bUseComplexAsSimpleCollision` 代理上的
`UpdateMeshSection_LinearColor` —— 它是重建刚体状态，而不是原地更新。四个区块就足够：

| 16 次编辑（8 刻挖 + 8 回填）、半径 300 cm，同样的位置、同样的常驻集 | 碰撞在 `ApplyEdit` 内 cook | 碰撞由每帧 ticker cook |
|---|---|---|
| 整组编辑（wall clock） | 53.4 ms（每次编辑 3.3 ms） | **20.6 ms（每次编辑 1.3 ms）** |
| 其中的网格部分 | 18.7 ms | 14.8 ms |
| CSV profiler 里该组最差的帧 | 75.1 ms 帧、70.1 ms 游戏线程 | 35.1 ms 帧、35.7 ms 游戏线程 |
| 碰撞实测 | 每组约 31 ms | 每组 2.7 ms，分摊到 2 帧（每区块 0.7 ms） |

旋钮是 `VoxelTerrain.CollisionRebuildsPerTick [1-64]`（组件属性 `CollisionRebuildsPerTick`，默认 3）：编辑
只把碰到的区块标脏，`ProcessDirtyCollisionRebuilds()`（自己的 core ticker，每帧一拍）每帧最多重 cook 那么
多个，从离观察 pawn 最近的开始，直到脏集合为空。一个区块在 cook 之前被编辑两次就只 cook 一次，用的是最终
网格。区块在 cook 之前流送出去或离开碰撞半径，就直接从脏集合里去掉，`ProcessCollisionQueue()` 会在它回来
时用当前网格重建它。区块碰撞就是 0 号分段、每区块一个分段，所以“重 cook 这个区块的碰撞”就是完整的工作单位。

代价说清楚：碰撞现在会落后体素数据最多 `碰到的区块数 / CollisionRebuildsPerTick` 帧（在 (1,1,1) 碰撞半径、
300 cm 笔刷下是 2-3 帧）。如果编辑之后马上会站到刚挖出来的地面上，就调大这个数；`64` 就是原来的行为，
全部在点击那一帧里 cook。`VoxelTerrain.EditStats` 两半都报：`EditDiag split (us total)` 是编辑调用自己花的
时间，下面那一行报点击帧花了多少、ticker 接走了多少（`VoxelTerrain.BenchEdit <r> <n> <delay> 1` 是同一个基准
但分摊到帧上而不是一组同步打完，那就是按住鼠标不放时的编辑频率）。

**尚未解决：** cook 移出点击帧之后，16 次编辑的一组在 CSV profiler 里仍有一个约 30-35 ms 的游戏线程帧
（上面 35.1 / 32.1 ms 两行，`RenderThreadTime` 都很小）。它不是碰撞，也不是重网格化（14.8 ms 分摊在 30 次
区块重切里），也不是粗 LOD 作废（1.4 ms，作废 0 个区块）。它出现在编辑前后的那些帧里，也就是编辑让流送
接下来做的事，是下一个要插桩的地方。

---

## 6. 碰撞池

* `BeginPlay()` 预热 **256** 个 `UProceduralMeshComponent`：`RF_Transient`，附着到地形组件上，
  `SetHiddenInGame(true)`、`SetVisibility(false)`、`ECC_WorldStatic`、阻挡所有通道、不产生 overlap
  事件、`bUseAsyncCooking = true`、`bUseComplexAsSimpleCollision = true`，初始碰撞为 `NoCollision`。
* `ProcessCollisionQueue()`（0.33 秒 ticker）释放在 `CollisionRadius` 盒子之外的代理，并为盒子内的
  常驻区块创建代理，每个区块一次 `CreateMeshSection_LinearColor(0, …)`。交给组件的网格是从两个复用的
  暂存数组（`CollisionScratchVerts` / `CollisionScratchTris`）拷进去的，所以重建分段本身不分配。
* 编辑不再在点击帧里 cook 碰撞：`ApplyEdit` 只把碰到的区块标脏，`ProcessDirtyCollisionRebuilds()` 每帧
  重 cook `CollisionRebuildsPerTick` 个（两种做法的实测代价见 §5）。体素数据、网格和渲染代理仍在点击帧里
  更新，所以你看到的东西是最新的；只有碰撞体会晚一两帧。
* 池耗尽时 `AcquireCollisionComponent()` 会当场多创建一个 `RF_Transient` 组件，并打
  `AcquireCollisionComponent: pool exhausted (prewarmed …), created an extra component …`。它不会失败。
  256 个条目覆盖 `CollisionRadius` = (1,1,1)（27 个区块）还有非常大的余量，所以这条警告意味着别的地方
  出了问题——通常是 `CollisionRadius` 比预热时估算的大得多。

complex-as-simple 碰撞意味着物理场景直接 cook 原始三角网格：有利于精确的挖掘手感，但比凸包更贵。
如果几米之外不需要碰撞，请调小 `CollisionRadius`。

### 绘制量：为什么上下移动会掉帧而左右移动不会

实测结果，同一个地图、同一个组件、默认流送（`LOD0RadiusChunksXY` 8、`LOD0RadiusChunksZ` 2、
`LODShellChunks` 2、`StreamingMaxLOD` 2），相机每 0.6 秒传送 2 000 cm
（`VoxelTerrain.AutoMoveView 0 0 -2000 3 25 0.6 0`，`sweep 0`，所以地形拦不住移动）：

| 观察 | 常驻区块 | 有网格的区块 | 常驻三角形 | CSV `RHI/PrimitivesDrawn` | `RHI/DrawCalls` | `DrawCall/Basepass` = `DrawCall/Prepass` | GPUTime | 帧 | `StreamDiag` fps |
|---|---|---|---|---|---|---|---|---|---|
| 地表静置 | 5 324 | 1 522 | 14.12 M | 10.9 M | 1 146 | 469 | 7.70 ms | 7.99 ms | 124-126 |
| 下降中、网格稀疏的窗口 | 807-1 889 | 173-465 | 1.3-3.4 M | — | — | — | — | — | 164-170 |
| 下到 470 m 后静置 | 5 324 | 1 994-2 051 | 17.3-18.0 M | 14.0-16.3 M | 1 637-1 830 | 696-775 | 8.0-8.7 ms | 9.0-9.4 ms | **104-110** |
| 同一深度再左右移动 60 m | 5 324 | 2 051 | 18.03 M | 8.19 M | 832 | 309-314 | 7.33-7.37 ms | 7.61-7.65 ms | 131 |

这张表得出三件事，也就是垂直移动掉帧的全部诊断：

1. **这是绘制量效应，不是流送效应。** fps 跟着相机携带的*常驻三角形*数量走：1.3-3.4 M → 164-170 fps，
   14.1 M → 124-126，17.3-18.0 M → 104-110。往下走会抬高这个数，因为在地表以下地形是在相机四周的（洞穴
   顶、壁、底，以及头顶的地表），所以常驻集里有更多部分需要画：地表是 1 522 个有网格的区块，-470 m 是
   1 994-2 051 个，而窗口仍然是同样的 5 324 个区块。
2. **开销在 GPU，不在游戏线程。** 深处的窗口里 `GameThreadTime` 仍是 2.7-3.0 ms，而 `GPUTime` 升到
   8.0-8.7 ms，`Exclusive/RenderThread/EventWait` 从 1.6-1.8 ms 升到 4.0-4.7 ms —— 渲染线程把时间花在等
   GPU 上。同深度左右移动更便宜（同样 18.03 M 常驻却是 131 fps），因为屏幕上只有 8.19 M。
3. **地形每帧为自己的三角形付两次钱。** `DrawCall/Prepass` 与 `DrawCall/Basepass` 相等，
   `RHI/PrimitivesDrawn` 约是屏幕上的三角形数两倍：一次完整深度预通道在同一套几何上跑了一遍。
   `ShouldForceFullDepthPass()`（`Engine/Private/SceneRendering.cpp`）列出了强制它的工程特性，而本工程启用了
   Lumen（`r.Lumen.DiffuseIndirect.Allow:1`、`r.LumenScene.SurfaceCache.*`），所以这个预通道不是地形能交出去
   的：实测 `r.AmbientOcclusion.Compute 0`（125.1-125.2 fps）和 `r.HZBOcclusion 1`（124.5-124.7 fps，
   `DrawCall/BeginOcclusionTests` 始终是 0.00）都没有改变任何东西。能推动这个数的是常驻三角形本身。

调这些旋钮时要看的是 `LogVoxelTerrain` 里的 `Terrain draw volume: N of M resident chunk(s) have geometry,
X.XX M triangles (…)`，以及每条 `StreamDiag fps` 结尾的 `resident … with geometry, … M triangles`。

同样下降到 -470 m 的实测半径：

| `VoxelTerrain.StreamRadius XY Z shell` | 常驻区块 | 有网格的区块 | 常驻三角形 | 深处窗口的 fps |
|---|---|---|---|---|
| `8 2 2`（当时的默认值） | 5 324 | 1 994-2 051 | 17.3-18.0 M | 104-110 |
| `8 1 2` | 3 924 | 1 716 | 15.09 M | 127.7 |
| `6 1 2` | 3 056 | 1 405 | 12.82 M | **127.5-127.9**（静置，0 个区块在到达） |
| `4 1 4` | 6 658 | 3 490 | 33.46 M | 101-102 |
| `12 4 2` | 13 027 | 2 556 | 23.79 M | 101 |
| `5 1 2` | 2 664 | 1 012 | 9.49 M | 144 |

对一个会*往下*走的游戏，`LOD0RadiusChunksZ` 是最便宜的那个杆：2 → 1 保留了你要看的水平细节，同时把 LOD0
窗口的垂直范围从 ±12.8 m 缩到 ±6.4 m，这里是少 16 % 的常驻三角形、地下多约 20 fps。再把
`LOD0RadiusChunksXY` 从 8 削到 6，同样的帧数是从 12.8 M 常驻三角形买来的，而不是 15.1 M。

不要试着用 `LODShellChunks` 把视距买回来：`4 1 4` 那一行把细窗口削到 4 个区块，但同时把每一层粗外壳变大，
常驻集最后落在 33.46 M 三角形、101 fps——比默认更差。外壳是以该 LOD 自己的区块单位为量，所以 LOD2 上多
一个外壳区块就是 8 个基础体积的区块。`MaxStreamingRadiusChunks`（这里 24）是硬上限，它防止一个大的
`LODShellChunks` 变成无限视距；`StreamingMaxLOD` 不会低过 `MaxLOD - MaxStreamingRadiusChunks`，所以粗 LOD
外壳总是在细窗口之外。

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

### 缩小 LOD0，把外圈交给 LOD1/LOD2（现在的发布默认值）

旧的默认值在相机周围放了一个 512-768 m 的 1 m 体素立方：那是眼睛分辨不出来的细节，也是绘制量里最大的那一项。
现在的发布默认值是 `LOD0RadiusChunksXY 4`、`LOD0RadiusChunksZ 1`、`LODShellChunks 2`。缩小改变的是
*细区块的数量*，不是一个区块的价格：LOD-L 区块宽 2^L 倍、粗 2^L 倍，所以一个有几何的区块在每个 LOD 上花几乎
同样的三角形数（`Terrain draw volume … triangles per chunk with geometry` 在每个 LOD 都是 8 500-9 800）。

在同一个会话内测——`VoxelTerrain.AutoStreamRadius 8 2 2 60` 在同一个运行里过了 60 秒后切换窗口，所以两半共享
同一个进程、同一个窗口焦点状态、同一台机器状态——在地表行走
（`VoxelTerrain.AutoMoveView 3000 0 0 5 30 0.6 0 1`）：

| 窗口 | 常驻区块 | 有几何 | 常驻三角形 | `StreamDiag` fps |
|---|---|---|---|---|
| `4 1 2`，发布默认值 | 1 850 | 751 | 6.81 M | **150.1-152.5** |
| `8 2 2`，旧默认值 | 5 324 | 1 752 | 15.84 M | 120-121 |

（发布默认值那一行是当前构建 + 出厂对齐（`World_covfix_surface.log`，地表左右行走
`AutoMoveView 1200 600 0 12 20 4`）；同一个窗口在 `AlignPolicy 1`（旧的舍入规则）下量到 2 004 / 808 / 7.34 M /
145-147 fps。`8 2 2` 那一行早于对齐改动，带 `AlignPolicy 1` 仍能重现。）

出厂窗口在地下（同一构建、移动停止后的静止 `StreamDiag fps` 窗口）：-1 600 m
（`AutoMoveView 0 0 -1600 6 100 0.5 0 0`，`World_covfix_412.log`）是常驻 1 850 / 1 146 有几何 / 10.73 M 三角形，
**124.5-125.1 fps**；-2 400 m（`AutoMoveView 0 0 -2400 6 100 0.5 0 0`，`World_covfix_deep2400.log`）是常驻 1 850 /
1 047 有几何 / 9.71 M 三角形，**195.5-197.8 fps**。两次都已静止、都报 0 个未填满的窗口格，`AutoSelfTest`
（maxLod 2、detail 2、quantum 64）在 LOD0 / LOD≤1 / LOD≤2 都是 WATERTIGHT。两个深度的帧数差远大于三角形差，
因为绘制量是视角真正看见的部分：-1 600 m 结束在一个大的空腔里，-2 400 m 结束在周围岩石把窗口大部分藏起来的
地方。对比旧默认值的同类视角：`8 2 2` 在 -470 m 是 17.3-18.0 M 三角形、104-110 fps（本节前面），所以出厂窗口在
同类视角下大概是 +20 % 到 +80 % 帧。(`AutoSelfTest` 本身是个很重的诊断：同一个运行在它建边表的那两个 5 秒窗口里
读到 77.7 与 2.8 fps——那是工具，不是地形。)

常驻区块一半、三角形一半，换来 +21% 帧率，而且是在同一个会话里。`4 1 3`（常驻 3 240、1 596 有几何、
14.89 M 三角形、在它自己那次会话里 128-129 fps，而那一半的 `8 2 2` 是 17.30 M 对应 128 fps）是保住旧外缘半径
的那个预设；三种配置的水密自测、`OverlapCheck` 与 `AutoNormalCheck`（0.000 度）都通过。

`Terrain draw volume by LOD: LOD0: … ; LOD1: … ; LOD2: …` 就是让这笔交换看得见的仪表。在 -470 m、`4 1 2` 时它读
作 LOD0 164 区块 / 1.24 M 三角形、LOD1 288 / 2.05 M、LOD2 535 / 5.40 M；`4 1 3` 时读作 LOD0 112 / 0.83 M、
LOD1 441 / 3.11 M、LOD2 1 043 / 10.95 M。细节没有消失，它换到了一个更粗的格子上。

缩小放弃的是外缘半径。`4 1 2` 的 LOD2 窗口覆盖 X/Y 方向 −1 024 … +1 536 m、Z 方向 ±1 024 m，而 `8 2 2` 到达
≈ ±1 536 m；`4 1 3` 又回到 ≈ ±1 536 m，同时把 LOD0 窗口从 3 200 格降到 576 格。视距比帧率重要就用 `4 1 3`，
反过来就用 `4 1 2`；而当两者要被比较时，用 `VoxelTerrain.AutoStreamRadius`，不要开第二个 `-game` 运行。

对上面那张往下走的数据表的一个修正，是在看这些运行真的在屏幕上显示什么时发现的：`sweep 0` 的下降会把视角目标
埋进地里——在这张地图上 `VoxelTerrain.ProbeAt` 对 Z = 0 以下的每一步都报 `SOLID rock`——而埋在实心里的相机只能
看到背面，所以窗口是空的，而渲染器每帧仍在提交 8.5 M primitives。上面那些地下数据行是那个状态下的绘制量数字：
关于常驻三角形的结论仍然成立，但“玩家在 470 m 深处看到什么”是另一个度量，而 `VoxelTerrain.AutoMoveView` 现在
默认把视角目标保持在空气里。

### 窗口对齐：每级两个区块，而不是 2^(MaxLOD-LOD)

`AlignWindowForCoverage` 把窗口边界舍入到某个整数倍，是为了覆盖判定永远不会落在一个更粗区块的子块组
`{2k, 2k+1}` 内部（`VoxelLODUtil.h` 里的 `CoverageAlignment`）。每级两个就够，因为每一级窗口都是由下一级
减半再加 `LODShellChunks` 导出的。这个构建此前出厂的规则按 `2^(MaxLOD-LOD)` 舍入——`StreamingMaxLOD 2` 时是
`4 / 2 / 1`，`MaxLOD 3` 时是 `8 / 4 / 2 / 1`——它用常驻区块买同一个性质。`VoxelTerrain.AlignPolicy [0|1] [delaySec]`
在两套规则之间切换（`0` 是现在出厂的，`1` 保留旧规则用于 A/B）；不写参数就打印当前模式以及两套规则会为当前
视角建出的窗口。舍入用的是*有效* MaxLOD，也就是内存门控削减之后的值，于是一个被门控停止流送的级别不会再把
它的子区块按它去舍入。

对齐只是覆盖规则需要的一半。`BuildCoverageWindows` 接着调用 `VoxelLOD::EnsureNestingMargin`，它把每一级较粗的
窗口增长到至少比下一级窗口的覆盖范围多守住 `MinNestingMarginChunks`（默认 1）个属于自己的区块，而
`StreamDiag LOD<n>: window … nesting-margin=N` 字段报告算出来的值（`8 2 2` 是 `nesting-margin=2`，`4 1 1` 是 `1`）。
为什么需要余量而对齐不够——就是本节后面壳 1 那段故事。

同一会话、同一趟下降（`VoxelTerrain.AutoMoveView 0 0 -1600 6 100 0.5 0 0`，视角目标在 Z = -1 600 m，静止的
`StreamDiag fps` 窗口取在移动停止之后；`ab_newalign.csv` / `ab_oldalign.csv`）：

| 对齐规则 | 窗口 | 常驻 | 有几何 | 常驻三角形 | `StreamDiag` fps | CSV 中位数：FrameTime / GPUTime / DrawCalls / PrimitivesDrawn |
|---|---|---|---|---|---|---|
| mode 0，每级两个 | `4 1 2` maxLod 2 | 1 850 | 1 146 | 10.73 M | **124.6-125.8** | 7.97 / 7.66 ms / 966 / 1 528 171 |
| mode 1，`2^(MaxLOD-LOD)` | `4 1 2` maxLod 2 | 2 004 | 1 189 | 11.09 M | 123.5-124.0 | 8.08 / 7.58 ms / 853 / 1 301 129 |

在回归预设上（`8 2 2`，`VoxelTerrain.AutoSelfTest 95 2 2 10 64` + `AutoNormalCheck 2 8`，视角目标在 -1 600 m）
同一个开关去掉了常驻集的五分之一，而两半都仍然水密：`World_next64_oldalign.log`（mode 1）是 5 324 常驻——
LOD0 646 个区块 / 6.14 M 三角形、LOD1 347 / 2.90 M、LOD2 529 / 5.77 M——`RESULT CLEAN` 加 LOD0 / LOD≤1 / LOD≤2
三处 WATERTIGHT，内部边 9 201 020 / 13 555 247 / 22 199 875；`World_next64_newalign.log`（mode 0）是 4 225 常驻——
LOD0 439 / 4.37 M、LOD1 404 / 3.34 M、LOD2 529 / 5.77 M——`RESULT CLEAN` 加 WATERTIGHT，内部边 6 544 233 /
11 556 293 / 20 200 921。两边的 LOD2 完全相同：mode 0 放弃的只是细窗口的舍入——LOD0 从 `[-8..12) x [-8..12) x
[-4..4)`（3 200 格）变成 `[-8..10) x [-8..10) x [-2..4)`（1 944 格），粗壳留在原位。两次运行都报 0 个未填满的
窗口格、0 个窗口外的常驻区块、`NormalCheck` 100.00 % GEOMETRY-TRUE、门控削减级别 0。mode 0 同一预设的行进版
（检查之前先 `VoxelTerrain.AutoMoveView 2400 1200 -1600 20 24 2.5 0 0`，`World_next_movedepth.log`）也是两次
`RESULT CLEAN` 加 WATERTIGHT，常驻 1 850。

帧率这一部分的改动很小（1–2 %），而且它是绘制量，不是流送代价。静止窗口里的流送自测显示 transition-mask
每个流送 tick 0.25 ms、每次 `UpdateStreamingWindowFootprint` 调用 0.16–0.19 ms、卸载扫描每 tick 0.08–0.09 ms，
每个 5 秒窗口里被折腾的区块是 0 个；上表两半的 `GameThreadTime` 都是 2.87 ms，而随常驻集移动的是 `GPUTime`、
`RHI/DrawCalls`、`DrawCall/Basepass` 与 `RHI/PrimitivesDrawn`。mode 0 买到的是同样的视野花更少的工：在回归预设上
常驻区块 -20.6 %、常驻三角形 -9 %。

同一会话也显示了帧里剩下的部分在哪里（`ab_winpolicy.csv`：`VoxelTerrain.AutoStreamRadius 4 1 1 56 3` 在运行 56 秒
之后——也就是下降停止之后——切换窗口）：

| 窗口 | 常驻 | 有几何 | 常驻三角形 | fps | FrameTime / GPUTime / DrawCalls / Basepass+Prepass 提交数 |
|---|---|---|---|---|---|
| `4 1 2` maxLod 2 | 1 850 | 1 063 | 9.60 M | 126.4-127.0 | 7.88 / 7.63 ms / 967 / 424 + 424 |
| `4 1 1` maxLod 3 | 1 050 | 565 | 7.13 M（其中 LOD3 219 个区块、4.17 M） | **143.2-144.4** | 6.91 / 6.68 ms / 485 / 193 + 193 |

帧时间一对一地跟着 `GPUTime` 和提交数走，而两半的流送侧代价相同。第二个配置**不能出厂**——见下面关于壳 1
的说明——但它量化了一个帧里有多少是地形自己的提交。

### 没有用的深度 prepass，以及一个层级界面曾经坏在哪里

**深度 prepass。** 用 `-cvarsini=` 传一个 `ConsoleVariables.ini`，在 `[Startup]` 段里写 `r.EarlyZPass 0`（日志里
确认：`LogConfig: Set CVar [[r.EarlyZPass:0]] … LastSetBy: ConsoleVariablesIni`）测不出任何变化：静止 124.9-125.0 fps、
`FrameTime` 8.01 ms，而 `DrawCall/Prepass` 仍然是每帧 424 次提交。渲染器 cvar 不能用 `-ExecCmds` 设置（`r.EarlyZPass`
回答 `Cannot be changed at runtime.`，不存在的名字回答 `r.<name> is not a console variable or command`），所以这些
运行用 `-cvarsini=` 或 `-ini:`。提交数不动的原因是引擎而不是地形：`ShouldForceFullDepthPass`
（`Engine/Source/Runtime/RenderCore/Private/RenderUtils.cpp`）只要 `r.Nanite` 开着就返回 true，这会在
`SceneVisibility.cpp` 里无视 `r.EarlyZPass` 地设下 `bFullEarlyZPass`；而把一个区块放进 depth pass 的是
`ShouldRenderInDepthPass`（`FPrimitiveSceneProxy::ComputeViewRelevance`）。再把 Nanite 与 Virtual Textures 一起去掉
（`r.Nanite 0 r.VirtualTextures 0`）量到 124.3 fps、`GPUTime` 7.80 ms——仍然和基线同一个帧时间。prepass 不是帧的去向。

**`-ExecCmds` 的列表是用逗号分隔，不是分号。** `-ExecCmds="A; B; C"` 只会跑 `A`：分号留在第一条命令的参数文本里，
对其余部分日志里什么都不会写，于是一个本来应当“检查完再退出”的会话会永远流送下去，必须从外部 kill，它的结论也就丢了
——而日志看上去倒像是 `VoxelTerrain.AutoSelfTest` 与 `VoxelTerrain.AutoQuit` 被从命令行里删掉了。写成
`-ExecCmds="A, B, C"`。插件每一个排期命令在被接受时都会打印自己的那一行（`AutoQuit: session ends in N s`、
`AutoSelfTest …`、`AutoStreamRadius: … in N s`），所以某个排期步骤假设都没有 = 它根本没被执行。

**地下的 `LODShellChunks 1`。** 壳 1 才是帧率所在（821–830 常驻、3.2–3.4 M 三角形、静止 158–170 fps），而且它在地
表是可靠的：视角目标在 Z ≈ 0 的 `4 1 1 2` 完全静止——0 个未填满的窗口格、0 个窗口外的常驻区块、`RESULT CLEAN`、
LOD0 / LOD≤1 / LOD≤2 三处 WATERTIGHT，830 常驻 / 3.21 M 三角形下 157.9–158.3 fps。它在地下坏掉：同一个 `4 1 1 2`
在 `AutoMoveView 0 0 -1600 …` 之后，留下 9 个 LOD2 窗口格（mode 0，`ab_shell1.log`）或 15 个（mode 1，
`ab_shell1_oldalign.log`，它要求的 141 格里常驻只有 126）既不常驻、也未请求、也未被覆盖——`requested=0`，而
`StreamDiag` 的 LOD2 常驻数在移动停止 50 秒之后仍然冻结在 224 格里的 215。`AutoSelfTest 90 1 2 10 64` 于是报出
2 310 条裂缝（mode 1：811）与 `RESULT BROKEN (STREAMING NOT SETTLED)`，而这些裂缝正是本该由那些缺失的粗区块合上的
平面上开了口的面：第一条问题边在 (29 431, -19 150, -153 600) cm，位于 LOD0 区块 (4, -3, -25) 的顶面，也就是那一列
的 LOD2 区块 -6 本该去网格化的平面。`maxLod 3` 以同样的方式失败（`World_next64_maxlod3.log`：LOD2 有 6 个、LOD3 有
4 个未填满的窗口格，LOD≤2 有 968 条裂缝、LOD≤3 有 2 496 条，而 LOD0 与 LOD≤1 都 WATERTIGHT），对齐规则改变之前
记录的那些运行也一样（`World_lod3_small.log`，5 774 条裂缝）。两套对齐规则都失败，所以这不是对齐改动带来的：这是
粗区块请求路径里的停滞，而这半现在已由实验证实。`BuildChunkMeshJob` 在某个更细邻居缺失时拒绝派发粗区块
（`!ChunkVoxelData.Contains(Fine[i]) && !ChunkMeshes.Contains(Fine[i]) && IsInStreamingWindow(Fine[i])`）：这个判断
对覆盖是盲的，于是一个 Rule 2 永远不会填上的更细格——因为更细一级的窗口覆盖了它，所以它的体素数据从未生成——
让每个碰到它的粗区块在每个 tick 上都推迟，永远如此。加上 `&& !VoxelLOD::IsCoveredByFiner(Fine[i], CachedWindows)`
之后停滞完全消失（`ab_shell1_covfix.log`）：同一个地下 `4 1 1 2` 把所有窗口都填满（LOD0 400/400 格、LOD1 206 常驻
+ 50 被更细覆盖、LOD2 224/224），0 个未填满窗口格、`requested=0`、每窗口 0 个 churn，并在 830 常驻 / 402 有几何 /
3.46 M 三角形下跑 162.3-162.8 fps。出厂回归带这个改动逐字不变（`World_next64_covfix.log`：常驻 4 225、
有几何 439 / 404 / 529、内部边 6 544 233 / 11 556 293 / 20 200 921、`RESULT CLEAN` 加 LOD0 / LOD≤1 / LOD≤2 三处
WATERTIGHT、NormalCheck 4.45 %），所以这个等待从来不是出厂窗口正确性的来源。

**层级界面上的两个缺陷现在都修好了，而且修的是窗口规则，不是网格化器。** 上面那个网格化缺口是两层缺陷叠在
一起的最后症状，记录它们的日志行都留在这里，因为每一行正是辨认那一层的依据。

**缺陷 1：对齐可能把窗口平移而不是撑大。** `AlignWindowForCoverage` 只把下界舍入到 `WindowAlign`，再由一个
对齐过的*尺寸*推出上界——那是平移，不是增长。壳 1 时 LOD1 窗口因此落在 `[-3..3)`，正是 LOD0 窗口结束的那个平面，
于是那平面上的每个 LOD1 区块的覆盖范围都在 LOD0 窗口之内，被 `IsCoveredByFiner` 丢弃——失败的运行打印的是 256 个
LOD1 窗口格里 `covered-by-finer=50`。只有两个界一起向外才能修：`[-4..4)` 既对齐，又留出 `[-4..-3)`，而那正是必须
与 LOD0 区块 (-2, 1, -13) 缝合的那个 LOD1 区块所在的位置。`Tools/tv_lod_policy.py` 一直都是两个界一起增长的，
这就是离线模型从不复现这个缺陷的原因。

**缺陷 2：单靠对齐无法保证一个层级界面存在。** 覆盖由*更细*的窗口决定，所以一个 LOD-(L-1) 区块只要覆盖范围落在
LOD-(L-2) 窗口之内就会被丢弃，无论它自己的窗口怎么界定。如果此时 LOD-(L) 窗口正好结束在同一平面，那常驻的
LOD-(L) 区块就没有 LOD-(L-1) 邻居可让 Rule 2 找到，而直接隔着那个面的却是细两级的区块。`VoxelTerrain.AutoDumpPatch
-1 0 -6 2 4 0 1 0 1` 证明了这点：那个 LOD2 区块的四个 LOD1 面邻居全是 `MISSING`，而运行里另一个缺四个中两个的区块
报 `BuildFineFace failed (the mesher skips this face)`——整个面组被跳过，这也正是它 4 096 条边界边里有 1 043 条根本
未被使用、而不是开口子的原因。

**修好两者的规则**是 `VoxelLODUtil.h` 的第 8 条：每一级较粗的窗口必须在所有六个方向上，与下一级窗口的覆盖范围
之间留下至少一个属于它自己的整块。实现是 `VoxelLOD::EnsureNestingMargin`（按对齐步长向外增长直到余量成立，再重新
对齐）与 `UVoxelTerrainComponent::MinNestingMarginChunks`（默认 1；`VoxelTerrain.NestingMargin 0` 关掉它以便测量，
`2` 重现壳厚 2 原本保证的厚度）。`BuildCoverageWindows` 先对齐再强制，用的都是各个 LOD 自己的区块单位，每条
`StreamDiag LOD<n>` 行都会打印算出来的值（`nesting-margin=N`，为 0 时另有一条警告）——这条字段正是规则存在之前
指出那些坏帧的东西。壳 2 本来就满足它，所以出厂行为没有任何变化：带着这条规则 `8 2 2` 测得逐字不变
（`margin_822.log`：常驻 4 225、有几何 1 372、12.85 M 三角形、128.0-128.8 fps、内部边
6 544 233 / 11 556 293 / 20 200 921、跳过边界边 8 460 / 12 836 / 24 022、LOD1 与 LOD2 都是 `nesting-margin=2`）。

带规则 8 的实测，地下视角（`AutoStreamRadius 4 1 1 2`、`AutoMoveView 0 0 -1600 6 100 0.5 0 0`，等它静止后再检查，
`margin_shell1_deep.log`、`margin_lod3_deep.log`）：

| 窗口 | 常驻 | 有几何 | 三角形 | 静止帧率 | 结论 |
|---|---|---|---|---|---|
| `4 1 2` 壳 2，MaxLOD 2 | 1 850 | 1 146 | 10.73 M | 124.6-125.1 | CLEAN，LOD0 / ≤1 / ≤2 WATERTIGHT |
| `4 1 1` 壳 1，MaxLOD 2 | 1 181 | 554 | 4.90 M | **148.9-149.9** | CLEAN，LOD0 / ≤1 / ≤2 WATERTIGHT |
| `4 1 1 2 3` 壳 1，MaxLOD 3 | 1 517 | 879 | 10.36 M | 131.1-131.5 | CLEAN，LOD0 / ≤1 / ≤2 / ≤3 WATERTIGHT |

地表（`AutoMoveView 1200 600 0 12 20 4`，`margin_shell1_surface2.log`、`margin_lod3_surface.log`）：`4 1 2` =
1 850 / 751 / 6.81 M / 154.2-154.5 fps；`4 1 1` = 1 110 / 440 / 3.90 M / **164.3 fps**；`4 1 1 2 3` =
1 110 / 545 / 6.02 M / 143.2-144.2 fps。这些运行每一条都打印 `Volume overlap: none … RESULT CLEAN`、低于流送上限的
每一级 `RESULT WATERTIGHT`、`RESULT NORMALS ARE GEOMETRY-TRUE`、0 个 churn，以及开启的记忆闸门停在 cut level 0
（峰值 commit 4.21-7.22 GiB，对应 5.88-8.15 GiB 的系统余量）。

帧率的“坑”也是同样幅度地往上抬，而这一半对往下走的相机才是要紧的。只统计下降过程中确实有区块变为常驻的那些
`StreamDiag fps` 窗口（两边各 11 个）：`4 1 2` 读到最低 124.6 / 均值 132.8 / 最高 140.0，`4 1 1` 读到 152.2 /
160.3 / 173.3——流送中 +21 %，与静止数字的幅度一致。

**壳 1 用这些帧换来的是视距，文档不该假装那不是代价。** 最粗的那一级窗口决定流送区域的外缘，`StreamDiag` 的窗口行
给出精确值：`4 1 2` 的 LOD2 窗口宽 10 块 = 2 560 m，`4 1 1` 是 8 块 LOD2 = 2 048 m，`8 2 2` 是 12 块 = 3 072 m，而
`4 1 1 2 3` 是 8 块 512 m 的 LOD3 = 4 096 m。壳 1 在同样半径下少画五分之一的世界，所以它更快。加第四级 LOD 把外缘
推到壳 2 从未到达的地方（4 096 m，对比 `8 2 2` 的 3 072 m），代价是区块数——地下 1 517 常驻、131 fps，地表 143 fps，
也就是并不比在更短视距出厂的壳 2 更快。因此出厂默认仍然是 `LODShellChunks 2`，而 `LODShellChunks` 现在才是它本来该
是的东西：一个成本与视距旋钮，水密性的契约由 `MinNestingMarginChunks 1` 承担。`StreamingMaxLOD 3` 不再坏掉（故障
排查 §2.1）；它只是把同样的绘制体量花得更远的第二种方式。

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
| 地形加载要多久、时间花在哪 | `LogVoxelTerrain` 里的 `StreamDiag`（每 5 秒一组）：每级窗口一条 `StreamDiag LOD<n>: window fully resident (N chunks) T s after the first streaming tick`；另有每级的 `chunks / queue / voxels / fine faces / regular mesh / transition mesh / uv+bounds / worker total / tri per chunk`，游戏线程行 `streaming scan+dispatch ms per tick`、`collision queue ms per call`、`chunk accept ms per chunk`，以及 `StreamDiag fps: … fps over … s (… chunk(s) became resident in that window)`。`queue` 是一个区块从派发到拿到工作线程的等待时间：`queue` 很大说明限制在线程池（机器已满，此时提高 `MaxConcurrentChunkRequests` 只会增加内存）；`queue` 接近零而区块数很低，说明限制在派发端 |
| 更快的预热会把帧率提高吗 | 不会，`StreamDiag fps` 就是用来确认这一点的：出厂窗口实测，5 324 块全部常驻时，固定每拍派发读 **122.5–123.0 fps**，队列驱动派发读 **123.0–125.1 fps**——帧率相同，因为渲染内容相同。加载期间在相同常驻块数下本构建反而读得更低（3200 块时 147.9 对约 153，155.3@3 019 与 150.7@3 552 插值），因为工作线程池被刻意填满；省下的是处于这种状态的 25 秒墙钟时间，不是帧。帧预算紧时，指针是半径、碰撞半径与 Octaves 数——不是派发 |
| Cook / 打包行为 | 打包一个含地形的关卡，检查 `LogVoxelTerrain` 关于噪声贴图格式的警告 |
| 一个度量窗口可信吗？ | 流送 tick 会采样窗口焦点，而未获得焦点的窗口确实会被引擎自己节流：`UEditorEngine::Tick` 在
  `!FApp::HasFocus()` 且工程的“后台时少用 CPU”（`EditorSettings` 的 `bThrottleCPUWhenNotForeground`，默认开启）
  成立时关掉所有视口渲染，游戏路径还有 `t.IdleWhenNotForeground`。一条 `StreamDiag fps` 以 `N of M streaming tick(s) in this window had no window focus` 结尾，就是那个窗口里有一段时间
  是窗口管理器在说话而不是地形——丢弃它，或者把它和帧时间一起读。自动跑的那两个脚本会传
  `-t.IdleWhenNotForeground=0` 与 `-ini:EditorSettings:[/Script/UnrealEd.EditorPerformanceSettings]:bThrottleCPUWhenNotForeground=False`；
  在本工程实测，被标记的窗口都是地图加载期间的那几个（那时候根本没有窗口），它们的帧率正常（162.8 / 161.2 / 150.5 fps，
  同时有 1 366-1 512 个区块在到达） |
| 垂直移动掉帧是流送还是绘制？ | `StreamDiag fps` 结尾的 `resident … with geometry, … M triangles`，加上 CSV profiler 的 `RHI/PrimitivesDrawn`、`RHI/DrawCalls`、`DrawCall/Basepass`、`DrawCall/Prepass`、`GPUTime`、`Exclusive/RenderThread/EventWait`。如果 fps 跟着常驻三角形走、而 `EventWait` 是渲染线程最大的那项，就是绘制（§7）。如果 fps 只在 `… chunk(s) became resident` 很大而三角形数持平的窗口里坑，就是流送 |
| 一个移动测试真的在移动相机吗？ | `VoxelTerrain.AutoMoveView <dx> <dy> [dz] [delay] [repeat] [step] [sweep]`：`sweep 1`（默认）用 `AddActorWorldOffset`，地形能拦停它，日志会打 `[BLOCKED: the move was stopped part way, the run is not measuring a travelling camera]`。`sweep 0` 是传送（`ETeleportType::TeleportPhysics`），测下降就用它 |
| 编辑会不会帧坑？ | `VoxelTerrain.EditStats`（`EditDiag` 拆分，§5）、按按住按钮的频率编辑的 `VoxelTerrain.BenchEdit <r> <n> <delay> 1`、`VoxelTerrain.CollisionRebuildsPerTick`（把物理 cook 从点击帧移到后面几帧），以及用 CSV profiler 看那一帧本身（`GameThreadTime` 尖峰而 `RenderThreadTime` 很小就是游戏线程的工作；`Exclusive/RenderThread/EventWait` 很大就是 GPU） |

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
