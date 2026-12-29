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
	// Stage 5.2: ticks only while the structure has wind turbine rotors (enabled in SyncFromStructure / disabled otherwise).
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = false;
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
	Rotors.Reset();
	RotorTargetSpeedByBlock.Reset();
	RotorCurrentSpeedByBlock.Reset();
	RotorAngleByBlock.Reset();
	Super::EndPlay(EndPlayReason);
}

float AExoStructureActor::MeshScaleForBlock(const FExoBlockDef& Def, int32 GridKind)
{
	return ExoConVisuals::MeshScaleForDef(Def, GridKind);
}

float AExoStructureActor::ComputeRotorTargetSpeedRad(const FExoBlockDef& Def, const FExoBlockInstance& Block)
{
	if (Def.RotorMaxRadPerSec <= 0.0f)
	{
		return 0.0f;
	}
	const float OutW = (Block.IsComplete() && Block.bEnabled) ? FMath::Max(0.0f, Block.OutPowerW) : 0.0f;
	const float Denom = FMath::Max(1.0f, Def.PowerPeakW * 0.98f);
	const float Ratio = FMath::Clamp(OutW / Denom, 0.0f, 1.15f);
	return Def.RotorMaxRadPerSec * Ratio;
}

FTransform AExoStructureActor::ComputeRotorBaseTransform(const FExoBlockDef& Def, const FExoBlockInstance& Block, const FVector& CellLocalCm, float Scale)
{
	// UE's A * B applies A first, then B: the hub offset lives in block-local space (rotated by LocalRot, scaled by Scale).
	return FTransform(FQuat::Identity, Def.RotorOffsetCm) * FTransform(Block.LocalRot.GetNormalized(), CellLocalCm, FVector(Scale));
}

FTransform AExoStructureActor::ComputeRotorInstanceTransform(const FTransform& HubBaseXf, const FVector& Axis, float AngleRad)
{
	FVector UseAxis = Axis.GetSafeNormal();
	if (UseAxis.IsNearlyZero())
	{
		UseAxis = FVector(1.0, 0.0, 0.0);
	}
	return FTransform(FQuat(UseAxis, AngleRad), FVector::ZeroVector, FVector::OneVector) * HubBaseXf;
}

void AExoStructureActor::SetMotionTarget(const FVector& TargetOrigin, const FQuat& TargetRotation, float LinearSpeedCmS, float AngularSpeedDegS)
{
	MotionTargetOrigin = TargetOrigin;
	MotionTargetRotation = TargetRotation.GetNormalized();
	bHasMotionTarget = true;
	MotionLinearSpeedCmS = FMath::Max(0.0f, LinearSpeedCmS);
	MotionAngularSpeedDegS = FMath::Max(0.0f, AngularSpeedDegS);
	const FVector CurrentLoc = GetActorLocation();
	const FQuat CurrentRot = GetActorQuat();
	// Snap when the target is far away (teleport / first sync / huge correction) instead of sliding across the map.
	if (FVector::DistSquared(CurrentLoc, MotionTargetOrigin) > FMath::Square(200.0))
	{
		SnapActorToTransform(MotionTargetOrigin, MotionTargetRotation);
		return;
	}
	const bool bDiffers = !CurrentLoc.Equals(MotionTargetOrigin, 0.05) || !CurrentRot.Equals(MotionTargetRotation, 1.0e-4f);
	if (bDiffers)
	{
		bMotionActive = true;
		SetActorTickEnabled(true);
	}
}

void AExoStructureActor::SnapActorToTransform(const FVector& InOrigin, const FQuat& InRotation)
{
	MotionTargetOrigin = InOrigin;
	MotionTargetRotation = InRotation.GetNormalized();
	bHasMotionTarget = true;
	bMotionActive = false;
	if (CachedWorldBounds.IsValid)
	{
		CachedWorldBounds += (MotionTargetOrigin - GetActorLocation());
	}
	SetActorTransform(FTransform(MotionTargetRotation, MotionTargetOrigin, FVector::OneVector), false, nullptr, ETeleportType::TeleportPhysics);
	SetActorTickEnabled(Rotors.Num() > 0);
}

void AExoStructureActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	if (Dt <= 0.0f)
	{
		return;
	}
	// Stage 5.4: interpolate toward the motion target of a moving dynamic structure (exponential ~12/s, snap > 200 cm).
	if (bMotionActive && bHasMotionTarget)
	{
		const FVector CurrentLoc = GetActorLocation();
		const FQuat CurrentRot = GetActorQuat();
		if (FVector::DistSquared(CurrentLoc, MotionTargetOrigin) > FMath::Square(200.0))
		{
			SetActorTransform(FTransform(MotionTargetRotation, MotionTargetOrigin, FVector::OneVector), false, nullptr, ETeleportType::TeleportPhysics);
			bMotionActive = false;
		}
		else
		{
			const float Alpha = 1.0f - FMath::Exp(-12.0f * Dt);
			const FVector NewLoc = FMath::Lerp(CurrentLoc, MotionTargetOrigin, Alpha);
			const FQuat NewRot = FQuat::Slerp(CurrentRot, MotionTargetRotation, Alpha).GetNormalized();
			SetActorTransform(FTransform(NewRot, NewLoc, FVector::OneVector), false, nullptr, ETeleportType::TeleportPhysics);
			if (CachedWorldBounds.IsValid)
			{
				CachedWorldBounds += (NewLoc - CurrentLoc);
			}
			const bool bLocDone = NewLoc.Equals(MotionTargetOrigin, 0.15);
			const bool bRotDone = NewRot.Equals(MotionTargetRotation, 1.5e-4f);
			if (bLocDone && bRotDone)
			{
				SetActorTransform(FTransform(MotionTargetRotation, MotionTargetOrigin, FVector::OneVector), false, nullptr, ETeleportType::TeleportPhysics);
				bMotionActive = false;
			}
		}
		if (!bMotionActive && Rotors.Num() == 0)
		{
			SetActorTickEnabled(false);
		}
	}
	if (Rotors.Num() == 0)
	{
		return;
	}
	// Exponential approach to the target angular speed with a ~1.5 s time constant.
	const float SmoothAlpha = 1.0f - FMath::Exp(-Dt / 1.5f);
	for (const FExoRotorInstance& R : Rotors)
	{
		UInstancedStaticMeshComponent* Ism = R.Ism.Get();
		if (!Ism || R.InstanceIndex < 0 || R.InstanceIndex >= Ism->GetInstanceCount())
		{
			continue;
		}
		float& CurrentSpeed = RotorCurrentSpeedByBlock.FindOrAdd(R.BlockIndex);
		const float TargetSpeed = RotorTargetSpeedByBlock.FindRef(R.BlockIndex);
		CurrentSpeed = FMath::Lerp(CurrentSpeed, TargetSpeed, SmoothAlpha);
		float& Angle = RotorAngleByBlock.FindOrAdd(R.BlockIndex);
		Angle = FMath::Fmod(Angle + CurrentSpeed * Dt, 2.0f * PI);
		if (Angle < 0.0f)
		{
			Angle += 2.0f * PI;
		}
		// Spin around the rotor's local axis in the hub frame: Spin(Axis, Angle) is the child of the hub base transform.
		const FTransform Xf = ComputeRotorInstanceTransform(R.BaseXf, R.Axis, Angle);
		Ism->UpdateInstanceTransform(R.InstanceIndex, Xf, /*bWorldSpace*/ false, /*bMarkRenderStateDirty*/ true, /*bTeleport*/ false);
	}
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
	Rotors.Reset();
	RotorTargetSpeedByBlock.Reset();
	RotorCurrentSpeedByBlock.Reset();
	RotorAngleByBlock.Reset();
	bHasMotionTarget = false;
	bMotionActive = false;
	SetActorTickEnabled(false);
}

