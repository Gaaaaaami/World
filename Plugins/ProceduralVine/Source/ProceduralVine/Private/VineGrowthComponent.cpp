// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#include "VineGrowthComponent.h"
#include "VineGenerator.h"
#include "VineMeshBuilder.h"
#include "VineBaker.h"
#include "ProceduralMeshComponent.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Async/Async.h"

#if WITH_EDITOR
#include "Engine/StaticMeshActor.h"
#include "AssetRegistry/AssetRegistryModule.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogVineGrowthBake, Log, All);

UVineGrowthComponent::UVineGrowthComponent()
{
	PrimaryComponentTick.bCanEverTick = false;

	// 这两个组件保持世界原点变换；生成出的节点本身就是世界坐标，
	// 因此藤蔓吸附在世界表面上，不会随生成器 Actor 移动而漂移。
	// bTransient=true：组件对象本身及其生成数据不写入关卡包，避免 .umap 膨胀；
	// 打开关卡时由 OnConstruction 自动重建即可。
	VineMesh = CreateDefaultSubobject<UProceduralMeshComponent>(TEXT("VineMesh"), /*bTransient=*/true);
	LeafHISM = CreateDefaultSubobject<UHierarchicalInstancedStaticMeshComponent>(TEXT("LeafHISM"), /*bTransient=*/true);
}

void UVineGrowthComponent::BeginPlay()
{
	Super::BeginPlay();

	if (bAutoGrowOnBeginPlay)
	{
		RegenerateVine();
	}
}

void UVineGrowthComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	ClearGrowthTicker();
	Super::EndPlay(EndPlayReason);
}

void UVineGrowthComponent::ClearGrowthTicker()
{
	if (GrowthTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(GrowthTickerHandle);
		GrowthTickerHandle.Reset();
	}
}

void UVineGrowthComponent::ClearVine()
{
	ClearGrowthTicker();

	if (VineMesh)
	{
		VineMesh->ClearAllMeshSections();
	}
	if (LeafHISM)
	{
		LeafHISM->ClearInstances();
	}
}

void UVineGrowthComponent::RegenerateVine()
{
	ClearVine();

	GeneratedNodes.Reset();
	Attractors.Reset();
	Tips.Reset();
	TipCursor = 0;
	GeneratedNodeCount = 0;

	if (!GetOwner() || !GetWorld())
	{
		return;
	}

	// 同一个 Seed + 同一份 Settings => 完全一致的形态
	const int32 EffectiveSeed = Settings.bRandomizeSeed ? FMath::Rand() : Settings.RandomSeed;
	RandomStream = FRandomStream(EffectiveSeed);
	NoiseOffset = FVector(
		RandomStream.FRandRange(-1000.f, 1000.f),
		RandomStream.FRandRange(-1000.f, 1000.f),
		RandomStream.FRandRange(-1000.f, 1000.f));

	const FVector StartLocation = GetOwner()->GetActorLocation();
	const FVector StartNormal = GetOwner()->GetActorUpVector().GetSafeNormal();

	// 多宿主 Mesh：收集所有宿主表面种子（显式列表优先，否则自动发现附近 Mesh）
	// 根分布仍用种子，保证每块 Mesh 都有起点。
	TArray<FVector> Seeds, SeedNormals;
	if (Settings.bEnableSurfaceWrap
		&& (Settings.HostActors.Num() > 0 || Settings.bAutoFindHostMeshes))
	{
		UVineGenerator::CollectHostSeeds(GetWorld(), Settings, StartLocation, GetOwner(), Seeds, SeedNormals);
	}

	// 多宿主全部蔓延：把宿主种子传给根生成器，让两块 Cube 与地板都分到生长起点
	TArray<FVector> RootPositions, RootNormals;
	UVineGenerator::GenerateRootTransforms(GetWorld(), Settings, StartLocation, StartNormal, GetOwner(), RandomStream, RootPositions, RootNormals,
		Seeds.Num() > 0 ? &Seeds : nullptr, Seeds.Num() > 0 ? &SeedNormals : nullptr);

	for (int32 r = 0; r < RootPositions.Num(); ++r)
	{
		FVineNode Root;
		Root.Position = RootPositions[r];
		Root.SurfaceNormal = RootNormals[r];
		Root.Energy = 1.f;
		GeneratedNodes.Add(Root);

		FVineTip MainTip;
		MainTip.NodeIndex = GeneratedNodes.Num() - 1;
		Tips.Add(MainTip);
	}

	// 半径域覆盖：以生长点为球心，铺满半径内所有宿主 Mesh 表面的吸引点
	if (Settings.bEnableSurfaceWrap)
	{
		TArray<FVector> AttractorNormals;
		UVineGenerator::GenerateVolumeAttractors(GetWorld(), Settings, StartLocation, GetOwner(), RandomStream, Attractors, AttractorNormals);
	}
	else
	{
		UVineGenerator::GenerateAttractors(Settings, StartLocation, RandomStream, Attractors);
	}

	// 缓存生长球心，供分帧推进时做距离衰减
	GrowthCenter = StartLocation;

	// 分帧推进：每帧走 NodesPerFrame 步，避免一帧内做完所有射线检测
	GrowthTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateUObject(this, &UVineGrowthComponent::TickGrowth));
}

