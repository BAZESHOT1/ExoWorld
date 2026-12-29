// ExoWorld Stage 4 — dropped item pickup actor (Agent CORE; Stage 5.5 visuals + 1 s arming delay by Agent PICKUPS).
#include "Stage4/ExoItemPickupActor.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemRegistry.h"
#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "World/ExoChunkSubsystem.h"

#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Net/UnrealNetwork.h"
#include "UObject/ConstructorHelpers.h"

namespace
{
	constexpr float GPickupGravityCmS2 = 980.0f;
	constexpr float GPickupCubeHalfHeightCm = 8.5f;    // 17 cm cube resting on the ground
	constexpr float GPickupCubeBaseScale = 0.17f;      // Cube mesh is 100 cm -> 17..22 cm
	constexpr float GPickupRestitution = 0.28f;
	constexpr float GPickupAirDrag = 1.1f;
	constexpr float GPickupStopBounceExtentCmS = 70.0f;
	constexpr float GPickupMaxFallSpeedCmS = 2400.0f;
	/** Stage 5.5: walk-over auto-pickup only after the chunk has settled for at least 1 second (user requirement). */
	constexpr float GPickupAutoPickupRadiusCm = 160.0f;
	constexpr float GPickupArmingDelaySeconds = 1.0f;
	constexpr float GPickupMagnetDurationSeconds = 0.20f;
	constexpr float GPickupClaimDestroyDelaySeconds = 0.15f;
	constexpr float GPickupStuckFallbackSeconds = 4.0f;
	constexpr float GPickupRetryAfterFullInventorySeconds = 0.8f;

	const TCHAR* GBasicShapeMaterialPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");
	const TCHAR* GCubeMeshPath = TEXT("/Engine/BasicShapes/Cube.Cube");
	const TCHAR* GItemDir = TEXT("/Game/Characters/Items/");
	const TCHAR* GConMeshDir = TEXT("/Game/Construction/Meshes/");
	const TCHAR* GChunkDir = TEXT("/Game/Pickups/Meshes/");

	/** Mining materials dropped as realistic rock chunks: item id == SM_Chunk_<id> suffix. */
	const TCHAR* const GChunkIds[] = {
		TEXT("soil"), TEXT("sand"), TEXT("stone"),
		TEXT("iron_ore"), TEXT("copper_ore"), TEXT("gold_ore"), TEXT("silver_ore"),
		TEXT("uranium_ore"), TEXT("cobalt_ore"), TEXT("philonite_ore"),
	};

	struct FItemVisualRow
	{
		const TCHAR* Id;
		const TCHAR* MeshPath;   // full object path
		float TargetSizeCm;      // 0 = keep native authored size (chunk meshes)
	};

