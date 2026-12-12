// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#include "VineGenerator.h"
#include "VineMeshBuilder.h"
#include "Engine/World.h"
#include "CollisionShape.h"
#include "CollisionQueryParams.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "Components/StaticMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"

namespace VineLocal
{
	/** 沿切线方向做 Perlin 横向扰动：去掉平行分量，避免生长速度畸变 */
	static FVector PerturbByPerlin(const FVector& InDir, const FVector& Position, const FVineGrowthSettings& Settings, const FVector& NoiseOffset)
	{
		const FVector Dir = InDir.GetSafeNormal();
		const FVector Sample = Position * Settings.NoiseFrequency + NoiseOffset;

		const FVector Noise(
			FMath::PerlinNoise3D(Sample),
			FMath::PerlinNoise3D(Sample + FVector(17.31f, 9.17f, 3.77f)),
			FMath::PerlinNoise3D(Sample + FVector(43.11f, 71.53f, 19.05f))
		);

		const FVector Lateral = FVector::VectorPlaneProject(Noise, Dir);
		return (Dir + Lateral * Settings.NoiseAmplitude).GetSafeNormal();
	}

	/** 由法线构造稳定的切平面正交基（避免依赖引擎版本相关的 FindBestAxisVectors） */
	static void BuildTangentBasis(const FVector& Normal, FVector& OutU, FVector& OutV)
	{
		const FVector N = Normal.GetSafeNormal();
		const FVector Ref = FMath::Abs(N.Z) < 0.9f ? FVector::UpVector : FVector::ForwardVector;
		OutU = FVector::VectorPlaneProject(Ref, N).GetSafeNormal();
		OutV = FVector::CrossProduct(N, OutU).GetSafeNormal();
	}

	/** 攀爬高度上限：以原点(Actor Location)为基准，<=0 表示不限制。返回世界 Z 上限。 */
	static float ClimbCeilingZ(const FVineGrowthSettings& Settings, const FVector& Origin)
	{
		return Settings.MaxClimbHeight > 0.f ? Origin.Z + Settings.MaxClimbHeight : TNumericLimits<float>::Max();
	}

	/** 世界坐标 P 是否越过攀爬高度上限 */
	static bool AboveCeiling(const FVector& P, float CeilingZ)
	{
		return P.Z > CeilingZ;
	}
}

bool UVineGenerator::TraceSurface(
	UObject* WorldContextObject,
	const FVector& Start,
	const FVector& Direction,
	float TraceRadius,
	float TraceDistance,
	TEnumAsByte<ECollisionChannel> Channel,
	const AActor* IgnoreActor,
	FHitResult& OutHit)
{
	UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
	if (!World || TraceRadius <= 0.f || TraceDistance <= 0.f)
	{
		return false;
	}

	const FVector End = Start + Direction.GetSafeNormal() * TraceDistance;
	const FCollisionShape Sphere = FCollisionShape::MakeSphere(TraceRadius);
	FCollisionQueryParams Params(FName(TEXT("VineSurfaceTrace")), false, IgnoreActor);

	OutHit = FHitResult();
	return World->SweepSingleByChannel(OutHit, Start, End, FQuat::Identity, Channel, Sphere, Params);
}

void UVineGenerator::GenerateAttractors(const FVineGrowthSettings& Settings, const FVector& Center, FRandomStream& Random, TArray<FVector>& OutAttractors)
{
	OutAttractors.Reset();
	OutAttractors.Reserve(Settings.AttractorCount);
	const float CeilingZ = VineLocal::ClimbCeilingZ(Settings, Center);

	for (int32 i = 0; i < Settings.AttractorCount; ++i)
	{
		// 球内均匀分布：半径取立方根，避免吸引点堆积在球心
		const FVector UnitDir = Random.VRand();
		const float Radius = Settings.AttractorRadius * FMath::Pow(Random.FRand(), 1.f / 3.f);
		FVector P = Center + UnitDir * Radius;
		if (Settings.MaxClimbHeight > 0.f && P.Z > CeilingZ)
		{
			P.Z = CeilingZ;
		}
		OutAttractors.Add(P);
	}
}

