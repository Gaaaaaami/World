// Copyright 2026 GlimmerWorks Studio. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "Math/Color.h"
#include "VineTypes.generated.h"

/**
 * 藤蔓路径上的一个节点。
 * Position 已包含沿法线的偏移，可直接用于生成网格，避免与宿主表面 Z-fighting。
 */
USTRUCT(BlueprintType)
struct PROCEDURALVINE_API FVineNode
{
	GENERATED_BODY()

	/** 节点世界坐标（已沿表面法线偏移 SurfaceOffsetCm） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Node")
	FVector Position = FVector::ZeroVector;

	/** 命中表面的法线；未吸附时为上一节点的法线 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Node")
	FVector SurfaceNormal = FVector::UpVector;

	/** 半径倍率（自然粗细抖动），最终半径 = Lerp(RootRadius, TipRadius, Taper) * RadiusScale */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Node", meta = (ClampMin = "0.05"))
	float RadiusScale = 1.f;

	/** 父节点在路径数组中的索引，根节点为 INDEX_NONE */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Node")
	int32 ParentIndex = INDEX_NONE;

	/** 生长能量，从根部向末端衰减，可用于驱动粗细/叶密度 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Node", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float Energy = 1.f;

	/** 该节点是否由射线命中表面生成 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Node")
	bool bAttachedToSurface = false;

	/** 分枝层级：0 = 主蔓，1 = 一级侧枝，2 = 二级侧枝 ... */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Node")
	int32 BranchDepth = 0;

	/** 从根沿枝条累计的弧长（cm），驱动螺旋缠绕相位与叶序角度 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Node")
	float ArcLength = 0.f;
};

/** 一个活跃生长尖端。多个尖端 = 主蔓 + 侧枝同时延伸。 */
USTRUCT(BlueprintType)
struct PROCEDURALVINE_API FVineTip
{
	GENERATED_BODY()

	/** 该尖端所在节点在 Nodes 数组中的索引 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Vine|Tip")
	int32 NodeIndex = INDEX_NONE;

	/** 分枝层级 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Vine|Tip")
	int32 Depth = 0;

	/** 距上次分枝累计长度，达到 BranchSpacing 才允许再次分枝 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Vine|Tip")
	float LengthSinceFork = 0.f;

	/** 侧枝分出时的引导方向（零向量表示跟随吸引点） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Vine|Tip")
	FVector PreferredDir = FVector::ZeroVector;

	/** 建桥起点（发起跨 Mesh 连接时的位置） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Vine|Tip")
	FVector BridgeStart = FVector::ZeroVector;

	/** 建桥目标点（非零表示正在跨越 Mesh 之间的空隙） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Vine|Tip")
	FVector BridgeTarget = FVector::ZeroVector;

	/** 建桥已走步数 / 总步数，达到目标后清零回到贴面生长 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Vine|Tip")
	int32 BridgeSteps = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Vine|Tip")
	int32 BridgeTotalSteps = 0;

	/**
	 * 贴面高度层：该尖端的藤蔓在宿主表面上方多高的位置贴面生长（cm）。
	 * 不同根分配不同层，使多条藤蔓在同一表面上方分层交织，形成"一层层缠绕包裹"。
	 * 吸附时目标高度 = SurfaceOffsetCm + SurfaceLift；侧枝继承父尖端。
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "Vine|Tip")
	float SurfaceLift = 0.f;
};

/**
 * 全部可调参数。所有影响形态的随机都来自 RandomSeed，保证可复现。
 */
USTRUCT(BlueprintType)
struct PROCEDURALVINE_API FVineGrowthSettings
{
	GENERATED_BODY()

	// ---- 可复现性 -------------------------------------------------------
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Seed")
	int32 RandomSeed = 1337;

