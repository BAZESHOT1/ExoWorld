// ExoWorld Stage 4 — server-authoritative player inventory + hotbar + crafting (Agent CORE).
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemPickupActor.h"
#include "Stage4/ExoItemRegistry.h"
#include "Character/ExoPlayerController.h"
#include "Core/ExoLog.h"
#include "World/ExoWorldManager.h"

#include "Dom/JsonObject.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerState.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Net/UnrealNetwork.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace
{
	constexpr double GInventoryAutosaveIntervalSeconds = 3.0;
	/** Slightly above the 320 cm [F] range to absorb latency / interpolation. */
	constexpr float GPickupServerRangeCm = 450.0f;
	constexpr int32 GMaxCraftBatch = 999;
	constexpr int32 GMaxPickupCount = 9999;

	/** Serializes a captured inventory snapshot into compact JSON. */
	void SerializeInventoryJson(const TArray<FExoItemStack>& InSlots, const TArray<int32>& InHotbar, int32 InSelected, FString& OutJson)
	{
		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetNumberField(TEXT("version"), 1);

		TArray<TSharedPtr<FJsonValue>> SlotValues;
		SlotValues.Reserve(UExoInventoryComponent::NumSlots);
		for (int32 I = 0; I < UExoInventoryComponent::NumSlots; ++I)
		{
			if (InSlots.IsValidIndex(I) && !InSlots[I].IsEmpty())
			{
				TSharedRef<FJsonObject> SlotObj = MakeShared<FJsonObject>();
				SlotObj->SetStringField(TEXT("id"), InSlots[I].ItemId.ToString());
				SlotObj->SetNumberField(TEXT("count"), InSlots[I].Count);
				SlotValues.Add(MakeShared<FJsonValueObject>(SlotObj));
			}
			else
			{
				SlotValues.Add(MakeShared<FJsonValueNull>());
			}
		}
		Root->SetArrayField(TEXT("slots"), SlotValues);

		TArray<TSharedPtr<FJsonValue>> HotbarValues;
		HotbarValues.Reserve(UExoInventoryComponent::NumHotbar);
		for (int32 I = 0; I < UExoInventoryComponent::NumHotbar; ++I)
		{
			const int32 SlotIndex = InHotbar.IsValidIndex(I) ? InHotbar[I] : INDEX_NONE;
			HotbarValues.Add(MakeShared<FJsonValueNumber>(static_cast<double>(SlotIndex)));
		}
		Root->SetArrayField(TEXT("hotbar"), HotbarValues);
		Root->SetNumberField(TEXT("selected"), InSelected);

		OutJson.Reset();
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&OutJson);
		FJsonSerializer::Serialize(Root, Writer);
	}

	/** Keeps only [A-Za-z0-9_-], max 64 chars (mirrors the persistence slot sanitizer). */
	FString SanitizeInvSlotFolder(const FString& InSlot)
	{
		FString Out;
		Out.Reserve(FMath::Min(InSlot.Len(), 64));
		for (const TCHAR C : InSlot)
		{
			const bool bAlpha = (C >= TEXT('a') && C <= TEXT('z')) || (C >= TEXT('A') && C <= TEXT('Z'));
			const bool bDigit = C >= TEXT('0') && C <= TEXT('9');
			if (bAlpha || bDigit || C == TEXT('_') || C == TEXT('-'))
			{
				Out.AppendChar(C);
				if (Out.Len() >= 64)
				{
					break;
				}
			}
		}
		return Out;
	}
}

UExoInventoryComponent::UExoInventoryComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = true;
	SetIsReplicatedByDefault(true);

	Slots.SetNum(NumSlots);
	Hotbar.Init(INDEX_NONE, NumHotbar);
	SelectedHotbar = 0;
}

void UExoInventoryComponent::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME_CONDITION(UExoInventoryComponent, Slots, COND_OwnerOnly);
	DOREPLIFETIME_CONDITION(UExoInventoryComponent, Hotbar, COND_OwnerOnly);
	DOREPLIFETIME_CONDITION(UExoInventoryComponent, SelectedHotbar, COND_OwnerOnly);
}

void UExoInventoryComponent::BeginPlay()
{
	Super::BeginPlay();
	if (Slots.Num() != NumSlots)
	{
		Slots.SetNum(NumSlots);
	}
	if (Hotbar.Num() != NumHotbar)
	{
		Hotbar.Init(INDEX_NONE, NumHotbar);
	}
	SelectedHotbar = FMath::Clamp(SelectedHotbar, 0, NumHotbar - 1);
}

void UExoInventoryComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (IsAuthority() && bDiskLoaded)
	{
		SaveToDisk();
	}
	Super::EndPlay(EndPlayReason);
}

void UExoInventoryComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	if (!IsAuthority())
	{
		return;
	}

	if (!bDiskLoaded)
	{
		// Load the player's saved state once the authoritative world (and its save slot) is ready.
		const AActor* Owner = GetOwner();
		AExoWorldManager* Manager = Owner && Owner->GetWorld() ? AExoWorldManager::Find(Owner->GetWorld()) : nullptr;
		if (Manager && Manager->IsWorldReady())
		{
			LoadFromDisk();
		}
		return;
	}

	if (bDirty)
	{
		const double Now = FPlatformTime::Seconds();
		if (Now - LastSaveRealTime >= GInventoryAutosaveIntervalSeconds)
		{
			SaveToDisk();
		}
	}
}

// ============================================================================ helpers

AExoPlayerController* UExoInventoryComponent::GetOwnerController() const
{
	return Cast<AExoPlayerController>(GetOwner());
}

bool UExoInventoryComponent::IsAuthority() const
{
	const AActor* Owner = GetOwner();
	return Owner ? Owner->HasAuthority() : true;
}

void UExoInventoryComponent::NotifyChanged()
{
	bDirty = true;
	OnInventoryChanged.Broadcast();
	OnHotbarChanged.Broadcast();
}

void UExoInventoryComponent::ClearHotbarRefsToSlot(int32 SlotIndex)
{
	for (int32 I = 0; I < Hotbar.Num(); ++I)
	{
		if (Hotbar[I] == SlotIndex)
		{
			Hotbar[I] = INDEX_NONE;
		}
	}
}

void UExoInventoryComponent::RemapHotbarSlot(int32 FromSlot, int32 ToSlot, bool bSwap)
{
	for (int32 I = 0; I < Hotbar.Num(); ++I)
	{
		if (bSwap)
		{
			if (Hotbar[I] == FromSlot)
			{
				Hotbar[I] = ToSlot;
			}
			else if (Hotbar[I] == ToSlot)
			{
				Hotbar[I] = FromSlot;
			}
		}
		else if (Hotbar[I] == FromSlot)
		{
			Hotbar[I] = ToSlot;
		}
	}
}

// ============================================================================ read API

FExoItemStack UExoInventoryComponent::GetSlot(int32 SlotIndex) const
{
	if (Slots.IsValidIndex(SlotIndex))
	{
		return Slots[SlotIndex];
	}
	return FExoItemStack();
}

int32 UExoInventoryComponent::GetHotbarSlot(int32 HotbarIndex) const
{
	if (!Hotbar.IsValidIndex(HotbarIndex))
	{
		return INDEX_NONE;
	}
	const int32 SlotIndex = Hotbar[HotbarIndex];
	return (SlotIndex >= 0 && SlotIndex < NumSlots) ? SlotIndex : INDEX_NONE;
}

FExoItemStack UExoInventoryComponent::GetHotbarStack(int32 HotbarIndex) const
{
	const int32 SlotIndex = GetHotbarSlot(HotbarIndex);
	return (SlotIndex != INDEX_NONE) ? GetSlot(SlotIndex) : FExoItemStack();
}

int32 UExoInventoryComponent::CountItem(FName ItemId) const
{
	if (ItemId.IsNone())
	{
		return 0;
	}
	int32 Total = 0;
	for (const FExoItemStack& Stack : Slots)
	{
		if (!Stack.IsEmpty() && Stack.ItemId == ItemId)
		{
			Total += Stack.Count;
		}
	}
	return Total;
}

float UExoInventoryComponent::GetTotalMassKg() const
{
	float Total = 0.0f;
	for (const FExoItemStack& Stack : Slots)
	{
		if (Stack.IsEmpty())
		{
			continue;
		}
		const FExoItemDef* Def = ExoItems::Find(Stack.ItemId);
		const float Mass = Def ? Def->MassKg : 0.5f;
		Total += Mass * static_cast<float>(Stack.Count);
	}
	return Total;
}

int32 UExoInventoryComponent::FindSlotWithItem(FName ItemId) const
{
	if (ItemId.IsNone())
	{
		return INDEX_NONE;
	}
	for (int32 I = 0; I < Slots.Num(); ++I)
	{
		if (!Slots[I].IsEmpty() && Slots[I].ItemId == ItemId)
		{
			return I;
		}
	}
	return INDEX_NONE;
}

int32 UExoInventoryComponent::FindFirstEmptySlot() const
{
	for (int32 I = 0; I < NumSlots; ++I)
	{
		if (!Slots.IsValidIndex(I) || Slots[I].IsEmpty())
		{
			return I;
		}
	}
	return INDEX_NONE;
}

