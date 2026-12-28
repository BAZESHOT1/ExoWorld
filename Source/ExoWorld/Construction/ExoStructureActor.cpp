// ExoWorld Stage 5 — per-structure ISM actor + shared visual asset helpers (Agent GRID).
#include "Construction/ExoStructureActor.h"
#include "Construction/ExoConVisuals.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoGridMath.h"
#include "Construction/ExoStructureOps.h"

#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Materials/MaterialInterface.h"
#include "Misc/PackageName.h"

// ============================================================================ ExoConVisuals
namespace ExoConVisuals
{
	const TCHAR* const FrameMaterialAssetPath = TEXT("/Game/Construction/Materials/M_Con_FrameGhost.M_Con_FrameGhost");
	const TCHAR* const PartialMaterialAssetPath = TEXT("/Game/Construction/Materials/M_Con_GreyClay.M_Con_GreyClay");
	const TCHAR* const DefaultMeshAssetPath = TEXT("/Engine/BasicShapes/Cube.Cube");
	const TCHAR* const DefaultMaterialAssetPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");

	UStaticMesh* GetFallbackCubeMesh()
	{
		return LoadMeshAsset(DefaultMeshAssetPath);
	}

	UMaterialInterface* GetFallbackMaterial()
	{
		return LoadMaterialAsset(DefaultMaterialAssetPath);
	}

	bool IsConstructionFamily(EExoBlockFamily Family)
	{
		// Block, Wall, Floor, Ceiling, Corner, Stairs, Slope, Frame, Pipe -> authored inside a 1 m cube cell.
		return static_cast<uint8>(Family) <= static_cast<uint8>(EExoBlockFamily::Pipe);
	}

	float MeshScaleForDef(const FExoBlockDef& Def, int32 GridKind)
	{
		return IsConstructionFamily(Def.Family) ? ExoGrid::CellCm(GridKind) / 100.0f : 1.0f;
	}

	FString ResolveAssetPath(const FString& Path)
	{
		if (Path.IsEmpty())
		{
			return FString();
		}
		if (Path.Contains(TEXT(".")))
		{
			return Path;
		}
		FString Base = Path;
		int32 Slash = INDEX_NONE;
		if (Base.FindLastChar(TEXT('/'), Slash))
		{
			Base = Base.Mid(Slash + 1);
		}
		return Path + TEXT(".") + Base;
	}

	template <typename T>
	static T* LoadAssetChecked(const FString& Path)
	{
		if (Path.IsEmpty())
		{
			return nullptr;
		}
		const FString Full = ResolveAssetPath(Path);
		T* Obj = LoadObject<T>(nullptr, *Full, nullptr, LOAD_NoWarn | LOAD_Quiet);
		if (!Obj && Full != Path)
		{
			Obj = LoadObject<T>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
		}
		return Obj;
	}

	UStaticMesh* LoadMeshAsset(const FString& Path)
	{
		return LoadAssetChecked<UStaticMesh>(Path);
	}

	UMaterialInterface* LoadMaterialAsset(const FString& Path)
	{
		return LoadAssetChecked<UMaterialInterface>(Path);
	}
}

// ============================================================================ AExoStructureActor
namespace
{
	FORCEINLINE FIntVector SafeSize(const FIntVector& Size)
	{
		return FIntVector(FMath::Max(1, Size.X), FMath::Max(1, Size.Y), FMath::Max(1, Size.Z));
	}

	FORCEINLINE uint32 HashInt(int32 V)
	{
		return GetTypeHash(V);
	}

	/** Visual signature: identical hash means the ISM instances would be identical (blocks, cells, stages, rotations, lattice). */
	uint32 ComputeVisualHash(const FExoStructure& S)
	{
		uint32 H = HashInt(S.Id);
		H = HashCombine(H, HashInt(static_cast<int32>(S.GridKind)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.OriginCm.X) * 10.0f)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.OriginCm.Y) * 10.0f)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.OriginCm.Z) * 10.0f)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.Rotation.X) * 1000.0f)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.Rotation.Y) * 1000.0f)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.Rotation.Z) * 1000.0f)));
		H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(S.Rotation.W) * 1000.0f)));
		H = HashCombine(H, HashInt(S.Blocks.Num()));
		for (const FExoBlockInstance& B : S.Blocks)
		{
			H = HashCombine(H, GetTypeHash(B.DefId));
			H = HashCombine(H, HashInt(B.Cell.X));
			H = HashCombine(H, HashInt(B.Cell.Y));
			H = HashCombine(H, HashInt(B.Cell.Z));
			H = HashCombine(H, HashInt(static_cast<int32>(B.Progress)));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(B.LocalRot.X) * 1000.0f)));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(B.LocalRot.Y) * 1000.0f)));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(B.LocalRot.Z) * 1000.0f)));
			H = HashCombine(H, HashInt(FMath::RoundToInt(static_cast<float>(B.LocalRot.W) * 1000.0f)));
		}
		return H;
	}
}

