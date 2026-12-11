// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class UStaticMesh;
class UMaterialInterface;

/**
 * 把运行时生成的藤蔓几何（枝干 + 展开后的叶片实例）烘焙为 StaticMesh 资产。
 * 仅编辑器可用（CallInEditor 按钮触发），构建流程基于 UE5 的 MeshDescription / StaticMesh::Build。
 */
class PROCEDURALVINE_API FVineBaker
{
public:
	/**
	 * @param VerticesW       枝干顶点（世界坐标）
	 * @param Triangles       枝干三角形索引（每 3 个一组）
	 * @param NormalsW        枝干法线（世界坐标方向）
	 * @param UVs             枝干 UV0
	 * @param Colors          枝干顶点色
	 * @param LeafSourceMesh  叶片源 StaticMesh（LOD0），为 null 或 bIncludeLeaves=false 时跳过叶片
	 * @param LeafWorldXforms 每片叶子的世界变换（HISM 实例展开）
	 * @param StemMaterial    枝干材质（材质槽 0）
	 * @param LeafMaterial    叶片材质（材质槽 1）
	 * @param bIncludeLeaves  是否写入叶片
	 * @param AssetName       资产名（不含路径）
	 * @param Folder          包目录，如 /Game/VineBaked
	 * @param Pivot           资产原点（世界坐标）；调用方会把生成的 StaticMeshActor 放在此处
	 * @param OutError        失败原因
	 * @return 成功返回新资产，失败返回 nullptr
	 */
	static UStaticMesh* Bake(
		const TArray<FVector>& VerticesW,
		const TArray<int32>& Triangles,
		const TArray<FVector>& NormalsW,
		const TArray<FVector2D>& UVs,
		const TArray<FLinearColor>& Colors,
		UStaticMesh* LeafSourceMesh,
		const TArray<FTransform>& LeafWorldXforms,
		UMaterialInterface* StemMaterial,
		UMaterialInterface* LeafMaterial,
		bool bIncludeLeaves,
		const FString& AssetName,
		const FString& Folder,
		const FVector& Pivot,
		FString& OutError);
};