	/** Mirrors ExoCharacterVisuals.cpp GItemRows (SM_Item_* table) — smallest mesh an item is authored with. */
	const FItemVisualRow GItemVisualRows[] = {
		{ TEXT("berries"), TEXT("/Game/Characters/Items/SM_Item_Berries.SM_Item_Berries"), 11.0f },
		{ TEXT("mushroom"), TEXT("/Game/Characters/Items/SM_Item_Mushroom.SM_Item_Mushroom"), 11.0f },
		{ TEXT("wood_log"), TEXT("/Game/Characters/Items/SM_Item_WoodLog.SM_Item_WoodLog"), 17.0f },
		{ TEXT("plank"), TEXT("/Game/Characters/Items/SM_Item_Plank.SM_Item_Plank"), 18.0f },
		{ TEXT("stick"), TEXT("/Game/Characters/Items/SM_Item_Stick.SM_Item_Stick"), 19.0f },
		{ TEXT("frame"), TEXT("/Game/Characters/Items/SM_Item_Frame.SM_Item_Frame"), 14.0f },
		{ TEXT("plant_fiber"), TEXT("/Game/Characters/Items/SM_Item_Fiber.SM_Item_Fiber"), 14.0f },
		{ TEXT("nail"), TEXT("/Game/Characters/Items/SM_Item_Nail.SM_Item_Nail"), 9.0f },
		// Stage 5.5: the 5 legacy component items (wire, circuit, motor, gear, steel_plate) now resolve through their
		// registry WorldMeshPath (SM_Comp_*) below — dropped components use the detailed Stage 5.2 models.
		{ TEXT("water_skin"), TEXT("/Game/Characters/Items/SM_Item_WaterSkin.SM_Item_WaterSkin"), 14.0f },
		{ TEXT("iron_ingot"), TEXT("/Game/Characters/Items/SM_Item_Ingot.SM_Item_Ingot"), 12.0f },
		{ TEXT("copper_ingot"), TEXT("/Game/Characters/Items/SM_Item_Ingot.SM_Item_Ingot"), 12.0f },
		{ TEXT("gold_ingot"), TEXT("/Game/Characters/Items/SM_Item_Ingot.SM_Item_Ingot"), 12.0f },
		{ TEXT("silver_ingot"), TEXT("/Game/Characters/Items/SM_Item_Ingot.SM_Item_Ingot"), 12.0f },
		{ TEXT("uranium_ingot"), TEXT("/Game/Characters/Items/SM_Item_Ingot.SM_Item_Ingot"), 12.0f },
		{ TEXT("cobalt_ingot"), TEXT("/Game/Characters/Items/SM_Item_Ingot.SM_Item_Ingot"), 12.0f },
		{ TEXT("philonite_ingot"), TEXT("/Game/Characters/Items/SM_Item_Ingot.SM_Item_Ingot"), 12.0f },
	};

	/** Tools dropped from the hotbar (grip-pivot meshes, normalised to a ~26 cm world item). */
	const FItemVisualRow GToolVisualRows[] = {
		{ TEXT("tool_axe"), TEXT("/Game/Meshes/Vegetation/SM_Axe.SM_Axe"), 26.0f },
		{ TEXT("tool_mallet"), TEXT("/Game/Construction/Meshes/SM_Tool_Mallet.SM_Tool_Mallet"), 26.0f },
		{ TEXT("tool_pickaxe"), TEXT("/Game/Construction/Meshes/SM_Tool_Pickaxe.SM_Tool_Pickaxe"), 26.0f },
		{ TEXT("tool_borer"), TEXT("/Game/Construction/Meshes/SM_Tool_Drill_1.SM_Tool_Drill_1"), 26.0f },
		{ TEXT("tool_widebore"), TEXT("/Game/Construction/Meshes/SM_Tool_Drill_2.SM_Tool_Drill_2"), 26.0f },
		{ TEXT("tool_tunnel"), TEXT("/Game/Construction/Meshes/SM_Tool_Drill_3.SM_Tool_Drill_3"), 26.0f },
		{ TEXT("tool_directional"), TEXT("/Game/Construction/Meshes/SM_Tool_Drill_4.SM_Tool_Drill_4"), 26.0f },
	};