void UVineGenerator::GenerateVolumeAttractors(
	UWorld* World,
	const FVineGrowthSettings& Settings,
	const FVector& Center,
	const AActor* IgnoreActor,
	FRandomStream& Random,
	TArray<FVector>& OutAttractors,
	TArray<FVector>& OutNormals)
{
	OutAttractors.Reset();
	OutNormals.Reset();

	if (!World)
	{
		GenerateAttractors(Settings, Center, Random, OutAttractors);
		OutNormals.Init(FVector::UpVector, OutAttractors.Num());
		return;
	}

	const float Radius = FMath::Max(50.f, Settings.GrowthRadius);
	const float RadiusSq = FMath::Square(Radius);
	const float Spacing = FMath::Max(18.f, Settings.SurfaceSampleSpacing);
	const float MinDistSq = FMath::Square(Spacing * 0.78f);
	const float Lift = FMath::Max(Settings.SurfaceOffsetCm + Settings.AttachTraceRadius + 2.f, 8.f);
	const int32 MaxPoints = FMath::Max(200, Settings.AttractorCount);
	// 高度限制：攀爬上限之上的表面不铺吸引点，藤蔓自然不会长上去
	const float CeilingZ = VineLocal::ClimbCeilingZ(Settings, Center);

	// 允许的宿主判定：显式列表优先，否则自动发现模式接受任意 Static/Skeletal Mesh。
	auto IsAllowedHost = [&](const AActor* Actor) -> bool
	{
		if (!Actor || Actor == IgnoreActor)
		{
			return false;
		}
		if (Settings.HostActors.Num() > 0)
		{
			for (const TWeakObjectPtr<AActor>& H : Settings.HostActors)
			{
				if (H.Get() == Actor)
				{
					return true;
				}
			}
			return false;
		}
		return Settings.bAutoFindHostMeshes;
	};

	struct FSample { FVector Pos; FVector Normal; };
	TArray<FSample> Accepted;

	// 性能：去重从 O(n²) 线性扫描改为空间哈希网格。
	// cell 边长 = 去重半径(MinDist)，因此任何距离 < MinDist 的点必落在同格或相邻 26 格内，
	// 只需查 27 个格子即可等价判定，采样点上万时提速一个数量级。
	const float CellSize = FMath::Max(1.f, FMath::Sqrt(MinDistSq));
	TMap<FIntVector, TArray<int32>> DedupGrid;
	DedupGrid.Reserve(4096);

	auto TryAddSample = [&](const FHitResult& Hit)
	{
		const FVector SurfacePoint = Hit.ImpactPoint;
		const FVector SurfaceNormal = Hit.ImpactNormal.GetSafeNormal();
		// 只保留朝上 / 侧向表面；朝下的底面画面里看不见，跳过
		if (SurfaceNormal.Z < -0.55f)
		{
			return;
		}
		// 半径域裁剪：只接受落在生长球内的表面点
		if (FVector::DistSquared(SurfacePoint, Center) > RadiusSq)
		{
			return;
		}
		// 攀爬高度限制：高于上限的表面点不铺吸引点
		if (VineLocal::AboveCeiling(SurfacePoint, CeilingZ))
		{
			return;
		}
		const FIntVector Cell(
			FMath::FloorToInt(SurfacePoint.X / CellSize),
			FMath::FloorToInt(SurfacePoint.Y / CellSize),
			FMath::FloorToInt(SurfacePoint.Z / CellSize));
		// 只检查 3×3×3 相邻格；逻辑与原来的全量扫描等价
		for (int32 dx = -1; dx <= 1; ++dx)
		for (int32 dy = -1; dy <= 1; ++dy)
		for (int32 dz = -1; dz <= 1; ++dz)
		{
			const TArray<int32>* Bucket = DedupGrid.Find(Cell + FIntVector(dx, dy, dz));
			if (!Bucket)
			{
				continue;
			}
			for (int32 Idx : *Bucket)
			{
				if (FVector::DistSquared(Accepted[Idx].Pos, SurfacePoint) < MinDistSq)
				{
					return;
				}
			}
		}
		const int32 NewIdx = Accepted.Num();
		Accepted.Add({ SurfacePoint, SurfaceNormal });
		DedupGrid.FindOrAdd(Cell).Add(NewIdx);
	};

	// 对每个宿主 Mesh 的包围盒做"顶面网格 + 四周侧面网格"扫描。
	// 只扫朝上/侧向可见面，均匀覆盖所有宿主的全部表面。
	for (TActorIterator<AActor> It(World); It; ++It)
	{
		AActor* Actor = *It;
		if (!IsAllowedHost(Actor))
		{
			continue;
		}
		if (!Actor->GetComponentByClass(UStaticMeshComponent::StaticClass())
			&& !Actor->GetComponentByClass(USkeletalMeshComponent::StaticClass()))
		{
			continue;
		}

		FVector BoundsCenter, Extent;
		Actor->GetActorBounds(true, BoundsCenter, Extent);
		if (Extent.IsNearlyZero())
		{
			continue;
		}
		// 快速剔除：包围盒到球心最近点都超出半径则跳过
		const FVector Closest(
			FMath::Clamp(Center.X, BoundsCenter.X - Extent.X, BoundsCenter.X + Extent.X),
			FMath::Clamp(Center.Y, BoundsCenter.Y - Extent.Y, BoundsCenter.Y + Extent.Y),
			FMath::Clamp(Center.Z, BoundsCenter.Z - Extent.Z, BoundsCenter.Z + Extent.Z));
		if (FVector::DistSquared(Closest, Center) > RadiusSq)
		{
			continue;
		}

		const float TopZ = BoundsCenter.Z + Extent.Z;
		const float BottomZ = BoundsCenter.Z - Extent.Z;
		const float ScanDepth = (Extent.Z * 2.f) + Lift + 80.f;

		// --- 顶面：XY 网格从上往下打 ---
		const int32 NX = FMath::Clamp(FMath::CeilToInt(2.f * Extent.X / Spacing), 1, 64);
		const int32 NY = FMath::Clamp(FMath::CeilToInt(2.f * Extent.Y / Spacing), 1, 64);
		for (int32 ix = 0; ix <= NX; ++ix)
		{
			const float X = BoundsCenter.X - Extent.X + (2.f * Extent.X) * float(ix) / float(NX);
			for (int32 iy = 0; iy <= NY; ++iy)
			{
				const float Y = BoundsCenter.Y - Extent.Y + (2.f * Extent.Y) * float(iy) / float(NY);
				const FVector Start(X, Y, TopZ + Lift + 40.f);
				FHitResult Hit;
				if (TraceSurface(World, Start, -FVector::UpVector, Settings.AttachTraceRadius,
					ScanDepth, Settings.AttachChannel, IgnoreActor, Hit))
				{
					TryAddSample(Hit);
				}
			}
		}

		// --- 四周侧面：按水平法线方向网格扫描 ---
		const FVector AxisDirs[4] = { FVector(1,0,0), FVector(-1,0,0), FVector(0,1,0), FVector(0,-1,0) };
		for (const FVector& D : AxisDirs)
		{
			const bool bAlongX = FMath::Abs(D.X) > 0.5f;
			const float SpanH = bAlongX ? Extent.Y : Extent.X;
			const float Wall = bAlongX ? (BoundsCenter.X + D.X * Extent.X) : (BoundsCenter.Y + D.Y * Extent.Y);
			const float WallDepth = (bAlongX ? Extent.X : Extent.Y) * 2.f + Lift + 80.f;

			const int32 NU = FMath::Clamp(FMath::CeilToInt(2.f * SpanH / Spacing), 1, 64);
			const int32 NV = FMath::Clamp(FMath::CeilToInt((TopZ - BottomZ) / Spacing), 1, 32);
			for (int32 iu = 0; iu <= NU; ++iu)
			{
				const float U = (bAlongX ? BoundsCenter.Y : BoundsCenter.X) - SpanH + (2.f * SpanH) * float(iu) / float(NU);
				for (int32 iv = 0; iv <= NV; ++iv)
				{
					const float Z = BottomZ + (TopZ - BottomZ) * float(iv) / float(NV);
					const FVector Start = bAlongX
						? FVector(Wall + D.X * (Lift + 40.f), U, Z)
						: FVector(U, Wall + D.Y * (Lift + 40.f), Z);
					FHitResult Hit;
					if (TraceSurface(World, Start, -D, Settings.AttachTraceRadius,
						WallDepth, Settings.AttachChannel, IgnoreActor, Hit))
					{
						TryAddSample(Hit);
					}
				}
			}
		}
	}

	// 随机打乱，避免扫描顺序导致藤蔓总是从某个角开始
	for (int32 i = Accepted.Num() - 1; i > 0; --i)
	{
		const int32 j = Random.RandRange(0, i);
		Accepted.Swap(i, j);
	}
	const int32 Keep = FMath::Min(MaxPoints, Accepted.Num());
	OutAttractors.Reserve(Keep);
	OutNormals.Reserve(Keep);
	for (int32 i = 0; i < Keep; ++i)
	{
		OutAttractors.Add(Accepted[i].Pos + Accepted[i].Normal * Settings.SurfaceOffsetCm);
		OutNormals.Add(Accepted[i].Normal);
	}

	if (OutAttractors.Num() == 0)
	{
		GenerateAttractors(Settings, Center, Random, OutAttractors);
		OutNormals.Init(FVector::UpVector, OutAttractors.Num());
	}
}

void UVineGenerator::CollectHostSeeds(
	UWorld* World,
	const FVineGrowthSettings& Settings,
	const FVector& Origin,
	const AActor* IgnoreActor,
	TArray<FVector>& OutSeeds,
	TArray<FVector>& OutSeedNormals)
{
	OutSeeds.Reset();
	OutSeedNormals.Reset();
	if (!World)
	{
		return;
	}

	// 半径域约束：根种子宿主必须在生长球内。
	// 旧值 max(AttractorRadius*2, 1200) 会把远在球外的宿主（如把中心点拖远后的 cube）
	// 仍当成种子来源 → cube 上照样长出根 → 再被缝合/建桥连回主网，形成"强制绑定"。
	// 改用 GrowthRadius，并以包围盒最近点到球心的距离判断（大地板虽中心远但覆盖球心，应保留）。
	const float MaxDist = FMath::Max(50.f, Settings.GrowthRadius);
	const float MaxDistSq = FMath::Square(MaxDist);
	const float Lift = FMath::Max(Settings.SurfaceOffsetCm + Settings.AttachTraceRadius + 2.f, 8.f);

	// 判断是否命中"允许宿主"：显式列表优先，否则自动发现模式接受任意 StaticMesh
	auto IsAllowedHost = [&](const AActor* Actor) -> bool
	{
		if (!Actor || Actor == IgnoreActor)
		{
			return false;
		}
		if (Settings.HostActors.Num() > 0)
		{
			for (const TWeakObjectPtr<AActor>& H : Settings.HostActors)
			{
				if (H.Get() == Actor)
				{
					return true;
				}
			}
			return false;
		}
		return Settings.bAutoFindHostMeshes;
	};

	// 对每个候选 Actor 取包围盒 8 角作为采样种子：从包围盒外沿指向中心下扫捕获表面。
	// 这样柱状/块状 Mesh 的多个面都能成为藤蔓的攀附起点。
	for (TActorIterator<AActor> It(World); It; ++It)
	{
		AActor* Actor = *It;
		if (!IsAllowedHost(Actor))
		{
			continue;
		}
		if (!Cast<UStaticMeshComponent>(Actor->GetComponentByClass(UStaticMeshComponent::StaticClass()))
			&& !Actor->GetComponentByClass(USkeletalMeshComponent::StaticClass()))
		{
			continue;
		}

		FVector Center, Extent;
		Actor->GetActorBounds(true, Center, Extent);
		if (Extent.IsNearlyZero())
		{
			continue;
		}
		// 用包围盒最近点到球心的距离判断：大地板中心可能远离球心，
		// 但只要它覆盖球心（最近点在球内）就应作为宿主；远处 cube 最近点在球外则剔除。
		const FVector Closest(
			FMath::Clamp(Origin.X, Center.X - Extent.X, Center.X + Extent.X),
			FMath::Clamp(Origin.Y, Center.Y - Extent.Y, Center.Y + Extent.Y),
			FMath::Clamp(Origin.Z, Center.Z - Extent.Z, Center.Z + Extent.Z));
		if (FVector::DistSquared(Closest, Origin) > MaxDistSq)
		{
			continue;
		}

		const float SafeExtent = FMath::Max(Extent.GetMax(), 20.f);
		int32 SeedsForThis = 0;

		// 顶面中心种子：大地板从四角扩展时中心可能超出 AttractorRadius，
		// 显式补一个中心点才能让藤蔓铺满整块表面，而不是只在边缘绕圈。
		{
			const FVector TopCenter = Center + FVector(0.f, 0.f, Extent.Z);
			const FVector ScanStart = TopCenter + FVector::UpVector * (Lift + SafeExtent);
			FHitResult Hit;
			if (TraceSurface(World, ScanStart, -FVector::UpVector, Settings.AttachTraceRadius,
				SafeExtent * 2.f + Lift + 60.f, Settings.AttachChannel, IgnoreActor, Hit)
				&& IsAllowedHost(Hit.GetActor())
				&& Hit.ImpactNormal.Z > -0.5f)
			{
				OutSeeds.Add(Hit.ImpactPoint);
				OutSeedNormals.Add(Hit.ImpactNormal.GetSafeNormal());
				++SeedsForThis;
			}
		}

		// 先采顶面四角（cz=+1），再采底面与侧面。旧的 cz 从 -1 开始且只留 5 个种子，
		// 大地板的右上/右下角永远采不到，藤蔓自然铺不到地板远端。
		for (int32 cz = 1; cz >= -1; --cz)
		{
			for (int32 cx = -1; cx <= 1; ++cx)
			{
				for (int32 cy = -1; cy <= 1; ++cy)
				{
					if (cx == 0 && cy == 0 && cz == 0)
					{
						continue;
					}
					const FVector RawDir{float(cx), float(cy), float(cz)};
					const FVector Dir = RawDir.GetSafeNormal();
					const FVector Outside = Center + FVector(float(cx) * Extent.X, float(cy) * Extent.Y, float(cz) * Extent.Z);
					const FVector ScanStart = Outside + Dir * (Lift + SafeExtent * 0.5f);
					FHitResult Hit;
					if (TraceSurface(World, ScanStart, -Dir, Settings.AttachTraceRadius,
						SafeExtent * 2.f + Lift + 60.f, Settings.AttachChannel, IgnoreActor, Hit)
						&& IsAllowedHost(Hit.GetActor())
						&& Hit.ImpactNormal.Z > -0.5f)
					{
						OutSeeds.Add(Hit.ImpactPoint);
						OutSeedNormals.Add(Hit.ImpactNormal.GetSafeNormal());
						if (++SeedsForThis >= 12)
						{
							break;
						}
					}
				}
				if (SeedsForThis >= 12) break;
			}
			if (SeedsForThis >= 12) break;
		}
	}
}

