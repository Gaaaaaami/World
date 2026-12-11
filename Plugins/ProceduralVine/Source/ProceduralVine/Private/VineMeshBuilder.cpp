// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#include "VineMeshBuilder.h"

namespace VineBuilderLocal
{
	/** 由法线构造稳定的切平面正交基 */
	static void BuildBasis(const FVector& Normal, FVector& OutU, FVector& OutV)
	{
		const FVector N = Normal.GetSafeNormal();
		const FVector Ref = FMath::Abs(N.Z) < 0.9f ? FVector::UpVector : FVector::ForwardVector;
		OutU = FVector::VectorPlaneProject(Ref, N).GetSafeNormal();
		OutV = FVector::CrossProduct(N, OutU).GetSafeNormal();
	}

	/** Catmull-Rom 位置插值 */
	static FVector CatmullRom(const FVector& P0, const FVector& P1, const FVector& P2, const FVector& P3, float T)
	{
		const float T2 = T * T;
		const float T3 = T2 * T;
		return 0.5f * ((2.f * P1)
			+ (-P0 + P2) * T
			+ (2.f * P0 - 5.f * P1 + 4.f * P2 - P3) * T2
			+ (-P0 + 3.f * P1 - 3.f * P2 + P3) * T3);
	}

	/** Catmull-Rom 切线（导数），用于细分环的朝向 */
	static FVector CatmullRomTangent(const FVector& P0, const FVector& P1, const FVector& P2, const FVector& P3, float T)
	{
		const float T2 = T * T;
		return 0.5f * ((-P0 + P2)
			+ 2.f * (2.f * P0 - 5.f * P1 + 4.f * P2 - P3) * T
			+ 3.f * (-P0 + 3.f * P1 - 3.f * P2 + P3) * T2);
	}

	/**
	 * 一条骨架边上某个细分采样环的全部渲染数据。
	 * 帧(U)、切线、位置在同一条传输链上依次算出，保证与两端节点环连续。
	 */
	struct FEdgeSample
	{
		FVector Center;
		FVector U;
		FVector Tangent;
		float Radius = 1.f;
		float ColorAlpha = 0.f;
		float ArcLength = 0.f;
	};

	/** 把一个截面基沿切线变化旋转搬运到新切线（旋转最小化） */
	static void TransportFrame(FVector& BasisU, const FVector& PrevTangent, const FVector& NewTangent)
	{
		if (PrevTangent.IsNearlyZero() || NewTangent.IsNearlyZero())
		{
			return;
		}
		const FVector PrevU = BasisU;
		const FQuat Rot = FQuat::FindBetweenNormals(PrevTangent.GetSafeNormal(), NewTangent.GetSafeNormal());
		FVector U = Rot.RotateVector(BasisU);
		U = FVector::VectorPlaneProject(U, NewTangent);
		if (U.IsNearlyZero())
		{
			U = FVector::VectorPlaneProject(PrevU, NewTangent);
		}
		U = U.GetSafeNormal();
		// 强制与上一环同向，杜绝 180° 翻转造成的麻花
		if (FVector::DotProduct(U, PrevU) < 0.f)
		{
			U = -U;
		}
		BasisU = U;
	}

	/** 按截面内最接近宿主的径向计算贴面抬升，避免管壁插进宿主 */
	static float ComputeCenterLift(const FVector& SurfaceNormal, const FVector& Tangent,
		float Radius, float SurfaceOffsetCm)
	{
		const FVector N = SurfaceNormal.GetSafeNormal();
		const float DotNT = FMath::Clamp(FVector::DotProduct(N, Tangent), -1.f, 1.f);
		const float PlaneCos = FMath::Sqrt(FMath::Max(0.f, 1.f - DotNT * DotNT));
		return FMath::Max(0.f, 0.6f - SurfaceOffsetCm + Radius * PlaneCos);
	}
}