	/** Resolves the visual for an item id. Returns false when the tinted cube fallback should be used. */
	bool ResolveVisualSpec(FName InItemId, FString& OutPath, float& OutTargetSizeCm)
	{
		OutPath.Reset();
		OutTargetSizeCm = 0.0f;
		if (InItemId.IsNone())
		{
			return false;
		}
		const FString Id = InItemId.ToString();
		for (const TCHAR* ChunkId : GChunkIds)
		{
			if (Id == ChunkId)
			{
				OutPath = FString::Printf(TEXT("%sSM_Chunk_%s.SM_Chunk_%s"), GChunkDir, *Id, *Id);
				OutTargetSizeCm = 0.0f; // chunk meshes are authored at real size (15..22 cm)
				return true;
			}
		}
		for (const FItemVisualRow& Row : GItemVisualRows)
		{
			if (Id == Row.Id)
			{
				OutPath = Row.MeshPath;
				OutTargetSizeCm = Row.TargetSizeCm;
				return true;
			}
		}
		for (const FItemVisualRow& Row : GToolVisualRows)
		{
			if (Id == Row.Id)
			{
				OutPath = Row.MeshPath;
				OutTargetSizeCm = Row.TargetSizeCm;
				return true;
			}
		}
		if (Id == TEXT("wood_block_item") || Id == TEXT("stone_block_item"))
		{
			const TCHAR* Mesh = (Id == TEXT("wood_block_item")) ? TEXT("SM_Con_wood_block") : TEXT("SM_Con_stone_block");
			OutPath = FString::Printf(TEXT("%s%s.%s"), GConMeshDir, Mesh, Mesh);
			OutTargetSizeCm = 26.0f;
			return true;
		}
		// Stage 5.2 components / new items: registry WorldMeshPath (/Game/Components/Meshes/SM_Comp_<id>).
		if (const FExoItemDef* Def = ExoItems::Find(InItemId))
		{
			if (!Def->WorldMeshPath.IsEmpty())
			{
				FString WorldPath = Def->WorldMeshPath;
				if (!WorldPath.Contains(TEXT(".")))
				{
					FString Pkg = WorldPath;
					int32 Slash = INDEX_NONE;
					if (WorldPath.FindLastChar(TEXT('/'), Slash))
					{
						Pkg = WorldPath.Mid(Slash + 1);
					}
					WorldPath = FString::Printf(TEXT("%s.%s"), *Def->WorldMeshPath, *Pkg);
				}
				OutPath = WorldPath;
				OutTargetSizeCm = 14.0f;
				return true;
			}
		}
		return false;
	}
}

AExoItemPickupActor::AExoItemPickupActor()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	PrimaryActorTick.TickGroup = TG_PrePhysics;

	bReplicates = true;
	bAlwaysRelevant = true;
	SetReplicateMovement(true);
	SetCanBeDamaged(false);
	SetActorEnableCollision(false);

	Mesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("Mesh"));
	RootComponent = Mesh;
	Mesh->SetMobility(EComponentMobility::Movable);
	Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Mesh->SetGenerateOverlapEvents(false);
	Mesh->SetCanEverAffectNavigation(false);
	Mesh->SetCastShadow(true);

	static ConstructorHelpers::FObjectFinder<UStaticMesh> CubeFinder(TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (CubeFinder.Succeeded())
	{
		Mesh->SetStaticMesh(CubeFinder.Object);
	}
	Mesh->SetRelativeScale3D(FVector(GPickupCubeBaseScale));
}

void AExoItemPickupActor::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AExoItemPickupActor, ItemId);
	DOREPLIFETIME(AExoItemPickupActor, Count);
	DOREPLIFETIME(AExoItemPickupActor, bClaimed);
}

bool AExoItemPickupActor::HasChunkMesh(FName InItemId)
{
	const FString Id = InItemId.ToString();
	for (const TCHAR* ChunkId : GChunkIds)
	{
		if (Id == ChunkId)
		{
			return true;
		}
	}
	return false;
}

FString AExoItemPickupActor::ResolveVisualPath(FName InItemId, bool& bOutCubeFallback)
{
	FString Path;
	float TargetSize = 0.0f;
	const bool bHasSpec = ResolveVisualSpec(InItemId, Path, TargetSize);
	bOutCubeFallback = !bHasSpec;
	return Path;
}

void AExoItemPickupActor::BeginPlay()
{
	Super::BeginPlay();
	RefreshVisual();
}

