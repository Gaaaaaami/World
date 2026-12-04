// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

using System.IO;
using UnrealBuildTool;

public class VoxelTerrain : ModuleRules
{
    public VoxelTerrain(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

        // ------------------------------------------------------------------
        // Engine module dependencies.
        // Every entry below is required by the code in this module:
        //
        //   Core                     - FVector/FMath (PerlinNoise2D/3D), FTSTicker,
        //                              Async()/AsyncTask, containers/HashCombine, logging,
        //                              FPlatformTime.
        //   CoreUObject              - UObject/UCLASS/USTRUCT reflection
        //                              (UVoxelTerrainComponent, UVoxelGenerator, FVoxelNoiseLayerInfo, ...).
        //   Engine                   - UPrimitiveComponent / FPrimitiveSceneProxy custom rendering,
        //                              UMaterial::GetDefaultMaterial, UTexture2D / UVolumeTexture
        //                              CPU noise reads, UHierarchicalInstancedStaticMeshComponent
        //                              vegetation pool, line traces (FCollisionQueryParams / FHitResult),
        //                              APlayerController / APawn for streaming and editing.
        //   RenderCore               - render-thread types used by FVoxelSceneProxy
        //                              (FMeshElementCollector, FRHICommandListBase declarations).
        //   RHI                      - FRHICommandListBase / FRHICommandListImmediate and the
        //                              vertex/index buffer RHI resources of the custom scene proxy.
        //   ProceduralMeshComponent  - UProceduralMeshComponent per-chunk collision meshes
        //                              (CreateMeshSection_LinearColor). Also declared as a plugin
        //                              dependency in VoxelTerrain.uplugin.
        //   ImageCore                - FImage used by the editor path that reads noise texture mip 0
        //                              (UTexture2D::Source.GetMipImage).
        // ------------------------------------------------------------------
        PublicDependencyModuleNames.AddRange(new string[] {
            "Core",
            "CoreUObject",
            "Engine",
            "RenderCore",
            "RHI",
            "ProceduralMeshComponent",
            "ImageCore"
        });

        // Third-party Transvoxel look-up tables (MIT License, Eric Lengyel).
        // The headers are compiled into this module; see
        // Source/ThirdParty/Transvoxel/LICENSE.txt for the license text.
        PrivateIncludePaths.AddRange(new string[] {
            Path.Combine(ModuleDirectory, "..", "ThirdParty", "Transvoxel")
        });

        // InputCore: AVoxelInteractionActor polls FKey ("LeftMouseButton" /
        // "RightMouseButton") through APlayerController::IsInputKeyDown().
        PrivateDependencyModuleNames.AddRange(new string[] {
            "InputCore"
        });
    }
}