AExoStructureActor::AExoStructureActor()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = false;
	bNetLoadOnClient = false;
	SetCanBeDamaged(false);

	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	Root->SetMobility(EComponentMobility::Movable);
	SetRootComponent(Root);
}

void AExoStructureActor::BeginPlay()
{
	Super::BeginPlay();
}

void AExoStructureActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	for (UInstancedStaticMeshComponent* Ism : OwnedIsms)
	{
		if (IsValid(Ism))
		{
			Ism->ClearInstances();
		}
	}
	Super::EndPlay(EndPlayReason);
}

float AExoStructureActor::MeshScaleForBlock(const FExoBlockDef& Def, int32 GridKind)
{
	return ExoConVisuals::MeshScaleForDef(Def, GridKind);
}

UStaticMesh* AExoStructureActor::GetMesh(const FString& Path)
{
	if (Path.IsEmpty())
	{
		return nullptr;
	}
	if (TObjectPtr<UStaticMesh>* Found = MeshRefs.Find(Path))
	{
		return Found->Get();
	}
	UStaticMesh* Mesh = ExoConVisuals::LoadMeshAsset(Path);
	if (Mesh)
	{
		MeshRefs.Add(Path, Mesh);
	}
	return Mesh;
}

UMaterialInterface* AExoStructureActor::GetMaterial(const FString& Path)
{
	if (Path.IsEmpty())
	{
		return nullptr;
	}
	if (TObjectPtr<UMaterialInterface>* Found = MatRefs.Find(Path))
	{
		return Found->Get();
	}
	UMaterialInterface* Mat = ExoConVisuals::LoadMaterialAsset(Path);
	if (Mat)
	{
		MatRefs.Add(Path, Mat);
	}
	return Mat;
}

UInstancedStaticMeshComponent* AExoStructureActor::GetOrCreateIsm(const FString& MeshPath, const FString& MaterialPath, bool bCollision, bool bFrameStyle)
{
	const FString Key = FString::Printf(TEXT("%s|%s|%d|%d"), *MeshPath, *MaterialPath, bCollision ? 1 : 0, bFrameStyle ? 1 : 0);
	if (UInstancedStaticMeshComponent** Found = IsmByKey.Find(Key))
	{
		return *Found;
	}

	UStaticMesh* Mesh = GetMesh(MeshPath);
	if (!Mesh)
	{
		// Missing construction asset (e.g. registry points at content not imported yet): use the cube fallback.
		Mesh = ExoConVisuals::GetFallbackCubeMesh();
		if (!Mesh)
		{
			return nullptr;
		}
	}

	UInstancedStaticMeshComponent* Ism = NewObject<UInstancedStaticMeshComponent>(this, NAME_None, RF_Transient);
	if (!Ism)
	{
		return nullptr;
	}
	Ism->SetMobility(EComponentMobility::Movable);
	Ism->SetStaticMesh(Mesh);
	Ism->SetCastShadow(!bFrameStyle);
	Ism->bCastDynamicShadow = !bFrameStyle;
	Ism->SetGenerateOverlapEvents(false);
	Ism->SetCanEverAffectNavigation(false);
	Ism->bDisableCollision = !bCollision;

	if (bCollision)
	{
		// Complete & partial blocks: solid world-static colliders (ray aim, mallet trace, player walking).
		Ism->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		Ism->SetCollisionObjectType(ECC_WorldStatic);
		Ism->SetCollisionResponseToAllChannels(ECR_Block);
	}
	else
	{
		// Frames (Progress 0) are walk-through / non-blocking.
		Ism->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Ism->SetCollisionResponseToAllChannels(ECR_Ignore);
	}

	if (!MaterialPath.IsEmpty())
	{
		UMaterialInterface* Mat = GetMaterial(MaterialPath);
		if (!Mat)
		{
			Mat = ExoConVisuals::GetFallbackMaterial();
		}
		if (Mat)
		{
			const int32 NumSlots = FMath::Max(1, Mesh->GetStaticMaterials().Num());
			for (int32 Slot = 0; Slot < NumSlots; ++Slot)
			{
				Ism->SetMaterial(Slot, Mat);
			}
		}
	}

	Ism->SetupAttachment(Root);
	AddInstanceComponent(Ism);
	Ism->RegisterComponent();
	Ism->SetVisibility(false);

	IsmByKey.Add(Key, Ism);
	OwnedIsms.Add(Ism);
	return Ism;
}

void AExoStructureActor::ClearAllInstances()
{
	for (UInstancedStaticMeshComponent* Ism : OwnedIsms)
	{
		if (IsValid(Ism))
		{
			Ism->ClearInstances();
			Ism->SetVisibility(false);
		}
	}
	TotalInstances = 0;
	bHasSyncedOnce = false;
	LastVisualHash = 0;
}