void FVineMeshBuilder::BuildTubeMesh(
	const TArray<FVineNode>& Nodes,
	const FVineGrowthSettings& Settings,
	FRandomStream& Random,
	FVineMeshData& OutData)
{
	OutData = FVineMeshData();

	if (Nodes.Num() < 2 || Settings.RadialSegments < 3)
	{
		return;
	}

	const int32 Rings = Settings.RadialSegments;
	const int32 NodeCount = Nodes.Num();
	const int32 SubSteps = FMath::Clamp(Settings.SubdivisionSteps, 0, 8);

	// ------------------------------------------------------------------
	// 0) 子节点表（生长时父节点总是先入数组，故 ParentIndex < i 恒成立）
	// ------------------------------------------------------------------
	TArray<TArray<int32>> Children;
	Children.SetNum(NodeCount);
	for (int32 i = 0; i < NodeCount; ++i)
	{
		const int32 P = Nodes[i].ParentIndex;
		if (P >= 0 && P < i)
		{
			Children[P].Add(i);
		}
	}

	// ------------------------------------------------------------------
	// 0.5) 节点路径平滑：Catmull-Rom 会精确经过每个节点，若节点路径本身
	//      有锯齿（贴面 snap / 方向抖动），曲线也会跟着抖。
	//      这里做轻量 Laplacian 平滑（沿父子链向邻居中点靠拢），
	//      在保留整体走向的同时抹掉局部折点，让躯干路径圆润。
	//      强度随迭代递减，根节点固定不动以锚定形态。
	// ------------------------------------------------------------------
	TArray<FVector> WorkPos;
	WorkPos.SetNum(NodeCount);
	for (int32 i = 0; i < NodeCount; ++i)
	{
		WorkPos[i] = Nodes[i].Position;
	}
	for (int32 Iter = 0; Iter < 3; ++Iter)
	{
		const float Alpha = 0.32f / float(Iter + 1);
		TArray<FVector> Next = WorkPos;
		for (int32 i = 1; i < NodeCount; ++i) // i=0 根锚定
		{
			const int32 P = Nodes[i].ParentIndex;
			FVector Prev = (P >= 0 && P < i) ? WorkPos[P] : WorkPos[i];
			FVector Succ = Children[i].Num() > 0 ? WorkPos[Children[i][0]] : WorkPos[i];
			const FVector Mid = (Prev + Succ) * 0.5f;
			Next[i] = FMath::Lerp(WorkPos[i], Mid, Alpha);
		}
		WorkPos = Next;
	}

	// ------------------------------------------------------------------
	// 1) 统一切线场：中心差分（孩子位置 - 父位置）。
	//    这与 Catmull-Rom 在两端 T=0/1 处的导数方向一致，
	//    因此节点环与相邻细分环的切线天然连续，消除接缝折角。
	// ------------------------------------------------------------------
	TArray<FVector> Tangents;
	Tangents.SetNum(NodeCount);
	for (int32 i = 0; i < NodeCount; ++i)
	{
		const int32 P = Nodes[i].ParentIndex;
		FVector PrevPos;
		FVector NextPos;

		if (Children[i].Num() > 0)
		{
			NextPos = WorkPos[Children[i][0]];
		}
		else
		{
			NextPos = WorkPos[i]; // 末端无法中心差分
		}

		if (P >= 0 && P < i)
		{
			PrevPos = WorkPos[P];
		}
		else
		{
			// 根：用首个子方向外推，使切线仍等于 (孩子 - 自身) 方向
			PrevPos = WorkPos[i] * 2.f - NextPos;
		}

		FVector T = NextPos - PrevPos;
		if (T.SizeSquared() < KINDA_SMALL_NUMBER)
		{
			T = Nodes[i].SurfaceNormal;
		}
		Tangents[i] = T.GetSafeNormal();
	}

	// ------------------------------------------------------------------
	// 2) 每个原节点的半径 / 抬升 / 颜色（不依赖帧）
	// ------------------------------------------------------------------
	float MaxArc = 1.f;
	for (const FVineNode& Node : Nodes)
	{
		MaxArc = FMath::Max(MaxArc, Node.ArcLength);
	}
	const float WobblePhase = Random.FRandRange(0.f, 100.f);
	// 可见粗度下限：节点环与细分环共用，防止藤蔓被压成细丝圈
	const float MinVisibleRadius = FMath::Max(1.2f, Settings.TipRadius * 0.55f);

	TArray<float> NodeRadius, NodeLift, NodeColor;
	NodeRadius.SetNum(NodeCount);
	NodeLift.SetNum(NodeCount);
	NodeColor.SetNum(NodeCount);
	TArray<int32> LeafSeq;
	LeafSeq.SetNumZeroed(NodeCount);

	for (int32 i = 0; i < NodeCount; ++i)
	{
		const FVineNode& Node = Nodes[i];
		const int32 P = Node.ParentIndex;

		// 半径：按全局弧长收尖，受段长约束防折叠。
		// 抖动用低频 Perlin（低频 = 平滑起伏，不是逐节点锯齿）。
		const float TaperT = FMath::Clamp(Node.ArcLength / MaxArc, 0.f, 1.f);
		const float BaseTaper = Settings.bSmoothTaper ? FMath::SmoothStep(0.f, 1.f, TaperT) : TaperT;
		const float DepthFactor = FMath::Pow(0.72f, float(FMath::Max(0, Node.BranchDepth)));
		const float Wobble = 1.f + 0.06f * FMath::PerlinNoise1D(Node.ArcLength * 0.008f + WobblePhase);
		// 半径下限保持在可见粗度：距离衰减+收尖叠加不能把藤蔓压成"细丝圈"，
		// 否则视觉上像断开的头发丝，破坏连续感。下限随 TipRadius 走，至少 1.2cm。
		float Radius = FMath::Lerp(Settings.RootRadius, Settings.TipRadius, BaseTaper)
			* DepthFactor * Wobble * FMath::Max(0.55f, Node.RadiusScale);
		Radius = FMath::Max(MinVisibleRadius, Radius);
		if (P >= 0 && P < i)
		{
			// 段长约束只防折叠，不允许把半径压到低于可见下限
			Radius = FMath::Max(MinVisibleRadius, FMath::Min(Radius, FVector::Dist(WorkPos[P], WorkPos[i]) * 0.42f));
		}
		NodeRadius[i] = Radius;

		NodeLift[i] = (Node.bAttachedToSurface || P < 0)
			? VineBuilderLocal::ComputeCenterLift(Node.SurfaceNormal, Tangents[i], NodeRadius[i], Settings.SurfaceOffsetCm)
			: 0.f;
		NodeColor[i] = FMath::Clamp(Node.ArcLength / FMath::Max(1.f, Settings.AttractorRadius), 0.f, 1.f);
	}

	// ------------------------------------------------------------------
	// 3) 统一帧传输链 + 细分环采样。
	//    从根节点帧出发，沿每条父子边（含全部细分步）依次旋转最小化搬运，
	//    末端结果即为子节点的帧。节点环与细分环共用同一条链，
	//    彻底消除"另算节点帧"导致的截面扭转。
	// ------------------------------------------------------------------
	TArray<FVector> NodeFrameU;
	NodeFrameU.SetNum(NodeCount);
	// 根帧初始化
	{
		FVector V;
		VineBuilderLocal::BuildBasis(Tangents[0], NodeFrameU[0], V);
		LeafSeq[0] = 0;
	}

	// EdgeSamples[i] = 边 P->i 上的 SubSteps 个细分环（i>=1）
	TArray<TArray<VineBuilderLocal::FEdgeSample>> EdgeSamples;
	EdgeSamples.SetNum(NodeCount);

	for (int32 i = 1; i < NodeCount; ++i)
	{
		const int32 P = Nodes[i].ParentIndex;
		if (P < 0 || P >= i)
		{
			// 孤立节点（理论不会出现）：单独起帧
			FVector V;
			VineBuilderLocal::BuildBasis(Tangents[i], NodeFrameU[i], V);
			continue;
		}

		LeafSeq[i] = LeafSeq[P] + 1;

		// Catmull-Rom 控制点：P0=父的父（外推），P1=父，P2=子，P3=子的首个子（外推）
		const int32 PP = Nodes[P].ParentIndex;
		const FVector PosP0 = (PP >= 0 && PP < P) ? WorkPos[PP] : (WorkPos[P] * 2.f - WorkPos[i]);
		const FVector PosP1 = WorkPos[P];
		const FVector PosP2 = WorkPos[i];
		const FVector PosP3 = Children[i].Num() > 0
			? WorkPos[Children[i][0]]
			: (WorkPos[i] * 2.f - WorkPos[P]);

		FVector CurU = NodeFrameU[P];
		FVector CurT = Tangents[P];
		EdgeSamples[i].SetNum(SubSteps);

		for (int32 s = 1; s <= SubSteps; ++s)
		{
			const float T = float(s) / float(SubSteps + 1);
			const FVector SubPos = VineBuilderLocal::CatmullRom(PosP0, PosP1, PosP2, PosP3, T);
			FVector SubTangent = VineBuilderLocal::CatmullRomTangent(PosP0, PosP1, PosP2, PosP3, T);
			if (SubTangent.IsNearlyZero())
			{
				SubTangent = PosP2 - PosP1;
			}
			SubTangent = SubTangent.GetSafeNormal();

			// 同一条传输链：从上一环切线搬运到细分切线
			VineBuilderLocal::TransportFrame(CurU, CurT, SubTangent);
			CurT = SubTangent;

			const FVector SubNormal = FMath::Lerp(Nodes[P].SurfaceNormal, Nodes[i].SurfaceNormal, T).GetSafeNormal();
			const float SubRadius = FMath::Lerp(NodeRadius[P], NodeRadius[i], FMath::SmoothStep(0.f, 1.f, T));
			// 中心线必须与两端节点环严格连续：节点环用 Lerp(NodeLift[P], NodeLift[i])，
			// 细分环若在 T->0/1 处改用 ComputeCenterLift，会与自由节点(NodeLift=0)错开几个 cm，
			// 管壁在此撕裂成可见断面。统一走同一条插值链，端点自然对齐。
			const float SubLift = FMath::Lerp(NodeLift[P], NodeLift[i], FMath::SmoothStep(0.f, 1.f, T));
			const float SubColor = FMath::Lerp(NodeColor[P], NodeColor[i], T);
			const float SubArc = FMath::Lerp(Nodes[P].ArcLength, Nodes[i].ArcLength, T);

			VineBuilderLocal::FEdgeSample& S = EdgeSamples[i][s - 1];
			S.Center = SubPos + SubNormal * SubLift;
			S.U = CurU;
			S.Tangent = SubTangent;
			S.Radius = FMath::Max(MinVisibleRadius, SubRadius);
			S.ColorAlpha = SubColor;
			S.ArcLength = SubArc;
		}

		// 末端再搬运到子节点切线，得到子节点帧（与细分链连续）
		FVector FinalU = CurU;
		VineBuilderLocal::TransportFrame(FinalU, CurT, Tangents[i]);
		NodeFrameU[i] = FinalU;
	}

	// ------------------------------------------------------------------
	// 4) 生成渲染环：前 NodeCount 个是节点环（保持 Vertices[i*Rings+j] <-> Nodes[i]），
	//    其后追加各边的细分环。
	// ------------------------------------------------------------------
	TArray<VineBuilderLocal::FEdgeSample> RingsData; // 复用结构存环：Center/U/Tangent/Radius/ColorAlpha/ArcLength
	RingsData.SetNum(NodeCount);
	for (int32 i = 0; i < NodeCount; ++i)
	{
		VineBuilderLocal::FEdgeSample& R = RingsData[i];
		R.Center = WorkPos[i] + Nodes[i].SurfaceNormal.GetSafeNormal() * NodeLift[i];
		R.U = NodeFrameU[i];
		R.Tangent = Tangents[i];
		R.Radius = NodeRadius[i];
		R.ColorAlpha = NodeColor[i];
		R.ArcLength = Nodes[i].ArcLength;
	}

	// EdgeChain[i] = 从父环 P 到子环 i 的有序环索引 [P, sub..., i]
	TArray<TArray<int32>> EdgeChain;
	EdgeChain.SetNum(NodeCount);
	for (int32 i = 1; i < NodeCount; ++i)
	{
		const int32 P = Nodes[i].ParentIndex;
		if (P < 0 || P >= i)
		{
			continue;
		}
		TArray<int32>& Chain = EdgeChain[i];
		Chain.Add(P);
		for (int32 s = 0; s < EdgeSamples[i].Num(); ++s)
		{
			Chain.Add(RingsData.Num());
			RingsData.Add(EdgeSamples[i][s]);
		}
		Chain.Add(i);
	}

	const int32 TotalRings = RingsData.Num();
	OutData.Vertices.Reserve(TotalRings * Rings + NodeCount);
	OutData.Normals.Reserve(TotalRings * Rings + NodeCount);
	OutData.UVs.Reserve(TotalRings * Rings + NodeCount);
	OutData.Colors.Reserve(TotalRings * Rings + NodeCount);

	for (const VineBuilderLocal::FEdgeSample& R : RingsData)
	{
		const FVector U = R.U.GetSafeNormal();
		const FVector V = FVector::CrossProduct(R.Tangent, U).GetSafeNormal();
		for (int32 j = 0; j < Rings; ++j)
		{
			const float Theta = 2.f * PI * float(j) / float(Rings);
			const FVector Radial = U * FMath::Cos(Theta) + V * FMath::Sin(Theta);

			OutData.Vertices.Add(R.Center + Radial * R.Radius);
			OutData.Normals.Add(Radial);
			OutData.UVs.Add(FVector2D(float(j) / float(Rings), R.ArcLength / 25.f));
			OutData.Colors.Add(FLinearColor(
				FMath::Lerp(110.f / 255.f, 45.f / 255.f, R.ColorAlpha),
				FMath::Lerp(80.f / 255.f, 150.f / 255.f, R.ColorAlpha),
				FMath::Lerp(45.f / 255.f, 60.f / 255.f, R.ColorAlpha),
				1.f));
		}
	}

	// ------------------------------------------------------------------
	// 5) 三角形：沿每条边的细分环序列连接（分叉共享父环，天然闭合）
	// ------------------------------------------------------------------
	OutData.Triangles.Reserve(FMath::Max(0, (NodeCount - 1) * (SubSteps + 1)) * Rings * 6);
	for (int32 i = 0; i < NodeCount; ++i)
	{
		const TArray<int32>& Chain = EdgeChain[i];
		for (int32 seg = 0; seg < Chain.Num() - 1; ++seg)
		{
			const int32 RingA = Chain[seg];
			const int32 RingB = Chain[seg + 1];
			const int32 BaseA = RingA * Rings;
			const int32 BaseB = RingB * Rings;
			for (int32 j = 0; j < Rings; ++j)
			{
				const int32 A = BaseA + j;
				const int32 B = BaseA + (j + 1) % Rings;
				const int32 C = BaseB + j;
				const int32 D = BaseB + (j + 1) % Rings;

				OutData.Triangles.Add(A);
				OutData.Triangles.Add(C);
				OutData.Triangles.Add(B);

				OutData.Triangles.Add(B);
				OutData.Triangles.Add(C);
				OutData.Triangles.Add(D);
			}
		}
	}

	// ------------------------------------------------------------------
	// 6) 端盖：末端节点（无子节点）用半球形收尖封口。
	//    平切端盖会在藤蔓终止处露出一个硬断面；收成圆头后即使中断也自然。
	// ------------------------------------------------------------------
	const int32 CapSegments = 3;
	for (int32 i = 0; i < NodeCount; ++i)
	{
		if (Children[i].Num() > 0)
		{
			continue;
		}
		const VineBuilderLocal::FEdgeSample& R = RingsData[i];
		const FVector U = R.U.GetSafeNormal();
		const FVector V = FVector::CrossProduct(R.Tangent, U).GetSafeNormal();
		const int32 Base = i * Rings;

		int32 PrevBase = Base;
		for (int32 c = 1; c <= CapSegments; ++c)
		{
			const float Frac = float(c) / float(CapSegments);          // 0..1，越靠尖越收
			const float RingRadius = R.Radius * FMath::Sqrt(FMath::Max(0.f, 1.f - Frac * Frac));
			const float RingPush = R.Radius * Frac * 0.9f;             // 沿切线前伸，形成圆头
			const int32 CurBase = OutData.Vertices.Num();
			for (int32 j = 0; j < Rings; ++j)
			{
				const float Theta = 2.f * PI * float(j) / float(Rings);
				const FVector Radial = U * FMath::Cos(Theta) + V * FMath::Sin(Theta);
				OutData.Vertices.Add(R.Center + R.Tangent * RingPush + Radial * RingRadius);
				OutData.Normals.Add((Radial + R.Tangent * Frac).GetSafeNormal());
				OutData.UVs.Add(FVector2D(float(j) / float(Rings), R.ArcLength / 25.f));
				OutData.Colors.Add(FLinearColor(
					FMath::Lerp(110.f / 255.f, 45.f / 255.f, R.ColorAlpha),
					FMath::Lerp(80.f / 255.f, 150.f / 255.f, R.ColorAlpha),
					FMath::Lerp(45.f / 255.f, 60.f / 255.f, R.ColorAlpha), 1.f));
			}
			for (int32 j = 0; j < Rings; ++j)
			{
				const int32 A = PrevBase + j;
				const int32 B = PrevBase + (j + 1) % Rings;
				const int32 C = CurBase + j;
				const int32 D = CurBase + (j + 1) % Rings;
				OutData.Triangles.Add(A); OutData.Triangles.Add(C); OutData.Triangles.Add(B);
				OutData.Triangles.Add(B); OutData.Triangles.Add(C); OutData.Triangles.Add(D);
			}
			PrevBase = CurBase;
		}
		// 顶端收成一个点
		const int32 TipIndex = OutData.Vertices.Num();
		OutData.Vertices.Add(R.Center + R.Tangent * (R.Radius * 1.05f));
		OutData.Normals.Add(R.Tangent);
		OutData.UVs.Add(FVector2D(0.5f, R.ArcLength / 25.f));
		OutData.Colors.Add(FLinearColor(
			FMath::Lerp(110.f / 255.f, 45.f / 255.f, R.ColorAlpha),
			FMath::Lerp(80.f / 255.f, 150.f / 255.f, R.ColorAlpha),
			FMath::Lerp(45.f / 255.f, 60.f / 255.f, R.ColorAlpha), 1.f));
		for (int32 j = 0; j < Rings; ++j)
		{
			OutData.Triangles.Add(TipIndex);
			OutData.Triangles.Add(PrevBase + (j + 1) % Rings);
			OutData.Triangles.Add(PrevBase + j);
		}
	}

	// ------------------------------------------------------------------
	// 7) 叶序叶片：黄金角互生、叶面贴附宿主、末端叶渐小
	// ------------------------------------------------------------------
	for (int32 i = 0; i < NodeCount; ++i)
	{
		const FVineNode& Node = Nodes[i];
		// 叶子密度直接控制每条藤蔓的出叶概率；不再乘以 Node.Energy 大幅压制
		// （旧逻辑末端 Energy 低导致叶片稀疏）。仅在高密度时保留极轻微渐稀，
		// 末端叶子主要靠下面的 SizeFalloff 缩小自然收尾。
		const float LeafChance = Settings.LeafDensity * FMath::Lerp(0.85f, 1.f, FMath::Clamp(Node.Energy, 0.f, 1.f));
		if (LeafSeq[i] < 2 || Random.FRand() > LeafChance)
		{
			continue;
		}

		const FVector U = NodeFrameU[i];
		const FVector Up = Node.SurfaceNormal.GetSafeNormal();
		const FVector Along0 = FVector::VectorPlaneProject(Tangents[i], Up);
		FVector Along = Along0.IsNearlyZero() ? FVector::VectorPlaneProject(U, Up) : Along0;
		const FVector Side = FVector::CrossProduct(Up, Along).GetSafeNormal();
		if (Side.IsNearlyZero())
		{
			continue;
		}

		const float Angle = FMath::DegreesToRadians(Settings.PhyllotaxisAngleDeg) * float(LeafSeq[i])
			+ Random.FRandRange(-0.12f, 0.12f);
		FVector LeafX = (Along * FMath::Cos(Angle) + Side * FMath::Sin(Angle)).GetSafeNormal();
		const FVector LeafZ = (Up + LeafX * 0.15f).GetSafeNormal();
		FVector LeafY = FVector::CrossProduct(LeafZ, LeafX).GetSafeNormal();
		LeafX = FVector::CrossProduct(LeafY, LeafZ).GetSafeNormal();

		FMatrix RotationMatrix;
		RotationMatrix.SetAxes(&LeafX, &LeafY, &LeafZ);
		const FRotator LeafRotation = RotationMatrix.Rotator();

		const float SizeFalloff = FMath::Lerp(1.f, 0.6f, FMath::Clamp(Node.ArcLength / MaxArc, 0.f, 1.f));
		const float Scale = Random.FRandRange(Settings.LeafScaleMin, Settings.LeafScaleMax)
			* SizeFalloff * FMath::Pow(0.75f, float(FMath::Max(0, Node.BranchDepth)));
		const FVector Jitter = LeafX * Random.FRandRange(-0.8f, 0.8f) + Side * Random.FRandRange(-0.8f, 0.8f);
		const FVector StemCenter = WorkPos[i] + Up * NodeLift[i];
		const FVector Location = StemCenter + Up * (NodeRadius[i] * 0.75f + Settings.LeafSurfaceOffsetCm) + Jitter;

		OutData.LeafTransforms.Add(FTransform(LeafRotation, Location, FVector(Scale)));
	}
}