int32 UVineGenerator::GetVineRootCount(const FVineGrowthSettings& Settings)
{
	const int32 MaxRoots = FMath::Clamp(Settings.MaxVineRoots, 1, 128);
	const float Density = FMath::Clamp(Settings.VineDensity, 0.f, 1.f);
	return FMath::Clamp(FMath::RoundToInt(FMath::Lerp(1.f, float(MaxRoots), Density)), 1, MaxRoots);
}

void UVineGenerator::GenerateRootTransforms(
	UWorld* World,
	const FVineGrowthSettings& Settings,
	const FVector& Origin,
	const FVector& OriginNormal,
	const AActor* IgnoreActor,
	FRandomStream& Random,
	TArray<FVector>& OutPositions,
	TArray<FVector>& OutNormals,
	const TArray<FVector>* InSeeds,
	const TArray<FVector>* InSeedNormals)
{
	const int32 RootCount = GetVineRootCount(Settings);
	OutPositions.Reset();
	OutNormals.Reset();
	OutPositions.Reserve(RootCount);
	OutNormals.Reserve(RootCount);

	const FVector N = OriginNormal.GetSafeNormal();
	const float Lift = FMath::Max(Settings.SurfaceOffsetCm + Settings.AttachTraceRadius + 2.f, 8.f);
	const float CeilingZ = VineLocal::ClimbCeilingZ(Settings, Origin);

	// 第 0 根始终在 Origin，保证多次生成可复现，也为单宿主场景保留旧行为。
	OutPositions.Add(Origin + N * Settings.SurfaceOffsetCm);
	OutNormals.Add(N);

	// 多宿主"全部蔓延"：把其余根均匀分配到各宿主种子上。
	// 种子由 CollectHostSeeds 从每块 Mesh 的包围盒面采集而来，
	// 这样第二块 Cube 和地板中心都会有自己的生长起点。
	if (Settings.bDistributeRootsAcrossHosts && InSeeds && InSeeds->Num() > 1)
	{
		// 分成"高处宿主"(Cube 侧面/顶面) 与"地面宿主"两组，各给配额。
		// 纯最远点采样会被大地板角点占满，导致柱子几乎分不到根。
		TArray<int32> HighCandidates, LowCandidates;
		const float HighThreshold = Origin.Z + 40.f;
		for (int32 s = 0; s < InSeeds->Num(); ++s)
		{
			if (FVector::Dist((*InSeeds)[s], Origin) < Settings.SurfaceSampleSpacing * 1.5f)
			{
				continue;
			}
			// 底面朝下的种子会铺到地板背面，画面里看不见，跳过
			if (InSeedNormals && s < InSeedNormals->Num() && (*InSeedNormals)[s].Z < -0.5f)
			{
				continue;
			}
			if ((*InSeeds)[s].Z > HighThreshold)
			{
				HighCandidates.Add(s);
			}
			else
			{
				// 地面高度只接受朝上的顶面种子；侧面种子会让藤蔓贴着地板边缘走
				if (InSeedNormals && s < InSeedNormals->Num() && (*InSeedNormals)[s].Z < 0.5f)
				{
					continue;
				}
				LowCandidates.Add(s);
			}
		}

		const int32 Extra = RootCount - 1;
		int32 HighQuota = FMath::Clamp(FMath::CeilToInt(Extra * 0.4f), 2, Extra);
		HighQuota = FMath::Min(HighQuota, HighCandidates.Num());
		int32 LowQuota = Extra - HighQuota;
		if (LowQuota > LowCandidates.Num())
		{
			LowQuota = LowCandidates.Num();
			HighQuota = FMath::Min(Extra - LowQuota, HighCandidates.Num());
		}

		TArray<int32> Chosen;
		auto PickFarthest = [&](const TArray<int32>& Candidates, int32 Count)
		{
			for (int32 i = 0; i < Count; ++i)
			{
				int32 BestIndex = INDEX_NONE;
				float BestScore = -1.f;
				for (int32 c = 0; c < Candidates.Num(); ++c)
				{
					const int32 CandidateIndex = Candidates[c];
					if (Chosen.Contains(CandidateIndex))
					{
						continue;
					}
					const FVector& P = (*InSeeds)[CandidateIndex];
					float Score = FVector::Dist(P, Origin);
					for (int32 Prev : Chosen)
					{
						Score = FMath::Min(Score, FVector::Dist(P, (*InSeeds)[Prev]));
					}
					// 稍微偏向朝上的表面（地板顶面/柱顶），避免根落到看不见的底面
					if (InSeedNormals && CandidateIndex < InSeedNormals->Num()
						&& (*InSeedNormals)[CandidateIndex].Z > 0.5f)
					{
						Score *= 1.35f;
					}
					Score *= FMath::Lerp(0.95f, 1.05f, Random.FRand());
					if (Score > BestScore)
					{
						BestScore = Score;
						BestIndex = CandidateIndex;
					}
				}
				if (BestIndex != INDEX_NONE)
				{
					Chosen.Add(BestIndex);
				}
			}
		};
		PickFarthest(HighCandidates, HighQuota);
		PickFarthest(LowCandidates, LowQuota);

		for (int32 SeedIndex : Chosen)
		{
			FVector Pos = (*InSeeds)[SeedIndex];
			FVector Normal = (InSeedNormals && SeedIndex < InSeedNormals->Num())
				? InSeedNormals->operator[](SeedIndex).GetSafeNormal()
				: FVector::UpVector;

			FHitResult Hit;
			if (TraceSurface(World, Pos + Normal * (Lift + 20.f), -Normal, Settings.AttachTraceRadius,
				Lift + 120.f, Settings.AttachChannel, IgnoreActor, Hit))
			{
				Pos = Hit.ImpactPoint;
				Normal = Hit.ImpactNormal.GetSafeNormal();
			}

			FVector RootPos = Pos + Normal * Settings.SurfaceOffsetCm;
			if (Settings.MaxClimbHeight > 0.f && RootPos.Z > CeilingZ)
			{
				RootPos.Z = CeilingZ;
			}
			OutPositions.Add(RootPos);
			OutNormals.Add(Normal);
		}
		return;
	}

	// 旧行为：在起点切平面内散布，用于单宿主或不分发根的场景。
	for (int32 r = 1; r < RootCount; ++r)
	{
		FVector U, V;
		VineLocal::BuildTangentBasis(N, U, V);
		const float Angle = 2.f * PI * float(r) / float(RootCount) + Random.FRandRange(-0.2f, 0.2f);
		const float Spread = Settings.SurfaceSampleSpacing * (1.f + float(r % 3)) * FMath::Lerp(0.6f, 1.6f, Settings.VineDensity);
		const FVector Flat = Origin + (U * FMath::Cos(Angle) + V * FMath::Sin(Angle)) * Spread;

		FVector Pos = Flat;
		FVector Normal = N;
		FHitResult Hit;
		if (TraceSurface(World, Flat + N * (Lift + 60.f), -N, Settings.AttachTraceRadius,
			Lift + 160.f, Settings.AttachChannel, IgnoreActor, Hit))
		{
			Pos = Hit.ImpactPoint;
			Normal = Hit.ImpactNormal.GetSafeNormal();
		}
		FVector RootPos = Pos + Normal * Settings.SurfaceOffsetCm;
		if (Settings.MaxClimbHeight > 0.f && RootPos.Z > CeilingZ)
		{
			RootPos.Z = CeilingZ;
		}
		OutPositions.Add(RootPos);
		OutNormals.Add(Normal);
	}
}

