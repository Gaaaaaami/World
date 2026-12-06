# Continue — VoxelTerrain multi-LOD Transvoxel

Last updated: 2026-12-06 (latest session) — crossing 改为与方向无关的 `LatticeCrossPoint`，探针细到
32 位键的极限（`quantum -1`，1/419430 体素）并全绿，边表改成“按预算预留 + 事后实测”，`NormalCheck` 对
`NormalSource 1` 也有效，文档（en + ch）同步。

## 最新一轮 / Latest session digest (2026-12-06 — 方向无关 crossing、边表预算、最严探针、NormalCheck 普查)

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

## 上一轮 / Previous session digest (2026-12-06 早段 — 统一 crossing、严格探针转绿、AutoQuit)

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

## 更早一轮 / Earlier session digest (2026-12-05, streaming + normals + LOD3 + docs)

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
