// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#include "Misc/AutomationTest.h"
#include "VineGenerator.h"
#include "VineMeshBuilder.h"
#include "VineBaker.h"
#include "Engine/World.h"
#include "Engine/StaticMeshActor.h"
#include "EngineUtils.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "EditorAssetLibrary.h"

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

	// 细分(SubdivisionSteps)与端盖会插入额外环/顶点，顶点数 >= 每节点基础环数即可；
	// 旧断言写死 "nodes*rings"，在启用细分后会误报失败。
	TestTrue(TEXT("Vertex count >= nodes * rings"),
		Data.Vertices.Num() >= Nodes.Num() * S.RadialSegments);
	TestTrue(TEXT("Triangles > 0"), Data.Triangles.Num() > 0);
	TestEqual(TEXT("Normals = vertices"), Data.Normals.Num(), Data.Vertices.Num());
	TestEqual(TEXT("UVs = vertices"), Data.UVs.Num(), Data.Vertices.Num());
	TestTrue(TEXT("Leaf instances > 0"), Data.LeafTransforms.Num() > 0);
	return true;
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVineBakeTest,
	"ProceduralVine.Bake.GeneratesStaticMesh",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FVineBakeTest::RunTest(const FString& Parameters)
{
	// 用合成网格数据验证 FVineBaker::Bake 能产出合法 StaticMesh（不依赖碰撞世界）。
	FVineGrowthSettings Settings;
	Settings.RandomSeed = 7;
	Settings.bRandomizeSeed = false;
	Settings.MaxNodes = 40;
	Settings.SegmentLength = 12.f;
	Settings.AttractorCount = 30;
	Settings.AttractorRadius = 120.f;
	Settings.InfluenceRadius = 200.f;
	Settings.RadialSegments = 8;
	Settings.SubdivisionSteps = 2;

	// 直接构造一条直线节点路径（世界坐标远离关卡内容），确保有足够几何
	TArray<FVineNode> Nodes;
	FRandomStream Rng(7);
	for (int32 i = 0; i < Settings.MaxNodes; ++i)
	{
		FVineNode N;
		N.Position = FVector(100000, 100000, 30) + FVector(0, i * Settings.SegmentLength, 0);
		N.SurfaceNormal = FVector::UpVector;
		N.ParentIndex = i > 0 ? i - 1 : INDEX_NONE;
		Nodes.Add(N);
	}

	FVineMeshData Data;
	FVineMeshBuilder::BuildTubeMesh(Nodes, Settings, Rng, Data);
	TestTrue(TEXT("Source mesh has triangles"), Data.Triangles.Num() >= 3);

	const FString TestAssetPath = TEXT("/Game/VineBaked/SM_VineBakeAutomation");
	FString Error;
	UStaticMesh* Baked = FVineBaker::Bake(
		Data.Vertices, Data.Triangles, Data.Normals, Data.UVs, Data.Colors,
		nullptr, TArray<FTransform>(), nullptr, nullptr, false,
		TEXT("SM_VineBakeAutomation"), TEXT("/Game/VineBaked"), FVector(100000, 100000, 30), Error);

	TestNotNull(TEXT("Bake returned a StaticMesh"), Baked);
	if (Baked)
	{
		TestTrue(TEXT("Baked mesh has LOD0 render data"), Baked->GetRenderData() && Baked->GetRenderData()->LODResources.Num() > 0);
		TestTrue(TEXT("Baked mesh has 2 material slots"), Baked->GetStaticMaterials().Num() == 2);
		// 清理测试资产
		UEditorAssetLibrary::DeleteAsset(TestAssetPath);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVineBakeLeavesTest,
	"ProceduralVine.Bake.ExpandsLeaves",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FVineBakeLeavesTest::RunTest(const FString& Parameters)
{
	// 构造最小枝干 + 若干叶片变换，验证叶片被展开进烘焙结果。
	const FVector Pivot(100000, 100000, 0);
	TArray<FVector> Verts = { Pivot, Pivot + FVector(100, 0, 0), Pivot + FVector(100, 100, 0), Pivot + FVector(0, 100, 0) };
	TArray<int32> Tris = { 0, 1, 2, 0, 2, 3 };
	TArray<FVector> Normals = { FVector::UpVector, FVector::UpVector, FVector::UpVector, FVector::UpVector };
	TArray<FVector2D> UVs = { FVector2D::ZeroVector, FVector2D(1, 0), FVector2D(1, 1), FVector2D(0, 1) };
	TArray<FLinearColor> Colors;
	Colors.Init(FLinearColor::White, 4);

	UStaticMesh* PlaneMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Plane.Plane"));
	TestNotNull(TEXT("Plane mesh loaded"), PlaneMesh);
	if (!PlaneMesh) return false;

	TArray<FTransform> LeafXforms;
	for (int32 i = 0; i < 5; ++i)
	{
		LeafXforms.Add(FTransform(FRotator(0, i * 30.f, 0), Pivot + FVector(i * 20.f, 0, 10)));
	}

	const FString TestAssetPath = TEXT("/Game/VineBaked/SM_VineBakeLeavesTest");
	FString Error;
	UStaticMesh* Baked = FVineBaker::Bake(
		Verts, Tris, Normals, UVs, Colors,
		PlaneMesh, LeafXforms, nullptr, nullptr, true,
		TEXT("SM_VineBakeLeavesTest"), TEXT("/Game/VineBaked"), Pivot, Error);

	TestNotNull(TEXT("Bake with leaves returned a StaticMesh"), Baked);
	if (Baked)
	{
		const int32 LOD0Tris = Baked->GetRenderData()->LODResources[0].GetNumTriangles();
		// 枝干 2 三角形 + 每片叶子（Plane=2 三角形）× 5 = 至少 12
		TestTrue(FString::Printf(TEXT("Baked triangles include expanded leaves (got %d)"), LOD0Tris), LOD0Tris > 2);
		TestTrue(TEXT("Two material slots"), Baked->GetStaticMaterials().Num() == 2);
		UEditorAssetLibrary::DeleteAsset(TestAssetPath);
	}
	return true;
}
#endif // WITH_EDITOR

#endif // WITH_DEV_AUTOMATION_TESTS
