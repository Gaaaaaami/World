// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "VineTypes.h"
#include "VineGenerator.generated.h"

class UWorld;

/**
 * 生长算法工具库。
 * 所有射线检测都在游戏线程执行（UWorld::SweepSingleByChannel 非线程安全）；
 * 纯数学的网格构建交给 FVineMeshBuilder 在线程池执行。
 */
UCLASS(BlueprintType)
class PROCEDURALVINE_API UVineGenerator : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * 球扫射线：从 Start 沿 Direction 探测附近的 Static/Skeletal Mesh，
	 * 返回命中点 ImpactPoint 与表面法线 ImpactNormal。
	 */
	UFUNCTION(BlueprintCallable, Category = "Procedural Vine|Trace", meta = (WorldContext = "WorldContextObject"))
	static bool TraceSurface(
		UObject* WorldContextObject,
		const FVector& Start,
		const FVector& Direction,
		float TraceRadius,
		float TraceDistance,
		TEnumAsByte<ECollisionChannel> Channel,
		const AActor* IgnoreActor,
		FHitResult& OutHit);

	/** 退化用：在 Center 周围按 Seed 播撒球形吸引点（无世界或关闭表面采样时使用） */
	static void GenerateAttractors(const FVineGrowthSettings& Settings, const FVector& Center, FRandomStream& Random, TArray<FVector>& OutAttractors);

	/**
	 * 收集宿主种子点：显式 HostActors 优先；否则开启 bAutoFindHostMeshes 时，
	 * 自动取生长原点附近所有 StaticMeshActor 的包围盒表面作为采样种子。
	 * 每个种子 = (表面点, 朝外法线)。多块 Mesh 会各自产生种子，藤蔓可在其间蔓延。
	 */
	static void CollectHostSeeds(
		UWorld* World,
		const FVineGrowthSettings& Settings,
		const FVector& Origin,
		const AActor* IgnoreActor,
		TArray<FVector>& OutSeeds,
		TArray<FVector>& OutSeedNormals);

	/**
	 * 沿宿主表面采样吸引点：从每个宿主种子出发在切平面内多方向扩展，球扫重新捕获表面，
	 * 用 Poisson 最小间距得到贴合曲面的均匀"养分点"。
	 * 多个种子 = 多块 Mesh，覆盖全部宿主；无碰撞世界时退化为 GenerateAttractors。
	 */
	static void GenerateSurfaceAttractors(
		UWorld* World,
		const FVineGrowthSettings& Settings,
		const FVector& StartLocation,
		const FVector& StartNormal,
		const AActor* IgnoreActor,
		FRandomStream& Random,
		TArray<FVector>& OutAttractors,
		const TArray<FVector>* InSeeds = nullptr,
		const TArray<FVector>* InSeedNormals = nullptr);

	/**
	 * 半径域覆盖采样（新做法）：以 Center 为球心、GrowthRadius 为半径，
	 * 对每一块宿主 Mesh 用"等距网格 + 六向下扫"在其表面铺满吸引点，
	 * 只保留落在球内的点。这样藤蔓会覆盖半径内所有 Mesh 的全部表面，
	 * 而不是沿单条路径殖民生长。Mesh 表面之间的空隙自然没有点，由建桥逻辑跨越。
	 * 无碰撞世界时退化为 GenerateAttractors。
	 */
	static void GenerateVolumeAttractors(
		UWorld* World,
		const FVineGrowthSettings& Settings,
		const FVector& Center,
		const AActor* IgnoreActor,
		FRandomStream& Random,
		TArray<FVector>& OutAttractors,
		TArray<FVector>& OutNormals);

	/** 密度 -> 藤蔓根数 */
	static int32 GetVineRootCount(const FVineGrowthSettings& Settings);

	/**
	 * 为所有藤蔓根计算起点，返回根位置与法线。
	 * 第 0 根始终在 Origin，保证可复现与向后兼容。
	 * 传入宿主种子且 Settings.bDistributeRootsAcrossHosts 为 true 时，
	 * 其余根会均匀分配到各宿主表面，保证多块 Mesh 都有藤蔓覆盖。
	 */
	static void GenerateRootTransforms(
		UWorld* World,
		const FVineGrowthSettings& Settings,
		const FVector& Origin,
		const FVector& OriginNormal,
		const AActor* IgnoreActor,
		FRandomStream& Random,
		TArray<FVector>& OutPositions,
		TArray<FVector>& OutNormals,
		const TArray<FVector>* InSeeds = nullptr,
		const TArray<FVector>* InSeedNormals = nullptr);

	/**
	 * 推进一步生长：一个尖端朝影响半径内所有吸引点的加权平均方向前进。
	 * 支持侧枝尖端与跨 Mesh 建桥；无可用吸引点且无法建桥的尖端会被移除。
	 * InCenter 为生长球心，用于按距离衰减半径。
	 * 返回 false 表示全部尖端结束。
	 */
	static bool AdvanceGrowth(
		UWorld* World,
		const FVineGrowthSettings& Settings,
		const AActor* IgnoreActor,
		TArray<FVector>& InOutAttractors,
		TArray<FVineNode>& InOutNodes,
		FRandomStream& Random,
		const FVector& NoiseOffset,
		TArray<FVineTip>& InOutTips,
		int32& InOutTipCursor,
		const FVector& InCenter);

	/**
	 * 缝合连通分量：生长可能产生多棵互不相连的藤蔓（每个根一棵），
	 * 本函数反复取不同分量间最近的一对末端，生成贴面路径把它们接成一张连通网，
	 * 最后按父子关系拓扑重排节点（保证 ParentIndex < i，满足网格构建器约束）。
	 */
	static void StitchComponents(
		UWorld* World,
		const FVineGrowthSettings& Settings,
		const AActor* IgnoreActor,
		FRandomStream& Random,
		const FVector& InCenter,
		TArray<FVineNode>& InOutNodes);

	/** 一次性同步生成完整路径（蓝图/编辑器工具用；运行时建议用 UVineGrowthComponent 分帧） */
	UFUNCTION(BlueprintCallable, Category = "Procedural Vine|Generate", meta = (WorldContext = "WorldContextObject"))
	static void GeneratePathSync(
		UObject* WorldContextObject,
		const FVineGrowthSettings& Settings,
		const FVector& StartLocation,
		const FVector& StartNormal,
		TArray<FVineNode>& OutNodes);

	/**
	 * 根据路径点生成管状网格数据 + 叶片实例变换（纯计算，不写场景组件）。
	 * 便于蓝图 / Python 直接验证与二次加工；组件内部走的也是同一份算法。
	 */
	UFUNCTION(BlueprintCallable, Category = "Procedural Vine|Mesh")
	static void GenerateMeshData(
		const TArray<FVineNode>& Nodes,
		const FVineGrowthSettings& Settings,
		int32 MeshSeed,
		FVineMeshData& OutData);
};