	/** 为 true 时每次重新生成都换一个种子（调试形态用；正式出图请关闭） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Seed")
	bool bRandomizeSeed = false;

	// ---- 空间殖民生长 ---------------------------------------------------
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Growth", meta = (ClampMin = "1"))
	int32 MaxNodes = 140;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Growth", meta = (ClampMin = "1.0"))
	float SegmentLength = 12.f;

	/** 吸引点数量：越多，分枝/覆盖越密 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Growth", meta = (ClampMin = "1"))
	int32 AttractorCount = 70;

	/** 吸引点散布半径（相对根部） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Growth", meta = (ClampMin = "1.0"))
	float AttractorRadius = 500.f;

	/** 节点只被影响半径内的吸引点牵引 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Growth", meta = (ClampMin = "1.0"))
	float InfluenceRadius = 220.f;

	/** 距离吸引点小于该值时移除该吸引点 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Growth", meta = (ClampMin = "0.0"))
	float KillDistance = 16.f;

	// ---- 沿表面采样 -----------------------------------------------------
	/** 开启后吸引点沿宿主表面采样（真实藤蔓的养分点贴在支撑物表面） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|SurfaceSampling")
	bool bSampleAttractorsOnSurface = true;

	/** 表面相邻采样点间距；越小覆盖越密，射线次数越多 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|SurfaceSampling", meta = (ClampMin = "10.0"))
	float SurfaceSampleSpacing = 60.f;

	// ---- 自动吸附与缠绕 -------------------------------------------------
	/** 球扫半径（Sphere Trace），既是检测粗细也是贴面安全距离 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Attach", meta = (ClampMin = "0.5"))
	float AttachTraceRadius = 4.f;

	/** 命中点偏离候选点的最大容差，超出则视为自由生长 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Attach", meta = (ClampMin = "0.0"))
	float AttachDistance = 60.f;

	/** 沿法线偏移量（2-5cm），防止 Z-fighting */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Attach", meta = (ClampMin = "0.0", ClampMax = "20.0"))
	float SurfaceOffsetCm = 3.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Attach")
	TEnumAsByte<ECollisionChannel> AttachChannel = ECC_WorldStatic;

	/** 关闭后藤蔓只按吸引点自由生长，不做表面吸附 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Attach")
	bool bEnableSurfaceWrap = true;

	// ---- 分枝形态（主蔓 + 侧枝） ----------------------------------------
	/** 开启后从主蔓分出侧枝，形成真实藤蔓的层级结构 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Branching")
	bool bEnableBranching = true;

	/** 最大侧枝层级（0 = 只有主蔓） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Branching", meta = (ClampMin = "0", ClampMax = "3"))
	int32 MaxBranchDepth = 1;

	/** 一个尖端至少延伸这么长才允许再次分枝 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Branching", meta = (ClampMin = "10.0"))
	float BranchSpacing = 90.f;

	/** 侧枝与主蔓的最小夹角（度），越大侧枝越张开 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Branching", meta = (ClampMin = "10.0", ClampMax = "120.0"))
	float BranchAngleDeg = 55.f;

	/** 满足分枝条件时的分枝概率 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Branching", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float BranchChance = 0.28f;

	// ---- 螺旋缠绕（缠绕类藤蔓，如牵牛花/紫藤） --------------------------
	/** 开启后生长方向叠加绕表面法线的正弦摆动，形成螺旋攀援 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Twining")
	bool bEnableTwining = true;

	/** 螺旋一圈所需弧长（cm） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Twining", meta = (ClampMin = "20.0"))
	float TwinePitch = 240.f;

	/** 螺旋摆幅（0 = 关闭效果） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Twining", meta = (ClampMin = "0.0", ClampMax = "1.5"))
	float TwineAmplitude = 0.22f;

	// ---- Perlin 噪声 -----------------------------------------------------
	/** 噪声采样频率：越大抖动越碎 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Noise", meta = (ClampMin = "0.0001"))
	float NoiseFrequency = 0.02f;

	/** 横向扰动强度：0 为笔直 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Noise", meta = (ClampMin = "0.0"))
	float NoiseAmplitude = 0.20f;

	/**
	 * 方向惯性：新方向与上一实际步的混合比例。
	 * 越大越圆滑（抑制锯齿与 180° 回头），0 则完全跟随吸引点。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Noise", meta = (ClampMin = "0.0", ClampMax = "0.95"))
	float DirectionInertia = 0.72f;

	// ---- 管状网格 -------------------------------------------------------
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Mesh", meta = (ClampMin = "0.1"))
	float RootRadius = 8.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Mesh", meta = (ClampMin = "0.1"))
	float TipRadius = 1.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Mesh", meta = (ClampMin = "3", ClampMax = "32"))
	int32 RadialSegments = 12;

	/**
	 * 每条骨架边的曲面细分数（0 = 不细分）。
	 * 在父子节点间用 Catmull-Rom 样条插值出中间环，消除折角与锯齿；
	 * 越大躯干越圆滑，顶点数成倍增加。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Mesh", meta = (ClampMin = "0", ClampMax = "8"))
	int32 SubdivisionSteps = 4;

	/** 使用 SmoothStep 渐变，末端收尖更自然 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Mesh")
	bool bSmoothTaper = true;

	// ---- 叶片实例化 -----------------------------------------------------
	/**
	 * 叶子密度（0-1）：直接决定每条藤蔓上长多少叶子（每节点出叶概率）。
	 * 越高越茂密；默认高密度（0.9）。出叶判定不再被 Node.Energy 大幅压制，
	 * 只在末端做轻微渐稀，末端叶靠尺寸缩小自然收尾。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Leaf", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float LeafDensity = 0.9f;

	/** 叶序：相邻叶绕枝条的夹角（度），默认黄金角 137.5° */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Leaf", meta = (ClampMin = "0.0", ClampMax = "180.0"))
	float PhyllotaxisAngleDeg = 137.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Leaf", meta = (ClampMin = "0.01"))
	float LeafScaleMin = 0.8f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Leaf", meta = (ClampMin = "0.01"))
	float LeafScaleMax = 1.4f;

