// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once
#include "CoreMinimal.h"

/**
 * Vertex colour ramp shared by the regular mesher (TransvoxelMesher.cpp) and the
 * transition mesher (TransvoxelTransition.cpp). Defined in TransvoxelMesher.cpp.
 */
FColor ComputeVoxelVertexColor(const FVector3f& WorldPos, const FVector3f& Normal, float SurfaceHeight);
