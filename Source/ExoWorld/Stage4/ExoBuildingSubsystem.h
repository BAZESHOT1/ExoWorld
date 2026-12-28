// ExoWorld Stage 4 — placed building blocks registry + persistence (server-authoritative world subsystem).
// Contract file — implemented by Agent CORE.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Stage4/ExoStage4Types.h"
#include "ExoBuildingSubsystem.generated.h"

class AExoBuildBlockActor;

UCLASS()
class EXOWORLD_API UExoBuildingSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	static UExoBuildingSubsystem* Get(const UObject* WorldContext);

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual bool IsTickable() const override;
	virtual TStatId GetStatId() const override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

	/** Server only: spawns a replicated block actor, registers it and queues a save. */
	AExoBuildBlockActor* SpawnBlockServer(FName BlockId, const FVector& LocationCm, float YawDeg, float SizeCm, int32 Stage = 0);
	/** Server only: removes a placed block (not exposed as a player action yet; used for cleanup/tests). */
	bool RemoveBlockServer(AExoBuildBlockActor* Block);

	/** True when the AABB intersects any existing block (optionally ignoring one actor). Works on clients too (actor iteration). */
	bool OverlapsExisting(const FBox& Bounds, const AExoBuildBlockActor* Ignore = nullptr) const;
	/** Closest block whose bounds contain/touch the point. */
	AExoBuildBlockActor* FindBlockAt(const FVector& LocationCm, float ToleranceCm = 10.0f, bool bRequireUpgradeable = false) const;
	/** Ray vs block bounds (nearest hit within MaxDistCm); used by the [F] prompt / upgrade interaction. */
	AExoBuildBlockActor* FindBlockInReach(const FVector& OriginCm, const FVector& Direction, float MaxDistCm, FVector* OutHitCm = nullptr, bool bRequireUpgradeable = false) const;

	/** Server: write all placed blocks to Saved/WorldSaves/<slot>/blocks.exob (throttled + on demand). */
	void SaveToDisk();
	/** Server: spawn blocks from blocks.exob once the world is ready (called from Tick). */
	void LoadFromDisk();
	void MarkDirty() { bDirty = true; }

	/** All placed block actors currently in the world. */
	void GetAllBlocks(TArray<AExoBuildBlockActor*>& Out) const;

private:
	bool IsAuthority() const;
	bool ResolveSaveFilePath(FString& OutPath) const;
	bool bLoaded = false;
	bool bDirty = false;
	bool bHasPendingSave = false;
	double LastSaveRealTime = -1000.0;
	mutable FString CachedSlot;
};