bool UExoInventoryComponent::CanCraft(const FExoCraftRecipe& Recipe, int32 Count) const
{
	if (Count <= 0 || Recipe.Ingredients.Num() == 0 || Recipe.ResultItemId.IsNone() || !ExoItems::Find(Recipe.ResultItemId))
	{
		return false;
	}
	TMap<FName, int64> Required;
	for (const FExoCraftIngredient& Ing : Recipe.Ingredients)
	{
		if (Ing.ItemId.IsNone() || Ing.Count <= 0 || !ExoItems::Find(Ing.ItemId))
		{
			return false;
		}
		Required.FindOrAdd(Ing.ItemId) += static_cast<int64>(Ing.Count) * static_cast<int64>(Count);
	}
	for (const TPair<FName, int64>& Pair : Required)
	{
		if (static_cast<int64>(CountItem(Pair.Key)) < Pair.Value)
		{
			return false;
		}
	}
	return true;
}

// ============================================================================ internal pure stack operations

namespace
{
	int32 GrantItemToSlots(TArray<FExoItemStack>& InSlots, FName ItemId, int32 Count, int32 MaxStack)
	{
		if (ItemId.IsNone() || Count <= 0)
		{
			return FMath::Max(0, Count);
		}
		const int32 StackLimit = FMath::Max(1, MaxStack);
		int32 Remaining = Count;

		// 1) Top up existing stacks of the same item.
		for (int32 I = 0; I < InSlots.Num() && Remaining > 0; ++I)
		{
			FExoItemStack& Stack = InSlots[I];
			if (!Stack.IsEmpty() && Stack.ItemId == ItemId && Stack.Count < StackLimit)
			{
				const int32 Add = FMath::Min(StackLimit - Stack.Count, Remaining);
				Stack.Count += Add;
				Remaining -= Add;
			}
		}

		// 2) Fill empty slots.
		for (int32 I = 0; I < InSlots.Num() && Remaining > 0; ++I)
		{
			FExoItemStack& Stack = InSlots[I];
			if (Stack.IsEmpty())
			{
				const int32 Add = FMath::Min(StackLimit, Remaining);
				Stack.ItemId = ItemId;
				Stack.Count = Add;
				Remaining -= Add;
			}
		}
		return Remaining;
	}

	bool ConsumeItemFromSlots(TArray<FExoItemStack>& InSlots, FName ItemId, int32 Count)
	{
		if (Count <= 0)
		{
			return true;
		}
		if (ItemId.IsNone())
		{
			return false;
		}
		int32 Held = 0;
		for (const FExoItemStack& Stack : InSlots)
		{
			if (!Stack.IsEmpty() && Stack.ItemId == ItemId)
			{
				Held += Stack.Count;
			}
		}
		if (Held < Count)
		{
			return false;
		}
		int32 Remaining = Count;
		// Consume from the last matching stack first so items sitting in the first slots (hotbar-linked) last longer.
		for (int32 I = InSlots.Num() - 1; I >= 0 && Remaining > 0; --I)
		{
			FExoItemStack& Stack = InSlots[I];
			if (!Stack.IsEmpty() && Stack.ItemId == ItemId)
			{
				const int32 Take = FMath::Min(Stack.Count, Remaining);
				Stack.Count -= Take;
				Remaining -= Take;
				if (Stack.Count <= 0)
				{
					Stack.Clear();
				}
			}
		}
		return true;
	}
}

// ============================================================================ server mutations

int32 UExoInventoryComponent::GrantItem(FName ItemId, int32 Count)
{
	if (!IsAuthority())
	{
		return Count;
	}
	if (Count <= 0)
	{
		return 0;
	}
	const FExoItemDef* Def = ExoItems::Find(ItemId);
	if (!Def)
	{
		UE_LOG(LogExoWorld, Warning, TEXT("Inventory: GrantItem rejected unknown item '%s'."), *ItemId.ToString());
		return Count;
	}
	if (Slots.Num() != NumSlots)
	{
		Slots.SetNum(NumSlots);
	}
	const int32 Remainder = GrantItemToSlots(Slots, ItemId, Count, Def->MaxStack);
	if (Remainder < Count)
	{
		NotifyChanged();
	}
	return Remainder;
}

bool UExoInventoryComponent::ConsumeItem(FName ItemId, int32 Count)
{
	if (!IsAuthority())
	{
		return false;
	}
	if (Count <= 0)
	{
		return true;
	}
	if (Slots.Num() != NumSlots)
	{
		Slots.SetNum(NumSlots);
	}
	if (!ConsumeItemFromSlots(Slots, ItemId, Count))
	{
		return false;
	}
	NotifyChanged();
	return true;
}

