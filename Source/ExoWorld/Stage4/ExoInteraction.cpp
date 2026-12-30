// ExoWorld Stage 4/5 — interaction prompt query + F-key execution (Agent CORE / Stage 5 CRAFTING).
// Stage 5.2: placed construction blocks (UExoConstructionSubsystem) replace the legacy ExoBuildBlockActor flow:
//   - completed functional block within 330 cm -> UseBlock [F] "Управление" (opens the structure control panel;
//     with tool_mallet in hand the subtitle also shows "· ПКМ разобрать" / "· RMB dismantle")
//   - incomplete block (Progress < 100) within 330 cm while tool_mallet IS THE ITEM IN HAND (selected hotbar stack)
//     -> UpgradeBlock hint [ЛКМ] "Построить" with "ПКМ разобрать" in the subtitle; owning a mallet elsewhere is not enough
//   - complete non-functional block with tool_mallet in hand -> UpgradeBlock hint [ПКМ] "Разобрать" / "Dismantle"
#include "Stage4/ExoInteraction.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemPickupActor.h"
#include "Stage4/ExoItemRegistry.h"
#include "Stage4/ExoPickupRules.h"
#include "Stage4/ExoProfileComponent.h"
#include "Character/ExoPlayerCharacter.h"
#include "Character/ExoPlayerController.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoConstructionSubsystem.h"
// Stage 5.1 loose rocks (Agent ROCKS owns Rocks/ExoLooseRockSubsystem.h; guard so this file still builds if it is missing).
#if __has_include("Rocks/ExoLooseRockSubsystem.h")
#include "Rocks/ExoLooseRockSubsystem.h"
#define EXO_HAS_LOOSE_ROCKS 1
#endif
#include "Trees/ExoStickPileActor.h"
#include "Trees/ExoTreeSubsystem.h"
#include "UI/ExoLocalization.h"
#include "UI/ExoUISubsystem.h"
#include "Water/ExoWaterSimulation.h"

#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "InputCoreTypes.h"

#include <type_traits>

namespace
{
	constexpr float GPickupReachCm = 320.0f;
	constexpr float GPickupConeDegrees = 8.0f;
	constexpr float GDrinkReachCm = 280.0f;
	constexpr float GBlockReachCm = 330.0f;
	constexpr float GEyeFallbackHeightCm = 68.0f;
	constexpr float GFeetOffsetCm = 80.0f;

	/** Resolved placed block under the crosshair (Stage 5 construction lattice). */
	struct FTargetBlock
	{
		bool bValid = false;
		int32 StructureId = 0;
		int32 BlockIndex = -1;
		bool bFunctional = false;
		EExoBlockFamily Family = EExoBlockFamily::Block;
		uint8 Progress = 0;
		FString Name;
		FVector CenterCm = FVector::ZeroVector;
	};

	// Stage 5.2: UI-BASE adds OpenBasePanel / IsBasePanelOpen to UExoUISubsystem in parallel. The detection idiom keeps
	// this file compiling before they land and routes the BasePanel block prompt to the base panel as soon as they exist.
	template <typename T, typename = void>
	struct THasOpenBasePanel : std::false_type {};
	template <typename T>
	struct THasOpenBasePanel<T, std::void_t<decltype(std::declval<T&>().OpenBasePanel(0, 0))>> : std::true_type {};

	template <typename T, typename = void>
	struct THasIsBasePanelOpen : std::false_type {};
	template <typename T>
	struct THasIsBasePanelOpen<T, std::void_t<decltype(std::declval<T&>().IsBasePanelOpen())>> : std::true_type {};

	bool IsAnyControlPanelOpen(const UExoUISubsystem* UI)
	{
		if (!UI)
		{
			return false;
		}
		if (UI->IsControlPanelOpen())
		{
			return true;
		}
		if constexpr (THasIsBasePanelOpen<UExoUISubsystem>::value)
		{
			if (UI->IsBasePanelOpen())
			{
				return true;
			}
		}
		return false;
	}

