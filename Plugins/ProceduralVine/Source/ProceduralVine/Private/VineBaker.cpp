// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#include "VineBaker.h"

#include "Engine/StaticMesh.h"

DEFINE_LOG_CATEGORY_STATIC(LogVineBaker, Log, All);

#if WITH_EDITOR

#include "AssetRegistry/AssetRegistryModule.h"
#include "EditorAssetLibrary.h"
#include "Materials/MaterialInterface.h"
#include "MeshDescriptionBuilder.h"
#include "StaticMeshAttributes.h"
#include "UObject/Package.h"

namespace
{
	/**
	 * 从叶片源 StaticMesh 的 LOD0 读取三角形（位置/法线/UV），按一组世界变换展开追加到目标 MeshDescription。
	 * 顶点不共享（每角一份），避免实例缩放导致 UV/法线接缝错乱。
	 * @return 展开的叶片实例数
	 */
	int32 AppendExpandedLeafMesh(
		const UStaticMesh* SourceMesh,
		const TArray<FTransform>& WorldXforms,
		FMeshDescription& MD,
		FMeshDescriptionBuilder& Builder,
		const FPolygonGroupID& LeafGroup,
		FStaticMeshAttributes& Attr,
		const FVector& Pivot)
	{
		if (!SourceMesh || WorldXforms.Num() == 0)
		{
			return 0;
		}

		FMeshDescription* SourceMD = SourceMesh->GetMeshDescription(0);
		if (!SourceMD)
		{
			UE_LOG(LogVineBaker, Warning, TEXT("Bake: leaf mesh '%s' has no source MeshDescription, leaves skipped."), *SourceMesh->GetName());
			return 0;
		}

		FStaticMeshConstAttributes SrcAttr(*SourceMD);
		TVertexAttributesConstRef<FVector3f> SrcPos = SrcAttr.GetVertexPositions();
		TVertexInstanceAttributesConstRef<FVector3f> SrcNormal = SrcAttr.GetVertexInstanceNormals();
		TVertexInstanceAttributesConstRef<FVector3f> SrcTangent = SrcAttr.GetVertexInstanceTangents();
		TVertexInstanceAttributesConstRef<FVector2f> SrcUV = SrcAttr.GetVertexInstanceUVs();

		// 按三角形角展开成扁平数组：每个角 = 位置 + 法线 + 切线 + UV
		struct FCorner { FVector3f Pos; FVector3f Normal; FVector3f Tangent; FVector2f UV; };
		TArray<FCorner> Corners;
		for (const FTriangleID TriID : SourceMD->Triangles().GetElementIDs())
		{
			const TArrayView<const FVertexInstanceID> TriInst = SourceMD->GetTriangleVertexInstances(TriID);
			if (TriInst.Num() != 3)
			{
				continue;
			}
			for (const FVertexInstanceID& VID : TriInst)
			{
				FCorner C;
				C.Pos = SrcPos[SourceMD->GetVertexInstanceVertex(VID)];
				C.Normal = SrcNormal.IsValid() ? SrcNormal[VID] : FVector3f(0.f, 0.f, 1.f);
				C.Tangent = SrcTangent.IsValid() ? SrcTangent[VID] : FVector3f(1.f, 0.f, 0.f);
				C.UV = SrcUV.IsValid() ? SrcUV.Get(VID, 0) : FVector2f::ZeroVector;
				Corners.Add(C);
			}
		}

		if (Corners.Num() < 3)
		{
			return 0;
		}

		const int32 CornersPerLeaf = Corners.Num();
		MD.ReserveNewVertices(WorldXforms.Num() * CornersPerLeaf);
		MD.ReserveNewVertexInstances(WorldXforms.Num() * CornersPerLeaf);

		TVertexAttributesRef<FVector3f> DstPos = Attr.GetVertexPositions();
		TVertexInstanceAttributesRef<FVector3f> DstNormal = Attr.GetVertexInstanceNormals();
		TVertexInstanceAttributesRef<FVector3f> DstTangent = Attr.GetVertexInstanceTangents();
		TVertexInstanceAttributesRef<float> DstBinormalSign = Attr.GetVertexInstanceBinormalSigns();
		TVertexInstanceAttributesRef<FVector2f> DstUV = Attr.GetVertexInstanceUVs();

		for (const FTransform& Xform : WorldXforms)
		{
			for (int32 c = 0; c < CornersPerLeaf; c += 3)
			{
				FVertexInstanceID Inst[3];
				for (int32 k = 0; k < 3; ++k)
				{
					const FCorner& C = Corners[c + k];
					// 顶点从源尺寸（FVector3f）提升到 double 后做完整仿射变换，再减 Pivot
					const FVector Local = Xform.TransformPosition(FVector(C.Pos)) - Pivot;
					const FVector WNrm = Xform.TransformVectorNoScale(FVector(C.Normal)).GetSafeNormal();

					const FVertexID V = Builder.AppendVertex(Local);
					DstPos[V] = FVector3f(Local);
					const FVertexInstanceID I = Builder.AppendInstance(V);
					DstNormal[I] = FVector3f(WNrm);
					const FVector WTangent = Xform.TransformVectorNoScale(FVector(C.Tangent)).GetSafeNormal();
					DstTangent[I] = FVector3f(WTangent);
					DstBinormalSign[I] = 1.f;
					DstUV.Set(I, 0, C.UV);
					Inst[k] = I;
				}
				Builder.AppendTriangle(Inst[0], Inst[1], Inst[2], LeafGroup);
			}
		}
		return WorldXforms.Num();
	}
}

