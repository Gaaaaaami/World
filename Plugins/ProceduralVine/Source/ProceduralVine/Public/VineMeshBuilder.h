// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VineTypes.h"

/**
 * 纯数学网格构建器（不触碰 UObject），可在线程池中安全执行。
 * 输入：生长路径点集；输出：管状网格顶点/索引/法线/UV + 叶片实例变换。
 */
class PROCEDURALVINE_API FVineMeshBuilder
{
public:
	static void BuildTubeMesh(
		const TArray<FVineNode>& Nodes,
		const FVineGrowthSettings& Settings,
		FRandomStream& Random,
		FVineMeshData& OutData);
};