void UExoInventoryComponent::MoveSlot_Server(int32 FromSlot, int32 ToSlot)
{
	if (!IsAuthority() || !Slots.IsValidIndex(FromSlot) || !Slots.IsValidIndex(ToSlot) || FromSlot == ToSlot)
	{
		return;
	}
	FExoItemStack& From = Slots[FromSlot];
	FExoItemStack& To = Slots[ToSlot];
	if (From.IsEmpty())
	{
		return;
	}

	if (To.IsEmpty())
	{
		To = From;
		From.Clear();
		RemapHotbarSlot(FromSlot, ToSlot, false);
		NotifyChanged();
		return;
	}

	if (To.ItemId == From.ItemId)
	{
		const FExoItemDef* Def = ExoItems::Find(From.ItemId);
		const int32 MaxStack = Def ? Def->MaxStack : 99;
		const int32 Move = FMath::Min(From.Count, FMath::Max(0, MaxStack - To.Count));
		if (Move <= 0)
		{
			return;
		}
		To.Count += Move;
		From.Count -= Move;
		if (From.Count <= 0)
		{
			From.Clear();
			ClearHotbarRefsToSlot(FromSlot);
		}
		NotifyChanged();
		return;
	}

	Swap(From, To);
	RemapHotbarSlot(FromSlot, ToSlot, true);
	NotifyChanged();
}

void UExoInventoryComponent::SplitSlot_Server(int32 FromSlot, int32 SplitCount)
{
	if (!IsAuthority() || !Slots.IsValidIndex(FromSlot))
	{
		return;
	}
	const FExoItemStack& From = Slots[FromSlot];
	if (From.IsEmpty() || From.Count <= 1)
	{
		return;
	}
	int32 TargetSlot = INDEX_NONE;
	for (int32 I = 0; I < Slots.Num(); ++I)
	{
		if (I != FromSlot && Slots[I].IsEmpty())
		{
			TargetSlot = I;
			break;
		}
	}
	if (TargetSlot == INDEX_NONE)
	{
		return;
	}
	int32 MoveCount;
	if (SplitCount <= 0 || SplitCount >= From.Count)
	{
		MoveCount = From.Count / 2;
	}
	else
	{
		MoveCount = SplitCount;
	}
	MoveCount = FMath::Clamp(MoveCount, 1, From.Count - 1);
	Slots[TargetSlot].ItemId = From.ItemId;
	Slots[TargetSlot].Count = MoveCount;
	Slots[FromSlot].Count -= MoveCount;
	NotifyChanged();
}

void UExoInventoryComponent::DropSlot_Server(int32 FromSlot, int32 Count)
{
	if (!IsAuthority() || !Slots.IsValidIndex(FromSlot))
	{
		return;
	}
	FExoItemStack& Stack = Slots[FromSlot];
	if (Stack.IsEmpty())
	{
		return;
	}
	const int32 Want = (Count <= 0) ? Stack.Count : FMath::Min(Count, Stack.Count);
	if (Want <= 0)
	{
		return;
	}

	UWorld* World = GetWorld();
	AExoPlayerController* PC = GetOwnerController();
	APawn* Pawn = PC ? PC->GetPawn() : nullptr;
	if (World && !Pawn)
	{
		// In a live world without a pawn there is nobody to drop the item at: keep it in the slot.
		return;
	}

	FVector Forward = FVector::ForwardVector;
	FVector Origin = FVector::ZeroVector;
	if (Pawn)
	{
		Forward = Pawn->GetActorForwardVector();
		Forward.Z = 0.0;
		if (!Forward.Normalize())
		{
			Forward = FVector::ForwardVector;
		}
		Origin = Pawn->GetActorLocation() + Forward * 80.0 + FVector(0.0, 0.0, -40.0);
	}

	const FName ItemId = Stack.ItemId;
	Stack.Count -= Want;
	if (Stack.Count <= 0)
	{
		Stack.Clear();
		ClearHotbarRefsToSlot(FromSlot);
	}

	if (World && Pawn)
	{
		SpawnPickupServer(ItemId, Want, Origin, Forward);
	}
	NotifyChanged();
}