	FTargetBlock TraceTargetBlock(AExoPlayerController* PC, const FVector& ViewLoc, const FVector& Dir)
	{
		FTargetBlock Out;
		UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(PC);
		if (!Con)
		{
			return Out;
		}
		int32 StructureId = 0;
		int32 BlockIndex = INDEX_NONE;
		FVector HitCm = FVector::ZeroVector;
		if (!Con->TraceBlock(ViewLoc, Dir, GBlockReachCm, StructureId, BlockIndex, HitCm))
		{
			return Out;
		}
		const FExoBlockInstance* Block = nullptr;
		const FExoBlockDef* Def = nullptr;
		if (!Con->GetBlock(StructureId, BlockIndex, Block, Def) || !Block || !Def)
		{
			return Out;
		}
		Out.bValid = true;
		Out.StructureId = StructureId;
		Out.BlockIndex = BlockIndex;
		Out.bFunctional = Def->bFunctional;
		Out.Family = Def->Family;
		Out.Progress = Block->Progress;
		Out.Name = ExoBlocks::DisplayName(Def->Id);
		Out.CenterCm = HitCm;
		if (const TSharedPtr<FExoStructure> S = Con->FindStructure(StructureId))
		{
			const FIntVector Size = ExoBlocks::SizeCellsFor(*Def, S->GridKind);
			const FVector LocalMinCm = S->CellToLocalCm(Block->Cell);
			const FVector LocalMaxCm = S->CellToLocalCm(Block->Cell + Size);
			Out.CenterCm = S->OriginCm + S->Rotation.RotateVector((LocalMinCm + LocalMaxCm) * 0.5);
		}
		return Out;
	}
}

