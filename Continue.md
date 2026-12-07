# Continue — VoxelTerrain multi-LOD Transvoxel

Last updated: 2026-12-07 (latest session) — 窗口覆盖对齐改为出厂 mode 0（最外一级以外每级两个区块）+ 
`VoxelTerrain.AlignPolicy [0|1] [delaySec]`；同会话窗口 A/B（`4 1 2` maxLod 2 → `4 1 1` maxLod 3：127 → 144 fps）；
深度 prepass 被实测否定；`LODShellChunks 1` 在地表可用、在地下停滞（未填满的窗口格）。文档（en + ch）同步。
本轮的实测数据、验证命令、遗留问题与下一步见下一节。

## 最新一轮 / Latest session digest (2026-12-07 晚段 — 覆盖对齐 mode 0、AlignPolicy、窗口策略 A/B、prepass 否定、shell 1 停滞、崩溃修复与稳定性审计)

**状态**：`Result: Succeeded`（UE5.8 Win64 Development，`Tools/_scratch/build_alignpolicy.txt`，无新 warning）。
当前构建重现出厂回归：`VoxelTerrain.StreamRadius 8 2 2 2` + `AutoSelfTest 95 2 2 10 64` + `AutoNormalCheck 2 8`
（`World_next64_final.log`）= LOD0 439 / LOD1 404 / LOD2 529 个有几何区块、常驻 4 225、内部边 6 544 233 /
11 556 293 / 20 200 921、`RESULT CLEAN`、LOD0 / LOD≤1 / LOD≤2 三处 `RESULT WATERTIGHT`、0 个未填满窗口格、
0 个窗口外常驻、NormalCheck 100.00 % GEOMETRY-TRUE（台阶 4.45 %）、内存 4.73 GiB 物理 / 6.20 GiB commit
（峰值 7.21 GiB）、guard cut level 0。

### 1. 覆盖对齐：出厂 mode 0（每级两个区块）

`VoxelLOD::CoverageAlignment(LOD, MaxLod, AlignMode)`（`VoxelLODUtil.h`）：mode 0 = 最外一级以外 `WindowAlign`(2)，
最外一级 1；mode 1 = 旧的 `1 << (MaxLod - LOD)`。理由写在头文件注释里：窗口是逐级减半加壳导出的，因此
一个 2 的倍数边界不会切进更粗区块的子块组 `{2k, 2k+1}`。舍入用**有效** MaxLOD（内存门控削减之后的值）。
窗口构造抽到 `BuildCoverageWindows`（`VoxelTerrainComponent.cpp`），StreamTick 与 AlignPolicy 诊断共用，不会漂移。

新控制台命令 `VoxelTerrain.AlignPolicy [0|1] [delaySec]`：不写参数就打印当前模式与两套规则各自的窗口
（`AlignPolicy mode N (...): NNNN window slot(s) | LOD0 [...] align=2 cells`）；窗口或对齐变化会重置
“windows settled” 记账，所以切换之后的静止时间是从切换起算的。

同会话 A/B（`AutoMoveView 0 0 -1600 6 100 0.5 0 0`，静止窗口，`ab_newalign.csv` / `ab_oldalign.csv`，
`Tools/_scratch/csvwin.py` 统计）：`4 1 2` maxLod 2 下 mode 0 = 1 850 常驻 / 10.73 M 三角形 / **124.6-125.8 fps**
（FrameTime 7.97 ms、GPUTime 7.66、DrawCalls 966）；mode 1 = 2 004 常驻 / 11.09 M / 123.5-124.0 fps
（8.08 / 7.58 ms / 853）。回归预设（`8 2 2`）：mode 1 = 5 324 常驻 / 17.3 M 三角形 / 646 + 347 + 529；
mode 0 = 4 225 常驻 / 13.48 M / 439 + 404 + 529（LOD2 完全相同：mode 0 只放弃细窗口的舍入，粗壳留在原位）。
帧率变化只有 1-2 %，真正买到的是同样的视野少 20.6 % 常驻区块、少 9 % 三角形。

### 2. 窗口策略：帧数在 shell 1 / maxLod 3 那里，但它现在不能出厂

同会话 `ab_winpolicy`（前 56 秒 `4 1 2` maxLod 2，56 秒时 `VoxelTerrain.AutoStreamRadius 4 1 1 56 3`）：

| 窗口 | 常驻 | 有几何 | 常驻三角形 | fps | FrameTime / GPUTime / DrawCalls / Basepass+Prepass |
|---|---|---|---|---|---|
| `4 1 2` maxLod 2 | 1 850 | 1 063 | 9.60 M | 126.4-127.0 | 7.88 / 7.63 ms / 967 / 424 + 424 |
| `4 1 1` maxLod 3 | 1 050 | 565 | 7.13 M（LOD3 219 块 4.17 M） | **143.2-146.1** | 6.91 / 6.68 ms / 485 / 193 + 193 |

静止窗口里流送代价不变（transition-mask 0.25 ms/tick、`UpdateStreamingWindowFootprint` 0.16-0.19 ms/call、
卸载扫描 0.08-0.09 ms/tick、churn 0），`GameThreadTime` 两半都是 2.87 ms：帧时间一对一地跟着 GPUTime 与提交数走。
内存（`ab_shell1` / maxlod3）：commit 4.23 GiB、峰值 4.69 GiB、headroom 2.9 GiB——不是内存问题。

**出厂窗口在当前构建上的实测（就是应该报给用户的数字）**：

| 视角 | 常驻 | 有几何 | 常驻三角形 | 静止 fps |
|---|---|---|---|---|
| 地表左右行走（`AutoMoveView 1200 600 0 12 20 4`，`World_covfix_surface.log`） | 1 850 | 751 | 6.81 M | **150.1-152.5** |
| -1 600 m 静止（`World_covfix_412.log`） | 1 850 | 1 146 | 10.73 M | **124.5-125.1** |
| -2 400 m 静止（`World_covfix_deep2400.log`） | 1 850 | 1 047 | 9.71 M | **195.5-197.8** |

对比旧默认值 `8 2 2` 在 -470 m 的 17.3-18.0 M / 104-110 fps：同一类视角 +20 % 到 +80 % 帧。两个深度三角形只差
10 % 而帧数差很多，因为 -1 600 m 结束在一个大空腔里（四周都看得见），-2 400 m 周围岩石把窗口大部分藏起来了。
两个深度都 0 个未填满窗口格、`AutoSelfTest`（maxLod 2、detail 2、quantum 64）LOD0 / LOD≤1 / LOD≤2 全 WATERTIGHT。
（`AutoSelfTest` 自己建边表的那两个 5 秒窗口里帧数读到 77.7 与 2.8——那是诊断工具，不是地形。）

**但 watertight 自测在地下失败**：`4 1 1 2` 在 -1 600 m 留下 9 个 LOD2 未填满窗口格（mode 0，`ab_shell1.log`）
或 15 个（mode 1，`ab_shell1_oldalign.log`，141 格里常驻 126），`requested=0`，LOD2 常驻在移动停止 50 秒后仍冻结
在 224 格里的 215 → `AutoSelfTest` 读成 `RESULT BROKEN (STREAMING NOT SETTLED)`，裂缝 2 310 / 811 条，第一条问题边
在 (29 431, -19 150, -153 600) cm（LOD0 区块 (4,-3,-25) 顶面）。`maxLod 3` 同样失败（`World_next64_maxlod3.log`：
LOD2 缺 6 格、LOD3 缺 4 格，LOD0 与 LOD≤1 仍 WATERTIGHT），旧记录（`World_lod3_small.log`）也一样。
**地表不失败**：视角在 Z ≈ 0 的 `4 1 1 2` 完全静止且水密（0 未填满、0 窗口外、`RESULT CLEAN`、三处 WATERTIGHT、
830 常驻 / 3.21 M 三角形、157.9-158.3 fps，`World_shell1_surface.log`）。所以这是深视角下粗区块请求的停滞，
两套对齐规则都失败 ⇒ 早于本次对齐改动。

根因已实验确认（不再是候选）：`BuildChunkMeshJob`（`VoxelTerrainComponent.cpp:871`）的等待条件
`!ChunkVoxelData.Contains(Fine[i]) && !ChunkMeshes.Contains(Fine[i]) && IsInStreamingWindow(Fine[i])` 对覆盖是盲的：
一个被更细窗口覆盖、因此永远不会被请求的更细邻居，会让每个碰到它的粗区块每个 tick 都返回 false。加上
`&& !VoxelLOD::IsCoveredByFiner(Fine[i], CachedWindows)` 后停滞完全消失（`ab_shell1_covfix.log`）：LOD0 400/400、
LOD1 206 常驻 + 50 covered-by-finer、LOD2 224/224，0 个未填满格、`requested=0`、churn 0、162.3-162.8 fps
（830 常驻 / 402 有几何 / 3.46 M）；出厂 `8 2 2` 回归带这个改动逐字不变（`World_next64_covfix.log`：4 225 常驻、
6 544 233 / 11 556 293 / 20 200 921、`RESULT CLEAN` + 三处 WATERTIGHT、NormalCheck 4.45 %）。

剩下的缺陷以网格化形式现形：同一个运行报 `cracks=1983 -> RESULT BROKEN`，落在五个 `mask=0` 的 LOD2 区块上
（问题边 1043 / 424 / 337 / 90 / 89，第一条问题边 (-25 331.25, 8 800, -153 600) cm）：粗区块的更细邻居被一个
更更细的窗口覆盖时，那一侧没有格点数据（`TransitionMaskFor` 只看 `Key.LOD - 1` 的 `FineFaceChunks`），
于是那个面被平平地网格化，而真正填那个体积的几何细两级。修法二选一：跨两级的 transition 面，或者
为被覆盖的更细区块保留体素数据但不建网格。→ 实际的修法不是这个（见 §6b）：网格化器不需要动，坏的是窗口规则。

### 3. 没有用的杆（实测）

- 深度 prepass：`-cvarsini=` 传 `ConsoleVariables.ini`（`[Startup] r.EarlyZPass 0`，日志确认 `LastSetBy: ConsoleVariablesIni`）
  → 124.9-125.0 fps、FrameTime 8.01 ms、Prepass 提交仍 424；再加 `r.Nanite 0 r.VirtualTextures 0` → 124.3 fps、
  GPUTime 7.80 ms。`ShouldForceFullDepthPass`（`RenderCore/Private/RenderUtils.cpp`）在 Nanite 开启时返回 true，
  `bFullEarlyZPass` 在 `SceneVisibility.cpp` 被强制设下。渲染器 cvar 不能用 `-ExecCmds`（`r.EarlyZPass` 回答
  `Cannot be changed at runtime.`）。
- `LODShellChunks` 买视距（`4 1 4` → 33.46 M 常驻三角形、101 fps）仍然最差，结论不变。

### 4. 工具与坑

- `Tools/_scratch/csvwin.py`：按累计 FrameTime 切窗（`label=startSec:endSec`），输出 FrameTime / GameThread /
  RenderThread / GPUTime / DrawCalls / PrimitivesDrawn / Basepass / Prepass / EventWait 的 median/p90/p99/max 与直方图。
  取代不存在的 `csv_corr.py`。已知坑：`csvsum.py` 的直方图仍报 `ValueError: Precision not allowed in integer
  format specifier`，用 csvwin 或 grep 顶替。
- `Tools/_scratch/uerun_x.sh` / `uerun_xcsv.sh`：`EXTRA="..."` 原文追加（cvar ini 用 `-cvarsini=`，绝不用 `-ExecCmds`）。
- 测量必须带 `-t.IdleWhenNotForeground=0` 与 `-ini:EditorSettings:...bThrottleCPUWhenNotForeground=False`；
  `AutoSelfTest` 必须排在最后一个 `AutoMoveView` 之后。
- CSV 可能被供应商进程锁定，先 copy 到 `Tools/_scratch/`。

### 5. 崩溃修复：PIE 停止时 worker 活得比生成器久（本轮最后一个问题）

用户报告：堆栈停在 `UVoxelGenerator::GenerateChunk` ← `SpawnChunkAsyncTask` 的 lambda ←
`TAsyncQueuedWork<void>::DoThreadedWork`，异常 `0xC0000005 读取 0xFFFFFFFFFFFFFFFF`，日志里已经出现
`BeginTearingDown for /Game/Map/UEDPIE_0_DIM-2` 与 `CleanupWorld … bSessionEnded=true`。诊断：不是地形崩溃，
是区块 worker 活得比它正在生成的那个对象更久。两条竞态都真实存在：

1. `Async(EAsyncExecution::ThreadPool, …)` 没有任务句柄，没人等它；worker 只在**入口**校验
   `TWeakObjectPtr<UVoxelGenerator>`，然后在 `GenerateChunk` 里待几十毫秒。停止 PIE：`BeginTearingDown` →
   `CleanupWorld(bSessionEnded=true)` → GC 释放生成器与组件 → worker 正在读它的 `Settings` / 噪声表。
2. `LoadNoiseTextureData()` 在每个组件实例每次 `BeginPlay` 里替换进程全局 `GlobalNoiseLayers` /
   `GlobalNoiseLayers3D`，而 `TexFbm2D` / `TexFbm3D` 是通过对静态变量的**引用**遍历它们的 ——
   PIE 实例起停会把另一实例 worker 脚下的数组换掉（旧数组引用计数归零即释放）。

修：
- `VoxelGenerator.cpp`：`TexFbm2D` / `TexFbm3D` 改成取共享层数组的**副本**（`const TSharedPtr<…> Layers = Global…`），
  采样期间数组一定活着。数值行为逐字不变。（**本轮已被 §6 的发布/快照机制取代**：安全的代价是每次采样两次引用计数。）
- `VoxelTerrainComponent.h/.cpp`：新增 `WorkerTasksInFlight`（`TSharedPtr<std::atomic<int32>>`，构造里创建）+
  `FWorkerTaskGuard`（在每个 worker 体最前面声明，早退路径也计数）+ `WaitForWorkerTasks(TimeoutMs=15000)`；
  调用点两处：`FWorldDelegates::OnWorldBeginTearDown`（最早的拆卸信号，先于 `CleanupWorld` 与 GC，句柄
  `TearDownBarrierHandle` 在 EndPlay 里移除）与 `EndPlay`（在 `ClearAllCollisions()` 之前）。超时不挂死，
  报 `WaitForWorkerTasks: N worker task(s) still running after …`。
- 实测：`Saved/Logs/crashfix_quickquit2.log` —— 还在加载时（常驻 1 307 / 窗口要 1 848）被 `AutoQuit 12` 停止，
  打印 `StreamDiag teardown: waited 0.43 s for in-flight chunk workers before the world was torn down`，
  然后干净退出（`LogExit: Exiting.`）。Development 构建成功（`Tools/_scratch/build_crashfix2.txt`）。

坑（留给下一轮）：
- **DebugGame 还没重建**：用户的 `UnrealEditor-Win64-DebugGame.exe`（PID 13752）开着 →
  `Unable to build while Live Coding is active`。改了组件成员布局必须关编辑器再建 DebugGame。
  （**本轮已解决**：没有编辑器进程时 `Build.bat WorldEditor Win64 DebugGame` 成功，见 §6。）
- 那次 `8 2 2` 回归重跑（`Saved/Logs/crashfix_regression.log`）**作废**：机器上有 2.6 GB 的编辑器进程 →
  physical headroom 掉到 1.9-2.2 GiB → 内存护栏 cut level 2 → `streaming MaxLOD 0` → 未填满窗口格 949/562 →
  `RESULT BROKEN (STREAMING NOT SETTLED)`。这是护栏+邻居进程的测量结果，不是新 bug；要在空机器上重跑再比对
  6 544 233 / 11 556 293 / 20 200 921。

### 6. 稳定性审计：其余崩溃点与内存泄漏（不改性能的那一轮）

**修掉的三处**