void AExoItemPickupActor::InitPickupServer(FName InItemId, int32 InCount, const FVector& InVelocityCmS)
{
	if (!HasAuthority())
	{
		return;
	}
	ItemId = InItemId;
	Count = FMath::Clamp(InCount, 1, 9999);
	Velocity = InVelocityCmS;
	bClaimed = false;
	AgeSeconds = 0.0f;
	RestTimeSeconds = 0.0f;
	ClaimedAgeSeconds = 0.0f;
	bResting = false;
	bMagnetActive = false;
	MagnetTime = 0.0f;
	AutoPickupRetryTime = 0.0f;
	RefreshVisual();

	// Random resting orientation (replicated through root-component movement): every dropped chunk lies differently.
	const uint32 Seed = HashCombine(GetTypeHash(ItemId), static_cast<uint32>(GetUniqueID()) * 2654435761u);
	FRandomStream Rng(static_cast<int32>(Seed & 0x7FFFFFFFu));
	if (bCubeFallback)
	{
		SetActorRotation(FRotator(0.0f, Rng.FRandRange(0.0f, 360.0f), 0.0f));
	}
	else
	{
		// Pitch/roll are kept small so the bottom-pivot rest offset stays accurate.
		const float Pitch = Rng.FRandRange(-8.0f, 8.0f);
		const float Roll = Rng.FRandRange(-9.0f, 9.0f);
		const float Yaw = Rng.FRandRange(0.0f, 360.0f);
		SetActorRotation(FRotator(Pitch, Yaw, Roll));
	}
	ForceNetUpdate();

	bool bCube = false;
	const FString VisPath = ResolveVisualPath(ItemId, bCube);
	UE_LOG(LogExoWorld, Log, TEXT("Pickup spawned: id=%s count=%d loc=(%.0f, %.0f, %.0f) vel=(%.0f, %.0f, %.0f) mesh=%s groundOffset=%.1f"),
		*ItemId.ToString(), Count, GetActorLocation().X, GetActorLocation().Y, GetActorLocation().Z,
		Velocity.X, Velocity.Y, Velocity.Z, bCube ? TEXT("CubeFallback") : *VisPath, GroundOffsetCm);
}

void AExoItemPickupActor::ClaimServer()
{
	if (!HasAuthority() || bClaimed)
	{
		return;
	}
	bClaimed = true;
	Velocity = FVector::ZeroVector;
	bResting = true;
	bMagnetActive = false;
	ForceNetUpdate();
}

void AExoItemPickupActor::SetCountServer(int32 NewCount)
{
	if (!HasAuthority() || bClaimed)
	{
		return;
	}
	if (NewCount <= 0)
	{
		ClaimServer();
		return;
	}
	Count = FMath::Clamp(NewCount, 1, 9999);
	RefreshVisual();
	ForceNetUpdate();
}

FString AExoItemPickupActor::GetDisplayName() const
{
	return ExoItems::DisplayName(ItemId);
}

void AExoItemPickupActor::OnRep_Item()
{
	RefreshVisual();
}