bool UExoInventoryComponent::Craft_Server(FName RecipeId, int32 Count)
{
	if (!IsAuthority() || Count <= 0 || Count > GMaxCraftBatch)
	{
		return false;
	}
	const FExoCraftRecipe* Recipe = ExoItems::FindRecipe(RecipeId);
	if (!Recipe)
	{
		return false;
	}
	if (!CanCraft(*Recipe, Count))
	{
		return false;
	}
	const FExoItemDef* ResultDef = ExoItems::Find(Recipe->ResultItemId);
	if (!ResultDef)
	{
		return false;
	}

	// Aggregate totals so duplicate ingredient entries stay atomic.
	TMap<FName, int64> Totals;
	for (const FExoCraftIngredient& Ing : Recipe->Ingredients)
	{
		Totals.FindOrAdd(Ing.ItemId) += static_cast<int64>(Ing.Count) * static_cast<int64>(Count);
	}
	if (Slots.Num() != NumSlots)
	{
		Slots.SetNum(NumSlots);
	}
	for (const TPair<FName, int64>& Pair : Totals)
	{
		const int64 Needed = Pair.Value;
		if (Needed > MAX_int32 || !ConsumeItemFromSlots(Slots, Pair.Key, static_cast<int32>(Needed)))
		{
			UE_LOG(LogExoWorld, Warning, TEXT("Inventory: craft '%s' failed mid-consumption (state may be partial)."), *RecipeId.ToString());
			NotifyChanged();
			return false;
		}
	}

	const int64 TotalResult = static_cast<int64>(Recipe->ResultCount) * static_cast<int64>(Count);
	const int32 Remainder = GrantItemToSlots(Slots, Recipe->ResultItemId, static_cast<int32>(FMath::Min<int64>(TotalResult, MAX_int32)), ResultDef->MaxStack);
	if (Remainder > 0)
	{
		DropOverflowAtFeet(Recipe->ResultItemId, Remainder);
	}
	NotifyChanged();
	UE_LOG(LogExoWorld, Verbose, TEXT("Inventory: crafted %d x %s (recipe %s)."), Count, *Recipe->ResultItemId.ToString(), *RecipeId.ToString());
	return true;
}

void UExoInventoryComponent::AssignHotbar_Server(int32 HotbarIndex, int32 SlotIndex)
{
	if (!IsAuthority() || !Hotbar.IsValidIndex(HotbarIndex))
	{
		return;
	}
	if (SlotIndex != INDEX_NONE && !Slots.IsValidIndex(SlotIndex))
	{
		return;
	}
	if (SlotIndex == INDEX_NONE)
	{
		if (Hotbar[HotbarIndex] != INDEX_NONE)
		{
			Hotbar[HotbarIndex] = INDEX_NONE;
			NotifyChanged();
		}
		return;
	}
	if (Hotbar[HotbarIndex] == SlotIndex)
	{
		return;
	}
	// If the slot is already bound to another cell, swap the two cells.
	for (int32 I = 0; I < Hotbar.Num(); ++I)
	{
		if (I != HotbarIndex && Hotbar[I] == SlotIndex)
		{
			Hotbar[I] = Hotbar[HotbarIndex];
			break;
		}
	}
	Hotbar[HotbarIndex] = SlotIndex;
	NotifyChanged();
}

void UExoInventoryComponent::SwapHotbar_Server(int32 A, int32 B)
{
	if (!IsAuthority() || !Hotbar.IsValidIndex(A) || !Hotbar.IsValidIndex(B) || A == B)
	{
		return;
	}
	Swap(Hotbar[A], Hotbar[B]);
	NotifyChanged();
}

void UExoInventoryComponent::SelectHotbar_Server(int32 HotbarIndex)
{
	if (!IsAuthority() || HotbarIndex < 0 || HotbarIndex >= NumHotbar)
	{
		return;
	}
	if (SelectedHotbar == HotbarIndex)
	{
		return;
	}
	SelectedHotbar = HotbarIndex;
	NotifyChanged();
}

bool UExoInventoryComponent::Pickup_Server(AExoItemPickupActor* Pickup)
{
	if (!IsAuthority() || !IsValid(Pickup) || Pickup->bClaimed || Pickup->Count <= 0 || Pickup->ItemId.IsNone())
	{
		return false;
	}
	if (!ExoItems::Find(Pickup->ItemId))
	{
		return false;
	}
	AExoPlayerController* PC = GetOwnerController();
	UWorld* World = GetWorld();
	if (!PC || !World || Pickup->GetWorld() != World)
	{
		return false;
	}
	const APawn* Pawn = PC->GetPawn();
	if (!Pawn)
	{
		return false;
	}
	if (FVector::Dist(Pawn->GetActorLocation(), Pickup->GetActorLocation()) > GPickupServerRangeCm)
	{
		return false;
	}

	const int32 Count = FMath::Min(Pickup->Count, GMaxPickupCount);
	const int32 Remainder = GrantItem(Pickup->ItemId, Count);
	if (Remainder >= Count)
	{
		return false; // inventory full: leave the pickup untouched
	}
	if (Remainder <= 0)
	{
		Pickup->ClaimServer();
	}
	else
	{
		Pickup->SetCountServer(Pickup->Count - (Count - Remainder));
	}
	return true;
}

// ============================================================================ RPCs + request wrappers