1. 噪声表的生命周期改成显式发布：`VoxelNoiseTables::Publish(New2D, New3D)`（`VoxelGenerator.h` 声明，
   `VoxelGenerator.cpp` 实现：锁里一次性交换两半 + `std::atomic<uint32>` 版本号）+ `Get()`（**每线程**快照，
   版本号不同才进锁重拷）。上一轮的修法（每次调用拷贝一次 `TSharedPtr`）虽然安全，但给洞穴路径每个体素加了两次
   引用计数；现在每次调用只剩一个 relaxed 读 + 可预测分支。`LoadNoiseTextureData()` 里两处直接赋值合并成函数末尾
   一次 `Publish`（旧写法会让 worker 一瞬间看到新 2D 配旧 3D，而且是在被读的同时写那个 shared_ptr 对象本身）。
2. worker 早退时的派发记录泄漏：新增私有 `ForgetRequestedChunk(FChunkKey)`，worker 用
   `AsyncTask(ENamedThreads::GameThread, …)` 回报。不清记录的话那个区块永不重新派发（只有相机回到那里才看到的洞），
   并且永久占用 `MaxConcurrentChunkRequests` 一个名额 → 其他窗口整场被限流。
3. `BeginPlay` 里订阅 `OnWorldBeginTearDown` 之前先移除旧句柄（组件可以 BeginPlay 多次，而 EndPlay 只能移除一个
   句柄）。同时把拆卸日志改成**每次拆卸都打**（含 0 在飞）：
   `StreamDiag teardown: N chunk worker task(s) were in flight when <world> began tearing down; waited X s for them
   (M resident chunks left)` —— 崩溃报告里它的缺失才能区分“屏障没跑”和“没有东西要等”。

**查过、确认不需要改的地方**（列出来免得下一轮重查）

- 工作线程派发只有两处：`SpawnChunkAsyncTask`（`Async(ThreadPool)`，行 859）与 `DispatchVegetationTask`（行 3389，
  实际未被调用，行 2519 注释掉），两者都被 `FWorkerTaskGuard` 计数；其余 `AsyncTask` 都是 GameThread 且用
  `WeakThis.Get()` 保护，拆卸后跑到也不会碰已销毁对象。
- 四个 `ENQUEUE_RENDER_COMMAND`（1080 / 2252 / 2468 / 2822）捕获裸 `FVoxelSceneProxy*`：安全。proxy 只经引擎的正常
  延迟删除路径（`FRenderProxy::FinishDestroy` → `QueueDeleteRenderProxy`）消失，同一个渲染队列里顺序保证 Add/Remove
  先于删除；`if (Proxy)` 的判定在游戏线程上，不可能排在 `DestroySceneProxy` 之后入队；插件里没有手动 `delete SceneProxy`。
- `FVoxelSceneProxy::DestroyRenderThreadResources()` 释放每个 chunk 的 VertexFactory + 三个 VB + IB ✓（GPU 缓冲不泄）；
  `AddChunk_RenderThread` 对空网格与重复 key 都先释放旧资源 ✓；proxy 不存组件指针（构造里只取材质）✓ 渲染线程不碰游戏线程数据。
- 卸载路径（行 2240-2245）把 `ChunkMeshes` / `ChunkVoxelData` / `ChunkLastActiveTime` / `ChunkTransitionMasks` /
  `RequestedChunks` / `ChunkVersions` 全清 ✓（`ChunkTransitionMasks` 是覆盖规则新加的，曾被怀疑只增不删，实际有删）。
- 碰撞池：`RemoveCollisionForChunk` → `ReturnCollisionComponent`（卸载 2287、重派 1115 都调）✓ 池只会长到并发峰值，
  `ClearAllCollisions()`（EndPlay）销毁 pool + active。HISMI 池同理 `ReturnHISM` ✓。植被没接线 → 预热的 256 个 HISM
  组件 `SetVisibility(false)` 且没有实例 → 不建 scene proxy，只是少量 UObject 内存，可忽略（若要省可关掉预热）。
- BulkData：三处 `Lock(LOCK_READ_ONLY)` 都有配对 `Unlock()`，失败分支在 Lock 之后立即 continue/return ✓ 不会漏 Unlock。
- `check(` 在插件里只有 1 处且不在 worker 路径，生成器 / 网格化 / proxy 里 0 处 ✓ DebugGame 不会因 check 崩。
- 无 `AddToRoot` / `TStrongObjectPtr` / 裸 `new`（`new FVoxelSceneProxy` 交给组件所有权）✓；`Async(ThreadPool)` 丢弃
  返回句柄在 DebugGame 日志里没有 “task handle destroyed without waiting” 警告 ✓。

**确认存在但故意不改**

- 编辑与粗区块网格化共享同一个 `FVoxelChunkData`（`ApplyEdit` 就地写体素，worker 通过 `Job->Sources` 读细区块）：
  该数组一次分配、从不 resize，`FVoxel` 就是一个权重 → 最坏读到一个半写的边界体素，而编辑已经 bump 了
  `ChunkVersions` → 下一拍重建。加锁等于给每个区块付钱。已写进 Troubleshooting §2.6。
- `CreateSceneProxy()` 不把 `ChunkMeshes` 重放进新 proxy：今天插件与关卡里没有任何东西触发 proxy 重建（没有
  `MarkRenderStateDirty` / `RecreateSceneProxy` / 可见性开关），所以是潜在缺口；正确重放点是
  `FVoxelSceneProxy::CreateRenderThreadResources`（`GetScene()` 到那里才有效，`AddChunk_RenderThread` 要用它取
  feature level）。已写进 Troubleshooting §2.8。

**验证（全部逐字复现契约，性能未变差）**

- Development 与 **DebugGame** 构建都成功：`Tools/_scratch/build_audit2.txt`、`build_audit3.txt`、
  `build_audit_dbg.txt`（`UnrealEditor-VoxelTerrain-Win64-DebugGame.dll` 已更新 → 用户可直接在 DebugGame 编辑器按 Stop 复测）。
- 出厂 `8 2 2` 回归在空机器上重跑（`Saved/Logs/audit_822.log`，补上上一轮作废的 `crashfix_regression.log`）：
  `RESULT CLEAN` @ 4225 常驻，LOD0/1/2 = 439 / 404 / 529（`requested=0 unfilled window cells=0`），内部边
  6 544 233 / 11 556 293 / 20 200 921（边界 8 460 / 12 836 / 24 022）→ `RESULT WATERTIGHT` ×3，NormalCheck 100.00 %
  GEOMETRY-TRUE（615 564 / 13 818 334 = 4.45 %，lattice 19 608），`guard on, cut level 0`，physical 4.74 GiB /
  commit 6.17 GiB（peak）/ headroom physical 3.93 GiB，`StreamDiag teardown: 0 … waited 0.00 s`，正常退出。
- 深视口出厂窗口（`Saved/Logs/audit_deep2.log`，与 `World_covfix_412.log` 同命令）：RESULT CLEAN ×2、LOD≤2 内部边
  16 867 434（边界 23 508）WATERTIGHT、125.0 / 125.1 / 124.7 / 124.6 fps @ 1850 常驻 / 1146 带几何 / 10.73 M tri、
  churn 0 —— 与基线 124.5-125.1 一致。最后一对构建（Development + DebugGame）建完后再跑一遍同一命令
  （`Saved/Logs/audit_final.log`）：边表逐字相同（1 026 152 / 6 984 599 / 16 867 434，边界 23 508）、NormalCheck
  759 544 / 11 215 460、lattice 3 138、124.2-125.5 fps、`StreamDiag teardown: 0 … waited 0.00 s`、正常退出。
- 地表出厂窗口（`Saved/Logs/audit_surface.log`）：154.2-154.5 fps @ 1850 / 751 / 6.81 M tri，physical 3.51 GiB /
  commit 4.55 GiB（peak 4.59） —— 基线 150.1-152.5，未变差。
- 拆卸屏障实跑（`Saved/Logs/audit_heavyquit3.log`）：`AutoStreamRadius 8 2 2 6 2` + `AutoQuit 7` →
  `BeginTearingDown for /Game/Map/DIM-2` 之后打印 `StreamDiag teardown: 12 chunk worker task(s) were in flight when
  DIM-2 began tearing down; waited 0.11 s for them (2155 resident chunks left)`，随后 `CleanupWorld …
  bSessionEnded=true`、正常退出。这正是用户崩溃的那个时间窗。

**本轮踩到的工具坑**

- `-ExecCmds` 的分隔符是**逗号**，不是分号：`"A; B; C"` 只执行 A，而且日志对 B/C 半个字都没有 → 会话不退出、检查不
  排期，看起来像命令被删了（`Saved/Logs/audit_deep.log` 就是这样：6 分钟不退出、没有 AutoSelfTest / AutoQuit 行）。
  已写进架构篇 §7（中英）。
- 顺带量到：同一场景、同一常驻集合，刚跑过 `AutoSelfTest` 的窗口是 124-125 fps，没跑过的是 152-154 fps（
  `audit_deep` vs `audit_deep2` vs `audit_surface`）→ SelfTest 的 GB 级边表会把大量页 fault 进来，它结束后的一段窗口
  帧数偏低。文档里不要把这两种窗口放进同一列。

### 6b. 层级界面缺陷：定位完成并修好（对齐只平移不增长 + EnsureNestingMargin）

证据链（不再是假设）：`ab_shell1_covfix.log` 里五个 `mask=0` 的 LOD2 区块全在 Z 带 -6，即 LOD0 窗口结束的那个平面；
`VoxelTerrain.AutoDumpPatch -1 0 -6 2 4 0 1 0 1` 报那个 LOD2 区块的四个 LOD1 面邻居全是 `MISSING`，另一个缺 2/4 的区块
报 `BuildFineFace failed (the mesher skips this face)` ⇒ 整个面组被跳过（1043 条边界边不是开口子，是根本没被用到）。

- **缺陷 1**：`AlignWindowForCoverage` 只舍入下界、由一个对齐过的*尺寸*推出上界 ⇒ 平移窗口而不是撑大窗口。壳 1 时
  LOD1 窗口落在 `[-3..3)`，与 LOD0 窗口同界，于是那个平面上的每个 LOD1 区块都被 `IsCoveredByFiner` 丢弃（日志里
  `covered-by-finer=50`）。改成两界都向外。`Tools/tv_lod_policy.py` 本来就两界都增长，这就是离线模型不复现的原因。
- **缺陷 2**：覆盖由*更细*的窗口决定 ⇒ 只对齐无法保证层级界面存在。新增规则 8（`VoxelLODUtil.h` 顶部契约段）+
  `VoxelLOD::WindowNestingMargin` / `EnsureNestingMargin`（`VoxelLODUtil.h:378` / `:407`）+ UPROPERTY
  `MinNestingMarginChunks = 1`（`VoxelTerrainComponent.h:226`，Clamp 0…4）+ 控制台命令 `VoxelTerrain.NestingMargin [n]`
  （`VoxelTerrainComponent.cpp:5220+`）+ `StreamDiag LOD<n>: … nesting-margin=N`（为 0 时额外警告）。
  `BuildCoverageWindows` 先对齐再强制（cpp:1270），诊断处读取实际值（cpp:1314 / :1963）。

实测（同一构建、同一走法、空机器、`-ExecCmds` 用逗号）：

| 窗口 | 视角 | 常驻 | 有几何 | 三角形 | 静止 fps | 结论 | 日志 |
|---|---|---|---|---|---|---|---|
| `4 1 2` maxLod 2（出厂） | -1 600 m | 1 850 | 1 146 | 10.73 M | 124.6-125.1 | CLEAN + 三级 WATERTIGHT | `audit_deep2.log` |
| `4 1 2` | 地表行走 | 1 850 | 751 | 6.81 M | 154.2-154.5 | 同上 | `audit_surface.log` |
| `8 2 2` | -1 600 m | 4 225 | 1 372 | 12.85 M | 128.0-128.8 | 逐字不变，`nesting-margin=2` | `margin_822.log` |
| `4 1 1` maxLod 2 | -1 600 m | 1 181 | 554 | 4.90 M | **148.9-149.9** | CLEAN + 三级 WATERTIGHT | `margin_shell1_deep.log` |
| `4 1 1` maxLod 2 | 地表行走 | 1 110 | 440 | 3.90 M | **164.3** | CLEAN + 三级 WATERTIGHT（修之前这里 cracks=1396） | `margin_shell1_surface2.log` |
| `4 1 1 2 3` maxLod 3 | -1 600 m | 1 517 | 879 | 10.36 M | 131.1-131.5 | CLEAN + 四级 WATERTIGHT，峰值 commit 5.59 GiB | `margin_lod3_deep.log` |
| `4 1 1 2 3` maxLod 3 | 地表行走 | 1 110 | 545 | 6.02 M | 143.2-144.2 | CLEAN + 四级 WATERTIGHT，峰值 commit 4.76 GiB | `margin_lod3_surface.log` |

边数：壳 1 maxLod 2 地下 1 684 902 / 3 869 620 / 7 707 591（跳过边界边 6 666 / 7 558 / 13 323），地表
2 886 570 / 4 465 134 / 6 136 798（4 566 / 4 698 / 8 068）；maxLod 3 地下再加 16 274 369（28 853）、地表 10 226 056（16 453）。
NormalCheck 全部 `RESULT NORMALS ARE GEOMETRY-TRUE`（地下壳 1 310 667 / 5 361 657 = 5.79 %，地表 115 568 / 4 372 166 = 2.64 %）。
下降过程中的“帧坑”同样上抬：只统计确实有区块变为常驻的 5 秒窗口（两边各 11 个），`4 1 2` 为 124.6 / 132.8 / 140.0
（min / mean / max），`4 1 1` 为 152.2 / 160.3 / 173.3，流送中 +21 %。

**视距账（诚实版）**：最粗窗口的宽度决定视距——`4 1 2` 是 10 块 LOD2 = 2 560 m，`4 1 1` 是 8 块 LOD2 = 2 048 m，
`8 2 2` 是 12 块 = 3 072 m，`4 1 1 2 3` 是 8 块 512 m 的 LOD3 = 4 096 m。壳 1 的帧数是少画五分之一的世界换来的，
maxLod 3 把外缘推到最远但更贵（地下 131 fps）。**出厂默认不动（`LODShellChunks 2`）**；`LODShellChunks` 从此只是成本与
视距旋钮，水密契约是 `MinNestingMarginChunks 1`。

文档已同步（en+ch）：`VoxelLODUtil.h` 规则 8 + 约定段；Architecture §7 新增“层级界面”小节（含表格与视距账）；
Troubleshooting §2.1 的 shell 1 条目重写为已修并给出实测；Configuration_Reference 属性表补 `LODShellChunks`（原本缺行）
与 `MinNestingMarginChunks`、命令表补 `VoxelTerrain.NestingMargin`、`StreamRadius` 里“maxLod 3 不受支持”改成受支持；
C++_API_Reference 的 VoxelLOD 行补 `WindowNestingMargin` / `EnsureNestingMargin`。

新的测量坑（本轮踩到）：一次 surface 运行被外部关掉游戏窗口中断（`LogEngine: All Windows Closed` →
`RequestExit(0, UGameEngine::Tick.ViewportClosed)`），而且它的 `StreamDiag fps` 行自己带了 “no window focus” 节流警告
⇒ 那个 log 作废重跑。判据：`grep -c "no window focus" <log>` 必须为 0。

### 7. 下一步（顺序）

1. 用户在 DebugGame 编辑器里按 Stop 复测崩溃（DebugGame DLL 已重建）：期望不再 `0xC0000005`，并且日志里有
   `StreamDiag teardown: N chunk worker task(s) were in flight when UEDPIE_0_DIM-2 began tearing down; …`。
   如果还崩，把这行贴出来：它在不在，决定下一刀是查 worker 还是查别的东西。
2. 由用户决定出厂窗口：`4 1 2`（地表 154.2-154.5 / -1 600 m 124.6-125.1，视距 2 560 m）还是 `4 1 1`（164.3 /
   148.9-149.9，视距 2 048 m）——现在两者都水密，差别只是看多远。切换：组件 `LODShellChunks`，或会话里
   `VoxelTerrain.AutoStreamRadius 4 1 1 2`。要多视距而不是多帧数就用 `maxLod 3`（4 096 m、1 517 常驻、131 fps）。
