// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once
#include "CoreMinimal.h"
#include "PrimitiveSceneProxy.h"
#include "LocalVertexFactory.h"
#include "Rendering/PositionVertexBuffer.h"
#include "Rendering/StaticMeshVertexBuffer.h"
#include "Rendering/ColorVertexBuffer.h"
#include "RawIndexBuffer.h"
#include "VoxelMeshData.h"
#include "VoxelTypes.h"

class UVoxelTerrainComponent;

class VOXELTERRAIN_API FVoxelSceneProxy : public FPrimitiveSceneProxy
{
public:
    /** Render resources of one chunk: every chunk owns its own vertex/index buffers and factory. */
    struct FChunkRender
    {
        FPositionVertexBuffer   PositionVB;
        FStaticMeshVertexBuffer StaticVB;
        FColorVertexBuffer      ColorVB;
        FRawStaticIndexBuffer   IB;
        FLocalVertexFactory     VertexFactory;
        FBox                    Bounds = FBox(ForceInit);
        bool                    bReady = false;

        explicit FChunkRender(ERHIFeatureLevel::Type FL)
            : VertexFactory(FL, "FVoxelChunkVF") {
        }
    };

    FVoxelSceneProxy(const UVoxelTerrainComponent* InComponent,
        UMaterialInterface* InMaterial);
    virtual ~FVoxelSceneProxy() override;

    virtual SIZE_T GetTypeHash() const override;
    virtual void   CreateRenderThreadResources(FRHICommandListBase& RHICmdList) override;
    virtual void   DestroyRenderThreadResources() override;
    virtual void   GetDynamicMeshElements(
        const TArray<const FSceneView*>& Views,
        const FSceneViewFamily& ViewFamily,
        uint32 VisibilityMap,
        FMeshElementCollector& Collector) const override;
    virtual FPrimitiveViewRelevance GetViewRelevance(const FSceneView* View) const override;
    virtual uint32 GetMemoryFootprint() const override;

    /** Incremental interface: add or remove one chunk (render thread only) */
    void AddChunk_RenderThread(
        FRHICommandListBase& RHICmdList,
        const FChunkKey& Key,
        TSharedPtr<FVoxelMeshData, ESPMode::ThreadSafe> Mesh);

    void RemoveChunk_RenderThread(
        FRHICommandListBase& RHICmdList,
        const FChunkKey& Key);

private:
    void ReleaseChunkResources_RenderThread(FChunkRender& R);

    const FMaterialRenderProxy* MaterialProxy = nullptr;

    // Key -> GPU resources of a chunk.
    // Accessed on the render thread only, so no synchronisation is needed.
    TMap<FChunkKey, TSharedPtr<FChunkRender>> ChunkRenders;
};