bool UVineGrowthComponent::TickGrowth(float DeltaTime)
{
	const AActor* Owner = GetOwner();

	for (int32 i = 0; i < FMath::Max(1, NodesPerFrame); ++i)
	{
		if (!UVineGenerator::AdvanceGrowth(GetWorld(), Settings, Owner, Attractors, GeneratedNodes, RandomStream, NoiseOffset, Tips, TipCursor, GrowthCenter))
		{
			// 生长结束：把所有独立藤蔓缝合成一整张连通网（cube 顶面等不再各长一段）
			UVineGenerator::StitchComponents(GetWorld(), Settings, Owner, RandomStream, GrowthCenter, GeneratedNodes);

			// 返回 false 会让 Ticker 自动注销，这里只有效化句柄
			GrowthTickerHandle.Reset();
			RequestMeshBuild();
			return false;
		}
	}

	return true;
}

void UVineGrowthComponent::RequestMeshBuild()
{
	GeneratedNodeCount = GeneratedNodes.Num();

	// 叶片使用独立的随机流，与主生长流互不干扰，保证同 Seed 可复现
	const int32 LeafSeed = (Settings.bRandomizeSeed ? FMath::Rand() : Settings.RandomSeed) + 9187;
	FRandomStream LeafRandom(LeafSeed);

	if (bUseAsyncMeshBuild)
	{
		TWeakObjectPtr<UVineGrowthComponent> WeakThis(this);
		const TArray<FVineNode> NodesSnapshot = GeneratedNodes;
		const FVineGrowthSettings SettingsSnapshot = Settings;

		Async(EAsyncExecution::ThreadPool, [WeakThis, NodesSnapshot, SettingsSnapshot, LeafRandom]() mutable
		{
			FVineMeshData Data;
			FVineMeshBuilder::BuildTubeMesh(NodesSnapshot, SettingsSnapshot, LeafRandom, Data);

			// PMC / HISM 只能在游戏线程写入
			AsyncTask(ENamedThreads::GameThread, [WeakThis, Data]()
			{
				if (UVineGrowthComponent* Self = WeakThis.Get())
				{
					Self->ApplyMeshData(Data);
				}
			});
		});
	}
	else
	{
		FVineMeshData Data;
		FVineMeshBuilder::BuildTubeMesh(GeneratedNodes, Settings, LeafRandom, Data);
		ApplyMeshData(Data);
	}
}

void UVineGrowthComponent::ApplyMeshData(const FVineMeshData& Data)
{
	// 生成的数据是世界坐标；统一转换到组件局部空间再写入 PMC / HISM，
	// 这样无论组件是否跟随 Actor 变换，藤蔓都正确贴合在世界表面上。
	const FTransform CompInv = VineMesh
		? VineMesh->GetComponentTransform().Inverse()
		: (GetOwner() ? GetOwner()->GetActorTransform().Inverse() : FTransform::Identity);

	if (VineMesh)
	{
		VineMesh->ClearAllMeshSections();
		if (Data.Triangles.Num() > 0)
		{
			TArray<FVector> LocalVerts;
			TArray<FVector> LocalNormals;
			LocalVerts.Reserve(Data.Vertices.Num());
			LocalNormals.Reserve(Data.Normals.Num());
			for (const FVector& V : Data.Vertices)
			{
				LocalVerts.Add(CompInv.TransformPosition(V));
			}
			for (const FVector& N : Data.Normals)
			{
				LocalNormals.Add(CompInv.TransformVectorNoScale(N).GetSafeNormal());
			}

			VineMesh->CreateMeshSection_LinearColor(
				0,
				LocalVerts,
				Data.Triangles,
				LocalNormals,
				Data.UVs,
				Data.Colors,
				TArray<FProcMeshTangent>(),
				false,
				true);
		}
		if (VineMaterial)
		{
			VineMesh->SetMaterial(0, VineMaterial);
		}
	}

	if (LeafHISM)
	{
		LeafHISM->ClearInstances();
		if (LeafMesh)
		{
			LeafHISM->SetStaticMesh(LeafMesh);
		}
		if (LeafMaterial)
		{
			LeafHISM->SetMaterial(0, LeafMaterial);
		}
		if (Data.LeafTransforms.Num() > 0)
		{
			// 叶片世界变换 -> 组件局部变换
			TArray<FTransform> LocalLeaves;
			LocalLeaves.Reserve(Data.LeafTransforms.Num());
			for (const FTransform& WT : Data.LeafTransforms)
			{
				LocalLeaves.Add(WT * CompInv);
			}
			// 一次提交全部实例，渲染开销只有 1 个 draw call
			LeafHISM->AddInstances(LocalLeaves, false);
		}
	}
}