3. 在编辑器与实玩里目视核对窗口（近处细节与 transition 带）——目前只有 headless 自测跑过。
4. 剩下的帧数杠杆是提交数（Basepass 424 → 193 当窗口变小时）：`FVoxelSceneProxy::GetDynamicMeshElements` /
   批量合并区块网格。
5. 如果要把 `maxLod 3` 出厂，先在更大半径、空机器上重测内存（现在的最深实测：1 517 常驻、峰值 commit 5.59 GiB）。
6. 可选小项（不影响契约）：`CreateSceneProxy` 的重放缺口（Troubleshooting §2.8）；植被没接线时可以考虑关掉
   `PrewarmHISMPool(256)`。

## 上一轮 / 2026-12-07 中段 session digest (碰撞 cook 延后、绘制量诊断、EditDiag/AutoMoveView 诊断)

**状态**：`Result: Succeeded`（UE5.8 Win64 Development，`Tools/_scratch/build42.txt`，无新 warning）。
出厂窗口（`8/2`，shell 2，`StreamingMaxLOD 2` → 5324 块）仍水密：编辑过的世界与未编辑的世界都
`RESULT WATERTIGHT` ×6、`Volume overlap: none -> RESULT CLEAN`（`World_reg03_edited` / `World_reg01_clean`）。

### 1. 编辑：碰撞 cook 不再在点击帧里

原来 `ApplyEdit` 对每个碰到的、已有碰撞代理的区块调 `UProceduralMeshComponent::UpdateMeshSection_LinearColor`
（`bUseComplexAsSimpleCollision = true`）——那是**重建刚体状态**，不是原地更新。四个区块就够把一帧打成
75 ms。现在 `ApplyEdit` 只调 `MarkCollisionDirty(Key)`，`ProcessDirtyCollisionRebuilds()`（新的 core ticker，
每帧一拍，`CollisionDirtyTickHandle`，`EndPlay` 移除）每帧重 cook `CollisionRebuildsPerTick`（默认 3，1-64）
个、从离观察 pawn 最近的开始，并且无论这个数写多少，每帧 cook 上限 2 ms。两条路径（自然加载的
`ProcessCollisionQueue` 与编辑的延后重建）共用 `CookCollisionSection(PMC, Mesh)`：`CreateMeshSection_LinearColor`
写 0 号分段，顶点和索引拷进两个复用的成员数组（`CollisionScratchVerts` / `CollisionScratchTris`），空网格走
`ClearMeshSection(0)`。脏集合是 `TSet<FChunkKey>`：同一区块被编辑两次只 cook 一次（用最终网格）；区块在
cook 之前流送出去或离开 `CollisionRadius`，脏键被丢掉（`RemoveCollisionForChunk` 与队列的释放路径都清），
回来时由 `ProcessCollisionQueue` 用当前网格重建。

实测（`VoxelTerrain.BenchEdit 300 8 40`，16 次编辑 = 8 刻挖 + 8 回填，同一位置、同一常驻集）：

| | 碰撞在 `ApplyEdit` 内 cook（build38） | 碰撞由每帧 ticker cook（build42） |
|---|---|---|
| 整组编辑（wall clock） | 53.4 ms（3.3 ms/次） | **20.6 ms（1.3 ms/次）** |
| 其中网格部分 | 18.7 ms | 14.8 ms |
| CSV profiler 该组最差帧 | 75.1 ms 帧 / 70.1 ms 游戏线程 | 35.1 ms 帧 / 35.7 ms 游戏线程 |
| 碰撞实测 | 每组约 31 ms（4 个区块） | 每组 2.7-3.5 ms，分摊 2 帧（每区块 0.7-0.9 ms） |

按按住鼠标的频率编辑（`VoxelTerrain.BenchEdit 300 30 45 1`，每 0.16 s 一拍一对）：60 次 `ApplyEdit`、
86 次区块重网格化、1 073 µs/次，而 42 个碰撞段的 26.6 ms 全在编辑调用之外（ticker 接走）。同一基准把
`CollisionRebuildsPerTick` 调到 64 时分布几乎不变（帧均值 7.33 vs 7.63 ms），因为一帧 8 ms 的 GPU 约束
能吸收 2 ms 的 cook——真正被消掉的是那个 70 ms 的尖峰。

**代价**：碰撞体现在落后体素数据最多 `碰到的区块数 / CollisionRebuildsPerTick` 帧（(1,1,1) 碰撞半径 +
300 cm 笔刷下 2-3 帧）。挖完立刻站到刚挖的表面上时调大它（`VoxelTerrain.CollisionRebuildsPerTick 16`）。

### 2. 垂直移动掉帧：是绘制量，不是流送

同一地图、出厂窗口、`VoxelTerrain.AutoMoveView 0 0 -2000 3 25 0.6 0`（`sweep 0` = 传送，地形拦不住）：

| 观察 | 常驻区块 | 有网格 | 常驻三角形 | `RHI/PrimitivesDrawn` | `RHI/DrawCalls` | Basepass=Prepass | GPUTime | 帧 | fps |
|---|---|---|---|---|---|---|---|---|---|
| 地表静置 | 5 324 | 1 522 | 14.12 M | 10.9 M | 1 146 | 469 | 7.70 ms | 7.99 ms | 124-126 |
| 下降中网格稀疏的窗口 | 807-1 889 | 173-465 | 1.3-3.4 M | — | — | — | — | — | 164-170 |
| 下到 -470 m 静置 | 5 324 | 1 994-2 051 | 17.3-18.0 M | 14.0-16.3 M | 1 637-1 830 | 696-775 | 8.0-8.7 ms | 9.0-9.4 ms | **104-110** |
| 同深度再左右 60 m | 5 324 | 2 051 | 18.03 M | 8.19 M | 832 | 309-314 | 7.33 ms | 7.61 ms | 131 |

- fps 跟着常驻三角形走；往下去时同一个窗口里的几何更多（洞穴顶/壁/底 + 头顶地表）：1 522 → 1 994-2 051 个
  有网格的区块，14.12 → 18.03 M。这就是用户报的 20-30 fps 落差。
- 开销在 GPU：`GameThreadTime` 仍是 2.7-3.0 ms，`GPUTime` 8.0-8.7 ms，`Exclusive/RenderThread/EventWait`
  从 1.6-1.8 ms 升到 4.0-4.7 ms。同深度左右移动只用 8.19 M 屏幕三角形 → 131 fps。
- 地形每帧被画两遍：`DrawCall/Prepass` == `DrawCall/Basepass`。`ShouldForceFullDepthPass()`
  （`Engine/Private/SceneRendering.cpp`）列出的强制项里本工程命中 Lumen（`r.Lumen.DiffuseIndirect.Allow:1`、
  `r.LumenScene.SurfaceCache.*`）。实测 `r.HZBOcclusion 1`（124.5-124.7 fps，`DrawCall/BeginOcclusionTests`
  始终 0.00）与 `r.AmbientOcclusion.Compute 0`（125.1-125.2 fps）都无效。
- 有效的杆（同一下降到 -470 m）：`8 2 2` 默认 104-110 fps；`8 1 2` → 3 924 块 / 15.09 M / **127.7**；
  `6 1 2` → 3 056 块 / 12.82 M / **127.5-127.9**（静置）；`5 1 2` → 2 664 块 / 9.49 M / 144（地表）；
  `12 4 2` → 13 027 块 / 23.79 M / 101。
- **不要用 `LODShellChunks` 把视距买回来**：`4 1 4` 把细窗口削到 4 块，但每一层粗外壳都变大，常驻变成
  6 658 块 / 3 490 块有网格 / 33.46 M 三角形 → 101-102 fps，比默认更差。

### 3. 本轮新增的诊断旋钮

- `Terrain draw volume: N of M resident chunk(s) have geometry, X.XX M triangles (…)`，以及每条
  `StreamDiag fps` 结尾的 `resident … with geometry, … M triangles`。
- `EditDiag`（整数微秒，不再打印 0.0 ms）：`VoxelTerrain.EditStats` / `.Reset`；拆分为体素 / 重网格化 /
  包围盒 / 渲染拷贝+推送 / 碰撞 / 粗 LOD 作废 / 过渡掩码，另加每次重切区块的均摊。
- `VoxelTerrain.CollisionRebuildsPerTick [n]`（设值 + 报等待 cook 的区块数）。
- `VoxelTerrain.BenchEdit <r> <n> <delay> [spread]`：`spread 1` 每拍一对编辑，并报告延后 cook 用了多少帧。
- `VoxelTerrain.AutoMoveView <dx> <dy> [dz] [delay] [repeat] [step] [sweep]`：`sweep 1` 用
  `AddActorWorldOffset`（会被地形拦停，日志会打 `[BLOCKED: …]`），`sweep 0` 用
  `SetActorLocation(…, ETeleportType::TeleportPhysics)`。

### 4. 回归

`World_reg01_clean`（未编辑）与 `World_reg03_edited`（先 16 次编辑，再 `AutoSelfTest 100 2 2 10 64` +
`AutoNormalCheck 2 8`）：两者都是 `RESULT WATERTIGHT` ×6、`Volume overlap: none -> RESULT CLEAN`、
`NormalCheck` 计数与本轮基线一致（LOD0 shared edges 9 115 284、mean 2.89 deg 等），常驻 5 324 块、
峰值 commit ~6.9 GiB、静置 124.7 fps。没有新的内存增长：scratch 数组是两块常驻（约 0.24 + 0.12 MB）。

### 5. 度量陷阱：窗口焦点（本轮发现，已修）

引擎自己会节流未获得焦点的窗口：`EditorEngine.cpp:1807` 的 `bShouldDisableRendering = !FApp::HasFocus() &&
PerformanceSettings->bThrottleCPUWhenNotForeground`（`UEditorPerformanceSettings` 是 `config=EditorSettings`，
那个开关默认 `true`，`EditorPerformanceSettings.cpp:21`），游戏路径则是 `t.IdleWhenNotForeground`（默认 0，
`ConsoleManager.cpp:4324`，在 `FEngineLoop::ShouldUseIdleMode()` 里用）。所以手动跑的时候不小心碰了一下鼠标
就会把帧数读数打到很低，而且看不出原因。

处理：`Tools/_scratch/uerun.sh` 与 `uerun_csv.sh` 现在传 `-t.IdleWhenNotForeground=0` 与
`-ini:EditorSettings:[/Script/UnrealEd.EditorPerformanceSettings]:bThrottleCPUWhenNotForeground=False`
（`-ini:IniName:[Section]:Key=Value` 的语法在 `ConfigCacheIni.cpp:1716/2322`）；`StreamTick` 每拍采样
`FApp::HasFocus()`（`VoxelChunkTiming::Counters.FocusTicks / FocusUnfocusedTicks`），`StreamDiag fps` 行在有
未聚焦的拍时追加 `N of M streaming tick(s) in this window had no window focus …`。

重测（build45，`Result: Succeeded`）：`World_focus_check` 静置 125.8-127.1 fps、无焦点标记；
`World_edit07_burst_nofocus` 16 次编辑整组 **19.9 ms（1.2 ms/次）**、延后碰撞 3.0 ms / 2 拍（与之前的
20.6 ms / 2.7-3.5 ms 一致）；`World_zdeep2` 地下静置 108.5-109.1 fps @ 17.30 M 三角形（与之前的 104-110 一致）。
`World_zdeep2` 里被标记的 7 个窗口都是地图加载期间的那几个（那时候还没有窗口），它们的帧率本来就正常
（162.8 / 161.2 / 150.5 / 141.4 / 112.7 fps）——所以这个标记要和帧时间一起读，日志行里也这么写了。

### 6. 遗留 / 下一步

1. **编辑组里仍有 30-35 ms 的游戏线程帧**（build42 的 CSV：35.1 ms 帧 / 35.7 ms GT、32.1 / 26.3）。那一帧的
   所有 `Exclusive/*` 统计都只有 1-2 ms，`RenderThreadTime` 很小，`RHI/DrawCalls` 与静置时相同（1 196 /
   11.37 M）——即不是碰撞、不是重网格化（14.8 ms 摊在 30 次）、不是粗 LOD 作废（1.4 ms，作废 0 块）。
   下一步：对 `BenchEdit` 前后 2 s 打开 Unreal Insights（`-trace=...`）看游戏线程的调用栈。
2. `World_reg02_edited`（`BenchEdit … 1`  spread + `AutoSelfTest 60`）那次会话在 74 s 干净退出，SelfTest 没有
   跑到（`RESULT WATERTIGHT` 计数 0），原因未查明：`AutoQuit` 明明排在 150 s。用 burst 版本重跑（reg03）通过。
   **spread 编辑与排期检查的组合需要复查**（可能是 StreamTick 的“等到窗口全常驻才跑排期测试”门道）。
3. 碰撞延后 2-3 帧的实机手感（挖完立刻站立、快速下落进刚挖的洞）尚未在编辑器里人工确认。
4. `run_gpu2.sh` 里 `VoxelTerrain.StreamRadius` 两组（`World_sr_small` / `World_sr_big`）的 CSV 还没解析完；
   `-ExecCmds` 里放 cvar 时有被吸进 map URL 的迹象（`r.AmbientOcclusion.Compute=0/Game/Map/DIM-2?Name=Player`），
   以后测 cvar 用 `-ini:Engine:[/Script/Engine.RendererSettings]:…` 或改配置副本，不要塞进 ExecCmds。

**验证命令（本轮用的）**

```
bash Tools/_scratch/uerun_csv.sh "VoxelTerrain.BenchEdit 300 8 40, VoxelTerrain.AutoQuit 70" World_edit04_burst 100
bash Tools/_scratch/uerun_csv.sh "VoxelTerrain.BenchEdit 300 30 45 1, VoxelTerrain.AutoQuit 100" World_edit05_spread 120
bash Tools/_scratch/uerun_csv.sh "VoxelTerrain.AutoMoveView 0 0 -2000 3 25 0.6 0, VoxelTerrain.AutoQuit 90, VoxelTerrain.MemoryStats" World_zdeep 130
bash Tools/_scratch/uerun_csv.sh "VoxelTerrain.StreamRadius 6 1 2, VoxelTerrain.AutoMoveView 0 0 -2000 3 25 0.6 0, VoxelTerrain.AutoQuit 90" World_rad_r6 120
bash Tools/_scratch/uerun.sh  "VoxelTerrain.BenchEdit 300 8 30, VoxelTerrain.AutoSelfTest 100 2 2 10 64, VoxelTerrain.AutoNormalCheck 2 8, VoxelTerrain.AutoQuit 170" World_reg03_edited 220
```

## 上一轮 / Previous session digest (2026-12-06 晚段 — 队列驱动派发、粗区块延后、采样热点)

**状态**：`Result: Succeeded`（UE5.8 Win64 Development，无新 warning）。出厂窗口（`8/2`，shell 2，
`StreamingMaxLOD 2` → 3200 LOD0 + 1168 LOD1 + 956 LOD2 = 5324 块）冷加载：LOD0 全部常驻 **15.2 s**（严格 A/B
重测的旧策略：**45.5 s**），整组 **20.3 s**（旧策略 LOD2：**60.7 s**）。常驻集合、内部边普查、`NormalCheck` 计数与本轮基线
**逐位一致**，峰值 commit 也不变（6.92 GiB）。常驻后的帧率不变（122.5–123.0 → 123.0–125.1 fps）。

**1. 先量清楚瓶颈在哪（本轮新增的 `StreamDiag cost` 行）**

每块 worker 成本：voxels 20-22 ms、regular mesh 3.8 ms、transition/fine faces ≈ 0（LOD0）、uv/bounds ≈ 0。
游戏线程：`streaming scan+dispatch 1.0-1.1 ms/tick`（一拍 0.16 s），`chunk accept ≈ 0.01 ms`，`collision queue ≈ 0.01 ms`。

- 优化前（以及本轮做的一次严格 A/B：`build33_ab` 只把派发退回固定每拍预算、关掉延后，其余相同，同一地图与相机）：
  每 5 s 完成 400-670 块（**78–132 块/秒**），`queue ≈ 0.1 ms`，每个报表都读 `in flight 0` 而 LOD0 还缺一千多块 ——
  线程池在两拍之间被排空。**限制是每拍的固定预算，不是 CPU。** 常驻时间实测 **45.5 s**（LOD0）/ **50.6 s**（LOD1）。