void UVineGenerator::GenerateSurfaceAttractors(
	UWorld* World,
	const FVineGrowthSettings& Settings,
	const FVector& StartLocation,
	const FVector& StartNormal,
	const AActor* IgnoreActor,
	FRandomStream& Random,
	TArray<FVector>& OutAttractors,
	const TArray<FVector>* InSeeds,
	const TArray<FVector>* InSeedNormals)
{
	OutAttractors.Reset();

	if (!World)
	{
		GenerateAttractors(Settings, StartLocation, Random, OutAttractors);
		return;
	}

	const float Spacing = FMath::Max(10.f, Settings.SurfaceSampleSpacing);
	const float MinDistSq = FMath::Square(Spacing * 0.7f);
	const float Lift = FMath::Max(Settings.SurfaceOffsetCm + Settings.AttachTraceRadius + 2.f, 8.f);
	const float CeilingZ = VineLocal::ClimbCeilingZ(Settings, StartLocation);

	struct FSurfaceSample
	{
		FVector Pos;
		FVector Normal;
	};

	TArray<FSurfaceSample> Samples;
	TArray<int32> Frontier;

	// 1) 先把【起点吸附点】作为第一个种子——保证根部周围一定有吸引点，
	//    否则多宿主模式下 8 个根尖会因"附近无目标"被全部移除（曾导致只生成 8 节点）。
	FVector RootPos = StartLocation;
	FVector RootNormal = StartNormal.GetSafeNormal();
	FHitResult RootHit;
	if (TraceSurface(World, StartLocation + RootNormal * Lift, -RootNormal,
		Settings.AttachTraceRadius, Lift + 120.f, Settings.AttachChannel, IgnoreActor, RootHit))
	{
		RootPos = RootHit.ImpactPoint;
		RootNormal = RootHit.ImpactNormal.GetSafeNormal();
	}

	TArray<FVector> Seeds;
	TArray<FVector> SeedNormals;
	Seeds.Add(RootPos);
	SeedNormals.Add(RootNormal);

	// 追加外部宿主种子（多块 Mesh）；与根种子过近的会被后面 Poisson 去重过滤
	if (InSeeds)
	{
		for (int32 s = 0; s < InSeeds->Num(); ++s)
		{
			Seeds.Add((*InSeeds)[s]);
			SeedNormals.Add(InSeedNormals && s < InSeedNormals->Num() ? (*InSeedNormals)[s] : FVector::UpVector);
		}
	}

	for (int32 s = 0; s < Seeds.Num(); ++s)
	{
		const FVector SeedNormal = s < SeedNormals.Num() ? SeedNormals[s].GetSafeNormal() : FVector::UpVector;
		FVector SeedPos = Seeds[s];
		FHitResult Hit;
		if (TraceSurface(World, SeedPos + SeedNormal * (Lift + 20.f), -SeedNormal, Settings.AttachTraceRadius,
			Lift + 120.f, Settings.AttachChannel, IgnoreActor, Hit))
		{
			SeedPos = Hit.ImpactPoint;
		}
		// Poisson 去重：不同 Mesh 的种子可能落在同一位置
		bool bDup = false;
		for (const FSurfaceSample& Exist : Samples)
		{
			if (FVector::DistSquared(Exist.Pos, SeedPos) < MinDistSq)
			{
				bDup = true;
				break;
			}
		}
		if (!bDup)
		{
			Samples.Add({ SeedPos, SeedNormal });
			Frontier.Add(Samples.Num() - 1);
		}
		if (s == 0)
		{
			RootPos = SeedPos;
		}
	}

	// 多宿主时吸引点预算随种子数提升，保证每块 Mesh 都有足够覆盖
	const int32 TargetCount = Settings.AttractorCount
		+ FMath::Max(0, Seeds.Num() - 1) * FMath::Max(12, Settings.AttractorCount / 8);
	OutAttractors.Reserve(TargetCount);

	const int32 MaxSamples = FMath::Max(TargetCount * 2, Samples.Num() * 8);
	const int32 MaxTries = FMath::Max(256, TargetCount * 12);
	int32 Tries = 0;
	int32 NextFrontier = 0;

	// 2) 测地线式扩展：在每个宿主种子的切平面内多方向扩展，垂直下扫重新捕获表面
	while (Frontier.Num() > 0 && OutAttractors.Num() < TargetCount && Tries++ < MaxTries && Samples.Num() < MaxSamples)
	{
		// 轮询而非随机选前沿：避免大地板抢占全部预算，让每块宿主轮流扩展
		const int32 PickSlot = NextFrontier++ % Frontier.Num();
		const FSurfaceSample Base = Samples[Frontier[PickSlot]];
		Frontier.RemoveAtSwap(PickSlot);

		FVector BasisU, BasisV;
		VineLocal::BuildTangentBasis(Base.Normal, BasisU, BasisV);

		const float Angle0 = Random.FRandRange(0.f, 2.f * PI);
		const int32 Fanout = 6;

		for (int32 k = 0; k < Fanout && OutAttractors.Num() < TargetCount; ++k)
		{
			const float Angle = Angle0 + 2.f * PI * float(k) / float(Fanout) + Random.FRandRange(-0.25f, 0.25f);
			const FVector Tangent = (BasisU * FMath::Cos(Angle) + BasisV * FMath::Sin(Angle)).GetSafeNormal();
			const float Step = Spacing * Random.FRandRange(0.85f, 1.25f);

			const FVector TargetFlat = Base.Pos + Tangent * Step;
			const FVector DownStart = TargetFlat + Base.Normal * (Lift + 60.f);
			FHitResult Hit;
			if (!TraceSurface(World, DownStart, -Base.Normal, Settings.AttachTraceRadius,
				Lift + 120.f, Settings.AttachChannel, IgnoreActor, Hit))
			{
				continue;
			}

			const FVector SurfacePoint = Hit.ImpactPoint;
			const FVector SurfaceNormal = Hit.ImpactNormal.GetSafeNormal();
			// 攀爬高度限制：高于上限的表面点不铺吸引点
			if (VineLocal::AboveCeiling(SurfacePoint, CeilingZ))
			{
				continue;
			}
			// 朝下的底面 attractor 会让藤蔓钻到地板背面，画面里看不见
			if (SurfaceNormal.Z < -0.5f)
			{
				continue;
			}
			// 地面高度只保留朝上的顶面 attractor，避免全部长到地板侧边
			if (SurfacePoint.Z < StartLocation.Z + 40.f && SurfaceNormal.Z < 0.5f)
			{
				continue;
			}
			// 多宿主时只要落在任意一个宿主种子的覆盖半径内就接受，
			// 不再以主根为中心裁剪，否则第二块 Cube / 地板远端永远采不到吸引点。
			if (Seeds.Num() > 1)
			{
				bool bNearAnySeed = false;
				for (const FVector& Seed : Seeds)
				{
					if (FVector::Dist(SurfacePoint, Seed) <= Settings.AttractorRadius + Spacing * 2.f)
					{
						bNearAnySeed = true;
						break;
					}
				}
				if (!bNearAnySeed)
				{
					continue;
				}
			}
			else if (FVector::Dist(SurfacePoint, RootPos) > Settings.AttractorRadius)
			{
				continue;
			}

			bool bTooClose = false;
			for (const FVector& Existing : OutAttractors)
			{
				if (FVector::DistSquared(Existing, SurfacePoint) < MinDistSq)
				{
					bTooClose = true;
					break;
				}
			}
			if (bTooClose)
			{
				continue;
			}

			OutAttractors.Add(SurfacePoint + SurfaceNormal * Settings.SurfaceOffsetCm);
			Samples.Add({ SurfacePoint, SurfaceNormal });
			Frontier.Add(Samples.Num() - 1);
		}
	}

	// 3) 极端情况（无碰撞/极小表面）退回球形分布，保证一定能生长
	if (OutAttractors.Num() == 0)
	{
		GenerateAttractors(Settings, StartLocation, Random, OutAttractors);
	}
}

