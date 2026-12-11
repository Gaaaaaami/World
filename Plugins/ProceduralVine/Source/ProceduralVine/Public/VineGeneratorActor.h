// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Containers/Ticker.h"
#include "VineGrowthComponent.h"
#include "VineGeneratorActor.generated.h"

/** 场景中的藤蔓生成器：放到关卡里即可拖拽调试参数。 */
UCLASS(Blueprintable)
class PROCEDURALVINE_API AVineGeneratorActor : public AActor
{
	GENERATED_BODY()

public:
	AVineGeneratorActor();

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Vine")
	TObjectPtr<UVineGrowthComponent> VineGrowth;

	/** 编辑器中移动 Actor 后是否立即重新生成 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine")
	bool bRegenerateOnConstruction = false;

	// ---- 烘焙为 StaticMesh（Details 面板按钮） --------------------------
	/** 烘焙生成的 StaticMesh 资产名 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Bake")
	FString BakeAssetName = TEXT("SM_VineBaked");

	/** 烘焙资产的 Content 目录 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Bake")
	FString BakeFolder = TEXT("/Game/VineBaked");

	/** 是否把叶片实例一起展开烘焙进 StaticMesh */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Bake")
	bool bBakeIncludeLeaves = true;

	/** 烘焙后是否在生成器位置生成一个显示用的 StaticMeshActor */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Bake")
	bool bBakeSpawnActor = true;

	/** 【烘焙按钮】把当前藤蔓烘焙成 StaticMesh 资产 */
	UFUNCTION(CallInEditor, BlueprintCallable, Category = "Vine|Bake")
	void BakeToStaticMesh();

protected:
	virtual void OnConstruction(const FTransform& Transform) override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
	/** 编辑器世界延迟生成：等关卡碰撞/变换初始化完成后再采样表面 */
	bool DelayedEditorRegen(float DeltaTime);
	FTSTicker::FDelegateHandle EditorRegenHandle;
};