- 优化后：同样 5 s 完成 1492 / 1710 / 806 块（**293 / 335 / 158 块/秒**），`queue 27-114 ms`（真队列积压），
  约 7 个物理核在跑；常驻时间 **15.2 s**（LOD0）/ **20.3 s**（LOD1、LOD2）。两次重复到 1 fps / 1 块以内。
- `queue` 是判据：`queue` 大 = 机器满；`queue` 接近零而块数低 = 派发端是瓶颈。

**帧率：不变，而且这是新加的 `StreamDiag fps` 行测出来的（`GFrameCounter` / 报表窗口，5 s 一组）**

| | 旧派发（固定每拍） | 新派发（队列驱动） |
|---|---|---|
| 5324 块全常驻时 | 122.5–123.0 fps | 123.0–125.1 fps |
| 填满时间 | 45.5 / 50.6 / 60.7 s | 15.2 / 20.3 / 20.3 s |
| 加载期（同一个 5 s 窗口） | 170 → 134 fps | 163 → 124 fps |
| 同等常驻块数时 | 3200 块：~153 fps（155.3@3 019 / 150.7@3 552 插值） | 3200 块：147.9 fps |
| 游戏线程成本 | 1.03 ms / 0.16 s 一拍 | 同上（未变） |

结论：常驻后帧率相同（渲染内容相同）；加载期新策略在同等内容下略低 1–7 fps（~1–4%），因为它把池填满而不是
留空；省下的是处于这种状态的 25 秒墙钟时间。想要帧率得看半径 / 碰撞半径 / Octaves，不是派发。

**2. 派发改为队列驱动（`VoxelTerrainComponent.cpp` / `StreamTick_Implementation`）**

旧：每级 `Budget = MaxRequestsPerTick`（粗壳 `FMath::Max(8, MaxRequestsPerTick)`），再用 `InFlightBudget` 截断。
新：每级拿到 `MaxConcurrentChunkRequests`（默认 64）还能容纳的量，减去为更粗窗口保留的下限；
每级下限仍按 pawn 速度 12 / 24 / 40，粗壳下限不低于 8。

- 下限是**保证不是上限**：冷加载把整个队列问满；池饱和时 `InFlightBudget` 自己回到 0，节流与旧行为等价。
- 护栏必须是绝对的：`MaxRequestsPerTick <= 0` 时 `Budget` 写成 `0`，不是 `max(...)`。
  旧写法 `FMath::Max(8, MaxRequestsPerTick)` 在护栏生效时算出 8，本来就在绕过 `bStopRequesting`；
  现在队列项也不能把它绕过去（这是本轮顺手修掉的一个真实缺陷）。
- 内存代价：峰值 commit 两种策略都是 6.92 GiB —— 更快的预热不额外吃内存。

**3. 粗区块在所需的更细邻区块常驻之前不派发**

`BuildChunkMeshJob(Key, Job)` 失败时 `continue`：这一拍不请求它，下一拍重试。判据扩展到
“细邻区块已被窗口要求但尚未常驻”，不只是“已在飞”。动机是实测：旧行为先出粗网格，细邻区块到了之后
`ChunkTransitionMasks` 变化 → `RebuildChunksWithChangedTransitionMask()` 重网格，本轮前那轮跑出了
6464 个生成任务对 5324 个常驻块，即 1140 次重网格被浪费。不延后的另一半后果是接缝顺序：粗面必须对着
它将要拼接的几何网格化，这才是 watertight 的时序。驻留检查保留：细邻区块已常驻时**不**延后，否则粗壳会被永久饿死。

**4. `VoxelGenerator.cpp` 噪声采样热点（逐位相同的削减）**

- `WrapLattice` / `NextTileIndex`：tile 尺寸为 2 的幂（本构建所有无缝噪声贴图都是）时用 `V * (1/S)` 与
  `(x0+1) & (Size-1)`。除以 2 的幂和乘其倒数是同一个 IEEE-754 运算（两端都是精确 2 的幂，缩放无舍入），
  `x % S` 对非负 `x` 就是 `x & (S-1)`。非 2 的幂保留原表达式逐字不变。
  一次 3D 读取原本有 3 个 float 除法 + 6 个整数取模（x64 上 `idiv` ~20-25 周期）。
- `SampleTex3D`：4 个 row base 取代 8 个 `z*ZStride + y*Size + x`（同一批地址，少 16 个整数乘法）；
  `const float* RESTRICT A = D->GetData()` 取代 `TArray::operator[]`（Development 下索引检查，每块 240 万次访问）。
- 结果：voxels 24.3 ms → 21.8 ms（约 −10 %），worker total 34.5 → 31.5 ms。
- 等价性证据：改动前后两次运行的内部边普查完全相同（`internal edges=9 924 224 / 14 999 526 / 23 286 230`，
  `skipped boundary edges=10 958 / 13 842 / 22 634`，quantum 1024，行走相机）——网格逐位相同。

**已验证的用例与命令**（`bash Tools/_scratch/uerun.sh "<ExecCmds>" <log> <maxSeconds>`，日志在 `Saved/Logs/`）

| 用例 | ExecCmds | 结果 |
|---|---|---|
| 出厂静态 | `VoxelTerrain.AutoSelfTest 55 2 2 10 64, VoxelTerrain.AutoNormalCheck 2 8, VoxelTerrain.AutoQuit 120` | `RESULT CLEAN`；LOD0/≤1/≤2 `RESULT WATERTIGHT`；`RESULT NORMALS ARE GEOMETRY-TRUE`（`625 160 / 15 563 653`，`lattice-aligned 20 102`）；5324 常驻。`World_final_ship_static.log` |
| 行走 + 长距离传送 | `VoxelTerrain.AutoMoveView 2400 1200 0 12 22 3, VoxelTerrain.AutoMoveView 90000 45000 0 1 40 2, VoxelTerrain.AutoSelfTest 95 2 2 10 1024, VoxelTerrain.AutoNormalCheck 3 2, VoxelTerrain.AutoQuit 190` | `RESULT CLEAN`、6 次 `RESULT WATERTIGHT`、`NORMALS ARE GEOMETRY-TRUE`（`615 202 / 16 710 070`）；传送后补满于 80.6 s。`World_final_ship_walk.log` |
| 连续行进 ~8 m/s | `VoxelTerrain.AutoMoveView 2400 1200 0 20 32 3, VoxelTerrain.AutoSelfTest 30 2 2 10 1024, VoxelTerrain.AutoQuit 70` | 窗口在行进开始时就已填满（15.2 / 20.3 s），途中检查 `RESULT CLEAN` + `RESULT WATERTIGHT`。**本轮前同一用例是 `RESULT BROKEN (STREAMING NOT SETTLED)`、差 264 格**。`World_final_travel.log` |
| 大半径 | `VoxelTerrain.StreamRadius 16 8 2 2, VoxelTerrain.AutoSelfTest 70 2 2 10 1024, VoxelTerrain.AutoQuit 160` | `RESULT CLEAN` ×2，但内存护栏从 cut level 1 一路升到 7：常驻峰值 19 382，commit 15.57 GiB（16 GiB 机器），watertight 探针没有产出判定（见遗留问题）。`World_final_bigradius.log` |

| 帧率 A/B（同构建族、同地图、同相机） | 旧派发：`VoxelTerrain.AutoQuit 95` ×2（`World_fps_ab_static1/2`）；新派发：同命令（`World_fps_opt_static1/2`、`World_fps_opt_travel`） | 旧：常驻后 122.5–123.0 fps、45.5 / 50.6 s 填满；新：常驻后 123.0–125.1 fps、15.2 / 20.3 s 填满。旧策略构建是用临时退回（`bABDisableDeferral` + `Budget = BaseBudget`，`Tools/_scratch/build33_ab.txt`）测的，测完已恢复（`build34.txt`，`grep bABDisableDeferral` = 0） |

**文档已同步（en + ch）**：`Architecture_and_Performance_*` §2 第 4 条与“冷加载受线程池限制”段（包括 A/B 数字与帧率结论）、
§8 的“加载耗时/时间去向”行（补充 `StreamDiag fps`、报表节奏更正为 **5 秒**）与新增行“更快的预热会把帧率提高吗”；
`Configuration_Reference_*` 新增 `MaxConcurrentChunkRequests` 行并改掉“每拍预算是固定的（8 / 16 / 24）”；
`Troubleshooting_and_Limitations_*` “地形出现得很慢”一节改为队列驱动的判据与新实测。`VoxelTerrainComponent.h` 的
`MaxConcurrentChunkRequests` 与 `StreamTick` 注释同步。

**遗留问题**

1. 大半径（`StreamRadius 16 8`）下护栏连升 7 级、常驻从 19 382 塌到 4 608；此时 `AutoSelfTest` 只打印了
   overlap 的 `RESULT CLEAN`，没有打印任何 watertight 判定 —— 检查在常驻集被抽空时静默跳过探针。
   应该让它在这种情况下明确打印 `STREAMING NOT SETTLED` / 探针跳过原因，而不是沉默。
2. 15.2 / 20.3 s 是“这台 8 物理核 / 16 逻辑核、16 GB”机器的数字。`MaxConcurrentChunkRequests = 64` 现在同时是内存帽与
   速率阀：更多核心的机器可以再提高（这台机器上池已饱和，看不到收益），更小内存的机器要降低。
3. 体素采样仍是每块 20-22 ms 的主导项，其中洞穴路径的两次 `TexFbm3D` 是主要成本；本轮只做了逐位相同的
   常数削减（−10 %）。更大的削减要么改采样结构（跨 iz 复用已 wrap 的 X/Y 格坐标），要么调质量（LOD0 对角 marching、
   减少 Octaves）——两者都会改变输出，必须先证明 watertight 仍然成立。
4. `MaxRequestsPerTick` 不再是 UPROPERTY，也不再是上限；它现在是下限。任何“调小它以省 CPU”的直觉都不再成立——
   要限 CPU 应该看 `MaxConcurrentChunkRequests` 或半径。

**下一步（按优先级）**

1. 让 watertight 探针在窗口未填满/常驻被抽空时明确报告（遗留 1），这是回归网络里目前唯一的静默洞。
2. 把 `StreamDiag` 做成可开关（`VoxelTerrain.StreamDiag 0/1`）：墙钟行（`window fully resident`）与
   `StreamDiag fps` 已经写了，目前剩下的只有“每 5 s 固定一组、无法关掉”这一点。
3. 在另一台机器（更多核心 / 更多内存）上重测 `MaxConcurrentChunkRequests` 64 vs 128，确认它是速率阀而不是噪声。
4. 采样结构优化（遗留 3）：先写一个离线对照（同一 chunk 新旧两条路径打印 300 763 个权重做逐位比较），再上引擎。
5. `VoxelTerrain.BenchEdit` 一侧尚未在本轮重跑（编辑→失效→重网格路径未受本轮改动影响，但值得回归）。

**陷阱（已修复的历史 bug，别重新引入）**

- 固定每拍预算：会在冷加载时让池在两拍之间排空（这就是 A/B 重测的 45.5 / 50.6 s 的来源）。
- `FMath::Max(8, MaxRequestsPerTick)` 之类写法：护栏置 0 时它会算出 8，绕过 `bStopRequesting`。
- 粗区块无条件派发：省下的是这一拍的等待，付出的是 1140 次重网格与错序的接缝。
- 噪声 wrap / 索引 / lerp 顺序的任何“等价”改写必须逐位等价（2 的幂除外不可假设一般情况成立）：粗块与细邻块
  必须采样出同一个权重，否则 crossing 点两端不一致，watertight 直接破。
- 内部边普查数字（`9 924 224 / 14 999 526 / 23 286 230`，quantum 1024，行走相机）是免费的网格哈希：
  任何“不应改变几何”的改动都应当复现这三个数字。
- 用日志前缀里的帧号推算 fps 不可靠：那个字段是 mod 1000 显示的，而日志行间隔常常正好是 5 s（≈600–800 帧），
  就在能正确回绕的边界上，算出来会出 0 fps / 106 fps 这种假数字。要帧率就读 `StreamDiag fps`
  （它用 `GFrameCounter`，uint64 不回绕）。本轮先踩了这个坑，才有那行诊断。

## 更早一轮 / Earlier session digest (2026-12-06 中段 — 方向无关 crossing、边表预算、最严探针、NormalCheck 普查)

**状态**：`Result: Succeeded`（UE5.8，无新 warning）。出厂 `1/64`、严格 `1/1024`、以及新的“最严探针”
`quantum -1` 在 `NormalSource 0` 与 `NormalSource 1` 下都是 LOD0 / LOD≤1 / LOD≤2 `RESULT WATERTIGHT`。

**1. `VoxelLOD::LatticeCrossPoint`（`VoxelLODUtil.h`）取代 `CrossingT` + `LatticeLerp`**
旧的写法是先解 `t = -WA / (WB - WA)` 再套 `A + t·(B - A)`：同一条边从另一端走时算的是
`-WB/(WA-WB)`，两者差约一个 ulp 的 `t`（~1e-6 cm），任何出厂容差都看不见它。新函数一步写成
逐分量 `(WB·A[i] − WA·B[i]) / (WB − WA) · Scale`：在 `(A, WA) ↔ (B, WB)` 交换下反对称（同样的两个乘积、
`fl(X-Y) == -fl(Y-X)`、`(-N)/(-D) == N/D` 逐位相同），因此两侧得到同一个 double 与同一个 float；
它在这里条件数也更好（穿零的一对权重异号，相减是把两个量级相加而不是抵消近似相等的量）。退化情形是精确的：
`WA == 0` 返回 `A`、`WB == 0` 返回 `B`（正好落在格点上的 crossing 漂一个 ulp 就会变成裂缝）、权重相等返回对称中点。
调用点：`TransvoxelMesher.cpp`（常规与 transition）、`TransvoxelTransition.cpp`（slab）。

**2. `SelfTestQuantumPerVoxel = -1`：本检查能表达的最严探针**
不再猜一个数字，而是由被测量的区域推导：`Quantum = (MAX_int32 * 0.25) / MaxSpan`，与收窄路径用同一个
头部余量。它会打印自己在声称的那件事：
```
SelfTest watertight: strictest probe this region allows: 419430 steps per voxel (a key every 0.000238 cm,
  region spans 128000 cm) against a float32 spacing of at most 0.009155 cm at these coordinates
  -> positions that differ by one bit get different keys
```
结论（`World_x_m0_bit.log` / `World_x_m1_bit.log`，两者常驻都是 5324 区块）：
```
LOD0  : internal edges=9201072  -> RESULT WATERTIGHT
LOD<=1: internal edges=13555326 -> RESULT WATERTIGHT
LOD<=2: internal edges=22199935 -> RESULT WATERTIGHT     （与旧的 1/1024 基线逐字相同）
```
也就是比旧上限细约 400 倍仍然水密，且与法线来源无关。控制台：`VoxelTerrain.SelfTest [maxLod] [detail] [quantum]`
与 `AutoSelfTest … [quantum]` 的 clamp 已放开到 `-1 … 1048576`（`AutoSelfTest` 里 `0` = 保持当前值）。

最后一次重跑（本轮所有改动后的构建，`World_x_final_64.log`，出厂 `1/64`）与基线逐字相同：
```
LOD0 9201020 / LOD<=1 13555247 / LOD<=2 22199875  -> RESULT WATERTIGHT（两次 SelfTest 都如此）
Volume overlap: none (resident chunks=5324) -> RESULT CLEAN
NormalCheck: mean=0.000 deg, 100.00 %, surface steps 625160 / 15563653 (4.02 %) -> NORMALS ARE GEOMETRY-TRUE
```

