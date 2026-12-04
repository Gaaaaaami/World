// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once
#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "VoxelInteractionActor.generated.h"

class UVoxelTerrainComponent;

UCLASS(ClassGroup = Voxel, Blueprintable)
class VOXELTERRAIN_API AVoxelInteractionActor : public AActor
{
    GENERATED_BODY()

public:
    AVoxelInteractionActor();

protected:
    virtual void BeginPlay() override;
    virtual void Tick(float DeltaTime) override;

    /** Trace length from the player view point, in cm. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel Interaction")
    float MaxTraceDistance = 1000.f;

    /** Radius of the edit brush applied at the hit location, in cm. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel Interaction")
    float EditRadius = 150.f;

    /** Minimum seconds between two edits while a mouse button stays pressed. */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel Interaction")
    float EditCooldown = 0.1f;

private:
    void HandleMouseClick(bool bIsAdd);

    TObjectPtr<APlayerController> CachedPC;
    float LastLeftClickTime = 0.f;
    float LastRightClickTime = 0.f;
};