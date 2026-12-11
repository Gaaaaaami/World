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

	/**
	 * 把当前生成的枝干 + 叶片烘焙成 StaticMesh 资产（编辑器按钮调用）。
	 * @param AssetName   资产名（如 SM_VineBaked）
	 * @param Folder      包目录（如 /Game/VineBaked）
	 * @param bIncludeLeaves 是否把叶片实例一起展开烘焙
	 * @param bSpawnActor    烘焙后是否在生成器位置生成一个显示用的 StaticMeshActor
	 * @return 生成的 StaticMesh；失败返回 nullptr
	 */
	UFUNCTION(BlueprintCallable, Category = "Procedural Vine|Bake")
	UStaticMesh* BakeToStaticMesh(const FString& AssetName, const FString& Folder, bool bIncludeLeaves, bool bSpawnActor);

	/** 读取当前 PMC 数据（世界坐标），供烘焙使用 */
	void CollectBakeGeometry(TArray<FVector>& OutVerts, TArray<int32>& OutTris, TArray<FVector>& OutNormals, TArray<FVector2D>& OutUVs, TArray<FLinearColor>& OutColors) const;

	/** 读取当前 HISM 的全部叶片世界变换，供烘焙使用 */
	void CollectLeafTransforms(TArray<FTransform>& OutXforms) const;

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

	/**
	 * 叶片贴面后处理（游戏线程，需要 World 做射线）：
	 * 把每片叶子射线吸附到真实宿主表面并按命中法线重新对齐；
	 * 对叶面四角采样，若在拐角/轮廓处悬空则逐级缩小、仍不贴合则剔除。
	 * 修正后的世界变换直接写入 HISM，因此烘焙读取到的是同一份贴合数据。
	 */
	TArray<FTransform> ConformLeavesToSurface(const TArray<FTransform>& InWorldLeaves) const;
};