FExoInteractionInfo ExoInteraction::Compute(AExoPlayerController* PC)
{
	FExoInteractionInfo Info;
	if (!PC)
	{
		return Info;
	}
	if (PC->IsSeated())
	{
		// Stage 5.4: while seated in a pilot seat the world prompts are suppressed (the pilot panel is the UI).
		return Info;
	}
	APawn* Pawn = PC->GetPawn();
	UWorld* World = PC->GetWorld();
	if (!Pawn || !World)
	{
		return Info;
	}
	// Stage 5.6: Shift held at this frame switches the pickup / trunk / stick-pile prompt to the take-all variant.
	const bool bAllPickup = ExoPickups::IsPickupAllModifierHeld(PC->IsInputKeyDown(EKeys::LeftShift), PC->IsInputKeyDown(EKeys::RightShift));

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

	// ---------------------------------------------------------------- 0) placed construction block under the crosshair
	const FTargetBlock TargetBlock = TraceTargetBlock(PC, ViewLoc, Dir);
	const UExoInventoryComponent* Inventory = PC->GetInventory();
	const FExoItemStack SelectedStack = Inventory ? Inventory->GetSelectedHotbarStack() : FExoItemStack();
	// Stage 5.2: blocks are built only with the mallet actually in hand (selected hotbar stack == tool_mallet);
	// merely owning a mallet in the inventory no longer shows the [ЛКМ] Построить hint while another tool / hands are in hand.
	const bool bMalletInHand = !SelectedStack.IsEmpty() && SelectedStack.ItemId == FName(TEXT("tool_mallet"));

	// ---------------------------------------------------------------- 0b) Stage 6.0: doors / garage doors -> [F] Открыть / Закрыть
	// Server open state = Block.bEnabled (false = open), toggled through the existing ToggleBlock request (persisted).
	if (TargetBlock.bValid && TargetBlock.Progress >= 100
		&& (TargetBlock.Family == EExoBlockFamily::Door || TargetBlock.Family == EExoBlockFamily::GarageDoor))
	{
		Info.bValid = true;
		Info.KeyLabel = TEXT("F");
		Info.Kind = EExoInteractKind::UseBlock;
		Info.Action = EXOLOC("Открыть / Закрыть", "Open / Close");
		Info.Target = TargetBlock.Name;
		if (bMalletInHand)
		{
			Info.SubTarget = EXOLOC("ПКМ разобрать", "RMB dismantle");
		}
		Info.WorldLocation = TargetBlock.CenterCm;
		Info.StructureId = TargetBlock.StructureId;
		Info.BlockIndex = TargetBlock.BlockIndex;
		Info.Progress01 = 1.0f;
		return Info;
	}

	// ---------------------------------------------------------------- 1) UseBlock / SitSeat: completed functional block
	// Stage 5.2: the BasePanel block (Def.Family == BasePanel) opens the base control panel (overview / crafting / access / respawn).
	// Stage 5.4: the PilotSeat block (Def.Family == PilotSeat) -> [F] Сесть (sit down, opens the pilot panel).
	if (TargetBlock.bValid && TargetBlock.bFunctional && TargetBlock.Progress >= 100)
	{
		Info.bValid = true;
		Info.KeyLabel = TEXT("F");
		if (TargetBlock.Family == EExoBlockFamily::PilotSeat)
		{
			Info.Kind = EExoInteractKind::SitSeat;
			Info.Action = EXOLOC("Сесть", "Sit");
			Info.Target = TargetBlock.Name;
			Info.SubTarget = EXOLOC("Панель пилота", "Pilot panel");
			Info.WorldLocation = TargetBlock.CenterCm;
			Info.StructureId = TargetBlock.StructureId;
			Info.BlockIndex = TargetBlock.BlockIndex;
			Info.Progress01 = 1.0f;
			return Info;
		}
		Info.Kind = EExoInteractKind::UseBlock;
		if (TargetBlock.Family == EExoBlockFamily::BasePanel)
		{
			Info.Action = EXOLOC("Управление", "Control");
			Info.Target = TargetBlock.Name;
			Info.SubTarget = EXOLOC("Сводка базы, крафт, доступ", "Base overview, crafting, access");
		}
		else
		{
			Info.Action = EXOLOC("Управление", "Controls");
			Info.Target = TargetBlock.Name;
		}
		// Stage 5.2: completed functional blocks keep [F] as the shown prompt; with the mallet in hand RMB still
		// dismantles them, so append the dismantle hint to the subtitle.
		if (bMalletInHand)
		{
			const FString DismantleHint = EXOLOC("ПКМ разобрать", "RMB dismantle");
			Info.SubTarget = Info.SubTarget.IsEmpty() ? DismantleHint : FString::Printf(TEXT("%s · %s"), *Info.SubTarget, *DismantleHint);
		}
		Info.WorldLocation = TargetBlock.CenterCm;
		Info.StructureId = TargetBlock.StructureId;
		Info.BlockIndex = TargetBlock.BlockIndex;
		Info.Progress01 = 1.0f;
		return Info;
	}

	// ---------------------------------------------------------------- 1b) PickRock: small loose stone aimed at (Stage 5.1, Agent ROCKS)
	// Priority: UseBlock -> PickRock -> item pickups / stick pile / harvest log -> drink -> mallet hint.
	// A placed block aimed at with the mallet in hand is the exception: the build/dismantle hint wins over a rock in front of it.
	const bool bMalletHintBlock = TargetBlock.bValid && bMalletInHand;
#if defined(EXO_HAS_LOOSE_ROCKS)
	if (!bMalletHintBlock)
	{
		if (UExoLooseRockSubsystem* Rocks = UExoLooseRockSubsystem::Get(PC))
		{
			FExoInteractionInfo RockInfo;
			if (Rocks->FindRockTarget(PC, RockInfo))
			{
				// Trust the subsystem payload but make sure the contract fields are always filled.
				RockInfo.bValid = true;
				RockInfo.Kind = EExoInteractKind::PickRock;
				if (RockInfo.KeyLabel.IsEmpty())
				{
					RockInfo.KeyLabel = TEXT("F");
				}
				if (RockInfo.Action.IsEmpty())
				{
					RockInfo.Action = EXOLOC("Подобрать", "Pick up");
				}
				if (RockInfo.Target.IsEmpty())
				{
					RockInfo.Target = EXOLOC("Камень", "Stone");
				}
				return RockInfo;
			}
		}
	}
#endif

	// ---------------------------------------------------------------- 2) item pickup: nearest within 320 cm & ~8° cone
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
			// Stage 5.6: [F] takes ONE item from the stack; [Shift+F] takes the whole stack.
			Info.bValid = true;
			Info.Kind = EExoInteractKind::Pickup;
			Info.KeyLabel = bAllPickup ? TEXT("Shift+F") : TEXT("F");
			Info.Action = bAllPickup ? EXOLOC("Забрать всё", "Take all") : EXOLOC("Подобрать", "Pick up");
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

	// ---------------------------------------------------------------- 2b) stick pile left by a fully harvested Black Alder (F pickup)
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
			// Stage 5.6: [F] Подобрать палку ×N (one stick); [Shift+F] Забрать все ×N (whole pile).
			Info.bValid = true;
			Info.Kind = EExoInteractKind::Pickup;
			Info.KeyLabel = bAllPickup ? TEXT("Shift+F") : TEXT("F");
			Info.Action = bAllPickup ? EXOLOC("Забрать все", "Take all") : EXOLOC("Подобрать", "Pick up");
			Info.Target = ExoItems::DisplayName(FName(TEXT("stick")));
			Info.SubTarget = FString::Printf(TEXT("×%d"), BestPile->GetStickCount());
			Info.WorldLocation = BestPile->GetActorLocation();
			Info.Actor = BestPile;
			Info.TargetId = BestPile->GetTreeId();
			return Info;
		}
	}

	// ---------------------------------------------------------------- 2c) felled Black Alder trunk: [F] one log / [Shift+F] ALL remaining logs
	if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(PC))
	{
		FExoTreeInfo TreeInfo;
		uint64 HarvestTreeId = 0;
		if (Trees->FindHarvestTarget(ViewLoc, Dir, 330.0f, TreeInfo, HarvestTreeId) && HarvestTreeId != 0)
		{
			Info.bValid = true;
			Info.Kind = EExoInteractKind::HarvestLog;
			Info.KeyLabel = bAllPickup ? TEXT("Shift+F") : TEXT("F");
			Info.Action = bAllPickup ? EXOLOC("Забрать всё", "Take all") : EXOLOC("Забрать бревно", "Take log");
			Info.Target = ExoLoc::Tr(TEXT("Ольха чёрная"), TEXT("Black Alder"));
			Info.SubTarget = FString::Printf(TEXT("%s %u/%u"), *EXOLOC("брёвна", "logs"), static_cast<uint32>(TreeInfo.LogsRemaining), static_cast<uint32>(TreeInfo.LogsTotal));
			Info.WorldLocation = TreeInfo.RestLoc;
			Info.TargetId = HarvestTreeId;
			return Info;
		}
	}

	// ---------------------------------------------------------------- 3) drink: water under the crosshair within 280 cm or standing in water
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

	// ---------------------------------------------------------------- 4) mallet in hand (within 330 cm)
	//  - incomplete block (Progress < 100): [ЛКМ] Построить (LMB mallet hits, hold = continuous) with "ПКМ разобрать" in the subtitle;
	//  - complete non-functional block: [ПКМ] Разобрать (RMB dismantle; complete functional blocks were already returned as
	//    UseBlock [F] above, with the dismantle hint appended there).
	// The actions themselves are handled by AExoPlayerCharacter MALLET mode (TryMalletHit / TryMalletDismantle); F ignores
	// UpgradeBlock, so Execute() returns false for it. With any other tool or bare hands in hand no hint is shown.
	if (TargetBlock.bValid && bMalletInHand)
	{
		Info.bValid = true;
		Info.Kind = EExoInteractKind::UpgradeBlock;
		Info.Target = TargetBlock.Name;
		Info.WorldLocation = TargetBlock.CenterCm;
		Info.Actor = nullptr;
		Info.StructureId = TargetBlock.StructureId;
		Info.BlockIndex = TargetBlock.BlockIndex;
		if (TargetBlock.Progress < 100)
		{
			Info.KeyLabel = EXOLOC("ЛКМ", "LMB");
			Info.Action = EXOLOC("Построить", "Build");
			Info.SubTarget = FString::Printf(TEXT("%s · %d%% · %s"), *EXOLOC("Киянка", "Mallet"), static_cast<int32>(TargetBlock.Progress), *EXOLOC("ПКМ разобрать", "RMB dismantle"));
			// Stage 5.1: build progress 0..1 for the HUD progress bar ("Постройка N%").
			Info.Progress01 = FMath::Clamp(static_cast<float>(TargetBlock.Progress) / 100.0f, 0.0f, 1.0f);
		}
		else
		{
			Info.KeyLabel = EXOLOC("ПКМ", "RMB");
			Info.Action = EXOLOC("Разобрать", "Dismantle");
			Info.SubTarget = EXOLOC("Киянка", "Mallet");
			// 1.0 -> the HUD block progress bar (only drawn for < 0.999) stays hidden for complete blocks.
			Info.Progress01 = 1.0f;
		}
		return Info;
	}

	return Info;
}