void UVineGrowthComponent::CollectBakeGeometry(
	TArray<FVector>& OutVerts,
	TArray<int32>& OutTris,
	TArray<FVector>& OutNormals,
	TArray<FVector2D>& OutUVs,
	TArray<FLinearColor>& OutColors) const
{
	OutVerts.Reset();
	OutTris.Reset();
	OutNormals.Reset();
	OutUVs.Reset();
	OutColors.Reset();

	if (!VineMesh)
	{
		return;
	}

	// PMC 里存的是组件局部坐标；烘焙需要世界坐标（组件在世界原点，变换通常为单位，但一律转换以稳妥）
	const FTransform& CompXform = VineMesh->GetComponentTransform();
	const FProcMeshSection* Section = VineMesh->GetProcMeshSection(0);
	if (!Section)
	{
		return;
	}

	OutVerts.Reserve(Section->ProcVertexBuffer.Num());
	OutNormals.Reserve(Section->ProcVertexBuffer.Num());
	OutUVs.Reserve(Section->ProcVertexBuffer.Num());
	OutColors.Reserve(Section->ProcVertexBuffer.Num());
	for (const FProcMeshVertex& V : Section->ProcVertexBuffer)
	{
		OutVerts.Add(CompXform.TransformPosition(V.Position));
		OutNormals.Add(CompXform.TransformVectorNoScale(V.Normal).GetSafeNormal());
		OutUVs.Add(V.UV0);
		OutColors.Add(FLinearColor(V.Color));
	}
	OutTris.Reserve(Section->ProcIndexBuffer.Num());
	for (int32 Idx : Section->ProcIndexBuffer)
	{
		OutTris.Add(Idx);
	}
}

void UVineGrowthComponent::CollectLeafTransforms(TArray<FTransform>& OutXforms) const
{
	OutXforms.Reset();
	if (!LeafHISM)
	{
		return;
	}
	const FTransform& CompXform = LeafHISM->GetComponentTransform();
	const int32 Count = LeafHISM->GetInstanceCount();
	OutXforms.Reserve(Count);
	for (int32 i = 0; i < Count; ++i)
	{
		FTransform Xform;
		if (LeafHISM->GetInstanceTransform(i, Xform, /*bWorldSpace=*/false))
		{
			// 实例是组件局部坐标，转成世界坐标供烘焙使用
			OutXforms.Add(Xform * CompXform);
		}
	}
}

UStaticMesh* UVineGrowthComponent::BakeToStaticMesh(
	const FString& AssetName,
	const FString& Folder,
	bool bIncludeLeaves,
	bool bSpawnActor)
{
#if WITH_EDITOR
	TArray<FVector> Verts, Normals;
	TArray<int32> Tris;
	TArray<FVector2D> UVs;
	TArray<FLinearColor> Colors;
	CollectBakeGeometry(Verts, Tris, Normals, UVs, Colors);

	if (Verts.Num() < 3 || Tris.Num() < 3)
	{
		UE_LOG(LogVineGrowthBake, Error, TEXT("烘焙失败：没有可烘焙的藤蔓网格，请先生成藤蔓（GeneratedNodeCount=%d）"), GeneratedNodeCount);
		return nullptr;
	}

	TArray<FTransform> LeafXforms;
	if (bIncludeLeaves)
	{
		CollectLeafTransforms(LeafXforms);
	}

	// 以生成器 Actor 位置为资产原点（Pivot），使 StaticMeshActor 放到原位置后藤蔓保持原位
	const FVector Pivot = GetOwner() ? GetOwner()->GetActorLocation() : FVector::ZeroVector;
	UStaticMesh* LeafSource = (bIncludeLeaves && LeafHISM) ? LeafHISM->GetStaticMesh() : nullptr;

	FString Error;
	UStaticMesh* Baked = FVineBaker::Bake(
		Verts, Tris, Normals, UVs, Colors,
		LeafSource, LeafXforms,
		VineMaterial, LeafMaterial,
		bIncludeLeaves,
		AssetName, Folder,
		Pivot, Error);

	if (!Baked)
	{
		UE_LOG(LogVineGrowthBake, Error, TEXT("烘焙失败：%s"), *Error);
		return nullptr;
	}

	UE_LOG(LogVineGrowthBake, Display, TEXT("%s"), *Error);

	if (bSpawnActor && GetWorld())
	{
		FActorSpawnParameters Params;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		AStaticMeshActor* Actor = GetWorld()->SpawnActor<AStaticMeshActor>(AStaticMeshActor::StaticClass(), Pivot, FRotator::ZeroRotator, Params);
		if (Actor)
		{
			Actor->SetActorLabel(AssetName + TEXT("_Baked"));
			UStaticMeshComponent* SMC = Actor->GetStaticMeshComponent();
			SMC->SetStaticMesh(Baked);
			// 静态网格资产自带两个材质槽（枝干/叶片），无需再逐槽设置
		}
	}

	return Baked;
#else
	UE_LOG(LogVineGrowthBake, Warning, TEXT("BakeToStaticMesh 仅在编辑器中可用"));
	return nullptr;
#endif
}
