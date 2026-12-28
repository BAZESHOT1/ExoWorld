// ExoWorld Stage 4 — interaction prompt query + F-key execution (Agent CORE).
#include "Stage4/ExoInteraction.h"
#include "Stage4/ExoBuildBlockActor.h"
#include "Stage4/ExoBuildComponent.h"
#include "Stage4/ExoBuildingRegistry.h"
#include "Stage4/ExoBuildingSubsystem.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemPickupActor.h"
#include "Stage4/ExoItemRegistry.h"
#include "Stage4/ExoProfileComponent.h"
#include "Character/ExoPlayerCharacter.h"
#include "Character/ExoPlayerController.h"
#include "Trees/ExoStickPileActor.h"
#include "Trees/ExoTreeSubsystem.h"
#include "UI/ExoLocalization.h"
#include "Water/ExoWaterSimulation.h"

#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"

namespace
{
	constexpr float GPickupReachCm = 320.0f;
	constexpr float GPickupConeDegrees = 8.0f;
	constexpr float GDrinkReachCm = 280.0f;
	constexpr float GUpgradeReachCm = 320.0f;
	constexpr float GEyeFallbackHeightCm = 68.0f;
	constexpr float GFeetOffsetCm = 80.0f;
}

FExoInteractionInfo ExoInteraction::Compute(AExoPlayerController* PC)
{
	FExoInteractionInfo Info;
	if (!PC)
	{
		return Info;
	}
	APawn* Pawn = PC->GetPawn();
	UWorld* World = PC->GetWorld();
	if (!Pawn || !World)
	{
		return Info;
	}

	FVector ViewLoc = FVector::ZeroVector;
	FRotator ViewRot = FRotator::ZeroRotator;
	PC->GetPlayerViewPoint(ViewLoc, ViewRot);
	if (ViewLoc.IsNearlyZero())
	{
		ViewLoc = Pawn->GetActorLocation() + FVector(0.0, 0.0, GEyeFallbackHeightCm);
		ViewRot = PC->GetControlRotation();
	}
	FVector Dir = ViewRot.Vector();
	if (!Dir.Normalize())
	{
		Dir = FVector::ForwardVector;
	}

	// ---------------------------------------------------------------- 1) item pickup: nearest within 320 cm & ~8° cone
	{
		AExoItemPickupActor* BestPickup = nullptr;
		double BestDistSq = static_cast<double>(GPickupReachCm) * GPickupReachCm;
		const double MinCos = FMath::Cos(FMath::DegreesToRadians(static_cast<double>(GPickupConeDegrees)));
		for (TActorIterator<AExoItemPickupActor> It(World); It; ++It)
		{
			AExoItemPickupActor* Pickup = *It;
			if (!IsValid(Pickup) || Pickup->bClaimed || Pickup->Count <= 0)
			{
				continue;
			}
			const FVector To = Pickup->GetActorLocation() - ViewLoc;
			const double DistSq = To.SizeSquared();
			if (DistSq > BestDistSq || DistSq < 1e-4)
			{
				continue;
			}
			const FVector ToDir = To / FMath::Sqrt(DistSq);
			if (FVector::DotProduct(Dir, ToDir) < MinCos)
			{
				continue;
			}
			BestDistSq = DistSq;
			BestPickup = Pickup;
		}
		if (BestPickup)
		{
			Info.bValid = true;
			Info.Kind = EExoInteractKind::Pickup;
			Info.KeyLabel = TEXT("F");
			Info.Action = EXOLOC("Подобрать", "Pick up");
			Info.Target = ExoItems::DisplayName(BestPickup->ItemId);
			if (BestPickup->Count > 1)
			{
				Info.SubTarget = FString::Printf(TEXT("×%d"), BestPickup->Count);
			}
			Info.WorldLocation = BestPickup->GetActorLocation();
			Info.Actor = BestPickup;
			return Info;
		}
	}

	// ---------------------------------------------------------------- 1b) stick pile left by a fully harvested Black Alder (F pickup)
	if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(PC))
	{
		AExoStickPileActor* BestPile = nullptr;
		double BestPileDistSq = static_cast<double>(GPickupReachCm) * GPickupReachCm;
		for (TActorIterator<AExoStickPileActor> It(World); It; ++It)
		{
			AExoStickPileActor* Pile = *It;
			if (!IsValid(Pile) || Pile->IsLooted() || Pile->GetStickCount() <= 0)
			{
				continue;
			}
			const FVector To = Pile->GetActorLocation() + FVector(0.0, 0.0, 15.0) - ViewLoc;
			const double DistSq = To.SizeSquared();
			// Generous cone for a pile on the ground: it is usually below the horizon line while standing next to it.
			if (DistSq > BestPileDistSq || DistSq < 1e-4)
			{
				continue;
			}
			const FVector ToDir = To / FMath::Sqrt(DistSq);
			if (FVector::DotProduct(Dir, ToDir) < 0.25 && DistSq > FMath::Square(170.0))
			{
				continue;
			}
			BestPileDistSq = DistSq;
			BestPile = Pile;
		}
		if (BestPile)
		{
			Info.bValid = true;
			Info.Kind = EExoInteractKind::Pickup;
			Info.KeyLabel = TEXT("F");
			Info.Action = EXOLOC("Подобрать", "Pick up");
			Info.Target = ExoItems::DisplayName(FName(TEXT("stick")));
			Info.SubTarget = FString::Printf(TEXT("×%d"), BestPile->GetStickCount());
			Info.WorldLocation = BestPile->GetActorLocation();
			Info.Actor = BestPile;
			Info.TargetId = BestPile->GetTreeId();
			return Info;
		}
	}

	// ---------------------------------------------------------------- 1c) felled Black Alder log: [F] harvest one log
	if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(PC))
	{
		FExoTreeInfo TreeInfo;
		uint64 HarvestTreeId = 0;
		if (Trees->FindHarvestTarget(ViewLoc, Dir, 330.0f, TreeInfo, HarvestTreeId) && HarvestTreeId != 0)
		{
			Info.bValid = true;
			Info.Kind = EExoInteractKind::HarvestLog;
			Info.KeyLabel = TEXT("F");
			Info.Action = EXOLOC("Добыть брёвна", "Get logs");
			Info.Target = ExoLoc::Tr(TEXT("Ольха чёрная"), TEXT("Black Alder"));
			Info.SubTarget = FString::Printf(TEXT("%s %u/%u"), *EXOLOC("брёвна", "logs"), static_cast<uint32>(TreeInfo.LogsRemaining), static_cast<uint32>(TreeInfo.LogsTotal));
			Info.WorldLocation = TreeInfo.RestLoc;
			Info.TargetId = HarvestTreeId;
			return Info;
		}
	}

	// ---------------------------------------------------------------- 2) drink: water under the crosshair within 280 cm or standing in water
	if (UExoWaterSubsystem* Water = UExoWaterSubsystem::Get(PC))
	{
		if (Water->IsWorldInitialized())
		{
			bool bCanDrink = false;
			FVector DrinkLoc = Pawn->GetActorLocation();
			float OutDist = 0.0f;
			FVector OutHit = FVector::ZeroVector;
			float OutSurfaceZ = 0.0f;
			if (Water->RaycastWater(ViewLoc, Dir, GDrinkReachCm, OutDist, OutHit, OutSurfaceZ))
			{
				bCanDrink = true;
				DrinkLoc = OutHit;
			}
			if (!bCanDrink)
			{
				const AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(Pawn);
				const FVector Feet = Pawn->GetActorLocation() - FVector(0.0, 0.0, GFeetOffsetCm);
				if ((Char && Char->IsInWater())
					|| Water->QueryWaterAt(Feet).bInWater
					|| Water->QueryWaterAt(Pawn->GetActorLocation()).bInWater)
				{
					bCanDrink = true;
					DrinkLoc = Pawn->GetActorLocation();
				}
			}
			if (bCanDrink)
			{
				Info.bValid = true;
				Info.Kind = EExoInteractKind::Drink;
				Info.KeyLabel = TEXT("F");
				Info.Action = EXOLOC("Выпить", "Drink");
				Info.Target = EXOLOC("Вода", "Water");
				Info.WorldLocation = DrinkLoc;
				return Info;
			}
		}
	}

	// ---------------------------------------------------------------- 3) upgrade a placed block (stage < 2) within 320 cm
	if (UExoBuildingSubsystem* Building = UExoBuildingSubsystem::Get(PC))
	{
		FVector HitCm = FVector::ZeroVector;
		AExoBuildBlockActor* Block = Building->FindBlockInReach(ViewLoc, Dir, GUpgradeReachCm, &HitCm, true);
		if (Block)
		{
			Info.bValid = true;
			Info.Kind = EExoInteractKind::UpgradeBlock;
			Info.KeyLabel = TEXT("F");
			Info.Action = EXOLOC("Построить", "Build");
			Info.Target = ExoBuilding::DisplayName(Block->BlockId);
			Info.SubTarget = (Block->Stage <= 0) ? EXOLOC("Каркас", "Frame") : EXOLOC("Почти готово", "Almost done");
			Info.WorldLocation = Block->GetBlockCenter();
			Info.Actor = Block;
			return Info;
		}
	}

	return Info;
}