bool ExoInteraction::Execute(AExoPlayerController* PC)
{
	if (!PC)
	{
		return false;
	}
	// Stage 5.6: read Shift at the moment of the F press (LeftShift or RightShift held -> take all).
	const bool bAll = ExoPickups::IsPickupAllModifierHeld(PC->IsInputKeyDown(EKeys::LeftShift), PC->IsInputKeyDown(EKeys::RightShift));
	return Execute(PC, bAll);
}

bool ExoInteraction::Execute(AExoPlayerController* PC, bool bAll)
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
	case EExoInteractKind::UseBlock:
	{
		UExoUISubsystem* UI = UExoUISubsystem::Get(PC);
		if (!UI || Info.StructureId <= 0 || Info.BlockIndex < 0)
		{
			return false;
		}
		// Stage 5.2: BasePanel blocks open the base control panel; all other functional blocks keep the machine control panel.
		const FExoBlockInstance* TargetBlock = nullptr;
		const FExoBlockDef* TargetDef = nullptr;
		UExoConstructionSubsystem* Con = UExoConstructionSubsystem::Get(PC);
		// Stage 6.0: doors / garage doors toggle through ToggleBlock (Block.bEnabled false = open) instead of opening a panel.
		if (Con && Con->GetBlock(Info.StructureId, Info.BlockIndex, TargetBlock, TargetDef) && TargetDef
			&& (TargetDef->Family == EExoBlockFamily::Door || TargetDef->Family == EExoBlockFamily::GarageDoor))
		{
			if (IsAnyControlPanelOpen(UI))
			{
				return false;
			}
			FExoConRequest Req;
			Req.Type = static_cast<uint8>(EExoConRequestType::ToggleBlock);
			Req.A = Info.StructureId;
			Req.B = Info.BlockIndex;
			Con->SendRequest(PC, Req);
			return true;
		}
		const bool bBasePanel = Con && Con->GetBlock(Info.StructureId, Info.BlockIndex, TargetBlock, TargetDef) && TargetDef && TargetDef->Family == EExoBlockFamily::BasePanel;
		if (bBasePanel)
		{
			if (IsAnyControlPanelOpen(UI))
			{
				return false;
			}
			if constexpr (THasOpenBasePanel<UExoUISubsystem>::value)
			{
				UI->OpenBasePanel(Info.StructureId, Info.BlockIndex);
				return true;
			}
			return false;
		}
		if (IsAnyControlPanelOpen(UI))
		{
			return false;
		}
		UI->OpenControlPanel(Info.StructureId, Info.BlockIndex);
		return true;
	}
	case EExoInteractKind::SitSeat:
	{
		// Stage 5.4: sit down in the pilot seat (server validates seat / access / reach / occupancy and opens the pilot panel).
		if (PC->IsSeated() || Info.StructureId <= 0 || Info.BlockIndex < 0)
		{
			return false;
		}
		PC->RequestSitSeat(Info.StructureId, Info.BlockIndex, true);
		return true;
	}
	case EExoInteractKind::PickRock:
	{
		// Loose stone pickup (Stage 5.1, Agent ROCKS): routed through the subsystem so host authority / RPC + save work.
#if defined(EXO_HAS_LOOSE_ROCKS)
		if (UExoLooseRockSubsystem* Rocks = UExoLooseRockSubsystem::Get(PC))
		{
			Rocks->RequestPickRock(PC, static_cast<int32>(Info.TargetId));
			return true;
		}
#endif
		return false;
	}
	case EExoInteractKind::Pickup:
	{
		// Stick pile left by a fully harvested Black Alder (Agent ALDER).
		if (AExoStickPileActor* Pile = Cast<AExoStickPileActor>(Info.Actor.Get()))
		{
			if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(PC))
			{
				// Stage 5.6: bAll (Shift+F) takes the whole pile; plain F takes one stick and keeps the pile.
				Trees->RequestPickupStickPile(PC, Pile->GetTreeId(), bAll);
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
		// Stage 5.6: bAll (Shift+F) takes the whole stack; plain F takes exactly one item.
		Inventory->RequestPickup(Pickup, bAll);
		return true;
	}
	case EExoInteractKind::HarvestLog:
	{
		// Stage 5.6: plain F takes ONE log (ServerHarvestLog); Shift+F takes ALL remaining logs + sticks
		// (ServerHarvestLogsAll); clients route through Server_RequestTreeHarvest(TreeId, bAll).
		if (UExoTreeSubsystem* Trees = UExoTreeSubsystem::Get(PC))
		{
			if (PC->HasAuthority())
			{
				if (bAll)
				{
					Trees->ServerHarvestLogsAll(PC, Info.TargetId);
				}
				else
				{
					Trees->ServerHarvestLog(PC, Info.TargetId);
				}
			}
			else
			{
				Trees->RequestHarvestLog(PC, Info.TargetId, bAll);
			}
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
		// Mallet actions are mouse-button actions handled by the character MALLET mode: LMB = TryMalletHit (build),
		// RMB = TryMalletDismantle (dismantle). F never consumes this prompt.
		return false;
	default:
		return false;
	}
}