#endif // WITH_EDITOR

UStaticMesh* FVineBaker::Bake(
	const TArray<FVector>& VerticesW,
	const TArray<int32>& Triangles,
	const TArray<FVector>& NormalsW,
	const TArray<FVector2D>& UVs,
	const TArray<FLinearColor>& Colors,
	UStaticMesh* LeafSourceMesh,
	const TArray<FTransform>& LeafWorldXforms,
	UMaterialInterface* StemMaterial,
	UMaterialInterface* LeafMaterial,
	bool bIncludeLeaves,
	const FString& AssetName,
	const FString& Folder,
	const FVector& Pivot,
	FString& OutError)
{
#if WITH_EDITOR
	if (VerticesW.Num() < 3 || Triangles.Num() < 3)
	{
		OutError = TEXT("没有可烘焙的枝干几何（先生成藤蔓）");
		return nullptr;
	}

	FString CleanName = AssetName.IsEmpty() ? TEXT("SM_VineBaked") : AssetName;
	FString CleanFolder = Folder.IsEmpty() ? TEXT("/Game/VineBaked") : Folder;
	if (!CleanFolder.StartsWith(TEXT("/Game/")))
	{
		while (CleanFolder.StartsWith(TEXT("/")))
		{
			CleanFolder.RemoveAt(0, 1);
		}
		CleanFolder = TEXT("/Game/") + CleanFolder;
	}

	const FString AssetPath = CleanFolder / CleanName;
	if (UEditorAssetLibrary::DoesAssetExist(AssetPath))
	{
		UEditorAssetLibrary::DeleteAsset(AssetPath);
	}

	UPackage* Package = CreatePackage(*AssetPath);
	if (!Package)
	{
		OutError = FString::Printf(TEXT("无法创建 Package: %s"), *AssetPath);
		return nullptr;
	}

	UStaticMesh* NewMesh = NewObject<UStaticMesh>(Package, *CleanName, RF_Public | RF_Standalone | RF_Transactional);
	if (!NewMesh)
	{
		OutError = TEXT("无法创建 UStaticMesh 对象");
		return nullptr;
	}

	// 必须先创建 LOD0 的 SourceModel，否则 CommitMeshDescription 会断言 IsSourceModelValid 失败
	NewMesh->SetNumSourceModels(1);
	FMeshDescription* MeshDescPtr = NewMesh->CreateMeshDescription(0);
	if (!MeshDescPtr)
	{
		OutError = TEXT("无法创建 LOD0 MeshDescription");
		return nullptr;
	}
	FMeshDescription& MD = *MeshDescPtr;

	FStaticMeshAttributes Attr(MD);
	Attr.Register();
	FMeshDescriptionBuilder Builder;
	Builder.SetMeshDescription(&MD);

	TVertexAttributesRef<FVector3f> DstPos = Attr.GetVertexPositions();
	TVertexInstanceAttributesRef<FVector3f> DstNormal = Attr.GetVertexInstanceNormals();
	TVertexInstanceAttributesRef<FVector3f> DstTangent = Attr.GetVertexInstanceTangents();
	TVertexInstanceAttributesRef<float> DstBinormalSign = Attr.GetVertexInstanceBinormalSigns();
	TVertexInstanceAttributesRef<FVector2f> DstUV = Attr.GetVertexInstanceUVs();
	TVertexInstanceAttributesRef<FVector4f> DstColor = Attr.GetVertexInstanceColors();

	MD.ReserveNewVertices(VerticesW.Num() + (bIncludeLeaves ? LeafWorldXforms.Num() * 4 : 0));
	MD.ReserveNewVertexInstances(Triangles.Num() + (bIncludeLeaves ? LeafWorldXforms.Num() * 6 : 0));
	MD.ReserveNewPolygons(Triangles.Num() / 3 + (bIncludeLeaves ? LeafWorldXforms.Num() * 2 : 0));

	const FPolygonGroupID StemGroup = Builder.AppendPolygonGroup(TEXT("VineStem"));
	const FPolygonGroupID LeafGroup = Builder.AppendPolygonGroup(TEXT("VineLeaves"));

	// 枝干：顶点复用，逐三角形角创建实例以保留 UV/法线/顶点色
	TArray<FVertexID> Verts;
	Verts.Reserve(VerticesW.Num());
	for (int32 v = 0; v < VerticesW.Num(); ++v)
	{
		const FVector Local = VerticesW[v] - Pivot;
		const FVertexID ID = Builder.AppendVertex(Local);
		DstPos[ID] = FVector3f(Local);
		Verts.Add(ID);
	}

	const int32 NumTris = Triangles.Num() / 3;
	for (int32 t = 0; t < NumTris; ++t)
	{
		FVertexInstanceID Inst[3];
		for (int32 k = 0; k < 3; ++k)
		{
			const int32 vi = Triangles[t * 3 + k];
			if (!VerticesW.IsValidIndex(vi))
			{
				OutError = FString::Printf(TEXT("三角形索引越界: %d"), vi);
				return nullptr;
			}
			const FVertexInstanceID I = Builder.AppendInstance(Verts[vi]);
			const FVector N = NormalsW.IsValidIndex(vi) ? NormalsW[vi].GetSafeNormal() : FVector::UpVector;
			DstNormal[I] = FVector3f(N);
			// 构造与法线正交的切线，避免 MikkTSpace 退化切线基础警告
			const FVector RefAxis = FMath::Abs(N.Z) < 0.9f ? FVector::UpVector : FVector::ForwardVector;
			const FVector T = FVector::CrossProduct(RefAxis, N).GetSafeNormal();
			DstTangent[I] = FVector3f(T);
			DstBinormalSign[I] = 1.f;
			DstUV.Set(I, 0, FVector2f(UVs.IsValidIndex(vi) ? UVs[vi] : FVector2D::ZeroVector));
			const FLinearColor C = Colors.IsValidIndex(vi) ? Colors[vi] : FLinearColor::White;
			DstColor[I] = FVector4f(C.R, C.G, C.B, C.A);
			Inst[k] = I;
		}
		Builder.AppendTriangle(Inst[0], Inst[1], Inst[2], StemGroup);
	}

	int32 LeafCount = 0;
	if (bIncludeLeaves)
	{
		// 叶片顶点也要减 Pivot：把 Pivot 通过变换补偿进去（源顶点先按实例变换到世界，再平移 -Pivot）
		LeafCount = AppendExpandedLeafMesh(LeafSourceMesh, LeafWorldXforms, MD, Builder, LeafGroup, Attr, Pivot);
	}

	// MD 已直接写入 SourceModel（通过 CreateMeshDescription(0) 拿到的指针），直接提交
	NewMesh->CommitMeshDescription(0);

	NewMesh->GetStaticMaterials().Reset();
	NewMesh->GetStaticMaterials().Add(FStaticMaterial(StemMaterial, FName(TEXT("VineStem"))));
	NewMesh->GetStaticMaterials().Add(FStaticMaterial(LeafMaterial, FName(TEXT("VineLeaves"))));

	NewMesh->Build(false);

	Package->MarkPackageDirty();
	FAssetRegistryModule::AssetCreated(NewMesh);
	UEditorAssetLibrary::SaveAsset(AssetPath, false);

	OutError = FString::Printf(TEXT("烘焙完成: %s (%d 枝干三角形, %d 叶片实例)"), *AssetPath, NumTris, LeafCount);
	UE_LOG(LogVineBaker, Log, TEXT("%s"), *OutError);
	return NewMesh;
#else
	OutError = TEXT("烘焙 StaticMesh 仅在编辑器中可用");
	return nullptr;
#endif
}