**3. 边表：预算覆盖真正的预留量，并且事后实测**
`EstimatedEdges = SumTris * 3 / 2`，预留 `EstimatedEdges + max(1024, EstimatedEdges/4)`（+25 %），与预算比较的是
这个预留量，因为 `Reserve()` 才是提交内存的动作；预算是 `commit 余量 − max(256 MiB, MemoryGuardReserveMB)`，
安全边际与流送护栏同源。填完后实测：
```
SelfTest watertight edge table: reserved 27764932 entries, 22199935 used, arrays 1.10 GiB,
  process commit +1.11 GiB (42.8 B per entry reserved, 53.6 B per entry used), physical working set
  +1.10 GiB -> this pass stayed inside physical memory, against a model of 48.0 B/entry and a budget of 3.04 GiB
```
实测每个已用条目 53-56 B，即 48 B/条目的模型偏乐观 10-15 %，被 25 % 的预留覆盖。mode 1 在出厂半径下现在拿到
完整 LOD≤2 结论（22 446 166 条内部边，`World_x_m1_64.log`；最严探针下 22 199 935，`World_x_m1_bit.log`）——
以前收窄到 LOD≤1 是预算少留了。

**4. `bWillPage` 那条警告在这台机器上结构性不可达（已核实，不是遗漏）**
它比较的是*空闲物理*，而允许这次通过的预算是*空闲 commit* 减边际；本机每次护栏采样都是 commit 更紧
（`system headroom commit 2.77 GiB, physical 3.03 GiB`，`World_x_m1_bit.log`），所以预算允许的表一定也装得进空闲内存。
它在页面文件远大于空闲内存的机器上才会触发。历史上那次崩溃是 commit 耗尽（`页面文件太小`），不是换页。
可观察的一半（事后“有没有待在物理内存里”）本轮每次都是“待在物理内存里”。

**5. `NormalCheck` 对 `NormalSource 1` 重新变得有效**
新增按位共用边普查：`FVertexPosKey` / `FEdgePosKey`（文件作用域匿名 namespace）把三角形边按端点的 float 位模式
配对，按二面角分 `<5 / 5-15 / >=15 deg` 三档。mode 1 的“存储法线步长”列按构造就是 0（没有顶点被两个面共用），
所以那列读 `0 / 15563653 (0.00 %)` 而不再是没意义的 `0 / 0`；mode 1 该读的是普查：
`NormalCheck LOD2: shared edges (keyed on position bits)=8554926 dihedral <5=4805151 5-15=2793410 >=15=956365 mean=7.13 deg`。
存储法线 vs 几何仍是 `mean=0.000 deg / 100.00 %`。

**6. MSVC 的两条教训（写进注释）**
局部类里的 `friend GetTypeHash` 不能被另一个局部类可靠解析（C4813 / C2689 / C2665）：跨局部函数作用域用的
可哈希结构必须放在文件/namespace 作用域。`const FPlatformMemory::FStats After = FPlatformMemory::GetStats();`
不合法（C2039），写 `const auto After = …`。

**7. 问题边报告新增形状信息**：`problem edges per chunk: 1=%d 2-10=%d 11-100=%d >100=%d`（排在最差十个区块之前）。
一次都没有问题边的运行不会打印它（那是故障路径），所以本轮没有它的实测样本 —— 这是已知缺口，不是未接线。

**未做 / 下一步**：编辑器里的目视对比（`StreamingMaxLOD 0` vs `2`、`NormalSource 0` vs `1`）仍需人工做一轮并截图；
`DispatchVegetationTask(Key, Mesh)` 仍是注释状态（植被管线未接线，`slope census` 只是预测它将来会剔除多少）；
transition 宽度仍未暴露成属性（`VoxelLOD::TransitionWidthL0(LOD)` 是单一来源）。

## 之前一轮 / Earlier session digest (2026-12-06 早段 — 统一 crossing、严格探针转绿、AutoQuit)

**状态**：插件在 UE5.8 下编译通过（`Result: Succeeded`，无新 warning）；出厂 `1/64` 回归与严格 `1/1024`
探针**都全绿**；文档（en + ch 成对）已同步；本轮改动分两个 commit 入库（代码一个、文档一个）。

**1. `Eps` 皮肤边距的单位错误（`RunWatertightCheck` 的 `OnSkin`）**
`const double Eps = Quantum * 2.0` → `2.0 / Quantum`。`Quantum` 的单位是“每 cm 的量化步数”，所以
`Quantum * 2` 在 1024 步/体素下是几百 cm 宽的一条带 —— 它把 LOD 皮层（粗/细接缝正好所在的位置）当成
“区域切割边界”跳过了。现在它是两个量化步。检查日志里的 `skipped boundary edges` 因此才是真的边界。

**2. 出厂 `1/64` 回归重跑（`Saved/Logs/World_epsfix2_64.log`）**
```
-ExecCmds="VoxelTerrain.AutoSelfTest 95 2 2 10 64, VoxelTerrain.AutoNormalCheck 2 8, VoxelTerrain.AutoQuit 185"
  engine exited with status 0
  Volume overlap: none (resident chunks=5324) -> RESULT CLEAN
  LOD0 / LOD<=1 / LOD<=2 -> RESULT WATERTIGHT        (两轮都是，9 201 020 / 13 555 247 / 22 199 875 内部边)
  NormalCheck: mean=0.000 deg, 100.00 % verts == 自己的 face 平均, 0 chunks never touched
               -> RESULT NORMALS ARE GEOMETRY-TRUE
  AutoQuit: ending the session, 5324 resident chunks
```

**3. 严格 `1/1024` 的 `cracks=4 / 48` —— 不是 Eps 造成的，已经修掉**
先重跑确认（`World_epsfix_1024.log`）：cracks 仍然是 4（LOD≤1，1 个问题区块）/ 48（LOD≤2，9 个）。
明细把性质说清楚了：同一条接缝边，LOD0 chunk `(11,−8,−3)` 存的是 `(74 104.3516, −51 200, −18 000)`，
LOD1 chunk `(5,−5,−2)` 存的是 `(74 104.3438, …)` —— 差 0.0078 cm，在 ~740 m 处正好是 1 个 float ulp，
而 1/1024 的量化格宽 0.0488 cm，于是两侧落到了格线两边。拓扑没错，是两次舍入。

修法是“把 crossing 搬到共享的 LOD0 格点空间里去解”：
- `VoxelLODUtil.h` 新增 `L0OriginVector(const FChunkKey&)` 与 `L0Global(const int32 Local[3], const FIntVector& Origin, double Out[3])`；
- `GenerateRegular` / `GenerateTransitionFace` 的参数由 `const FVector3f& ChunkWorldOrigin` 改成
  `const FIntVector& ChunkOriginL0`，`GenerateRegularPartial` 两个都要（cm 那个只留给把顶点映射回单元索引的过滤器）；
- 两条路径都是：端点先 `L0Global` 抬进共享空间 → `CrossingT` → `LatticeLerp(..., VoxelSize)`，
  只向 float 舍入一次、且是在最终量级上；网格输出的坐标已经是组件空间的绝对坐标；
- `SpawnChunkAsyncTask` 里那个 `P += Offset` 循环删掉了（UV / Bounds 仍在那里算）。

结果：`1/1024` 在 LOD0 / LOD≤1 / LOD≤2 全部 `RESULT WATERTIGHT`（9 201 072 / 13 555 326 / 22 199 935 内部边），
而 `1/64` 的三个数字一位都没变 → 出厂几何无回归。`quantum 1024` 从此是一个可用的回归级别。

**4. `VoxelTerrain.AutoQuit <seconds>`（默认 10）/ `ScheduleQuit(double)` / `QuitDueTime`**
`-ExecCmds` 只在启动时执行一次，排定的检查一分半之后才跑，之后进程永远 tick —— 以前 headless 回归只能
`taskkill`，结论也丢了。现在 `StreamTick` 在 `QuitDueTime` 调 `GEngine->Exec(GetWorld(), TEXT("Quit"))`
（API 已对照 UE5.8 `Engine/Engine.h` 的 `UEngine::Exec(UWorld*, ...)` 核实）。回归脚本：
`Tools/_scratch/uerun.sh "<ExecCmds>" <log 名> [秒]`，它会把引擎退出码写进 wrapper 文件。

**5. 顺带收尾的三件小事**
- `ProcessCollisionQueue` 上方写明了“碰撞只走 LOD0 key”是设计而不是遗漏（LOD>0 stub 渲染的是同一片地面，
  给它物理体就是同一表面双重碰撞），并说明要让角色走在粗环上该怎么做。
- 旧的 `VoxelTerrain.AutoSelfTest: no UVoxelTerrainComponent in the world.` 噪声：本轮四次运行
  （`World_epsfix2_64` / `World_epsfix_1024` / `World_sharedspace_64` / `World_sharedspace_1024`）计数都是 0，
  早先那批日志里的出现来自还没加 `IsValid && !IsTemplate() && GetWorld() == World` 过滤的年代。已关闭。
- `Tools/__pycache__/` 进 `.gitignore`（根目录那个 4.3 MB 的 `pi-session-*.html` 会话导出保留在原处，
  已被 git 忽略 —— 它是上一轮明确决定“忽略但留着”的产物）。

**6. 提交后的复验（commit `e110a22` + `3eaa55c` 之后跑的）**
编译：`touch` 三个改过的 .cpp 后重新构建（`Tools/_scratch/build17.txt`），UBA 重编 `Module.VoxelTerrain.cpp`
并重链 `UnrealEditor-VoxelTerrain.dll`，`Result: Succeeded`，插件零 warning / 零 error。
两项回归在新链接出来的二进制上重跑（`Saved/Logs/World_verify_64.log` 与 `Saved/Logs/World_verify_1024.log`）：
引擎退出码均为 0，`Volume overlap: none (resident chunks=5324) -> RESULT CLEAN`，`1/64` 三级 WATERTIGHT
（9 201 020 / 13 555 247 / 22 199 875）与 `1/1024` 三级 WATERTIGHT（9 201 072 / 13 555 326 / 22 199 935），
与文档里的数字逐字一致，NormalCheck 也是 `100.00 %` / `RESULT NORMALS ARE GEOMETRY-TRUE`。
*决定性：把两份日志的 `LogVoxelTerrain` 全部输出逐行 diff，`World_sharedspace_64` 与 `World_verify_64`
只有一行不同——`NormalCheck memory`（6.97 / 11.53 对比 7.00 / 11.51 GiB），那是操作系统读数，
以运行会有百分之几 GiB 漂移。文档里已写明哪个数字可复现、哪个不会。*
日志里与插件无关的固定噪声（每一跑都一模一样，包括归档里最早的日志）：13 条
`LogAutomationTest: Error: Condition failed`（引擎自带内容测试，在 `Initializing Engine...` 之前）与
5 条 `LogPython: Error`（引擎的 `ToolsetRegistry/Content/Python/init_unreal.py` 找不到 `unreal.PythonTestRunner`）。
`LogVoxelTerrain` 里没有任何 Error。

*移动场景也重跑了（区块网格化顺序不同，这是共享格点空间最该出问题的地方）：*
- `AutoMoveView 1200 600 0 12 34 4` + `AutoSelfTest 175 1 2 10 64` + `AutoQuit 215`（走完 34 步、稳定后检查）：
  CLEAN + 三级 WATERTIGHT（9 248 332 / 14 111 903 / 22 535 858）+ NORMALS GEOMETRY-TRUE（`World_verify_walk64.log`）。
- `AutoMoveView 2400 1200 0 12 22 3` + `AutoSelfTest 95 2 2 10 1024` + `AutoQuit 165`：两轮都是 CLEAN +
  三级 WATERTIGHT（9 924 224 / 14 999 526 / 23 286 230）（`World_verify_move_1024.log`）——行走后常驻的是
  另一批区块，所以边数与静止时不同，但同一次运行的两轮逐位一致。
- 顺便发现一个文档缺口：如果在移动还在进行中做检查（如 `AutoSelfTest 95` 碰上一个跑到 144 s 的行走），会得到
  `stuck under finer window=108 → RESULT OVERLAP` 与 `cracks=3 344 / 6 802 → RESULT BROKEN (STREAMING NOT SETTLED)`，
  而 LOD0 仍 WATERTIGHT。对照归档里修复前的同一段行走（108 / 5 230 / 9 078）形状完全相同，所以那是卸载松弛 +
  常驻集正在更新，不是接缝缺陷。已在故障排查 §2.1 与 Configuration_Reference §8/§9 写成规则：`AutoSelfTest` 要排在最后一个
  `AutoMoveView` 步之后并留稳定时间。

**仍然在容差下面的东西（下一轮的候选，不是 bug）**
crossing 参数是从两端权重解出来的：同一条边从另一端算的是 `-WB/(WA-WB)` 而不是 `-WA/(WB-WA)`，两者差约
一个 ulp 的 `t`（~1e-6 cm，比 1/1024 的 0.0488 cm 小四个数量级）。要再把探针收紧一档，就得把 crossing 写成
与方向无关的加权平均 `(WB·PA − WA·PB) / (WB − WA)`（IEEE 的减法与除法对符号反对称，所以那样写两端必然逐位相同）。

## 之前 / Earlier session digest (2026-12-05, streaming + normals + LOD3 + docs)

**状态**：静止与移动两种场景都跑绿；法线源、编辑代价、LOD3 三件事有实测结论；中英文档已按新基线更新；
`Saved/Logs` 里的迭代快照已归档到 `Saved/Logs/_archive/`。**改动尚未 commit。**

**修掉的两个真 bug（都在 `VoxelTerrainComponent.cpp` 的卸载规则里）**
1. “resident parent” 检查写成 `Key.LOD > 0`，LOD0 被排除 → 只靠 1 格 slack 活着的 LOD0 子区块与它的粗父区块
   同时驻留，同一份地面被网格两次（旧 `32 partial overlap` 变成 `partially overlapped=68 + cracks=1194`）。
   去掉 `Key.LOD > 0` 后 `Volume overlap: none`。
2. `if (bInsideWindow && !bInsideResidentParent)` 完全不看 idle timer；最外层 LOD 没有更粗父区块 → 一圈窗口外
   网格永不卸载（`SelfTest LOD2: resident outside its window=184`），把 region 外皮肤撑大，窗口边缘开面不再是
   boundary → `cracks=1311 RESULT BROKEN`。改成 `bInsideWindow && bStrictlyInside && !bInsideResidentParent`
   才无条件保留（顺带修了 `bInsideWindow` 的 `break` 早于 strict 判断的顺序）。184 → 0，cracks 归零。

**新的全绿基线**（`Saved/Logs/World_final_settled2.log`，干净机器，进程已确认退出）
```
-ExecCmds="VoxelTerrain.AutoSelfTest 95 2 2 10 64, VoxelTerrain.AutoNormalCheck 2 8"
  Volume overlap: none (resident chunks=5324) -> RESULT CLEAN
  LOD0 / LOD<=1 / LOD<=2 -> RESULT WATERTIGHT   (三个 LOD 的 resident outside its window 都是 0)
  NormalCheck: mean=0.000 deg, 99.98 % verts == 自己的 face 平均, 0 chunks never touched
               -> RESULT NORMALS ARE GEOMETRY-TRUE
  NormalCheck memory: resident meshes=5324 verts=7651024 used 7.00 GiB physical, peak 11.52 GiB virtual
```
移动场景同样干净：`World_move_fix2.log`、`World_moving_stress_fix.log`（移动中检查会打
`(STREAMING NOT SETTLED)`，那是流送状态，不是网格缺陷）。

**新增的诊断（已固化进代码，不是临时补丁）**
- `VoxelTerrain.AutoMoveView <dx> <dy> [dz] [delay] [repeat] [step]` + `AddPendingViewMove()` / `PendingViewMoves`
  —— 命令行也能移动相机，行走流送从此可复现。
- `FTransvoxelMesher::FPartialTimings` / `GetPartialTimings()` / `ResetPartialTimings()`；
  `VoxelTerrain.BenchEdit <radiusCm> <iterations> [delaySec]` + `ScheduleBenchEdit()`（延迟到流送好之后）。
