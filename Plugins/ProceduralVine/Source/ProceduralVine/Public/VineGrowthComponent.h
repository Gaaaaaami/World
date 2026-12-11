// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Containers/Ticker.h"
#include "VineTypes.h"
#include "VineGrowthComponent.generated.h"

class UProceduralMeshComponent;
class UHierarchicalInstancedStaticMeshComponent;
class UStaticMesh;
class UMaterialInterface;

/**
 * 挂载到任意 Actor 上的藤蔓生长组件。
 * - 生长：在游戏线程用 FTSTicker 分帧推进（射线检测必须在游戏线程）
 * - 网格：在线程池计算纯数据，再回游戏线程写 PMC / HISM
 */
UCLASS(ClassGroup = (ProceduralVine), meta = (BlueprintSpawnableComponent), Blueprintable)
class PROCEDURALVINE_API UVineGrowthComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UVineGrowthComponent();

	// ---- 全部可调参数（细节面板） ---------------------------------------
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Settings")
	FVineGrowthSettings Settings;

	/** 开始游戏时自动生成 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Generation")
	bool bAutoGrowOnBeginPlay = true;

	/** 网格构建放入线程池；关闭则全部在游戏线程同步完成 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Performance")
	bool bUseAsyncMeshBuild = true;

	/** 每帧推进的生长步数，越大越快但单帧开销越高 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Performance", meta = (ClampMin = "1"))
	int32 NodesPerFrame = 6;

	/** 叶片 Static Mesh（建议用单面植物叶片） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Rendering")
	TObjectPtr<UStaticMesh> LeafMesh;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Rendering")
	TObjectPtr<UMaterialInterface> VineMaterial;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Rendering")
	TObjectPtr<UMaterialInterface> LeafMaterial;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Vine|Debug")
	int32 GeneratedNodeCount = 0;

	/** 重新生成（使用当前 Settings.RandomSeed，形态可复现） */
	UFUNCTION(BlueprintCallable, Category = "Procedural Vine")
	void RegenerateVine();

	/** 清空网格与叶片实例 */
	UFUNCTION(BlueprintCallable, Category = "Procedural Vine")
	void ClearVine();

	UFUNCTION(BlueprintPure, Category = "Procedural Vine")
	const TArray<FVineNode>& GetGeneratedNodes() const { return GeneratedNodes; }

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
	/**
	 * 生成用的网格组件，全部 Transient：不序列化到关卡。
	 * 其顶点/三角形/叶片实例数据在 OnConstruction 时重新生成，
	 * 持久化会让 .umap 膨胀到数百 MB 且与自动重建结果重复。
	 */
	UPROPERTY(Transient)
	TObjectPtr<UProceduralMeshComponent> VineMesh;

	UPROPERTY(Transient)
	TObjectPtr<UHierarchicalInstancedStaticMeshComponent> LeafHISM;

	/**
	 * 调试用：实际生成的路径节点（世界坐标）。仅查看，不要手动改。
	 * Transient：不序列化到关卡。高密度场景会生成上万节点，序列化会让 .umap 膨胀到数百 MB；
	 * 关卡已开启 bRegenerateOnConstruction，打开时会重新生成，持久化这些数据既冗余又有害。
	 */
	UPROPERTY(VisibleAnywhere, Transient, Category = "Vine|Debug")
	TArray<FVineNode> GeneratedNodes;

	/** 调试用：当前吸引点（世界坐标）。仅查看，不要手动改。Transient 同理，不写入关卡。 */
	UPROPERTY(VisibleAnywhere, Transient, Category = "Vine|Debug")
	TArray<FVector> Attractors;

	TArray<FVineTip> Tips;
	int32 TipCursor = 0;
	FRandomStream RandomStream;
	FVector NoiseOffset = FVector::ZeroVector;
	/** 生长球心（生成器位置），用于按到中心的距离衰减藤蔓半径 */
	FVector GrowthCenter = FVector::ZeroVector;
	FTSTicker::FDelegateHandle GrowthTickerHandle;

	bool TickGrowth(float DeltaTime);
	void ClearGrowthTicker();
	void RequestMeshBuild();
	void ApplyMeshData(const FVineMeshData& Data);
};