void UExoInventoryComponent::Server_MoveSlot_Implementation(int32 FromSlot, int32 ToSlot)
{
	MoveSlot_Server(FromSlot, ToSlot);
}

void UExoInventoryComponent::Server_SplitSlot_Implementation(int32 FromSlot, int32 Count)
{
	SplitSlot_Server(FromSlot, Count);
}

void UExoInventoryComponent::Server_DropSlot_Implementation(int32 FromSlot, int32 Count)
{
	DropSlot_Server(FromSlot, Count);
}

void UExoInventoryComponent::Server_Craft_Implementation(FName RecipeId, int32 Count)
{
	Craft_Server(RecipeId, Count);
}

void UExoInventoryComponent::Server_AssignHotbar_Implementation(int32 HotbarIndex, int32 SlotIndex)
{
	AssignHotbar_Server(HotbarIndex, SlotIndex);
}

void UExoInventoryComponent::Server_SwapHotbar_Implementation(int32 A, int32 B)
{
	SwapHotbar_Server(A, B);
}

void UExoInventoryComponent::Server_SelectHotbar_Implementation(int32 HotbarIndex)
{
	SelectHotbar_Server(HotbarIndex);
}

void UExoInventoryComponent::Server_Pickup_Implementation(AActor* PickupActor)
{
	if (AExoItemPickupActor* Pickup = Cast<AExoItemPickupActor>(PickupActor))
	{
		Pickup_Server(Pickup);
	}
}

void UExoInventoryComponent::RequestMoveSlot(int32 FromSlot, int32 ToSlot)
{
	if (IsAuthority())
	{
		MoveSlot_Server(FromSlot, ToSlot);
	}
	else
	{
		Server_MoveSlot(FromSlot, ToSlot);
	}
}

void UExoInventoryComponent::RequestSplitSlot(int32 FromSlot, int32 SplitCount)
{
	if (IsAuthority())
	{
		SplitSlot_Server(FromSlot, SplitCount);
	}
	else
	{
		Server_SplitSlot(FromSlot, SplitCount);
	}
}

void UExoInventoryComponent::RequestDropSlot(int32 FromSlot, int32 Count)
{
	if (IsAuthority())
	{
		DropSlot_Server(FromSlot, Count);
	}
	else
	{
		Server_DropSlot(FromSlot, Count);
	}
}

void UExoInventoryComponent::RequestCraft(FName RecipeId, int32 Count)
{
	if (IsAuthority())
	{
		Craft_Server(RecipeId, Count);
	}
	else
	{
		Server_Craft(RecipeId, Count);
	}
}

void UExoInventoryComponent::RequestAssignHotbar(int32 HotbarIndex, int32 SlotIndex)
{
	if (IsAuthority())
	{
		AssignHotbar_Server(HotbarIndex, SlotIndex);
	}
	else
	{
		Server_AssignHotbar(HotbarIndex, SlotIndex);
	}
}

void UExoInventoryComponent::RequestSwapHotbar(int32 A, int32 B)
{
	if (IsAuthority())
	{
		SwapHotbar_Server(A, B);
	}
	else
	{
		Server_SwapHotbar(A, B);
	}
}

void UExoInventoryComponent::RequestSelectHotbar(int32 HotbarIndex)
{
	if (IsAuthority())
	{
		SelectHotbar_Server(HotbarIndex);
	}
	else
	{
		Server_SelectHotbar(HotbarIndex);
	}
}

void UExoInventoryComponent::PreviewSelectHotbar(int32 HotbarIndex)
{
	if (HotbarIndex < 0 || HotbarIndex >= NumHotbar)
	{
		return;
	}
	if (IsAuthority())
	{
		SelectHotbar_Server(HotbarIndex);
		return;
	}
	if (SelectedHotbar != HotbarIndex)
	{
		SelectedHotbar = HotbarIndex;
		OnHotbarChanged.Broadcast();
	}
	Server_SelectHotbar(HotbarIndex);
}

void UExoInventoryComponent::RequestPickup(AExoItemPickupActor* Pickup)
{
	if (!Pickup)
	{
		return;
	}
	if (IsAuthority())
	{
		Pickup_Server(Pickup);
	}
	else
	{
		Server_Pickup(Pickup);
	}
}

// ============================================================================ OnRep

void UExoInventoryComponent::OnRep_Slots()
{
	OnInventoryChanged.Broadcast();
	OnHotbarChanged.Broadcast();
}

void UExoInventoryComponent::OnRep_Hotbar()
{
	OnHotbarChanged.Broadcast();
}

void UExoInventoryComponent::OnRep_Selected()
{
	OnHotbarChanged.Broadcast();
}

// ============================================================================ pickup / starting kit helpers