- `NormalCheck` 新增 `slope census`（`Z<=0.5 / Z<=0.25 / Z<=0`）与 `NormalCheck memory` 行。
- 每 LOD 的驻留索引范围 + “窗口外驻留数”诊断行；`CountUnsettledChunks()`（Missing / PendingUnload）。
- watertight 边表改 32 位区域相对 key + `EstimatedEdges` 预留 + 装不下时给明确结论而不是崩（原先 1235 MiB OOM）。
- 修了自己的测量 bug：`NormalCheck` 的 `Cross(P1-P0, P2-P0)` 指向实体内部，所有法线读起来 ~180° 偏
  （139.83 / 143.46 / 147.23 deg）；改成 `Cross(P2-P0, P1-P0)`。

**三个结论（有数字，已进文档）**
- `NormalSource 1`（`ApplyFlatFaceNormals`）会**复制顶点**：同一组 1 440 332 三角形从 741 184 顶点变 4 320 996
  （3.00/tri vs 0.51）；出厂半径下 9.66 GiB physical / 15.74 GiB peak virtual，连 49 KB 都分配不出来。
  结论：**保留为着色选项，不作默认**；而且它的 `NormalCheck` coplanar-edge 那趟失效（`flat edges = 0 / 0`）。
- 编辑代价：16 次 300 cm 笔刷 = `NormalSource 0` 62.2 ms（3.9 ms/edit，其中 shading 4.2 ms）vs
  `NormalSource 1` 185.4 ms（11.6 ms/edit，shading 只有 3.3 ms，但要复制的顶点是 3 倍）。
- LOD3 不划算：`StreamingMaxLOD=3` → resident 5324→7286、LOD0 窗口 3200→4608 格 95 s 未填满、申请 858 MiB OOM；
  radius4 下 4300 vs 2694 chunks。文档明确“流送到 `VoxelLOD::MaxLOD=3` 不支持”。

**文档已同步（en + ch 成对）**：`Architecture_and_Performance` §2/§4/§5、`Troubleshooting_and_Limitations`
§2.1/§2.2、`Configuration_Reference`（旧样本日志 `chunks=439` 已全部换成新基线，并补 `AutoMoveView` /
`BenchEdit` / `NormalCheck` 新参数）、`C++_API_Reference`（新增「调试与测量入口」表 + `FPartialTimings`）。

**植被**：仍未接线。slope census 只是把将来会被 `Normals[i].Z <= 0.5f` 剔除的那个人口先量出来
（LOD0：`rejected Z<=0.5=867600 (27.46 %)`）。

---

## 会话摘要 / Session digest (compressed)

**状态**：Python 仿真已完成并全绿；C++ 移植已写完并通过 UE5.8 编译；尚未在编辑器里跑过一次。

**Python（真值来源，已完成）**
- `Tools/tv_lod3.py` 14/14、`tv_lod_suite.py` 28/28、`tv_lod_suite2.py` 30/30、`tv_lod_corner.py` 4/4 PASS。
- 关键常量：`GRID_BIT=[0,1,2,7,8,3,6,5,4]`、`COARSE_SRC=[0,2,6,8]`、`TRANSITION_WIDTH_HALF=True`、
  `TRANS_FLIP_BASE=False`、`TANGENT={0:(2,1),1:(1,2),2:(0,2),3:(2,0),4:(1,0),5:(0,1)}`。
- 校验方法：无向边必须正好用两次且方向相反；外边界边跳过；零面积三角形丢弃（`dedupe`）。

**C++（已写、已编译，未验证）**
- `VoxelLODUtil.h`：策略头（7 条 watertight 规则 + `BuildLODWindows`/`IsCoveredByFiner`/
  `FineFaceChunks`/`ComputeTransitionMask`/`TransitionWidthL0`/`LatticeLocalL0`/
  `FTransitionFineFace`(129²)/`BuildFineFace`/`PlaneWeight`）。
- `TransvoxelMesher.cpp`：`GenerateRegular(..., LOD, TransitionMask, FineFaces, ...)` —
  保留外层规则层只缩放、逐格点 primary/secondary、边界权重取细采样、丢零面积；
  `TransitionMask==0` 时算术与旧 LOD0 完全一致。补 `ComputeVoxelVertexColor` 定义（原缺）。
- `TransvoxelTransition.cpp`：slab 重写；**绕序修正**=表高位置位→保持表序，未置位→翻转
  （旧代码相反，是 bug）。
- `VoxelTerrainComponent.*`：`StreamingMaxLOD`(默2，0=旧行为)、`LODShellChunks`；窗口化流送；
  `FChunkMeshJob`/`BuildChunkMeshJob` 快照细邻居；mask 变化自动重建；`ApplyEdit` →
  `InvalidateCoarseChunksInBox`；`SelfTestWatertight()` + 控制台 `VoxelTerrain.SelfTest`。

**下一步唯一动作**：编辑器里等流送稳定 → `VoxelTerrain.SelfTest` → 期望 `RESULT WATERTIGHT`；
再用 `StreamingMaxLOD=0` 对比 LOD0 无回归。失败排查顺序见下文 “What is still to do”。

## Where we are

The Python reference simulator `Tools/tv_lod3.py` is now **validated**: it generates a full
multi-LOD mesh (LOD0 + LOD1 + LOD2 + LOD3 windows, transition layers on coarse faces) and the
manifold checker reports **WATERTIGHT** for every tested configuration.

Validated runs:

- `Tools/tv_lod3.py` → `run_suite()` (14 window layouts, `python Tools/tv_lod3.py`)
- `Tools/tv_lod_suite.py` → 28 cases (14 layouts x 2 transition widths) → `28/28 watertight`
- `Tools/tv_lod_suite2.py` → 30 cases (widths half / cell-1 / zero, terrain + isosurface
  exactly tangent to the LOD interface planes, LOD chains up to LOD3) → `30/30 watertight`
- `Tools/tv_lod_corner.py` → new corner / edge stress suite: isosurface features placed exactly
  on chunk corners, on face planes, tangent to the lines where two or three transitioned faces
  of the same coarse chunk meet, plus one huge tangent box → `CORNER SUITE: PASS` (4/4).
  This is what proves the per-vertex primary/secondary rule needs no extra corner handling.

No simulator blockers remain.

## Key validated policy (this is what must be ported to C++)

All coordinates below are LOD0 voxels. LOD `L` voxel size = `2^L`; a LOD-L chunk index `k`
covers LOD0 chunk indices `[k*2^L, (k+1)*2^L)`.

1. **Windows** (`build_windows`): every LOD window is a box aligned to 2 in its own chunk
   units, so a coarse chunk is never *partially* covered by the finer window.
2. **Chunk selection** (`covered_by_finer`): a LOD-L chunk is dropped only when the LOD-(L-1)
   window covers it completely. Otherwise it is kept and meshed at its own LOD.
3. **Transition face test** (`transition_mask` / `fine_face_keys`): a face of a LOD-L chunk
   carries a transition layer iff the **4** LOD-(L-1) chunks on the far side of that face
   plane are loaded. `fine_face_keys` uses `idx[axis] = k*2 + (2 or -1)`,
   `idx[uax] = k*2 + qu`, `idx[vax] = k*2 + qv` with `qu,qv in {0,1}`.
4. **Transition layer = one-cell-thick slab** on the coarse face (Lengyel §4.5), `CH x CH`
   transition cells. Each cell has 13 samples but only 9 independent ones:
   - the 3x3 full-resolution grid on the shared plane, sampled from the LOD-(L-1) chunks
     (`M = 2*CH+1` samples per row), corner `k` at `(u,v) = (k%3, k/3)`;
   - the 4 half-resolution corners **copy the full-resolution corner values**
     (`COARSE_SRC = [0,2,6,8]`) → 9-bit case index.
   - Case bits: `GRID_BIT = [0, 1, 2, 7, 8, 3, 6, 5, 4]` (derived from the tables by
     `Tools/derive_bits.py`, which also confirmed the plane edge pairs
     `[(0,1),(0,3),(1,2),(1,4),(2,5),(3,4),(3,6),(4,5),(4,7),(5,8),(6,7),(7,8)]`
     and half-res pairs `[(9,10),(9,11),(10,12),(11,12)]`, no mixed pairs).
5. **Primary / secondary vertex positions** (thesis §4.4 + eq. 4.2/4.3) — this is the rule
   that finally made everything watertight. `lattice_point_pos(lat, mask, lod)`:
   a boundary lattice point is moved inward (secondary position, `width` from the plane)
   **only if every chunk face that point lies on is transitioned**; if any face it lies on is
   shared with a same-LOD neighbour, the primary (unscaled) position is used so both
   neighbours agree exactly. Full-resolution face vertices are never moved.
   Transition half-res corner positions use the **same** function as the regular mesher.
6. **Transition width** (`transition_width`): half a coarse cell (`(1<<L)/2`, i.e. one
   LOD-(L-1) voxel) — `TRANSITION_WIDTH_HALF = True`. Width `0` and `cell-1` also validate,
   so width is a free parameter.
7. **Winding**: `TRANS_FLIP_BASE = False` → reverse the table triangle order when the table's
   high bit (`cf & 0x80`) is **not** set; use table order when it is set. Same convention as
   the regular mesher.
8. **Degenerate triangles**: where a transition layer collapses to zero thickness (a layer
   border row whose tangent face is shared with a same-LOD chunk), flat transition cells
   produce zero-area triangles. They must be dropped (`dedupe()`); dropping them is what makes
   the manifold test pass. **The C++ mesher must skip zero-area triangles too.**
9. Face/tangent convention matches `VoxelLOD::TangentAxes`: `TANGENT = {0:(2,1), 1:(1,2),
   2:(0,2), 3:(2,0), 4:(1,0), 5:(0,1)}`, `(U, V, outward normal)` right-handed.

## Files changed this session

- `Tools/tv_lod3.py` — rewritten transition model (slab + scaled boundary lattice),
  per-vertex primary/secondary positions, `dedupe()`, manifold check with outer-boundary
  skipping (both manifold and winding parts), `run_suite()`, `TRANS_FLIP_BASE = False`.
- `Tools/tv_lod_suite.py`, `Tools/tv_lod_suite2.py` — new validation suites.
- `Tools/derive_bits.py` — derives `GRID_BIT` + edge-pair classification from the tables.
- `Tools/dbg3..dbg14.py` — throwaway debug scripts (fine to delete).
- `Tools/lengyel.txt`, `Tools/tv_paper_text.txt` — extracted reference text
  (from `Lengyel-VoxelTerrain.pdf` via `pdftotext -layout`, and the Transvoxel HTML).

## C++ port — written this session, compiles clean, not yet validated in editor

The policy above is now implemented in the plugin. The plugin **builds with UE 5.8**
(`Result: Succeeded`, no warnings).

### `Source/VoxelTerrain/Public/VoxelLODUtil.h` (rewritten)
Mirror of the simulator policy, with the seven watertight rules written out as a header
comment. `BuildLODWindows`, `FLODWindow::Covers`, `IsCoveredByFiner`, `FineFaceChunks` (4
finer chunks per face), `CoarseNeighbour`, `ComputeTransitionMask` (callable-based),
`TransitionWidthL0` (= `Step(LOD) >> 1`), `LatticeLocalL0` (per-lattice-point
primary/secondary), `FTransitionFineFace` (129x129 int8 face samples for ChunkSize 64),
`FTransitionFaceData`, `BuildFineFace`, `PlaneWeight`.

### `TransvoxelMesher.h` / `TransvoxelMesher.cpp`
- `GenerateRegular(Chunk, VoxelSize, LOD, TransitionMask, FineFaces, ChunkWorldOrigin, Out)`:
  keeps the outermost regular cell layer (never skips it), moves a boundary lattice point onto
  the half-resolution plane only when every face touching it is transitioned
  (`VoxelLOD::LatticeLocalL0`), takes boundary corner weights from the fine face samples
  (`VoxelLOD::PlaneWeight`) so the plane is sampled identically by the slab, the regular cells
  and the fine chunk, and drops zero-area triangles. With `TransitionMask == 0` (LOD0) it uses
  the original integer lattice arithmetic, so the LOD0 path is unchanged.
- `ComputeVoxelVertexColor` now has a definition in `TransvoxelMesher.cpp` (the transition file
  only had a declaration before, which was a link error).

### `TransvoxelTransition.cpp` (rewritten)
Slab of `ChunkSize x ChunkSize` transition cells per transitioned face:
3x3 fine plane samples (129 per row), 9-bit case via `TransitionGridBit = {0,1,2,7,8,3,6,5,4}`,
half-res corners copied from plane corners `TransitionCoarseSource = {0,2,6,8}`, separate
plane / half-res edge caches (the tables have no mixed pairs), half-res corner positions through
`LatticeLocalL0`, zero-area triangles dropped, and winding = table order when the table high bit
is set / reversed when it is not — which is `TRANS_FLIP_BASE = False`, **the opposite of the old
code in this file** (that flip was a real bug).

### `VoxelTerrainComponent.h` / `.cpp`
- New properties: `StreamingMaxLOD` (default **2**, set 0 to reproduce the old single-LOD
  behaviour) and `LODShellChunks` (default 2).
- `StreamTick_Implementation`: builds aligned LOD windows around the camera, skips chunks
  `IsCoveredByFiner`, requests per-LOD budgets, unloads by "outside your own LOD window
  (relaxed by one chunk) for longer than `UnloadDelay`", and rebuilds coarse chunks whose
  transition mask changed (`RebuildChunksWithChangedTransitionMask`).
- `FChunkMeshJob` + `BuildChunkMeshJob`: snapshot of the resident finer chunks (deduplicated,
  per-face slot table) taken on the game thread, so the worker never reads streaming state.
  A request is deferred one tick when a finer neighbour it needs is still in flight.
- `SpawnChunkAsyncTask` now meshes regular cells + one slab per masked face, and records
  `ChunkTransitionMasks` so a later mask change is detectable.
- `ApplyEdit` calls `InvalidateCoarseChunksInBox(MinGrid, MaxGrid)`: an edit changes the halo
  data a neighbouring transition layer was sampled from, so those coarse chunks are re-meshed.
- `SelfTestWatertight()` + console command **`VoxelTerrain.SelfTest`**: the engine-side mirror
  of `tv_lod3.py::check()`. Walks every resident chunk mesh, quantizes positions to 1/1024
  voxel, counts undirected edges (1 = crack, >2 = overlap, twice-same-direction = winding),
  skips edges whose both endpoints sit on the outer skin of the loaded region, and logs
  per-LOD triangle counts.

## First engine run result (headless `-game`, 2026-12-05 03:00) — BROKEN

Run command that works from the CLI (the game does not exit by itself, kill it manually):

```
"D:/Program Files/Epic Games/Engine/UE_5.8/Engine/Binaries/Win64/UnrealEditor.exe" \
    D:/Work/World/World.uproject -game -unattended -ExecCmds="VoxelTerrain.AutoSelfTest 25 4"
# read Saved/Logs/World.log (it flushes per line; -stdout is block-buffered when redirected)
taskkill //IM UnrealEditor.exe //F
```

Log output:

```
StreamTick: first tick (LOD0 radius 8 x 2 chunks, MaxLOD=2, shell=2, resident chunks=0)
SelfTest watertight: chunks=1838 (LOD0 tris=2849281, LOD1 tris=738511, LOD2 tris=1979438, coarse-with-slab tris=937903)
SelfTest watertight: internal edges=8332261 skipped boundary edges=2018
SelfTest watertight: cracks=15170 overlaps=26490 winding=10 -> RESULT BROKEN
```

Reading of it:

- Streaming + multi-LOD generation clearly works (1838 chunks, all three LODs, ~0.94 M triangles
  belong to coarse chunks that carry slabs).
- 41,670 problem edges out of 8,332,261 internal edges = **0.5 %**, so this is a *localized* seam
  fault at the LOD interfaces, not a global field mismatch (a wrong coarse field would break every
  seam edge).
- Suspicious: LOD2 triangles (1.98 M) are far more than LOD1 (0.74 M). With `LOD0RadiusChunksXY=8`
  the LOD-2 window seems to reach 4x further in world space instead of the same radius — check
  whether `BuildLODWindows` scales the radius in *chunk* units instead of *world* units.

## Two real bugs found and fixed (same run, 03:15 / 03:18)