	/** 叶片相对节点法线的额外偏移，避免叶片插进枝干 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Leaf", meta = (ClampMin = "0.0"))
	float LeafSurfaceOffsetCm = 1.f;

	/** 叶片贴面修正：叶片落点固定在藤蔓躯干上，仅在拐角/轮廓处顺模型表面转向并适度收缩；不移动叶片、不剔除 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Leaf")
	bool bConformLeavesToSurface = true;

	/** 贴面射线起点沿叶面法线抬起的距离，避免打到叶片自身或枝干 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Leaf", meta = (ClampMin = "0.0"))
	float LeafConformProbeLift = 12.f;

	/** 贴面射线向下探测的最大距离；超过则视为悬空（拐角/轮廓外） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Leaf", meta = (ClampMin = "1.0"))
	float LeafConformMaxDrop = 28.f;

	/** 叶片边缘贴合容差：采样点命中表面到叶片平面的最大偏离，超出则判定离开宿主 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Leaf", meta = (ClampMin = "0.5"))
	float LeafConformEdgeTolerance = 5.f;

	/** 超出轮廓时叶片逐级缩小的比例（如 0.75 = 每级缩到 75%） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Leaf", meta = (ClampMin = "0.1", ClampMax = "0.99"))
	float LeafConformShrinkStep = 0.75f;

	/** 收缩下限比例（代码保证不低于 0.55，保证叶片不会被缩到看不见） */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Leaf", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float LeafConformMinScale = 0.4f;

