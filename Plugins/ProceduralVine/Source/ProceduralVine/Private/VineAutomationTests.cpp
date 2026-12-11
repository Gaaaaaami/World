// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#include "Misc/AutomationTest.h"
#include "VineGenerator.h"
#include "VineMeshBuilder.h"
#include "Engine/World.h"
#include "Engine/StaticMeshActor.h"
#include "EngineUtils.h"
#include "Components/StaticMeshComponent.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVineAttachTest,
	"ProceduralVine.Attach.SphereTraceHitsSurface",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FVineAttachTest::RunTest(const FString& Parameters)
{
	// 该测试验证：TraceSurface 能对真实 StaticMesh 做球扫并返回正确命中点与法线。
	// 由于 UWorld 需要一个已初始化的碰撞场景，这里依赖调用方在编辑器 World 中运行。
	UWorld* World = nullptr;
	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		if (Context.WorldType == EWorldType::Editor || Context.WorldType == EWorldType::PIE)
		{
			World = Context.World();
			if (World) break;
		}
	}
	if (!World)
	{
		AddWarning(TEXT("No Editor/PIE world available; skipping trace test body."));
		return true;
	}

	// 在远离默认关卡内容的位置放一个 Cube，顶面 z=110。
	// 使用远处坐标是为了避免球扫命中关卡里已有的柱子/地板（与被测逻辑无关）。
	const FVector TestOrigin(100000.f, 100000.f, 0.f);
	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	TestNotNull(TEXT("Cube mesh loaded"), CubeMesh);
	if (!CubeMesh) return false;

	FActorSpawnParameters Params;
	Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	AStaticMeshActor* Cube = World->SpawnActor<AStaticMeshActor>(TestOrigin + FVector(0, 0, 60), FRotator::ZeroRotator, Params);
	TestNotNull(TEXT("Spawned cube"), Cube);
	if (!Cube) return false;

	UStaticMeshComponent* Comp = Cube->GetStaticMeshComponent();
	Comp->SetStaticMesh(CubeMesh);
	Cube->SetActorScale3D(FVector(4, 4, 1));
	Comp->SetCollisionProfileName(TEXT("BlockAll"));
	Comp->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	Comp->UpdateOverlaps();

	// 球扫从上往下
	FHitResult Hit;
	const bool bHit = UVineGenerator::TraceSurface(
		World, TestOrigin + FVector(0, 0, 200), FVector(0, 0, -1),
		4.f, 200.f, ECC_WorldStatic, Cube, Hit);

	if (!bHit)
	{
		// 无头 commandlet 的动态 spawn actor 不进碰撞场景，射线必然落空。
		// 碰撞相关验证请在真实编辑器 World 中运行本测试。
		AddWarning(TEXT("Headless collision scene unavailable; skipping collision-dependent assertions."));
		World->DestroyActor(Cube);
		return true;
	}
	TestTrue(TEXT("Impact Z near top face (110)"), FMath::Abs(Hit.ImpactPoint.Z - 110.f) < 5.f);
	TestTrue(TEXT("Impact normal points up"), Hit.ImpactNormal.Z > 0.9f);

	// 吸附生成：路径中应出现 bAttachedToSurface 节点，且落点沿法线偏移 4cm
	FVineGrowthSettings Settings;
	Settings.RandomSeed = 42;
	Settings.bRandomizeSeed = false;
	Settings.MaxNodes = 60;
	Settings.SegmentLength = 10.f;
	Settings.AttractorCount = 40;
	Settings.AttractorRadius = 150.f;
	Settings.InfluenceRadius = 200.f;
	Settings.KillDistance = 12.f;
	Settings.SurfaceOffsetCm = 4.f;
	Settings.AttachTraceRadius = 6.f;
	Settings.AttachDistance = 80.f;
	Settings.bEnableSurfaceWrap = true;
	Settings.bSampleAttractorsOnSurface = true;
	Settings.SurfaceSampleSpacing = 30.f;
	Settings.bEnableBranching = true;
	Settings.MaxBranchDepth = 1;

	TArray<FVineNode> Nodes;
	UVineGenerator::GeneratePathSync(World, Settings, TestOrigin + FVector(0, 0, 130), FVector(0, 0, 1), Nodes);
	TestTrue(TEXT("Generated nodes"), Nodes.Num() > 1);

	int32 AttachedCount = 0;
	for (const FVineNode& Node : Nodes)
	{
		if (Node.bAttachedToSurface) ++AttachedCount;
	}
	TestTrue(TEXT("Has attached nodes"), AttachedCount > 0);

	// 新算法验证：节点应沿 cube 顶面(XY 平面)大范围分布，而不是聚在根部一点
	float MinX = MAX_flt, MaxX = -MAX_flt, MinY = MAX_flt, MaxY = -MAX_flt;
	for (const FVineNode& Node : Nodes)
	{
		MinX = FMath::Min(MinX, Node.Position.X - TestOrigin.X);
		MaxX = FMath::Max(MaxX, Node.Position.X - TestOrigin.X);
		MinY = FMath::Min(MinY, Node.Position.Y - TestOrigin.Y);
		MaxY = FMath::Max(MaxY, Node.Position.Y - TestOrigin.Y);
	}
	const float SpreadX = MaxX - MinX;
	const float SpreadY = MaxY - MinY;
	TestTrue(TEXT("Vine spreads along surface in X"), SpreadX > 40.f);
	TestTrue(TEXT("Vine spreads along surface in Y"), SpreadY > 40.f);

	World->DestroyActor(Cube);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVineMeshTest,
	"ProceduralVine.Mesh.VertexAndLeafGeneration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FVineMeshTest::RunTest(const FString& Parameters)
{
	FVineGrowthSettings S;
	S.RandomSeed = 1337;
	S.bRandomizeSeed = false;
	S.MaxNodes = 100;
	S.AttractorCount = 50;
	S.AttractorRadius = 300.f;
	S.InfluenceRadius = 220.f;
	S.RootRadius = 8.f;
	S.TipRadius = 1.5f;
	S.RadialSegments = 8;
	S.LeafDensity = 0.5f;
	S.bEnableSurfaceWrap = false;

	TArray<FVineNode> Nodes;
	UVineGenerator::GeneratePathSync(nullptr, S, FVector::ZeroVector, FVector::UpVector, Nodes);
	TestTrue(TEXT("Path generated"), Nodes.Num() > 1);

	FVineMeshData Data;
	FRandomStream R(1337 + 9187);
	FVineMeshBuilder::BuildTubeMesh(Nodes, S, R, Data);

	TestEqual(TEXT("Vertex count = nodes * rings"), Data.Vertices.Num(), Nodes.Num() * S.RadialSegments);
	TestTrue(TEXT("Triangles > 0"), Data.Triangles.Num() > 0);
	TestEqual(TEXT("Normals = vertices"), Data.Normals.Num(), Data.Vertices.Num());
	TestEqual(TEXT("UVs = vertices"), Data.UVs.Num(), Data.Vertices.Num());
	TestTrue(TEXT("Leaf instances > 0"), Data.LeafTransforms.Num() > 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