bool UVineGenerator::AdvanceGrowth(
	UWorld* World,
	const FVineGrowthSettings& Settings,
	const AActor* IgnoreActor,
	TArray<FVector>& InOutAttractors,
	TArray<FVineNode>& InOutNodes,
	FRandomStream& Random,
	const FVector& NoiseOffset,
	TArray<FVineTip>& InOutTips,
	int32& InOutTipCursor,
	const FVector& InCenter)
{
	if (InOutNodes.Num() == 0 || InOutNodes.Num() >= Settings.MaxNodes
		|| InOutTips.Num() == 0 || InOutAttractors.Num() == 0)
	{
		return false;
	}

	// 性能：预计算阈值的平方，把热点循环里的 FVector::Dist(带 sqrt) 换成 DistSquared。
	// 清理阶段每步 = 尖端数 × 吸引点数，3000+ 点 × 数十尖端 × 数千步 = 上亿次调用，
	// 去掉 sqrt 是数量级收益（比较逻辑完全等价）。
	const float InfluenceSq = FMath::Square(Settings.InfluenceRadius);
	const float KillDistSq = FMath::Square(Settings.KillDistance);

	// 攀爬高度上限（以生长球心/Actor Location 为基准）
	const float CeilingZ = VineLocal::ClimbCeilingZ(Settings, InCenter);
	const bool bHasCeiling = Settings.MaxClimbHeight > 0.f;

	// 距离衰减：按节点到生长球心的距离把半径从 1 衰减到 EdgeRadiusScale。
	const float RadiusSpan = FMath::Max(50.f, Settings.GrowthRadius);
	auto RadiusFalloff = [&](const FVector& P) -> float
	{
		const float T = FMath::Clamp(FVector::Dist(P, InCenter) / RadiusSpan, 0.f, 1.f);
		const float FalloffT = Settings.bFalloffNearCenter ? (1.f - T) : T;
		return FMath::Lerp(1.f, FMath::Clamp(Settings.EdgeRadiusScale, 0.05f, 1.f), FalloffT);
	};

	// 建桥工具：在给定点附近找最近的吸引点索引，可指定搜索半径与最小距离
	auto NearestAttractor = [&](const FVector& P, float MaxDist, float MinDist, int32& OutIndex) -> bool
	{
		int32 Best = INDEX_NONE;
		float BestSq = FMath::Square(MaxDist);
		const float MinSq = FMath::Square(MinDist);
		for (int32 a = 0; a < InOutAttractors.Num(); ++a)
		{
			const float D2 = FVector::DistSquared(P, InOutAttractors[a]);
			if (D2 < MinSq || D2 >= BestSq)
			{
				continue;
			}
			BestSq = D2;
			Best = a;
		}
		OutIndex = Best;
		return Best != INDEX_NONE;
	};

	// 1) 清理无吸引点可追的尖端：优先尝试为其建立跨 Mesh 桥接，不行才移除。
	for (int32 t = InOutTips.Num() - 1; t >= 0; --t)
	{
		FVineTip& TipRef = InOutTips[t];
		if (!InOutNodes.IsValidIndex(TipRef.NodeIndex))
		{
			InOutTips.RemoveAtSwap(t);
			continue;
		}
		const FVector P = InOutNodes[TipRef.NodeIndex].Position;
		bool bHasTarget = false;
		for (const FVector& A : InOutAttractors)
		{
			if (FVector::DistSquared(P, A) <= InfluenceSq)
			{
				bHasTarget = true;
				break;
			}
		}
		if (bHasTarget)
		{
			continue;
		}
		// 附近没目标：若能找到远处未覆盖点，则发起建桥（逐步跨过空隙）
		if (Settings.bBridgeGaps && TipRef.BridgeSteps == 0)
		{
			int32 BridgeIdx = INDEX_NONE;
			if (NearestAttractor(P, Settings.BridgeSearchRadius, Settings.InfluenceRadius, BridgeIdx))
			{
				TipRef.BridgeStart = P;
				TipRef.BridgeTarget = InOutAttractors[BridgeIdx];
				TipRef.BridgeTotalSteps = FMath::Max(2,
					FMath::CeilToInt(FVector::Dist(P, TipRef.BridgeTarget) / FMath::Max(1.f, Settings.SegmentLength)));
				TipRef.BridgeSteps = 1;
				continue;
			}
		}
		// 已在建桥中允许继续；否则移除
		if (TipRef.BridgeSteps == 0)
		{
			InOutTips.RemoveAtSwap(t);
		}
	}
	if (InOutTips.Num() == 0)
	{
		return false;
	}

	// 2) 轮转一个尖端推进（拷贝，避免后续 Add 造成引用失效）
	if (InOutTipCursor >= InOutTips.Num())
	{
		InOutTipCursor = 0;
	}
	const int32 TipSlot = InOutTipCursor;
	const FVineTip Tip = InOutTips[TipSlot];
	InOutTipCursor = (TipSlot + 1) % InOutTips.Num();

	const FVineNode& Last = InOutNodes[Tip.NodeIndex];

	// 2b) 桥接模式：沿 起点->目标 的积分路径前进，不做贴面吸附/缠绕/噪声。
	//     中段叠加重力下垂 sin(πt)（两端为 0），到达目标后清除桥接状态。
	if (Tip.BridgeSteps > 0)
	{
		const int32 Total = FMath::Max(2, Tip.BridgeTotalSteps);
		const int32 StepNum = FMath::Min(Tip.BridgeSteps, Total);
		const float T = float(StepNum) / float(Total);

		FVector BridgePos = FMath::Lerp(Tip.BridgeStart, Tip.BridgeTarget, T);
		if (Settings.BridgeSag > 0.f)
		{
			BridgePos.Z -= Settings.BridgeSag * FMath::Sin(PI * T);
		}
		if (bHasCeiling && BridgePos.Z > CeilingZ)
		{
			BridgePos.Z = CeilingZ;
		}

		FVineNode BridgeNode;
		BridgeNode.ParentIndex = Tip.NodeIndex;
		BridgeNode.Energy = FMath::Max(0.1f, Last.Energy * 0.985f);
		// 桥段是悬空的，法线必须继承上一个贴面节点的表面法线。
		// 旧代码把"桥的前进方向"当法线（水平方向），桥结束后尖端用这个错误法线
		// 下扫吸附，永远命中不了表面，藤蔓就在桥末端断头。
		BridgeNode.SurfaceNormal = Last.SurfaceNormal;
		if (BridgeNode.SurfaceNormal.IsNearlyZero())
		{
			BridgeNode.SurfaceNormal = FVector::UpVector;
		}
		BridgeNode.bAttachedToSurface = false;
		BridgeNode.BranchDepth = Tip.Depth;
		BridgeNode.ArcLength = Last.ArcLength + FVector::Dist(Last.Position, BridgePos);
		BridgeNode.Position = BridgePos;
		// 桥段在两端最粗、中段随离中心距离衰减，整体比贴面段更细
		BridgeNode.RadiusScale = RadiusFalloff(BridgePos) * FMath::Lerp(1.f, 0.6f, FMath::Sin(PI * T));

		InOutNodes.Add(BridgeNode);
		const int32 BridgeIndex = InOutNodes.Num() - 1;

		// 消耗桥终点附近被触及的吸引点，避免到达后又立即回头追它
		const float BridgeKillSq = KillDistSq * 2.25f; // (1.5)²
		for (int32 i = InOutAttractors.Num() - 1; i >= 0; --i)
		{
			if (FVector::DistSquared(BridgePos, InOutAttractors[i]) <= BridgeKillSq)
			{
				InOutAttractors.RemoveAtSwap(i);
			}
		}

		const bool bReached = StepNum >= Total || FVector::Dist(BridgePos, Tip.BridgeTarget) <= Settings.KillDistance;
		if (FVineTip* T2 = InOutTips.IsValidIndex(TipSlot) ? &InOutTips[TipSlot] : nullptr)
		{
			if (T2->NodeIndex == Tip.NodeIndex)
			{
				T2->NodeIndex = BridgeIndex;
				if (bReached)
				{
					T2->BridgeSteps = 0;
					T2->BridgeTotalSteps = 0;
					T2->BridgeStart = FVector::ZeroVector;
					T2->BridgeTarget = FVector::ZeroVector;
				}
				else
				{
					T2->BridgeSteps = Tip.BridgeSteps + 1;
				}
			}
		}

		return true;
	}

	// 3) 标准空间殖民：影响半径内所有吸引点的距离加权平均方向
	FVector DirectionSum = FVector::ZeroVector;
	float WeightSum = 0.f;
	TArray<FVector> NearbyDirections;
	const float InvInfluence = 1.f / FMath::Max(1.f, Settings.InfluenceRadius);
	for (const FVector& Attractor : InOutAttractors)
	{
		const FVector Offset = Attractor - Last.Position;
		const float DistSq = Offset.SizeSquared();
		// 先用平方距离剔除（无开方）；绝大多数吸引点在影响半径外，直接跳过
		if (DistSq > InfluenceSq || DistSq < KINDA_SMALL_NUMBER)
		{
			continue;
		}
		const float Distance = FMath::Sqrt(DistSq);
		const FVector Dir = Offset / Distance;
		NearbyDirections.Add(Dir);
		const float Weight = 1.f - Distance * InvInfluence;
		DirectionSum += Dir * Weight;
		WeightSum += Weight;
	}
	if (WeightSum <= KINDA_SMALL_NUMBER)
	{
		return true;
	}

	FVector Direction = (DirectionSum / WeightSum).GetSafeNormal();

	// 侧枝初期沿分叉方向生长，摆脱主蔓的吸引点吸引
	if (Tip.PreferredDir.SizeSquared() > 0.01f)
	{
		Direction = (Direction * 0.3f + Tip.PreferredDir.GetSafeNormal() * 0.7f).GetSafeNormal();
	}

	// 4) 贴面滑行：把方向投影到切平面，保留少量法向分量让球扫能重新命中表面
	if (Last.bAttachedToSurface)
	{
		const FVector Tangential = FVector::VectorPlaneProject(Direction, Last.SurfaceNormal);
		if (!Tangential.IsNearlyZero())
		{
			Direction = (Tangential + Last.SurfaceNormal * 0.15f).GetSafeNormal();
		}
	}

	// 5) 缠绕类藤蔓：绕表面法线做正弦摆动，形成螺旋攀援
	if (Settings.bEnableTwining && Settings.TwineAmplitude > 0.f && Last.bAttachedToSurface)
	{
		const FVector N = Last.SurfaceNormal.GetSafeNormal();
		const FVector Lateral = FVector::CrossProduct(N, Direction);
		if (!Lateral.IsNearlyZero())
		{
			const float Phase = 2.f * PI * Last.ArcLength / FMath::Max(20.f, Settings.TwinePitch);
			Direction = (Direction + Lateral.GetSafeNormal() * (Settings.TwineAmplitude * FMath::Sin(Phase))).GetSafeNormal();
			const FVector OnSurface = FVector::VectorPlaneProject(Direction, N);
			if (!OnSurface.IsNearlyZero())
			{
				// 保留少量法向分量，才能在柱脚/柱顶自然切换到另一面；
				// 完全投影到切平面会让藤蔓永远贴着当前面打转。
				Direction = (OnSurface + N * 0.12f).GetSafeNormal();
			}
		}
	}

	// 5a) 攀爬高度限制：接近上限时逐步压平向上的生长趋势，让藤蔓沿水平蔓延
	//     而不是继续爬升；超过上限则强制去掉正 Z 分量。
	if (bHasCeiling)
	{
		const float Headroom = CeilingZ - Last.Position.Z;
		if (Headroom <= Settings.SegmentLength)
		{
			// 剩余空间不足一步：把方向投影到水平面（保留极小的水平分量）
			FVector Flat = FVector(Direction.X, Direction.Y, 0.f);
			if (Flat.IsNearlyZero())
			{
				FVector BasisU, BasisV;
				VineLocal::BuildTangentBasis(Last.SurfaceNormal, BasisU, BasisV);
				Flat = FVector(BasisU.X, BasisU.Y, 0.f);
			}
			if (!Flat.IsNearlyZero())
			{
				Direction = Flat.GetSafeNormal();
			}
			else if (Direction.Z > 0.f)
			{
				Direction = -Direction;
			}
		}
		else if (Direction.Z > 0.f)
		{
			// 朝上生长且有余量：按余量比例收敛 Z，越接近顶部越平
			const float Zenith = FMath::Clamp(Headroom / FMath::Max(1.f, Settings.SegmentLength * 6.f), 0.f, 1.f);
			Direction = FVector(Direction.X, Direction.Y, Direction.Z * Zenith).GetSafeNormal();
		}
	}

	Direction = VineLocal::PerturbByPerlin(Direction, Last.Position, Settings, NoiseOffset);

	// 5b) 方向惯性：与上一实际步混合，抑制噪声/缠绕叠加造成的锯齿和回头，
	//     让主蔓呈现一条连续圆滑的曲线而不是折线团。
	if (Settings.DirectionInertia > 0.f
		&& Last.ParentIndex >= 0 && InOutNodes.IsValidIndex(Last.ParentIndex))
	{
		const FVector PrevStep = (Last.Position - InOutNodes[Last.ParentIndex].Position).GetSafeNormal();
		if (!PrevStep.IsNearlyZero() && FVector::DotProduct(PrevStep, Direction) > -0.2f)
		{
			const float Inertia = FMath::Clamp(Settings.DirectionInertia, 0.f, 0.95f);
			Direction = (Direction * (1.f - Inertia) + PrevStep * Inertia).GetSafeNormal();
		}
	}

	const FVector Candidate = Last.Position + Direction * Settings.SegmentLength;

	// 6) 构造新节点
	FVineNode NewNode;
	NewNode.ParentIndex = Tip.NodeIndex;
	NewNode.Energy = FMath::Max(0.1f, Last.Energy * 0.985f);
	NewNode.Position = Candidate;
	if (bHasCeiling && NewNode.Position.Z > CeilingZ)
	{
		NewNode.Position.Z = CeilingZ;
	}
	// 距离衰减：越靠近半径边界越细（或反向），叠加自然抖动
	NewNode.RadiusScale = RadiusFalloff(Candidate) * (1.f + Random.FRandRange(-0.12f, 0.12f));
	NewNode.SurfaceNormal = Last.SurfaceNormal;
	NewNode.bAttachedToSurface = false;
	NewNode.BranchDepth = Tip.Depth;
	NewNode.ArcLength = Last.ArcLength + Settings.SegmentLength;

	// 7) 贴面吸附：命中表面后沿法线偏移，杜绝 Z-fighting。
	//    用「切向目标点 + 垂直下扫」（与 GenerateSurfaceAttractors 一致）。
	//    旧的球扫从表面外沿切向扫，平面表面上永远碰不到；若起点贴太近又会立刻命中脚下
	//    导致节点原地打转（曾使 320 节点全挤在 12cm 范围内）。
	FHitResult Hit;
	if (Settings.bEnableSurfaceWrap)
	{
		const FVector DownNormal = Last.SurfaceNormal.GetSafeNormal();
		const float DownLift = Settings.AttachTraceRadius + Settings.SurfaceOffsetCm + 20.f;
		const FVector DownStart = Candidate + DownNormal * (DownLift + 40.f);
		const float MinStep = Settings.SegmentLength * 0.55f;
		bool bDidSnap = false;

		// 层层缠绕：吸附高度 = 基础偏移 + 该藤蔓所属高度层
		const float LayerOffset = Settings.SurfaceOffsetCm + Tip.SurfaceLift;
		if (TraceSurface(World, DownStart, -DownNormal, Settings.AttachTraceRadius,
			DownLift + Tip.SurfaceLift + 80.f, Settings.AttachChannel, IgnoreActor, Hit)
			&& FVector::Dist(Hit.ImpactPoint, Candidate) <= Settings.AttachDistance + Tip.SurfaceLift)
		{
			const FVector Snapped = Hit.ImpactPoint + Hit.ImpactNormal * LayerOffset;
			// 吸附点若离上一节点过近，会让相邻截面互相穿插而折叠；此时放弃吸附，
			// 保留切向 Candidate 维持均匀步距（下一节点仍会重新捕获表面）。
			if (FVector::Dist(Snapped, Last.Position) >= MinStep)
			{
				NewNode.Position = Snapped;
				NewNode.SurfaceNormal = Hit.ImpactNormal;
				NewNode.bAttachedToSurface = true;
				NewNode.ArcLength = Last.ArcLength + FVector::Dist(Last.Position, NewNode.Position);
				// 攀爬高度限制：吸附点若越过上限，钳制到上限高度
				if (bHasCeiling && NewNode.Position.Z > CeilingZ)
				{
					NewNode.Position.Z = CeilingZ;
				}
				bDidSnap = true;
			}
		}

		// 跨面吸附：当前法线下扫没捕获到新表面时，沿实际前进方向做一次球扫。
		// 地面 -> 柱侧面、柱侧面 -> 地面的过渡都靠这一步完成；
		// 起点额外抬高半个球半径，避免像旧的纯球扫那样命中脚下原地打转。
		if (!bDidSnap)
		{
			const FVector SweepStart = Last.Position + Direction * (Settings.SegmentLength * 0.30f)
				+ Last.SurfaceNormal * (Settings.AttachTraceRadius * 0.6f);
			const float SweepLen = Settings.SegmentLength + Settings.AttachDistance + Tip.SurfaceLift;
			if (TraceSurface(World, SweepStart, Direction, Settings.AttachTraceRadius,
				SweepLen, Settings.AttachChannel, IgnoreActor, Hit))
			{
				const FVector Snapped = Hit.ImpactPoint + Hit.ImpactNormal * LayerOffset;
				const float Step = FVector::Dist(Snapped, Last.Position);
				if (Step >= MinStep && Step <= SweepLen + LayerOffset)
				{
					NewNode.Position = Snapped;
					NewNode.SurfaceNormal = Hit.ImpactNormal.GetSafeNormal();
					NewNode.bAttachedToSurface = true;
					NewNode.ArcLength = Last.ArcLength + Step;
					if (bHasCeiling && NewNode.Position.Z > CeilingZ)
					{
						NewNode.Position.Z = CeilingZ;
					}
				}
			}
		}
	}

	InOutNodes.Add(NewNode);
	const int32 NewNodeIndex = InOutNodes.Num() - 1;

	// 8) 移除被触及的吸引点（空间殖民的"养分消耗"）
	for (int32 i = InOutAttractors.Num() - 1; i >= 0; --i)
	{
		if (FVector::DistSquared(NewNode.Position, InOutAttractors[i]) <= KillDistSq)
		{
			InOutAttractors.RemoveAtSwap(i);
		}
	}

	// 9) 侧枝：达到间距且找到与主蔓足够不同方向的吸引点时分叉。
	//    活跃尖端上限跟随密度（MaxVineRoots），高密度时允许多条侧枝同时铺开，
	//    否则硬上限 8 会让藤蔓始终只走几条线，无法覆盖整个 mesh 表面。
	const int32 MaxActiveTips = FMath::Max(8, GetVineRootCount(Settings) * 2);
	if (Settings.bEnableBranching && Tip.Depth < Settings.MaxBranchDepth
		&& Tip.LengthSinceFork >= Settings.BranchSpacing
		&& InOutTips.Num() < MaxActiveTips
		&& Random.FRand() < Settings.BranchChance)
	{
		float BestDot = 1.f;
		FVector BestDir = FVector::ZeroVector;
		const float Threshold = FMath::Cos(FMath::DegreesToRadians(Settings.BranchAngleDeg));
		for (const FVector& Dir : NearbyDirections)
		{
			const float Dot = FVector::DotProduct(Dir, Direction);
			if (Dot < BestDot)
			{
				BestDot = Dot;
				BestDir = Dir;
			}
		}
		if (BestDot < Threshold && !BestDir.IsZero())
		{
			FVineTip BranchTip;
			BranchTip.NodeIndex = NewNodeIndex;
			BranchTip.Depth = Tip.Depth + 1;
			BranchTip.LengthSinceFork = 0.f;
			BranchTip.PreferredDir = BestDir;
			BranchTip.SurfaceLift = Tip.SurfaceLift; // 侧枝继承父藤蔓的高度层
			InOutTips.Add(BranchTip);
		}
	}

	// 10) 更新该尖端状态
	if (InOutTips.IsValidIndex(TipSlot))
	{
		FVineTip& UpdatedTip = InOutTips[TipSlot];
		if (UpdatedTip.NodeIndex == Tip.NodeIndex)
		{
			UpdatedTip.NodeIndex = NewNodeIndex;
			UpdatedTip.LengthSinceFork += FVector::Dist(Last.Position, NewNode.Position);
			UpdatedTip.PreferredDir = FVector::ZeroVector;
		}
	}

	return true;
}