1. **`FLODWindow::Covers` shifted by the wrong amount** (`Lo[a] << (LOD - Key.LOD)` instead of
   `Lo[a] << LOD`, plus the guard `if (Shift <= 0) return false`). Because a covering window is
   always finer, `Shift` was negative and the function **always returned false**, so
   `IsCoveredByFiner` never dropped anything: coarse chunks were meshed straight on top of the
   fine region. That was the "区块重叠" the eye saw. Fixed in `VoxelLODUtil.h`: guard is now
   `if (LOD >= Key.LOD) return false;` and each side shifts by its own LOD.
2. **Covered coarse chunks were never unloaded** (the unload pass only tested "outside my own
   LOD window"). Added `IsCoveredByFiner(Key, Windows) && FinerChunksPresent(Key)` to the unload
   pass; `FinerChunksPresent` keeps the chunk until its 8 finer children are resident or requested,
   so the fix cannot punch a hole.

Also raised the streaming budget (`MaxRequestsPerTick` 8 → 12, coarse shells no longer get half of
it) because a half-filled window shows up as cracks, and added a periodic `StreamDiag` log that
prints each LOD window's extent, cell count, `covered-by-finer`, `need` and `resident`.

## Current engine numbers (settled, `-game`, LOD0Radius 8x8x2, MaxLOD 2, shell 2)

```
StreamDiag LOD0: window [-8..10)x[-8..10)x[-2..4) cells=1944 covered-by-finer=0   need=1944 resident=1944
StreamDiag LOD1: window [-6..8)x[-6..8)x[-4..4)  cells=1568 covered-by-finer=243  need=1325 resident=1325
StreamDiag LOD2: window [-6..6)x[-6..6)x[-4..4)  cells=1152 covered-by-finer=196  need=956  resident=956

LOD<=0 : internal edges= 6,349,149  cracks=0   overlaps=7   winding=0
LOD<=1 : internal edges=11,237,481  cracks=3   overlaps=10  winding=0
LOD<=2 : internal edges=19,760,638  cracks=42  overlaps=21  winding=0
```

Progress: overlaps 49,704 → 21, cracks 23,295 → 42, winding errors gone (confirms the
`TRANS_FLIP_BASE = False` winding choice). `covered-by-finer` matches the hand calculation from
the window algebra (243 for LOD1, 196 for LOD2), which confirms the window/coverage algebra is
now identical to `tv_lod3.py`.

## Remaining residue to chase (next session)

1. ~~LOD0 overlaps~~ fixed (never-zero weights).
2. ~~volume/chunk overlap~~ fixed (`Covers` + unload); `RunVolumeOverlapCheck` reports CLEAN.
3. ~~Remaining **cracks = 6**~~ fixed: they were the degenerate-slab-triangle filter, not a window
   bound rule. See the "SOLVED ... zero-area filter" section. The 1e-3 cm interface disagreement
   between the two mesher paths is still there (float, cosmetic).
4. Transition width is still hard-coded to half a coarse cell; the knob exists in the Python
   reference only.
5. **cracks = 46** (3 already at LOD<=1): the T-junction described above. Reproduce the same
   face in `Tools/tv_lod3.py` (same window sizes, a feature crossing `X = -51200`) and diff the plane
   triangles against the engine's dump to find which triangulation is wrong.
3. `ApplyEdit` writes weights directly and can still produce exact zeros; the never-zero rule is
   only applied in `GenerateChunk` so far.
4. `VoxelTerrain.AutoSelfTest` still prints a stray `no UVoxelTerrainComponent in the world.`
   warning (the exec command appears to run twice, once against a world without the component).

## LOD0 residue solved (never-zero weight)

The 7 LOD0 "overlaps" were not a streaming bug. The detail dump showed all 4 users of each flagged
edge living in one chunk, with **both endpoints on exact lattice points**, e.g.

```
edge (-900,-2600,2000) - (-800,-2600,2000): used 4 times, direction sum 0
  tri 13832: (-900,-2600,2000) (-800,-2500,1991.358) (-800,-2600,2000)
  tri 13827: (-900,-2600,2000) (-800,-2600,2000)     (-800,-2700,2014.118)
  tri 13825: (-900,-2700,1900) (-900,-2600,2000)     (-800,-2600,2000)
  tri 13823: (-800,-2700,1953.846) (-800,-2600,2000) (-900,-2600,2000)
```

Cause: `GenerateChunk` quantises density to `int8` with `RoundToInt(W * 127)`, so a lot of samples
land on **weight 0 exactly**, i.e. the isosurface runs through a lattice corner or along a whole
lattice edge. Four cells then meet on that edge and each emits triangles: a genuine local
non-manifold. Fix in `VoxelGenerator.cpp`: `if (FinalWeight == 0) FinalWeight = (W >= 0.f) ? 1 : -1;`
(never-zero weights, same trick the Python reference uses with `4 * min(feats) + 1`; moves the
surface by at most half a quantisation step).

Result (`VoxelTerrain.AutoSelfTest 85 1 2 8`):

```
LOD<=0 : internal edges= 6,543,131  RESULT WATERTIGHT
LOD<=1 : internal edges=11,554,699  cracks=3  overlaps=0  winding=0
LOD<=2 : internal edges=20,199,580  cracks=46 overlaps=0  winding=0
```

Overlaps are now zero at every level and the LOD0-only regression test is fully watertight.

## Volume overlap check + float tolerance (answers "LOD1 and LOD2 look overlapped")

Added `RunVolumeOverlapCheck()` (console `VoxelTerrain.OverlapCheck`, also runs first in the auto
self-test). It ignores triangles and asks the structural question: does a resident chunk share
volume with a resident chunk of a finer LOD? It also counts the dangerous "covered by a finer window
but its finer children never arrived" state, which can never be unloaded.

Result with a fully settled world (4225 resident chunks):

```
Volume overlap: none (resident chunks=4225) -> RESULT CLEAN
```

So there is no duplicated chunk volume anywhere; the earlier `Covers` bug was the whole overlap
problem and it is gone.

The watertight check's vertex tolerance is now configurable (`SelfTestQuantumPerVoxel`, console arg:
`VoxelTerrain.SelfTest [maxLod] [detail] [quantum]`, `VoxelTerrain.AutoSelfTest d r maxLod detail quantum`):

```
tolerance 1/1024 voxel : LOD<=1 cracks=3   LOD<=2 cracks=46
tolerance 1/64  voxel : LOD<=1 cracks=3   LOD<=2 cracks=6   (LOD0 still WATERTIGHT)
```

40 of the 46 were float noise. The pairs prove it - the two sides of the same interface edge differ
by 1e-3 cm and only fell on opposite sides of a rounding boundary:

```
LOD1 chunk (5,-1,-4) tri 2223 : (67000,-1969.0479,-51200) - (67200,-1951.8076,-51200)
LOD2 chunk (2,-1,-3) tri 4815 : (67000,-1969.0469,-51200) - (67200,-1951.8066,-51200)
```

That means the two mesher paths re-derive the same crossing through different arithmetic and do not
agree bit-for-bit. Cosmetic for now, but worth unifying later (one shared interpolation helper in
`TransvoxelMesher.cpp` / `TransvoxelTransition.cpp`, evaluated in double from the same two weights).
**Done on 2026-12-06 — and the unification was not enough by itself: the endpoints had to be lifted into
the shared LOD0 lattice as well. See the latest session digest for the measured before/after.**

The 6 real ones all sit on **window outer bounds** (`X = -51200` = LOD0 window Lo, `Z = -51200` and
`Y = 102400` = LOD1 window bounds) and they are the same shape every time: one side bridges a span
the other side subdivides, e.g.

```
LOD1 chunk (-6,7,-2) tri 2165 / 2191   vs   LOD2 chunk (-3,4,-1) tri 19459   on plane Y = 102400
```

That is the *coarse-to-coarse* case: the LOD1 chunk is not transitioned on that face (its finer
neighbours are outside the LOD0 window) while the LOD2 chunk is transitioned towards the same
neighbour, and the two sides then triangulate the shared plane differently. Next step: reproduce one
of those planes in `Tools/tv_lod3.py` (a feature crossing `Y = 102400`-equivalent) and diff the
plane triangles; then decide the rule for a transitioned coarse face whose neighbour face is
untransitioned.

Note: a visible "second surface layer" at an LOD interface would NOT be caught by either test, if it
comes from the transition slab itself (slab depth is half a coarse cell: 1 m at LOD1, 2 m at LOD2).
The Python reference validates zero-width slabs as watertight, so exposing transition width as a
property and trying 0 / 1 voxel is the quickest way to tell slab appearance apart from seam errors.

## What the remaining cracks looked like (analysed -> solved, see the zero-area filter section)

The detail dump for the 3 LOD<=1 cracks shows a **T-junction on an LOD0/LOD1 interface plane**:

```
edge (-51200,-38500,2109.375) - (-51200,-38400,2098.828): used 1 time, direction sum -1
  LOD1 chunk (-5,-4,0) tri 10000: (-51200,-38500,2109.4119) (-51300,-38600,2099.4084) (-51200,-38400,2098.8235)
  (the LOD0 neighbour instead has the bent chain (-51200,-38500,2109.4119) -> (-51200,-38411.1094,2100)
   -> (-51200,-38400,2098.8235), i.e. it subdivides the span the coarse side bridges)
```

So the coarse side emits a straight edge between two *fine-spaced* (100 cm apart) points on the
interface plane while the fine side has an extra vertex in between. Since the coarse vertices are
at fine spacing, that face is being treated as transitioned, but its plane triangulation does not
reproduce the fine chunk's boundary triangulation. Leads to chase, in order:

1. Compare, for one such face, the plane triangles emitted by `GenerateRegular` (boundary cell
   layer with `TransitionMask` set) against the fine chunk's boundary-cell triangles. The Python
   reference reproduces the fine triangulation exactly; the C++ side appears to bridge a span.
2. Check the 3x3 fine face indexing in `VoxelLOD::BuildFineFace` for faces whose fine neighbour
   offset is 1 versus 2 (`FineOffsetIndex`) - the reported faces sit on the LOD0 window's outer
   bound (`X = -51200` = window Lo), where the halo is read across a chunk border.
3. The `OnSkin` skip test in the checker is built from the union of *mesh* bounds, so an open edge
   just inside that AABB is reported rather than skipped; a per-window outer test would be exact.

## SOLVED (2026-12-05): the zero-area filter was the whole remaining crack — ALL LEVELS WATERTIGHT

Both mesher paths had `if (Cross.SizeSquared() < 1e-6f) continue;` ("drop zero-area triangles").
The Python reference (`Tools/tv_lod3.py::dedupe`) drops a triangle **only when two of its three
vertex positions coincide**. Collinear-but-distinct crossings are *kept* there and *dropped* in C++.
That difference is exactly the 6 remaining cracks.

Proof chain:

1. Python side is provably clean: `Tools/tv_lod_plane.py` enumerates all 2^9 sign patterns of one
   interface plane -> `PLANE SUITE: 512/512 watertight`; `Tools/tv_lod_fuzz.py` fuzzes multi-LOD
   layouts (random fields on the shared LOD0 lattice) -> `TOTAL BROKEN: 0`; `Tools/tv_lod_open.py`
   with engine-shaped asymmetric windows + full-extent terrain -> watertight with real transition
   triangle counts. So no watertight *rule* was missing.
2. Added engine-side dumps that print what the mesher itself sees (see "Diagnostics" below):
   `VoxelTerrain.DumpPatch` / `VoxelTerrain.DumpCells`, plus `VoxelTerrain.AutoDumpPatch` /
   `AutoDumpCells` which queue the dump to run *after* the last auto self-test pass (a plain
   `-ExecCmds` dump runs before streaming settles).
3. The dump of the cracked LOD1 chunk (-5,-4,0) face +X, cell `cu=63 cv=10` (case 263, class 3,
   flip 1, 4 vertices, tris `(0,1,2) (0,2,3)`), gives the three plane crossings
   `C = (-51200,-38400,2098.8235)`, `D = (-51200,-38411.1111,2100)`,
   `A = (-51200,-38500,2109.4118)`. `t_D = 8/9`, `t_A = 8/85`, `t_C = 84/85` ->
   `(D-C) = (-1/9, 1/85)` and `(A-C) = (-1, 10/85)` are **exactly proportional** (ratio `-85/9`):
   the slab triangle `(C,D,A)` is analytically degenerate -> the area test dropped it, while the
   LOD0 side keeps `D` (its triangles `(...,D,A)` and `(...,C,D)` are *not* degenerate) -> the three
   edges `C-D`, `D-A`, `A-C` each end up used once -> 3 cracks.
4. The same collinear triple shows on the LOD2 chunk (-3,4,-1) face -Y. From the dump of cell
   `cu=12 cv=0` (case 380, class 5), the three plane crossings of the cracked triple are
   `C2 = (25.16, 0)`, `B2 = (25, 4/19)`, `A2 = (24.4, 1)` in fine `(u,v)`:
   `(-4/25)(1) - (4/19)(-19/25) = -4/25 + 4/25 = 0` -> exactly collinear, and the three reported
   crack edges are exactly the three edges of that triangle. The +1 triangle at LOD2 after the fix,
   with those 3 cracks gone, closes the case.

Fix (`TransvoxelTransition.cpp` + `TransvoxelMesher.cpp`): replace the area test with the Python
rule — drop only `V0==V1 || V1==V2 || V0==V2` or `P0==P1 || P1==P2 || P0==P2`.

Result (`-ExecCmds="VoxelTerrain.AutoSelfTest 85 1 2 10 64"`, settled 4225 resident chunks):

```
Volume overlap: none (resident chunks=4225) -> RESULT CLEAN
LOD<=0 : internal edges= 6,544,257 skipped boundary= 8,412 -> RESULT WATERTIGHT
LOD<=1 : internal edges=11,556,333 skipped boundary=12,756 -> RESULT WATERTIGHT
LOD<=2 : internal edges=20,200,921 skipped boundary=24,022 -> RESULT WATERTIGHT
```

Triangle-count delta confirms the diagnosis exactly: LOD0 unchanged (4,365,642), LOD1 +1 triangle,
LOD2 +1 triangle — the two recovered slivers, 3 edges each = the 6 reported cracks.

Repeated runs (`VoxelTerrain.AutoSelfTest 30 4 2 10 64`, i.e. 4 passes while the world is still
rebuilding masks): 4 x CLEAN + 12 x WATERTIGHT, 0 BROKEN — the fix holds across streaming rebuilds,
not only in the settled state.

Note: collinear triples are *not* a curiosity, they are the normal case whenever a coarse cell's
three plane crossings lie on the (near-planar) surface, so this filter would have kept biting on
any smooth terrain.

## Diagnostics that are now available

- `VoxelTerrain.SelfTest [maxLod] [detailEdges]` and
  `VoxelTerrain.AutoSelfTest [delaySeconds] [runs] [maxLod] [detailEdges]`.
  The auto path walks LOD0, LOD1, ... `SelfTestMaxLOD` so every interface is measured separately.
  With `detailEdges > 0` the check does a second mesh pass and prints every triangle that touches a
  reported edge (chunk key, triangle index, three vertex positions, triangle area). Implemented in
  `RunWatertightCheck(int32 MaxLODToCheck, int32 MaxDetailReports = 0)`; records are self-contained
  (vertex positions copied out) because `TMap::Find`/`operator[]` refuse to return pointers to
  `TArray<TInlineAllocator>` / `TSharedPtr` values in this engine version - use an index linked list
  instead (see `FTriRef::Next`).
- `RunWatertightCheck(int32 MaxLODToCheck)` restricts the check to chunks of `LOD <= MaxLODToCheck`;
  LOD0 alone is the regression test for the pre-existing single-LOD path.
