// ExoWorld Stage 4 — server-authoritative player inventory + hotbar + crafting.
// Attached to AExoPlayerController (created in its constructor); owner-only replication.
// Contract file — implemented by Agent CORE (Stage4/ExoInventoryComponent.cpp).
#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Stage4/ExoStage4Types.h"
#include "ExoInventoryComponent.generated.h"

class AExoItemPickupActor;
class AExoPlayerController;

DECLARE_MULTICAST_DELEGATE(FOnExoInventoryChanged);

UCLASS(ClassGroup = (ExoWorld), meta = (BlueprintSpawnableComponent))
class EXOWORLD_API UExoInventoryComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	static constexpr int32 NumSlots = 48;
	static constexpr int32 NumHotbar = 8;

	UExoInventoryComponent();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	// ------------------------------------------------------------------ replicated state
	UPROPERTY(ReplicatedUsing = OnRep_Slots)
	TArray<FExoItemStack> Slots;

	/** 8 hotbar cells; each value is an index into Slots (0..NumSlots-1) or INDEX_NONE when the cell is empty. */
	UPROPERTY(ReplicatedUsing = OnRep_Hotbar)
	TArray<int32> Hotbar;

	UPROPERTY(ReplicatedUsing = OnRep_Selected)
	int32 SelectedHotbar = 0;

	/** Broadcast on server after every mutation and on owner clients in the OnRep handlers. */
	FOnExoInventoryChanged OnInventoryChanged;
	FOnExoInventoryChanged OnHotbarChanged;

	// ------------------------------------------------------------------ read API (UI / HUD / gameplay)
	const TArray<FExoItemStack>& GetSlots() const { return Slots; }
	int32 GetSlotCount() const { return NumSlots; }
	FExoItemStack GetSlot(int32 SlotIndex) const;
	/** Slot index stored in a hotbar cell, INDEX_NONE if empty/invalid. */
	int32 GetHotbarSlot(int32 HotbarIndex) const;
	/** Stack currently bound to a hotbar cell (empty stack when unassigned). */
	FExoItemStack GetHotbarStack(int32 HotbarIndex) const;
	int32 GetSelectedHotbar() const { return SelectedHotbar; }
	int32 CountItem(FName ItemId) const;
	float GetTotalMassKg() const;
	int32 FindSlotWithItem(FName ItemId) const;
	int32 FindFirstEmptySlot() const;
	/** True if the inventory holds enough items for the recipe * Count (Count <= 1 supported). */
	bool CanCraft(const FExoCraftRecipe& Recipe, int32 Count = 1) const;
	/** First stack of the currently selected hotbar cell used by the player. */
	FExoItemStack GetSelectedHotbarStack() const { return GetHotbarStack(SelectedHotbar); }
	AExoPlayerController* GetOwnerController() const;

	// ------------------------------------------------------------------ client requests (safe to call anywhere; route to server)
	/** Async request used by the HUD hotbar on every client: replicated through the server. */
	void RequestSelectHotbar(int32 HotbarIndex);
	/**
	 * Client-side optimistic preview used only for local snappy UI: moves the replicated index locally on the
	 * owning client and sends Server_SelectHotbar. Remote clients only see the replicated value.
	 */
	void PreviewSelectHotbar(int32 HotbarIndex);

	// ------------------------------------------------------------------ server-authoritative mutations (callable on host/standalone; clients use Request*)
	/** Grants Count items (adds to existing stacks, then empty slots). Returns the number of items that did not fit. */
	int32 GrantItem(FName ItemId, int32 Count);
	/** Removes Count items from the inventory. Returns false and changes nothing when not enough items are held. */
	bool ConsumeItem(FName ItemId, int32 Count);
	/** Merges identical stacks or swaps two slots. Server only. */
	void MoveSlot_Server(int32 FromSlot, int32 ToSlot);
	/** Splits a stack: moves half (or SplitCount) to the first empty slot. Server only. */
	void SplitSlot_Server(int32 FromSlot, int32 SplitCount = -1);
	/** Drops Count items (<=0 = whole stack) from a slot as a pickup in front of the player. Server only. */
	void DropSlot_Server(int32 FromSlot, int32 Count = -1);
	/** Atomically consumes ingredients and grants the recipe result Count times. Server only. */
	bool Craft_Server(FName RecipeId, int32 Count = 1);
	/** Assigns a slot to a hotbar cell (swapping if the slot is already bound to another cell; SlotIndex INDEX_NONE clears). */
	void AssignHotbar_Server(int32 HotbarIndex, int32 SlotIndex);
	void SwapHotbar_Server(int32 A, int32 B);
	void SelectHotbar_Server(int32 HotbarIndex);
	/** Server-side pickup validation + grant (destroys the pickup on success). */
	bool Pickup_Server(AExoItemPickupActor* Pickup);

	// ------------------------------------------------------------------ RPCs (implemented by CORE, bound to PlayerController ownership)
	UFUNCTION(Server, Reliable)
	void Server_MoveSlot(int32 FromSlot, int32 ToSlot);

	UFUNCTION(Server, Reliable)
	void Server_SplitSlot(int32 FromSlot, int32 Count);

	UFUNCTION(Server, Reliable)
	void Server_DropSlot(int32 FromSlot, int32 Count);

	UFUNCTION(Server, Reliable)
	void Server_Craft(FName RecipeId, int32 Count);

	UFUNCTION(Server, Reliable)
	void Server_AssignHotbar(int32 HotbarIndex, int32 SlotIndex);

	UFUNCTION(Server, Reliable)
	void Server_SwapHotbar(int32 A, int32 B);

	UFUNCTION(Server, Reliable)
	void Server_SelectHotbar(int32 HotbarIndex);

	UFUNCTION(Server, Reliable)
	void Server_Pickup(AActor* PickupActor);

	/** Client -> server request wrappers (call these from UI on any machine). */
	void RequestMoveSlot(int32 FromSlot, int32 ToSlot);
	void RequestSplitSlot(int32 FromSlot, int32 SplitCount = -1);
	void RequestDropSlot(int32 FromSlot, int32 Count = -1);
	void RequestCraft(FName RecipeId, int32 Count = 1);
	void RequestAssignHotbar(int32 HotbarIndex, int32 SlotIndex);
	void RequestSwapHotbar(int32 A, int32 B);
	void RequestPickup(AExoItemPickupActor* Pickup);

	// ------------------------------------------------------------------ persistence (player_<n>.exop in the save slot folder, server only)
	void SaveToDisk();
	void LoadFromDisk();
	FString ExportStateJson() const;
	bool ImportStateJson(const FString& Json);

	UFUNCTION()
	void OnRep_Slots();

	UFUNCTION()
	void OnRep_Hotbar();

	UFUNCTION()
	void OnRep_Selected();

private:
	void NotifyChanged();
	bool IsAuthority() const;
	void ClearHotbarRefsToSlot(int32 SlotIndex);
	void RemapHotbarSlot(int32 FromSlot, int32 ToSlot, bool bSwap);
	void GrantStartingKit();
	bool ResolveSaveFilePath(FString& OutPath) const;
	AExoItemPickupActor* SpawnPickupServer(FName ItemId, int32 Count, const FVector& Origin, const FVector& Forward) const;
	void DropOverflowAtFeet(FName ItemId, int32 Count);
	double LastSaveRealTime = -1000.0;
	bool bDirty = false;
	bool bDiskLoaded = false;
};