void UVineGenerator::StitchComponents(
	UWorld* World,
	const FVineGrowthSettings& Settings,
	const AActor* IgnoreActor,
	FRandomStream& Random,
	const FVector& InCenter,
	TArray<FVineNode>& InOutNodes)
{
	const int32 InitialCount = InOutNodes.Num();
	if (InitialCount < 2)
	{
		return;
	}

	// 缝合必须遵守半径域：只允许连接生长球内的分量。
	// 旧值 max(GrowthRadius*2.5, 2400) 会把远在球外的藤蔓（如拖远中心点后留在 cube 上的）
	// 强行连回主网，形成"强制绑定"。改用 GrowthRadius 作为硬上限。
	const float MaxStitchDist = FMath::Max(50.f, Settings.GrowthRadius);
	const int32 MaxNewNodes = FMath::Max(600, InitialCount / 2);
	int32 AddedNodes = 0;

	const float RadiusSpan = FMath::Max(50.f, Settings.GrowthRadius);
	const float RadiusSq = FMath::Square(RadiusSpan);
	const float CeilingZ = VineLocal::ClimbCeilingZ(Settings, InCenter);
	const bool bHasCeiling = Settings.MaxClimbHeight > 0.f;
	auto RadiusFalloff = [&](const FVector& P) -> float
	{
		const float T = FMath::Clamp(FVector::Dist(P, InCenter) / RadiusSpan, 0.f, 1.f);
		const float FalloffT = Settings.bFalloffNearCenter ? (1.f - T) : T;
		return FMath::Lerp(1.f, FMath::Clamp(Settings.EdgeRadiusScale, 0.05f, 1.f), FalloffT);
	};

	auto Find = [](TArray<int32>& Parent, int32 X)
	{
		while (Parent[X] != X)
		{
			Parent[X] = Parent[Parent[X]];
			X = Parent[X];
		}
		return X;
	};
	auto RebuildDSU = [&](TArray<int32>& OutParent)
	{
		const int32 N = InOutNodes.Num();
		OutParent.SetNum(N);
		for (int32 i = 0; i < N; ++i)
		{
			OutParent[i] = i;
		}
		for (int32 i = 0; i < N; ++i)
		{
			const int32 P = InOutNodes[i].ParentIndex;
			if (P >= 0 && P < N)
			{
				const int32 RA = Find(OutParent, i);
				const int32 RB = Find(OutParent, P);
				if (RA != RB)
				{
					OutParent[RA] = RB;
				}
			}
		}
	};

	// 反复把其它连通分量整棵嫁接到主分量上，直到全图连通
	for (int32 Iter = 0; Iter < 64 && AddedNodes < MaxNewNodes; ++Iter)
	{
		TArray<int32> DSU;
		RebuildDSU(DSU);

		TArray<int32> Roots;
		for (int32 i = 0; i < InOutNodes.Num(); ++i)
		{
			if (InOutNodes[i].ParentIndex == -1)
			{
				Roots.Add(i);
			}
		}
		if (Roots.Num() <= 1)
		{
			break;
		}

		const int32 MainRoot = Roots[0];
		const int32 MainRep = Find(DSU, MainRoot);

		// 在主分量里找离某个"其它分量根"最近的节点，作为缝合起点
		float BestSq = FMath::Square(MaxStitchDist);
		int32 BestA = INDEX_NONE;
		int32 BestB = INDEX_NONE;
		for (int32 r = 1; r < Roots.Num(); ++r)
		{
			const int32 OtherRoot = Roots[r];
			if (Find(DSU, OtherRoot) == MainRep)
			{
				continue;
			}
			const FVector& PB = InOutNodes[OtherRoot].Position;
			// 球外分量不缝合：中心点拖远后留在旧位置的藤蔓不应被强行连回。
			if (FVector::DistSquared(PB, InCenter) > RadiusSq)
			{
				continue;
			}
			for (int32 i = 0; i < InOutNodes.Num(); ++i)
			{
				if (Find(DSU, i) != MainRep)
				{
					continue;
				}
				if (FVector::DistSquared(InOutNodes[i].Position, InCenter) > RadiusSq)
				{
					continue;
				}
				const float D2 = FVector::DistSquared(InOutNodes[i].Position, PB);
				if (D2 < BestSq)
				{
					BestSq = D2;
					BestA = i;
					BestB = OtherRoot;
				}
			}
		}
		if (BestA < 0 || BestB < 0)
		{
			break;
		}

		const FVector PA = InOutNodes[BestA].Position;
		const FVector PB = InOutNodes[BestB].Position;
		const FVector NA = InOutNodes[BestA].SurfaceNormal.GetSafeNormal();
		const FVector NB = InOutNodes[BestB].SurfaceNormal.GetSafeNormal();
		const float Dist = FMath::Sqrt(BestSq);
		const int32 Steps = FMath::Clamp(FMath::CeilToInt(Dist / FMath::Max(1.f, Settings.SegmentLength)), 2, 48);

		int32 Prev = BestA;
		int32 Last = BestA;
		for (int32 s = 1; s < Steps && AddedNodes < MaxNewNodes; ++s)
		{
			const float T = float(s) / float(Steps);
			FVector Pos = FMath::Lerp(PA, PB, T);
			FVector Nor = FMath::Lerp(NA, NB, T).GetSafeNormal();
			if (Nor.IsNearlyZero())
			{
				Nor = FVector::UpVector;
			}

			bool bAttached = false;
			if (World)
			{
				const float Lift = Settings.AttachTraceRadius + Settings.SurfaceOffsetCm + 20.f;
				const FVector DownStart = Pos + Nor * Lift;
				FHitResult Hit;
				if (TraceSurface(World, DownStart, -Nor, Settings.AttachTraceRadius,
					Lift + 80.f, Settings.AttachChannel, IgnoreActor, Hit))
				{
					Pos = Hit.ImpactPoint + Hit.ImpactNormal * Settings.SurfaceOffsetCm;
					Nor = Hit.ImpactNormal.GetSafeNormal();
					bAttached = true;
				}
			}
			// 下扫失败（跨 Mesh 空隙）时保留悬空直线，叠加轻微下垂，行为与建桥一致
			if (!bAttached && Settings.BridgeSag > 0.f)
			{
				Pos.Z -= Settings.BridgeSag * FMath::Sin(PI * T) * 0.4f;
			}
			if (bHasCeiling && Pos.Z > CeilingZ)
			{
				Pos.Z = CeilingZ;
			}

			FVineNode Stitch;
			Stitch.ParentIndex = Prev;
			Stitch.Position = Pos;
			Stitch.SurfaceNormal = Nor;
			Stitch.Energy = FMath::Max(0.1f, InOutNodes[BestA].Energy * 0.98f);
			Stitch.RadiusScale = RadiusFalloff(Pos) * FMath::Lerp(1.f, 0.75f, FMath::Sin(PI * T));
			Stitch.BranchDepth = 0;
			Stitch.ArcLength = InOutNodes[BestA].ArcLength + Dist * T;
			Stitch.bAttachedToSurface = bAttached;
			InOutNodes.Add(Stitch);

			Prev = InOutNodes.Num() - 1;
			Last = Prev;
			++AddedNodes;
		}

		// 把另一棵树的根挂到缝合链末端：整棵子树随之并入，且无环
		if (Last != BestA)
		{
			InOutNodes[BestB].ParentIndex = Last;
		}
		else
		{
			break;
		}
	}

	if (AddedNodes == 0)
	{
		return;
	}

	// 拓扑重排：缝合后部分根 ParentIndex 指向了更大的新索引，
	// 必须重排使 ParentIndex < i（网格构建器的硬约束）。
	const int32 N = InOutNodes.Num();
	TArray<TArray<int32>> Children;
	Children.SetNum(N);
	TArray<int32> Roots;
	for (int32 i = 0; i < N; ++i)
	{
		const int32 P = InOutNodes[i].ParentIndex;
		if (P >= 0 && P < N)
		{
			Children[P].Add(i);
		}
		else
		{
			Roots.Add(i);
		}
	}

	TArray<int32> Order;
	Order.Reserve(N);
	TArray<bool> Visited;
	Visited.Init(false, N);
	for (int32 RootIndex : Roots)
	{
		if (Visited[RootIndex])
		{
			continue;
		}
		TArray<int32> Stack;
		Stack.Add(RootIndex);
		while (Stack.Num() > 0)
		{
			const int32 Cur = Stack.Pop(EAllowShrinking::No);
			if (Visited[Cur])
			{
				continue;
			}
			Visited[Cur] = true;
			Order.Add(Cur);
			for (int32 Child : Children[Cur])
			{
				if (!Visited[Child])
				{
					Stack.Add(Child);
				}
			}
		}
	}
	// 兜底：理论上都从根可达，这里防止漏网节点
	for (int32 i = 0; i < N; ++i)
	{
		if (!Visited[i])
		{
			Order.Add(i);
			Visited[i] = true;
		}
	}

	TArray<int32> OldToNew;
	OldToNew.SetNum(N);
	for (int32 k = 0; k < Order.Num(); ++k)
	{
		OldToNew[Order[k]] = k;
	}

	TArray<FVineNode> Reordered;
	Reordered.Reserve(N);
	for (int32 k = 0; k < Order.Num(); ++k)
	{
		FVineNode Node = InOutNodes[Order[k]];
		const int32 P = Node.ParentIndex;
		Node.ParentIndex = (P >= 0 && P < N && OldToNew[P] >= 0) ? OldToNew[P] : INDEX_NONE;
		Reordered.Add(Node);
	}
	InOutNodes = MoveTemp(Reordered);
}