- Problem edges are attributed to owning chunk keys (world origin + transition mask printed).
- `VoxelTerrain.DumpPatch x y z lod face u0 u1 v0 v1` / `VoxelTerrain.DumpCells x y z lod x0 x1 y0 y1 z0 z1`:
  print, for the exact cells the mesher walks, the 9 plane weights + 4 half-res weights, the 9-bit
  case, class + flip, every table edge with its `wA/wB/t` and world position, the pulled half-res
  lattice point, and the triangle list. `VoxelTerrain.AutoDumpPatch` / `VoxelTerrain.AutoDumpCells`
  queue the same dump to fire after the last `AutoSelfTest` pass (`PendingDumps` in `StreamTick`).
  All four must filter components the same way `SelfTest` does (`IsValid && !IsTemplate() &&
  GetWorld() == World`) or the command lands on the class default object and never runs.

## Diagnostics to add next (planned, not written yet)

1. ~~`SelfTestWatertight(int32 MaxLODToCheck)` variant~~ done — `RunWatertightCheck(MaxLODToCheck,
   MaxDetailReports)` restricts the check by LOD, and the per-LOD loop also prints
   `resident chunks / tris / requested / unfilled window cells / pending-unload resident` plus the
   resident index range and `resident outside its window` count.
2. Per-chunk histogram of problem edges (map a problem edge midpoint back to the owning chunk keys
   per LOD) + print the top ~10 worst chunks with their keys and world position — **still open**.
3. ~~Mask staleness report~~ done as an action rather than a report: `StreamTick` recomputes
   `TransitionMaskFor(Key)` over the resident set and re-queues every chunk whose stored
   `ChunkTransitionMasks` value differs.
4. ~~Fix the stray `VoxelTerrain.AutoSelfTest: no ... in the world.` warning~~ **closed 2026-12-06**:
   every component command now filters `IsValid && !IsTemplate() && GetWorld() == World`, and the four runs
   of this session log that string 0 times. It survives only in the archived early-December logs.

## What is still to do (next session)

1. ~~**Editor validation**~~ done, and ~~“re-run after camera moves”~~ done too: `VoxelTerrain.AutoMoveView`
   now reproduces the travelling case and both fixes are verified with it (`World_move_fix2.log`,
   `World_moving_stress_fix.log`). Still worth doing by eye in the editor: compare `StreamingMaxLOD = 0`
   against `2`, and `NormalSource 0` against `1`, for visual seams (the watertight test proves topology,
   not shading).
2. ~~Unify the two interpolation paths (see the float note above): one shared double-precision helper
   for "crossing between two weights", used by `TransvoxelMesher.cpp` and `TransvoxelTransition.cpp`,
   so the two sides agree bit-for-bit instead of to 1e-3 cm.~~ **Done (2026-12-06)**, and it turned out the
   helper was only half of it: `VoxelLOD::CrossingT` + `LatticeLerp` were already shared, but each path was
   feeding them chunk-local endpoints and the caller then added a float offset. Lifting the endpoints into
   the shared LOD0 lattice (`L0OriginVector` / `L0Global`) is what made `quantum 1024` pass. See the latest
   session digest.
3. Optional: expose the transition width as a property (half / cell-1 / zero all validate). Still open; the
   only code seam is `VoxelLOD::TransitionWidthL0(LOD)`, which `LatticeLocalL0` and the slab both read, so a
   mode would have to stay identical on both sides of a seam or watertightness is gone.
4. ~~Optional: LOD>0 collision is still off by design — `ProcessCollisionQueue` only walks LOD0
   keys. Fine for terrain the player never touches, but worth a comment or a guard.~~ **Done (2026-12-06)**:
   the reason is now written above `ProcessCollisionQueue` and at the LOD0 key loop.
5. ~~Delete `Tools/dbg*.py` and the scratch files …~~ done, by archiving instead of deleting:
   `Tools/_scratch/` (47 files: `dbg*.py`, `_new_*.txt`, `_selftest_v2.txt`, `build*.txt`,
   `run_*_stdout.txt`, `_patch_component.py`, `patch_streaming_tests.py`, `editor_*.log`) and
   `Tools/_reference/` (7 paper-text extracts); `Tools/` top level now keeps only the simulator
   suites and analysis scripts (`tv_*.py`, `derive_bits.py`) that `Continue.md` and the docs refer to.
   ~~Still open: nothing from the last two sessions is committed yet.~~ Committed on 2026-12-06 as two
   commits (mesher/streaming code + diagnostics, then documentation).
6. `Saved/Logs` cleanup — done: the iteration snapshots now live in `Saved/Logs/_archive/` (18 files);
   kept at top level are the six named ones (`World_aligned_default`, `World_aligned_odd_radius`,
   `World_streaming_notsettled`, `World_final_clean`, `World_mode0_geometrytrue_broken`,
   `World_mode1_oom`) plus the runs the numbers in the docs come from (`World_final_settled2`,
   `World_settle_slackexpire`, `World_move_fix`, `World_move_fix2`, `World_move_then_settle`,
   `World_moving_stress_fix`, `World_bench_mode0*`, `World_bench_mode1_r5`, `World_lod3_small`,
   `World_lod3_stream`, `World_mode1_normalcheck`, `World_mode1_recheck`). UE's own
   `World.log` / `World-backup-*` / `World-prev.log` were left alone.

## Files changed this session

- `Plugins/VoxelTerrain/Source/VoxelTerrain/Public/VoxelLODUtil.h` — rewritten policy header.
- `Plugins/VoxelTerrain/Source/VoxelTerrain/Public/TransvoxelMesher.h` — new mesher API.
- `Plugins/VoxelTerrain/Source/VoxelTerrain/Private/TransvoxelMesher.cpp` — new
  `GenerateRegular`, `ComputeVoxelVertexColor` definition.
- `Plugins/VoxelTerrain/Source/VoxelTerrain/Private/TransvoxelTransition.cpp` — rewritten slab.
- `Plugins/VoxelTerrain/Source/VoxelTerrain/Public/VoxelTerrainComponent.h` and
  `Private/VoxelTerrainComponent.cpp` — LOD streaming, jobs, mask rebuild, edit invalidation,
  watertight self-test.
- `Tools/tv_lod_corner.py` — new corner/edge stress suite.

## Known risks / open questions

- `TRANSITION_WIDTH_HALF` is validated only for a *uniform* width; if the engine wants a
  larger width (paper's "large fraction of a full-resolution cell"), the boundary-layer
  scaling must stay consistent — re-run the suites after changing it.
- The simulator assumes a LOD-L lattice value equals the LOD-(L-1) lattice value at the same
  world position (same field sampled at a coarser lattice). The engine's generator must
  honour that, or the seams will not match.
- ~~Dropping zero-area triangles changes triangle counts between LOD states~~ — resolved and now a
  rule: a triangle may only be dropped when **two of its vertex positions coincide**, never on an
  area/collinearity test. Both `dedupe` in Python and both mesher paths in C++ now follow it.
- Streaming must not re-evaluate `transition_mask` for a chunk whose fine neighbours appear
  later without re-meshing that chunk, otherwise a face can be left in the wrong state.

## Commands

```bash
# simulator suites
cd D:/Work/World/Tools && python tv_lod3.py          # 14 configs
cd D:/Work/World/Tools && python tv_lod_suite.py     # 28 configs (2 widths)
cd D:/Work/World/Tools && python tv_lod_suite2.py    # 30 configs (width extremes, tangent surfaces)
cd D:/Work/World/Tools && python tv_lod_open.py      # engine-shaped asymmetric windows, full-extent field
cd D:/Work/World/Tools && python tv_lod_plane.py     # exhaustive 2^9 sign patterns of one interface plane
cd D:/Work/World/Tools && python tv_lod_fuzz.py      # random multi-LOD fields, several layouts

# build (UE 5.8)
"D:/Program Files/Epic Games/Engine/UE_5.8/Engine/Build/BatchFiles/Build.bat" WorldEditor Win64 Development -Project="D:/Work/World/World.uproject" -WaitMutex

# in-engine watertight check (console, after streaming has settled)
VoxelTerrain.SelfTest                      # [maxLod] [quantum]
VoxelTerrain.AutoSelfTest 95 2 2 10 64     # delay runs maxLod detailEdges quantum

# scripted headless regression (wrapper logs the exit code; AutoQuit is what ends it)
bash Tools/_scratch/uerun.sh "VoxelTerrain.AutoSelfTest 95 2 2 10 64, VoxelTerrain.AutoNormalCheck 2 8, VoxelTerrain.AutoQuit 185" World_sharedspace_64 320
bash Tools/_scratch/uerun.sh "VoxelTerrain.AutoSelfTest 95 1 2 10 1024, VoxelTerrain.AutoQuit 165" World_sharedspace_1024 300

# dump what the mesher itself sees (queue with Auto* so it runs after the self-test)
VoxelTerrain.AutoDumpPatch  -5 -4 0 1 1 62 63 9 11        # x y z lod face u0 u1 v0 v1
VoxelTerrain.AutoDumpCells  -8 -7 0 0 0 1 63 64 20 22     # x y z lod x0 x1 y0 y1 z0 z1

# is the transition band's visible fold forced, or our bug?
cd D:/Work/World/Tools && python tv_lod_pull_test.py
```

## Transition band "looks discontinuous" — checked, this part is normal (2026-12-05)

Question: after the watertight fix, some parts of the transition band still *look* broken on
screen. Verdict: what remains is the algorithm's intended shape, not a hole. A hole would show
up as `cracks` / `overlaps` / `winding` in `SelfTest`, and all three are 0 at LOD0, LOD<=1,
LOD<=2.

**1. The band deliberately thins to zero where a transitioned face meets a plain face.**
Both implementations move a coarse lattice point inward only when *every* chunk face touching
it carries a transition layer (thesis section 4.4 primary/secondary vertex position: the
secondary position is used only when all the transition cells affecting that vertex are
rendered; if any neighbouring block across a face the vertex is near is rendered at the same
LOD, the primary position wins). The thesis states outright that this tends to land on the
primary position at block corners, and its Figure 4.13 shows all three corner cases as valid:
primary at the corner unless *all three* neighbours are finer. Consequences in our layout:

- the slab is sheared (its half-resolution corners sit at different depths), so a transition
  cell is no longer a right-angled box — the thesis says exactly this for the two-face case;
- the slab thickness goes 100 cm -> 0 (LOD1) or 200 cm -> 0 (LOD2) across one coarse cell at
  every pinch line, i.e. a crease plus a shading discontinuity, while staying C0 continuous;
- where the thickness reaches 0 the slab's half-resolution corners coincide with full-resolution
  corners, and those degenerate triangles are dropped by the duplicate-position filter (the
  same rule that fixed the cracks).

**2. Constant band thickness is impossible — measured, not assumed.** `tv_lod_pull_test.py`
runs the reference with the opposite rule (pull a coarse point whenever *any* face it lies on is
transitioned, i.e. uniform slab thickness everywhere):

| rule | engine-shaped layout (radius (8,8,2), shell 2, maxlod 2, 4225 chunks) |
|---|---|
| all touching faces transitioned (ours) | WATERTIGHT |
| any transitioned face (constant thickness) | 3407 manifold problems + 3407 winding problems |

The failures cluster on the lines where a transitioned face meets a face shared with a same-LOD
neighbour — precisely the pinch lines. So the fold is forced by watertightness.

**3. Census of the pinch (engine window shape, correct rule).** Half-resolution lattice points
of every transition layer, pulled vs left at primary position:

```
LOD1: pulled=13230  pinch=8640   slab width 1 LOD0 voxel  = 100 cm
LOD2: pulled=10290  pinch=6720   slab width 2 LOD0 voxels = 200 cm
chunks whose transition mask covers fewer than 3 faces: 480
```

Roughly 40 % of the band's coarse-side vertices are at zero thickness, so pinches are the norm,
not an edge case: they run along the edges and corners of each LOD window.

**4. Flat ribbons inside the band are also intended.** The thesis's lateral-face rules mean that
when the three samples along a lateral edge alternate, the mesh edge is forced onto the line
between the lateral face and the full-resolution face and is *not* connected to the half-resolution
face; and many transition-cell triangulations contain internal edges that lie wholly in the
full-resolution face and can span several quadrants — the thesis says these cannot be avoided
without adding vertices, and that they usually cap fine-scale features the coarse map cannot
represent. That is the same family of triangles as the collinear sliver behind the last 6 cracks:
they read as flat strips pinned to the interface plane.

**5. What we do NOT implement (the actual "make it look better" levers).**

- Thesis Equation 4.3: after reserving room for the band (4.2), project the offset onto the
  vertex tangent plane. The thesis warns that applying the offset directly flattens a strip of
  triangles in the transition region and creates unwanted concavities — which is what our rigid
  lattice pull does. Applying 4.3 needs shared normals across the seam, so it risks breaking the
  exact vertex agreement the watertight check relies on; do it only with the check re-run.
- Thesis chapter 6 "enhanced transition cells": add an interior vertex on lateral faces so no
  triangle is coplanar with the full-resolution face (removes the flat ribbons), plus sharp-feature
  extraction. Needs new tables, so it is a larger job.
- Band width is a free global parameter (thesis: normally a large fraction of a coarse cell; even
  zero is legal but hurts shading). Ours is fixed at half a coarse cell — LOD1 is already at the
  smallest non-zero value (one fine voxel). Smaller width = shallower pinch, thinner band;
  larger width = the LOD change is spread over more cells.

## 2026-12-07 (later) — why the launched window showed no terrain, and the LOD0 shrink

- Reported symptom: "no terrain is rendered" in a window an automated `-game` run opened. Cause found with a new
  probe, not guessed: a `sweep 0` descent buries the view target. `VoxelTerrain.ProbeAt 0 0 -47000` (and every
  `AutoMoveView` step below Z = 0 on this map) reports `SOLID rock … weight -127`. A chunk mesh only exists at the
  solid/air boundary, so a buried camera sees only back faces: empty window while the CSV profiler still reports
  `RHI/PrimitivesDrawn` 8.5 M, `RHI/DrawCalls` 900, `DrawCall/Basepass` ~350 per frame.
- Rendering itself is fine: a surface-only session captures sky + ground colours (`Tools/_scratch/capture_window.ps1`,
  PrintWindow) and its CSV reads `RHI/PrimitivesDrawn` 5.77 M, `DrawCall/Basepass` 266, FrameTime 6.7 ms.
- New diagnostics (build50, succeeded): `VoxelTerrain.ProbeAt [x y z]` (`DescribeVoxelAt` / `IsPositionInsideSolid`),
  `VoxelTerrain.AutoStreamRadius <xy> [z] [shell] [delaySec]` (A/B of the window inside one session), and
  `AutoMoveView … [sweep] [keepInAir]` with `keepInAir` default 1 — the sequence stops before burying the view
  target and logs why. `AutoStreamRadius` exists because two separate `-game` runs are not comparable: the same
  `4 1 2` configuration measured 131 fps in one session and 157 fps in another, and cross-session fps differences
  of ±20 % were seen with identical resident sets.
- Same-session A/B while walking at the surface (`World_ab_walk.log`): `4 1 2` = 2 004 resident / 808 with geometry
  / 7.34 M triangles / 145-147 fps; `8 2 2` (old default) = 5 324 / 1 752 / 15.84 M / 120-121 fps.
- Shipped defaults are now `LOD0RadiusChunksXY 4`, `LOD0RadiusChunksZ 1`, `LODShellChunks 2`. Verified with the new
  defaults: `AutoSelfTest` 6× `RESULT WATERTIGHT`, `Volume overlap: none -> RESULT CLEAN`,
  `AutoNormalCheck … mean=0.000 deg`, resident 2 004 / 6.19 M triangles at the surface.
- Open decision: keep `4 1 2` (biggest frame rate, outer reach −1 024…+1 536 m X/Y, ±1 024 m Z) or move to `4 1 3`
  (outer reach ≈ ±1 536 m like the old default, 3 240 resident, 12.05 M at the surface / 14.89 M at −470 m).
  Nothing in the editor viewport or in a real play session has been eyeballed for the new window yet — the visual
  check of close-up detail and of the transition bands is still owed.
- Still open from before: the ~30-35 ms game-thread spike in a 16-edit burst after collision was deferred
  (`Profile(20261207_111549).csv`) is unattributed; a `BenchEdit` + `AutoSelfTest` combination still needs a run
  that actually finishes both (`World_reg02_edited` exited before the scheduled self-test ran).
