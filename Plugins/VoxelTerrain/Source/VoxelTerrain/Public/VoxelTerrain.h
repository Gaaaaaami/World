// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once

#include "Modules/ModuleManager.h"

/** Logging category used by the VoxelTerrain module. */
DECLARE_LOG_CATEGORY_EXTERN(LogVoxelTerrain, Log, All);

class FVoxelTerrainModule : public IModuleInterface
{
public:

	/** IModuleInterface implementation */
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;
};
