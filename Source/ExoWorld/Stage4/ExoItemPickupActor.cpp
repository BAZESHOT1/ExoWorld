// ExoWorld Stage 4 — dropped item pickup actor (Agent CORE).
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
	constexpr float GPickupHalfHeightCm = 9.0f;        // 18 cm cube resting on the ground
	constexpr float GPickupBaseScale = 0.17f;          // Cube mesh is 100 cm -> 17..22 cm
	constexpr float GPickupRestitution = 0.28f;
	constexpr float GPickupAirDrag = 1.1f;
	constexpr float GPickupStopBounceExtentCmS = 70.0f;
	constexpr float GPickupMaxFallSpeedCmS = 2400.0f;
	constexpr float GPickupAutoPickupRadiusCm = 140.0f;
	constexpr float GPickupArmingDelaySeconds = 0.30f;
	constexpr float GPickupClaimDestroyDelaySeconds = 0.15f;
	constexpr float GPickupStuckFallbackSeconds = 4.0f;

	const TCHAR* GBasicShapeMaterialPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");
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
	Mesh->SetRelativeScale3D(FVector(GPickupBaseScale));
}

void AExoItemPickupActor::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(AExoItemPickupActor, ItemId);
	DOREPLIFETIME(AExoItemPickupActor, Count);
	DOREPLIFETIME(AExoItemPickupActor, bClaimed);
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
	RefreshVisual();
	ForceNetUpdate();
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
	const float DisplayScale = GPickupBaseScale + FMath::Min(Count, 25) * 0.002f;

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
	Mesh->SetRelativeScale3D(FVector(DisplayScale));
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
			const float RestZ = GroundZ + GPickupHalfHeightCm;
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

	// ---- auto-pickup: walk-over within 140 cm claims the item for the nearest player with an inventory
	if (!bClaimed && AgeSeconds >= GPickupArmingDelaySeconds && World)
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
		if (BestPC && BestPC->GetInventory())
		{
			BestPC->GetInventory()->Pickup_Server(this);
		}
	}
}