void AExoStructureActor::SyncFromStructure(const FExoStructure& S)
{
	ExoBlocks::EnsureInit();
	StructureId = S.Id;

	// 2 Hz functional StructureSyncs mostly change only power/machine state: skip the ISM rebuild when visuals are identical.
	const uint32 VisualHash = ComputeVisualHash(S);
	if (bHasSyncedOnce && VisualHash == LastVisualHash)
	{
		return;
	}

	// Actor transform = structure lattice origin + axes. ISM instances live in actor-local space.
	SetActorTransform(FTransform(S.Rotation.GetNormalized(), S.OriginCm, FVector::OneVector), false, nullptr, ETeleportType::TeleportPhysics);

	for (UInstancedStaticMeshComponent* Ism : OwnedIsms)
	{
		if (IsValid(Ism))
		{
			Ism->ClearInstances();
			Ism->SetVisibility(false);
		}
	}
	TotalInstances = 0;
	CachedWorldBounds = FBox(ForceInit);

	TMap<UInstancedStaticMeshComponent*, TArray<FTransform>> Batches;
	const double CellCm = static_cast<double>(ExoGrid::CellCm(S.GridKind));
	FBox WorldBounds(ForceInit);

	for (const FExoBlockInstance& Block : S.Blocks)
	{
		const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
		if (!Def)
		{
			continue; // unknown def id: skip defensively (persistence may hold stale ids)
		}
		const FIntVector Size = SafeSize(ExoBlocks::SizeCellsFor(*Def, S.GridKind));
		const FVector CellLocalCm(
			static_cast<double>(Block.Cell.X) * CellCm,
			static_cast<double>(Block.Cell.Y) * CellCm,
			static_cast<double>(Block.Cell.Z) * CellCm);

		const bool bFrame = Block.Progress == 0;
		const bool bComplete = Block.Progress >= 100;

		// ---- mesh (complete mesh for all stages) + fallback cube when the asset is missing
		FString UseMeshPath = Def->MeshCompletePath;
		bool bUsingFallback = false;
		if (UseMeshPath.IsEmpty() || !GetMesh(UseMeshPath))
		{
			UseMeshPath = ExoConVisuals::DefaultMeshAssetPath;
			bUsingFallback = true;
		}

		// ---- stage material override (empty = keep the mesh's own PBR materials)
		FString UseMaterialPath;
		if (bFrame)
		{
			UseMaterialPath = Def->FrameMaterialPath.IsEmpty() ? FString(ExoConVisuals::FrameMaterialAssetPath) : Def->FrameMaterialPath;
			if (bUsingFallback && !ExoConVisuals::LoadMaterialAsset(UseMaterialPath))
			{
				UseMaterialPath = ExoConVisuals::DefaultMaterialAssetPath;
			}
		}
		else if (!bComplete)
		{
			UseMaterialPath = Def->PartialMaterialPath.IsEmpty() ? FString(ExoConVisuals::PartialMaterialAssetPath) : Def->PartialMaterialPath;
			if (bUsingFallback && !ExoConVisuals::LoadMaterialAsset(UseMaterialPath))
			{
				UseMaterialPath = ExoConVisuals::DefaultMaterialAssetPath;
			}
		}
		else if (bUsingFallback)
		{
			UseMaterialPath = ExoConVisuals::DefaultMaterialAssetPath;
		}

		UInstancedStaticMeshComponent* Ism = GetOrCreateIsm(UseMeshPath, UseMaterialPath, /*bCollision*/ !bFrame, bFrame);
		if (!Ism)
		{
			continue;
		}

		FTransform LocalXf;
		if (bUsingFallback)
		{
			// Unit cube (pivot at centre): cover the exact occupied cell box, ignore LocalRot.
			const FVector Scale(Size.X * CellCm / 100.0, Size.Y * CellCm / 100.0, Size.Z * CellCm / 100.0);
			const FVector Center = CellLocalCm + FVector(Size.X, Size.Y, Size.Z) * (CellCm * 0.5);
			LocalXf = FTransform(FQuat::Identity, Center, Scale);
		}
		else
		{
			// Authored mesh: min corner at cell corner; construction pieces scaled to the grid cell, functional scale 1.
			const float Scale = MeshScaleForBlock(*Def, S.GridKind);
			LocalXf = FTransform(Block.LocalRot.GetNormalized(), CellLocalCm, FVector(Scale));
		}

		Batches.FindOrAdd(Ism).Add(LocalXf);
		WorldBounds += ExoStructureOps::BlockWorldBounds(S, Block, Def);
	}

	for (TPair<UInstancedStaticMeshComponent*, TArray<FTransform>>& Pair : Batches)
	{
		UInstancedStaticMeshComponent* Ism = Pair.Key;
		if (!IsValid(Ism) || Pair.Value.Num() == 0)
		{
			continue;
		}
		Ism->AddInstances(Pair.Value, false, false);
		Ism->SetVisibility(true);
		TotalInstances += Pair.Value.Num();
	}

	CachedWorldBounds = WorldBounds.IsValid ? WorldBounds : FBox(S.OriginCm, S.OriginCm);
	LastVisualHash = VisualHash;
	bHasSyncedOnce = true;
}
