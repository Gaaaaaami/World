// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#include "VoxelTerrain.h"
#include "Transvoxel.h"

DEFINE_LOG_CATEGORY(LogVoxelTerrain);

#define LOCTEXT_NAMESPACE "FVoxelTerrainModule"

void FVoxelTerrainModule::StartupModule()
{
	// Sanity check that the third-party Transvoxel look-up tables are visible from
	// Source/ThirdParty/Transvoxel (see VoxelTerrain.Build.cs PrivateIncludePaths).
	static_assert(sizeof(regularCellClass) == 256 * sizeof(unsigned char),
		"Transvoxel regularCellClass table is missing or has an unexpected size.");
	static_assert(sizeof(transitionCellClass) == 512 * sizeof(unsigned char),
		"Transvoxel transitionCellClass table is missing or has an unexpected size.");

	UE_LOG(LogVoxelTerrain, Log, TEXT("VoxelTerrain: module started (%d regular cells, %d transition cells)."),
		(int32)(sizeof(regularCellClass) / sizeof(regularCellClass[0])),
		(int32)(sizeof(transitionCellClass) / sizeof(transitionCellClass[0])));
}

void FVoxelTerrainModule::ShutdownModule()
{
	// This function may be called during shutdown to clean up your module.  For modules that support dynamic reloading,
	// we call this function before unloading the module.
}

#undef LOCTEXT_NAMESPACE
	
IMPLEMENT_MODULE(FVoxelTerrainModule, VoxelTerrain)