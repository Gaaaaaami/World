// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#include "VineGeneratorActor.h"
#include "Components/SceneComponent.h"

AVineGeneratorActor::AVineGeneratorActor()
{
	PrimaryActorTick.bCanEverTick = false;

	USceneComponent* Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	RootComponent = Root;

	VineGrowth = CreateDefaultSubobject<UVineGrowthComponent>(TEXT("VineGrowth"));
}

void AVineGeneratorActor::OnConstruction(const FTransform& Transform)
{
	Super::OnConstruction(Transform);

	if (!bRegenerateOnConstruction || !GetWorld() || !VineGrowth)
	{
		return;
	}

	if (GetWorld()->IsGameWorld())
	{
		// PIE / 运行时：碰撞世界已就绪，立即生成
		VineGrowth->RegenerateVine();
	}
	else
	{
		// 编辑器世界：关卡刚加载时宿主的碰撞/变换尚未初始化完成，
		// 立刻采样会扫不到柱子导致藤蔓退化为自由生长。延迟几帧再生成。
		VineGrowth->bUseAsyncMeshBuild = false;
		if (EditorRegenHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(EditorRegenHandle);
		}
		TWeakObjectPtr<AVineGeneratorActor> WeakThis(this);
		TSharedRef<int32> FramesLeft = MakeShared<int32>(4);
		EditorRegenHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateLambda([WeakThis, FramesLeft](float) -> bool
			{
				if (!WeakThis.IsValid())
				{
					return false;
				}
				if (--(*FramesLeft) > 0)
				{
					return true; // 继续等下一帧
				}
				if (WeakThis->VineGrowth)
				{
					WeakThis->VineGrowth->RegenerateVine();
				}
				return false; // 只执行一次
			}));
	}
}

void AVineGeneratorActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (EditorRegenHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(EditorRegenHandle);
		EditorRegenHandle.Reset();
	}
	Super::EndPlay(EndPlayReason);
}

void AVineGeneratorActor::BakeToStaticMesh()
{
	if (VineGrowth)
	{
		VineGrowth->BakeToStaticMesh(BakeAssetName, BakeFolder, bBakeIncludeLeaves, bBakeSpawnActor);
	}
}