void AExoItemPickupActor::RefreshVisual()
{
	if (!Mesh)
	{
		return;
	}
	const FExoItemDef* Def = ExoItems::Find(ItemId);
	const FLinearColor Tint = Def ? Def->Tint : FLinearColor(0.7f, 0.7f, 0.72f, 1.0f);
	const float CountScale = 1.0f + FMath::Clamp(Count - 1, 0, 16) * 0.012f;

	FString Path;
	float TargetSizeCm = 0.0f;
	const bool bHasSpec = ResolveVisualSpec(ItemId, Path, TargetSizeCm);
	UStaticMesh* LoadedMesh = bHasSpec ? LoadObject<UStaticMesh>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet) : nullptr;
	if (!LoadedMesh)
	{
		// Fallback: tinted cube (unknown item id or a missing asset).
		static UStaticMesh* CubeFallback = LoadObject<UStaticMesh>(nullptr, GCubeMeshPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
		LoadedMesh = CubeFallback;
	}
	if (LoadedMesh && Mesh->GetStaticMesh() != LoadedMesh)
	{
		Mesh->SetStaticMesh(LoadedMesh);
	}

	const bool bCube = !bHasSpec || !LoadedMesh || LoadedMesh->GetPathName().StartsWith(GCubeMeshPath);
	bCubeFallback = bCube;
	if (bCube)
	{
		VisualScale = GPickupCubeBaseScale + FMath::Clamp(Count - 1, 0, 25) * 0.002f;
		GroundOffsetCm = GPickupCubeHalfHeightCm * (VisualScale / GPickupCubeBaseScale);
		if (!MID)
		{
			if (UMaterialInterface* Base = LoadObject<UMaterialInterface>(nullptr, GBasicShapeMaterialPath, nullptr, LOAD_NoWarn | LOAD_Quiet))
			{
				MID = UMaterialInstanceDynamic::Create(Base, this);
			}
		}
		if (MID)
		{
			MID->SetVectorParameterValue(FName(TEXT("Color")), FLinearColor(Tint.R, Tint.G, Tint.B, 1.0f));
			Mesh->SetMaterial(0, MID);
		}
		Mesh->SetRelativeScale3D(FVector(VisualScale));
		return;
	}

	// Real mesh: normalise to the target size (native size for chunk meshes) and rest its lowest point on the ground.
	if (MID)
	{
		Mesh->EmptyOverrideMaterials();
		MID = nullptr;
	}
	const FBoxSphereBounds B = LoadedMesh->GetBounds();
	const float MaxExtent = 2.0 * FMath::Max3(static_cast<float>(B.BoxExtent.X), static_cast<float>(B.BoxExtent.Y), 1.0f);
	const float BaseScale = TargetSizeCm > 0.0f ? (TargetSizeCm / MaxExtent) : 1.0f;
	VisualScale = BaseScale * CountScale;
	// Lowest mesh point relative to the actor pivot (bottom-pivot chunks: 0; centre-pivot items: +half height).
	GroundOffsetCm = FMath::Max(0.0f, static_cast<float>(B.BoxExtent.Z - B.Origin.Z) * VisualScale);
	GroundOffsetCm = FMath::Min(GroundOffsetCm, 30.0f);
	Mesh->SetRelativeScale3D(FVector(VisualScale));
}

void AExoItemPickupActor::RestoreToGround()
{
	bMagnetActive = false;
	Velocity = FVector::ZeroVector;
	bResting = true;
	if (UWorld* World = GetWorld())
	{
		if (UExoChunkSubsystem* Chunks = World->GetSubsystem<UExoChunkSubsystem>())
		{
			if (Chunks->IsWorldInitialized())
			{
				FVector Loc = GetActorLocation();
				Loc.Z = Chunks->GetTerrainHeightCm(static_cast<float>(Loc.X), static_cast<float>(Loc.Y)) + GroundOffsetCm;
				SetActorLocation(Loc, false, nullptr, ETeleportType::None);
			}
		}
	}
	ForceNetUpdate();
}

