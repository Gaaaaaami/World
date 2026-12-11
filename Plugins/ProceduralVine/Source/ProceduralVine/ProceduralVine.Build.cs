// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

using UnrealBuildTool;

public class ProceduralVine : ModuleRules
{
    public ProceduralVine(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

        // Core        : FVector / FMath::PerlinNoise3D / FRandomStream / Async / TTaskGraph / 日志
        // CoreUObject : UCLASS / USTRUCT / UPROPERTY 反射
        // Engine      : 射线检测 (SweepSingleByChannel)、UHierarchicalInstancedStaticMeshComponent、
        //               UStaticMesh / UMaterialInterface / FTSTicker
        // ProceduralMeshComponent : UProceduralMeshComponent 管状网格写入
        PublicDependencyModuleNames.AddRange(new string[] {
            "Core",
            "CoreUObject",
            "Engine",
            "ProceduralMeshComponent"
        });
    }
}