AExoItemPickupActor* UExoInventoryComponent::SpawnPickupServer(FName ItemId, int32 Count, const FVector& Origin, const FVector& Forward) const
{
	if (!IsAuthority() || ItemId.IsNone() || Count <= 0 || !ExoItems::Find(ItemId))
	{
		return nullptr;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}
	const FVector Velocity = Forward.GetSafeNormal2D() * 240.0 + FVector(0.0, 0.0, 200.0);
	AExoItemPickupActor* Pickup = World->SpawnActor<AExoItemPickupActor>(AExoItemPickupActor::StaticClass(), FTransform(FRotator::ZeroRotator, Origin));
	if (Pickup)
	{
		Pickup->InitPickupServer(ItemId, Count, Velocity);
	}
	return Pickup;
}

void UExoInventoryComponent::DropOverflowAtFeet(FName ItemId, int32 Count)
{
	if (!IsAuthority() || ItemId.IsNone() || Count <= 0)
	{
		return;
	}
	AExoPlayerController* PC = GetOwnerController();
	APawn* Pawn = PC ? PC->GetPawn() : nullptr;
	if (!GetWorld() || !Pawn)
	{
		return; // tests / pawnless: overflow is discarded
	}
	FVector Forward = Pawn->GetActorForwardVector().GetSafeNormal2D();
	if (Forward.IsNearlyZero())
	{
		Forward = FVector::ForwardVector;
	}
	const FVector Origin = Pawn->GetActorLocation() + Forward * 70.0 + FVector(0.0, 0.0, -40.0);
	SpawnPickupServer(ItemId, Count, Origin, Forward);
}

void UExoInventoryComponent::GrantStartingKit()
{
	if (!IsAuthority())
	{
		return;
	}
	Slots.SetNum(NumSlots);
	for (FExoItemStack& Stack : Slots)
	{
		Stack.Clear();
	}
	Hotbar.Init(INDEX_NONE, NumHotbar);
	SelectedHotbar = 0;

	GrantItemToSlots(Slots, FName(TEXT("tool_axe")), 1, 1);
	GrantItemToSlots(Slots, FName(TEXT("tool_pickaxe")), 1, 1);
	GrantItemToSlots(Slots, FName(TEXT("wood_block_item")), 6, 99);
	GrantItemToSlots(Slots, FName(TEXT("stone_block_item")), 4, 99);

	Hotbar[0] = FindSlotWithItem(FName(TEXT("tool_axe")));
	Hotbar[1] = FindSlotWithItem(FName(TEXT("tool_pickaxe")));
	Hotbar[2] = FindSlotWithItem(FName(TEXT("wood_block_item")));
	Hotbar[3] = FindSlotWithItem(FName(TEXT("stone_block_item")));
	UE_LOG(LogExoWorld, Log, TEXT("Inventory: granted starting kit (axe, pickaxe, wood blocks x6, stone blocks x4)."));
}

// ============================================================================ persistence

bool UExoInventoryComponent::ResolveSaveFilePath(FString& OutPath) const
{
	const AExoPlayerController* PC = GetOwnerController();
	const UWorld* World = PC ? PC->GetWorld() : nullptr;
	if (!World)
	{
		return false;
	}
	const AExoWorldManager* Manager = AExoWorldManager::Find(World);
	if (!Manager || !Manager->IsWorldReady())
	{
		return false;
	}
	const FString Slot = SanitizeInvSlotFolder(Manager->GetSaveSlot());
	if (Slot.IsEmpty())
	{
		return false;
	}
	const int32 PlayerId = PC->PlayerState ? PC->PlayerState->GetPlayerId() : 0;
	OutPath = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("WorldSaves"), Slot, FString::Printf(TEXT("player_%d.exop"), PlayerId));
	return true;
}

FString UExoInventoryComponent::ExportStateJson() const
{
	FString Json;
	SerializeInventoryJson(Slots, Hotbar, SelectedHotbar, Json);
	return Json;
}