void AExoItemPickupActor::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);

	if (!HasAuthority())
	{
		return;
	}

	const float Dt = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);

	if (bClaimed)
	{
		// Small grace period lets the replicated bClaimed flag reach clients before the actor disappears.
		ClaimedAgeSeconds += DeltaSeconds;
		if (ClaimedAgeSeconds >= GPickupClaimDestroyDelaySeconds)
		{
			Destroy();
		}
		return;
	}

	AgeSeconds += DeltaSeconds;
	UWorld* World = GetWorld();

	// ---- Stage 5.5: magnetic fly-to-player (short smooth lerp) before the claim.
	if (bMagnetActive)
	{
		APawn* TargetPawn = Cast<APawn>(MagnetPawn.Get());
		AExoPlayerController* TargetPC = Cast<AExoPlayerController>(MagnetPC.Get());
		if (!TargetPawn || !TargetPC || !TargetPC->GetInventory())
		{
			bMagnetActive = false;
			RestoreToGround();
			return;
		}
		MagnetTime += Dt / GPickupMagnetDurationSeconds;
		const float A = FMath::Clamp(MagnetTime, 0.0f, 1.0f);
		const float E = A * A * (3.0f - 2.0f * A);
		const FVector TargetLoc = TargetPawn->GetActorLocation() + FVector(0.0, 0.0, 20.0);
		FVector Loc = FMath::Lerp(MagnetStartLoc, TargetLoc, E);
		Loc.Z += FMath::Sin(A * 3.14159265f) * 16.0;
		SetActorLocation(Loc, false, nullptr, ETeleportType::None);
		if (A >= 1.0f)
		{
			bMagnetActive = false;
			TargetPC->GetInventory()->Pickup_Server(this);
			if (!bClaimed)
			{
				// Inventory full: settle back on the ground and retry a bit later.
				RestoreToGround();
				AutoPickupRetryTime = AgeSeconds + GPickupRetryAfterFullInventorySeconds;
			}
		}
		return;
	}

	UExoChunkSubsystem* Chunks = World ? World->GetSubsystem<UExoChunkSubsystem>() : nullptr;
	const bool bTerrainReady = Chunks && Chunks->IsWorldInitialized();

	// ---- gravity integration against the terrain height
	if (!bResting && Dt > 0.0f)
	{
		FVector Loc = GetActorLocation();
		Velocity.Z = FMath::Max(Velocity.Z - GPickupGravityCmS2 * Dt, -GPickupMaxFallSpeedCmS);
		const float Drag = FMath::Exp(-GPickupAirDrag * Dt);
		Velocity.X *= Drag;
		Velocity.Y *= Drag;

		Loc += Velocity * Dt;

		if (bTerrainReady)
		{
			const float GroundZ = Chunks->GetTerrainHeightCm(static_cast<float>(Loc.X), static_cast<float>(Loc.Y));
			const float RestZ = GroundZ + GroundOffsetCm;
			if (Loc.Z <= RestZ)
			{
				Loc.Z = RestZ;
				if (Velocity.Z < -GPickupStopBounceExtentCmS)
				{
					Velocity.Z = -Velocity.Z * GPickupRestitution;
					Velocity.X *= 0.55;
					Velocity.Y *= 0.55;
				}
				else
				{
					Velocity = FVector::ZeroVector;
					bResting = true;
					RestTimeSeconds = 0.0f;
				}
			}
		}
		else if (AgeSeconds > GPickupStuckFallbackSeconds && Velocity.Z < 0.0f)
		{
			// Terrain subsystem unavailable: stop simulating instead of falling forever.
			bResting = true;
			Velocity = FVector::ZeroVector;
		}
		if (!bResting)
		{
			SetActorLocation(Loc, false, nullptr, ETeleportType::None);
		}
		else
		{
			SetActorLocation(Loc, false, nullptr, ETeleportType::None);
			ForceNetUpdate();
		}
	}

	// ---- auto-pickup (Stage 5.5): only after 1.0 s since spawn and only when a player is within 160 cm.
	if (!bClaimed && !bMagnetActive && AgeSeconds >= GPickupArmingDelaySeconds && AgeSeconds >= AutoPickupRetryTime && World)
	{
		AExoPlayerController* BestPC = nullptr;
		float BestDistSq = FMath::Square(GPickupAutoPickupRadiusCm);
		const FVector PickupLoc = GetActorLocation();
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			AExoPlayerController* PC = Cast<AExoPlayerController>(It->Get());
			if (!PC || !PC->GetInventory() || !PC->GetPawn())
			{
				continue;
			}
			const float DistSq = static_cast<float>(FVector::DistSquared(PC->GetPawn()->GetActorLocation(), PickupLoc));
			if (DistSq <= BestDistSq)
			{
				BestDistSq = DistSq;
				BestPC = PC;
			}
		}
		if (BestPC && BestPC->GetPawn())
		{
			bMagnetActive = true;
			MagnetTime = 0.0f;
			MagnetStartLoc = PickupLoc;
			MagnetPawn = BestPC->GetPawn();
			MagnetPC = BestPC;
			Velocity = FVector::ZeroVector;
			bResting = true;
		}
	}
}