bool ExoInteraction::Execute(AExoPlayerController* PC)
{
	if (!PC)
	{
		return false;
	}
	const FExoInteractionInfo Info = Compute(PC);
	if (!Info.bValid)
	{
		return false;
	}

	switch (Info.Kind)
	{
	case EExoInteractKind::Pickup:
	{
		// Stick pile left by a fully harvested Black Alder (Agent ALDER).
		if (AExoStickPileActor* Pile = Cast<AExoStickPileActor>(Info.Actor.Get()))
		{
			if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(PC))
			{
				Trees->RequestPickupStickPile(PC, Pile->GetTreeId());
				return true;
			}
			return false;
		}
		AExoItemPickupActor* Pickup = Cast<AExoItemPickupActor>(Info.Actor.Get());
		UExoInventoryComponent* Inventory = PC->GetInventory();
		if (!Pickup || Pickup->bClaimed || !Inventory)
		{
			return false;
		}
		Inventory->RequestPickup(Pickup);
		return true;
	}
	case EExoInteractKind::HarvestLog:
	{
		if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(PC))
		{
			Trees->RequestHarvestLog(PC, Info.TargetId);
			return true;
		}
		return false;
	}
	case EExoInteractKind::Drink:
	{
		UExoProfileComponent* Profile = PC->GetProfile();
		if (!Profile)
		{
			return false;
		}
		if (PC->HasAuthority())
		{
			return Profile->Server_Drink();
		}
		Profile->Server_RequestDrink();
		return true;
	}
	case EExoInteractKind::UpgradeBlock:
	{
		AExoBuildBlockActor* Block = Cast<AExoBuildBlockActor>(Info.Actor.Get());
		UExoBuildComponent* BuildSystem = PC->GetBuildSystem();
		if (!Block || !BuildSystem)
		{
			return false;
		}
		BuildSystem->RequestUpgradeBlock(Block);
		return true;
	}
	default:
		return false;
	}
}