bool UExoInventoryComponent::ImportStateJson(const FString& Json)
{
	TSharedPtr<FJsonObject> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
	{
		return false;
	}
	const TArray<TSharedPtr<FJsonValue>>* SlotValues = nullptr;
	if (!Root->TryGetArrayField(TEXT("slots"), SlotValues) || !SlotValues)
	{
		return false;
	}

	TArray<FExoItemStack> NewSlots;
	NewSlots.SetNum(NumSlots);
	for (int32 I = 0; I < NumSlots && I < SlotValues->Num(); ++I)
	{
		const TSharedPtr<FJsonValue>& Value = (*SlotValues)[I];
		if (!Value.IsValid() || Value->IsNull())
		{
			continue;
		}
		const TSharedPtr<FJsonObject> SlotObj = Value->AsObject();
		if (!SlotObj.IsValid())
		{
			continue;
		}
		FString IdString;
		double CountNumber = 0.0;
		if (!SlotObj->TryGetStringField(TEXT("id"), IdString) || !SlotObj->TryGetNumberField(TEXT("count"), CountNumber))
		{
			continue;
		}
		const FExoItemDef* Def = ExoItems::Find(FName(*IdString));
		const int32 StackCount = static_cast<int32>(FMath::Clamp(CountNumber, 0.0, 1000000.0));
		if (!Def || StackCount <= 0)
		{
			continue;
		}
		NewSlots[I].ItemId = Def->Id;
		NewSlots[I].Count = FMath::Min(StackCount, Def->MaxStack);
	}

	TArray<int32> NewHotbar;
	NewHotbar.Init(INDEX_NONE, NumHotbar);
	const TArray<TSharedPtr<FJsonValue>>* HotbarValues = nullptr;
	if (Root->TryGetArrayField(TEXT("hotbar"), HotbarValues) && HotbarValues)
	{
		for (int32 I = 0; I < NumHotbar && I < HotbarValues->Num(); ++I)
		{
			const TSharedPtr<FJsonValue>& Value = (*HotbarValues)[I];
			double HotbarNumber = 0.0;
			if (Value.IsValid() && !Value->IsNull() && Value->TryGetNumber(HotbarNumber))
			{
				const int32 SlotIndex = static_cast<int32>(HotbarNumber);
				if (SlotIndex >= 0 && SlotIndex < NumSlots)
				{
					NewHotbar[I] = SlotIndex;
				}
			}
		}
	}

	int32 NewSelected = 0;
	double SelectedNumber = 0.0;
	if (Root->TryGetNumberField(TEXT("selected"), SelectedNumber))
	{
		NewSelected = FMath::Clamp(static_cast<int32>(SelectedNumber), 0, NumHotbar - 1);
	}

	Slots = MoveTemp(NewSlots);
	Hotbar = MoveTemp(NewHotbar);
	SelectedHotbar = NewSelected;
	if (IsAuthority())
	{
		bDirty = true;
	}
	OnInventoryChanged.Broadcast();
	OnHotbarChanged.Broadcast();
	return true;
}

void UExoInventoryComponent::SaveToDisk()
{
	if (!IsAuthority())
	{
		return;
	}
	FString Path;
	if (!ResolveSaveFilePath(Path))
	{
		return;
	}
	const FString Dir = FPaths::GetPath(Path);
	IFileManager::Get().MakeDirectory(*Dir, true);
	const FString TempPath = Path + TEXT(".tmp");
	if (!FFileHelper::SaveStringToFile(ExportStateJson(), *TempPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		UE_LOG(LogExoSave, Warning, TEXT("Inventory: failed to write '%s'."), *TempPath);
		return;
	}
	if (!IFileManager::Get().Move(*Path, *TempPath, true, true))
	{
		UE_LOG(LogExoSave, Warning, TEXT("Inventory: failed to move '%s' -> '%s'."), *TempPath, *Path);
		return;
	}
	LastSaveRealTime = FPlatformTime::Seconds();
	bDirty = false;
	UE_LOG(LogExoSave, Verbose, TEXT("Inventory saved to %s."), *Path);
}

void UExoInventoryComponent::LoadFromDisk()
{
	if (!IsAuthority())
	{
		return;
	}
	FString Path;
	if (!ResolveSaveFilePath(Path))
	{
		return;
	}
	FString Json;
	bool bLoaded = false;
	if (IFileManager::Get().FileExists(*Path))
	{
		if (FFileHelper::LoadFileToString(Json, *Path) && ImportStateJson(Json))
		{
			int32 UsedSlots = 0;
			for (const FExoItemStack& Stack : Slots)
			{
				UsedSlots += Stack.IsEmpty() ? 0 : 1;
			}
			bLoaded = true;
			UE_LOG(LogExoSave, Log, TEXT("Inventory loaded from %s (%d stacks)."), *Path, UsedSlots);
		}
		else
		{
			UE_LOG(LogExoSave, Warning, TEXT("Inventory: '%s' is unreadable or corrupt; starting fresh with the starting kit."), *Path);
		}
	}
	const bool bFresh = !bLoaded;
	if (bFresh)
	{
		GrantStartingKit();
		OnInventoryChanged.Broadcast();
		OnHotbarChanged.Broadcast();
	}
	bDiskLoaded = true;
	bDirty = bFresh; // persist a freshly granted kit on the next save tick / EndPlay
	if (!bFresh)
	{
		bDirty = false;
	}
}