void UVineGenerator::GeneratePathSync(
	UObject* WorldContextObject,
	const FVineGrowthSettings& Settings,
	const FVector& StartLocation,
	const FVector& StartNormal,
	TArray<FVineNode>& OutNodes)
{
	OutNodes.Reset();

	UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
	FRandomStream Random(Settings.bRandomizeSeed ? FMath::Rand() : Settings.RandomSeed);
	const FVector NoiseOffset(Random.FRandRange(-1000.f, 1000.f), Random.FRandRange(-1000.f, 1000.f), Random.FRandRange(-1000.f, 1000.f));

	TArray<FVector> Attractors;
	TArray<FVector> Seeds, SeedNormals, AttractorNormals;
	if (Settings.bEnableSurfaceWrap)
	{
		// 半径域覆盖：以生长点为球心，铺满半径内所有宿主表面的吸引点
		GenerateVolumeAttractors(World, Settings, StartLocation, nullptr, Random, Attractors, AttractorNormals);
		// 根分布仍复用宿主种子（显式/自动发现），保证每块 Mesh 都有起点
		if (Settings.HostActors.Num() > 0 || Settings.bAutoFindHostMeshes)
		{
			CollectHostSeeds(World, Settings, StartLocation, nullptr, Seeds, SeedNormals);
		}
	}
	else
	{
		GenerateAttractors(Settings, StartLocation, Random, Attractors);
	}

	// 密度驱动的多根起点；把宿主种子传进去，让多块 Mesh 各自分到藤蔓根
	TArray<FVector> RootPositions, RootNormals;
	GenerateRootTransforms(World, Settings, StartLocation, StartNormal, nullptr, Random, RootPositions, RootNormals,
		Seeds.Num() > 0 ? &Seeds : nullptr, Seeds.Num() > 0 ? &SeedNormals : nullptr);

	TArray<FVineTip> Tips;
	for (int32 r = 0; r < RootPositions.Num(); ++r)
	{
		FVineNode Root;
		Root.Position = RootPositions[r];
		Root.SurfaceNormal = RootNormals[r];
		Root.Energy = 1.f;
		OutNodes.Add(Root);

		FVineTip MainTip;
		MainTip.NodeIndex = OutNodes.Num() - 1;
		Tips.Add(MainTip);
	}

	int32 TipCursor = 0;
	int32 Guard = 0;
	while (Guard++ < Settings.MaxNodes * 3
		&& AdvanceGrowth(World, Settings, nullptr, Attractors, OutNodes, Random, NoiseOffset, Tips, TipCursor, StartLocation))
	{
	}

	// 缝合所有独立藤蔓为一整张连通网（cube 顶面等多处不再各长一段）
	StitchComponents(World, Settings, nullptr, Random, StartLocation, OutNodes);
}

void UVineGenerator::GenerateMeshData(
	const TArray<FVineNode>& Nodes,
	const FVineGrowthSettings& Settings,
	int32 MeshSeed,
	FVineMeshData& OutData)
{
	FRandomStream LeafRandom(MeshSeed + 9187);
	FVineMeshBuilder::BuildTubeMesh(Nodes, Settings, LeafRandom, OutData);
}