void AExoStructureActor::SyncFromStructure(const FExoStructure& S)
{
	ExoBlocks::EnsureInit();
	StructureId = S.Id;
	const FQuat StructureRot = S.Rotation.GetNormalized();

	// Stage 5.4: always refresh the motion target from the snapshot (dynamic structures move between StructureSyncs; the
	// actor interpolates toward it in Tick instead of snapping). The first sync / a far teleport snaps.
	if (!bHasSyncedOnce || !bHasMotionTarget)
	{
		SnapActorToTransform(S.OriginCm, StructureRot);
	}
	else
	{
		SetMotionTarget(S.OriginCm, StructureRot);
	}

	// Stage 5.2: cached rotor target speeds refresh on EVERY sync (OutPowerW changes at 2 Hz while the visual hash stays equal).
	RotorTargetSpeedByBlock.Reset();
	for (int32 i = 0; i < S.Blocks.Num(); ++i)
	{
		const FExoBlockInstance& Block = S.Blocks[i];
		const FExoBlockDef* Def = ExoBlocks::Find(Block.DefId);
		if (Def && !Def->RotorMeshPath.IsEmpty() && Def->RotorMaxRadPerSec > 0.0f)
		{
			RotorTargetSpeedByBlock.Add(i, ComputeRotorTargetSpeedRad(*Def, Block));
		}
	}

	// 2 Hz functional StructureSyncs mostly change only power/machine state: skip the ISM rebuild when visuals are identical.
	const uint32 VisualHash = ComputeVisualHash(S);
	if (bHasSyncedOnce && VisualHash == LastVisualHash)
	{
		return;
	}

	// Stage 5.4: the actor transform follows the motion target (SnapActorToTransform / SetMotionTarget above); ISM
	// instances live in actor-local space, so rebuilding them here stays correct while the actor is interpolating.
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
	Rotors.Reset();

	TMap<UInstancedStaticMeshComponent*, TArray<FTransform>> Batches;
	const double CellCm = static_cast<double>(ExoGrid::CellCm(S.GridKind));
	FBox WorldBounds(ForceInit);

	for (int32 BlockIdx = 0; BlockIdx < S.Blocks.Num(); ++BlockIdx)
	{
		const FExoBlockInstance& Block = S.Blocks[BlockIdx];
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

		// ---- Stage 5.2: wind turbine rotor (complete blocks with a rotor mesh): one instance per spinning rotor.
		if (bComplete && Def->Family == EExoBlockFamily::WindTurbine && !Def->RotorMeshPath.IsEmpty() && Def->RotorMaxRadPerSec > 0.0f)
		{
			// Skip the rotor when its mesh asset is missing (never spawn a placeholder cube spinning in the hub).
			if (GetMesh(Def->RotorMeshPath))
			{
				UInstancedStaticMeshComponent* RotorIsm = GetOrCreateIsm(Def->RotorMeshPath, FString(), /*bCollision*/ false, /*bFrameStyle*/ true);
				if (RotorIsm)
				{
					const float Scale = MeshScaleForBlock(*Def, S.GridKind);
					FExoRotorInstance Rotor;
					Rotor.BlockIndex = BlockIdx;
					Rotor.Ism = RotorIsm;
					Rotor.Axis = Def->RotorAxis.GetSafeNormal();
					if (Rotor.Axis.IsNearlyZero())
					{
						Rotor.Axis = FVector(1.0, 0.0, 0.0);
					}
					// Hub pose in actor space (translation = Cell + blockRot * (scale * RotorOffsetCm), rotation = blockRot).
					Rotor.BaseXf = ComputeRotorBaseTransform(*Def, Block, CellLocalCm, Scale);
					const float Angle = RotorAngleByBlock.FindRef(BlockIdx);
					const FTransform InitXf = ComputeRotorInstanceTransform(Rotor.BaseXf, Rotor.Axis, Angle);
					Rotor.InstanceIndex = RotorIsm->AddInstance(InitXf, /*bWorldSpace*/ false);
					RotorIsm->SetVisibility(true);
					Rotors.Add(Rotor);
				}
			}
		}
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

	// Drop cached spin state of blocks that no longer carry a rotor.
	{
		TArray<int32> StaleKeys;
		for (const TPair<int32, float>& Pair : RotorAngleByBlock)
		{
			if (!RotorTargetSpeedByBlock.Contains(Pair.Key))
			{
				StaleKeys.Add(Pair.Key);
			}
		}
		for (const int32 Key : StaleKeys)
		{
			RotorAngleByBlock.Remove(Key);
			RotorCurrentSpeedByBlock.Remove(Key);
		}
	}
	// Tick while rotors spin and/or the actor is still interpolating toward its motion target.
	SetActorTickEnabled(Rotors.Num() > 0 || bMotionActive);

	CachedWorldBounds = WorldBounds.IsValid ? WorldBounds : FBox(S.OriginCm, S.OriginCm);
	LastVisualHash = VisualHash;
	bHasSyncedOnce = true;
}
