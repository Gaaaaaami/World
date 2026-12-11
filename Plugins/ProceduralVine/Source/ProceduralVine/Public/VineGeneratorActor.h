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

protected:
	virtual void OnConstruction(const FTransform& Transform) override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

private:
	/** 编辑器世界延迟生成：等关卡碰撞/变换初始化完成后再采样表面 */
	bool DelayedEditorRegen(float DeltaTime);
	FTSTicker::FDelegateHandle EditorRegenHandle;
};