	// ---- 藤蔓密度 / 多根并发 -------------------------------------------
	/**
	 * 躯干密度（0-1）：控制生成多少条藤蔓（与叶子密度相互独立）。
	 * 实际根数 = Lerp(1, MaxVineRoots, VineDensity)；默认高密度（1.0 = 满根数）。
	 * 设为 1 时根数达到 MaxVineRoots，配合足够高的 MaxNodes / AttractorCount
	 * 可让藤蔓在半径域内层层交叠、爬满无明显空隙。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Density", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float VineDensity = 1.f;

	/**
	 * 躯干密度为 1 时的最大藤蔓条数。
	 * 上限提高到 128：高密度铺满需要几十条藤蔓同时生长（旧上限 24 太少）。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Density", meta = (ClampMin = "1", ClampMax = "128"))
	int32 MaxVineRoots = 64;

	/**
	 * 躯干缠绕层数（1 = 单层贴面）。
	 * 大于 1 时，吸引点会沿表面法线分层铺开，藤蔓在不同高度/切向偏移间交叉生长，
	 * 形成"一层层缠绕包裹"的观感。每层是一个独立的高度带，层间距见 StemLayerSpacing。
	 * 层数越多越密，但也需要同步提高 MaxNodes / AttractorCount。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Density", meta = (ClampMin = "1", ClampMax = "8"))
	int32 StemLayers = 3;

	/**
	 * 缠绕层间距（cm）：相邻层沿表面法线抬升的距离。
	 * 保持较小值（默认 6）让多条藤蔓紧贴表面分层交织；过大会让藤蔓悬空成粗绳、失去贴面缠绕感。
	 * 层的错落主要靠不同根的路径交织实现，而非大幅抬高。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Density", meta = (ClampMin = "1.0", ClampMax = "120.0"))
	float StemLayerSpacing = 6.f;

	// ---- 多宿主 Mesh ---------------------------------------------------
	/** 开启后自动把生长半径内所有可碰撞 Mesh 当作宿主，藤蔓可在多块 Mesh 间蔓延 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Hosts")
	bool bAutoFindHostMeshes = false;

	/**
	 * 开启后把藤蔓根均匀分布到所有宿主种子上（而不是全部挤在生长原点）。
	 * 多块 Mesh 想"全部蔓延"时必须开启；关闭则退回旧行为。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Hosts")
	bool bDistributeRootsAcrossHosts = true;

	/**
	 * 显式指定的宿主 Actor（为空且开启自动发现时，用生长原点附近的 StaticMeshActor）。
	 * 藤蔓只会吸附到这些宿主表面，避免误贴地面/天空。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Hosts")
	TArray<TObjectPtr<AActor>> HostActors;

	// ---- 半径域覆盖 + 跨 Mesh 建桥 ------------------------------------
	/**
	 * 生长半径（以生成器为球心）。藤蔓会在这个半径内的所有宿主 Mesh 表面蔓延，
	 * 超出半径的表面不会铺设吸引点。这是"范围蔓延"模式的主控制参数。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Volume", meta = (ClampMin = "50.0"))
	float GrowthRadius = 900.f;

	/**
	 * 跨 Mesh 建桥：当生长尖端附近（InfluenceRadius）没有可追的表面点时，
	 * 会在更大的 BridgeSearchRadius 内寻找其它 Mesh 表面上尚未覆盖的点，
	 * 生成一段悬空藤蔓把两块 Mesh 连接起来（Mesh 之间没有接触时尤其明显）。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Volume")
	bool bBridgeGaps = true;

	/** 建桥搜索半径：尖端在此距离内寻找远处的目标表面点 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Volume", meta = (ClampMin = "50.0"))
	float BridgeSearchRadius = 600.f;

	/**
	 * 桥段下垂量（cm）：悬空桥在直线基础上叠加的重力下垂，0 = 笔直。
	 * 少量下垂让跨空隙的藤蔓更自然。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Volume", meta = (ClampMin = "0.0"))
	float BridgeSag = 12.f;

	/**
	 * 最大攀爬高度（cm，相对 Actor Location 的 Z）。
	 * 0 = 不限制（旧行为）；>0 时藤蔓节点的世界高度不会超过 ActorLocation.Z + 该值。
	 * 生效范围覆盖：吸引点采样、根部、逐节点生长、跨 Mesh 建桥、缝合。
	 * 达到上限后该生长尖端停止向上，不会生成越界节点。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Volume", meta = (ClampMin = "0.0"))
	float MaxClimbHeight = 0.f;

	/**
	 * 粗细衰减方向：
	 * false（默认）= 越靠近半径边界越细，球心最粗，像从根部向外蔓延；
	 * true = 反过来，越靠近球心越细。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Volume")
	bool bFalloffNearCenter = false;

	/**
	 * 半径边界处的半径倍率（0-1）。距离衰减把节点 RadiusScale 从 1 衰减到该值。
	 * 例如 0.2 表示最细处只有根部 20% 粗。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Vine|Volume", meta = (ClampMin = "0.05", ClampMax = "1.0"))
	float EdgeRadiusScale = 0.2f;
};

/**
 * 纯数据结构：在线程池中计算完成，再送回游戏线程写入 PMC / HISM。
 */
USTRUCT(BlueprintType)
struct PROCEDURALVINE_API FVineMeshData
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	TArray<FVector> Vertices;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	TArray<int32> Triangles;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	TArray<FVector> Normals;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	TArray<FVector2D> UVs;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	TArray<FLinearColor> Colors;

	/** 全部叶片的实例变换，供 HISM 一次性 AddInstances */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	TArray<FTransform> LeafTransforms;
};
