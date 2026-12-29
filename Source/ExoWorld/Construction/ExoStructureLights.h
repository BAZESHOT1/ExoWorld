// ExoWorld Stage 5.8 (Agent LIGHTS) — mains-powered light blocks ("lamp" 60 W, "spotlight" 400 W): data constants,
// pure helpers and the pooled dynamic-light subsystem.
//
// Model
// -----
//  * Block defs (ExoBlockRegistry): Family = EExoBlockFamily::Light, Category = Energy, bFunctional, bConductive,
//    bConsumesPower, PowerUseW = 60 W (lamp) / 400 W (spotlight). 1x1x1 cells on the Big grid, 4x4x4 cells on the
//    Small grid -> the physical fixture is always 1 m (mesh scale 1, authored at 100 cm with the pivot at the cell min
//    corner, +X = front / spotlight beam axis). Both meshes carry M_Con_LightEmissive on the lens slot (dim static
//    "unpowered lens" MI); the subsystem adds a bright emissive glow overlay + the real light component only while
//    the block is powered and inside the active pool.
//  * Power (ExoPower::TickStructure, server authoritative): a complete, enabled light always requests Def.PowerUseW
//    (bRequestPower is forced true each power tick). After all-or-nothing machines and partial-power vehicle units
//    are served, the remaining component supply is shared between the unserved lights in proportion to their rated
//    demand. InPowerW = supplied watts (0..PowerUseW), bPowered = fully served. Batteries discharge into light demand
//    like into any other consumer. Disabled light (ToggleBlock) draws 0 W and is dark.
//  * Replication: InPowerW / bPowered / bEnabled / Progress travel in the 2 Hz StructureSync snapshot of functional
//    structures (lights are bFunctional), so clients derive the same power factor: frac = InPowerW / PowerUseW.
//  * Rendering (this subsystem, local machine only, skipped on dedicated servers): every RefreshIntervalSeconds
//    (5 Hz) all structures are scanned for complete, enabled light blocks. Powered candidates within
//    MaxActiveDistanceCm of the local camera are sorted by distance and the nearest MaxActiveLights get a pooled
//    slot (UPointLightComponent for lamp / USpotLightComponent for spotlight + emissive glow overlay). Active slots
//    follow their structure actor transform every frame (moving / floating structures). Lamp lights never cast
//    shadows; spotlights cast shadows on High / Ultra presets (cvar Exo.Light.StructureShadows overrides).
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "Construction/ExoConstructionTypes.h"
#include "ExoStructureLights.generated.h"

class UPointLightComponent;
class USpotLightComponent;
class UStaticMeshComponent;
class UMaterialInstanceDynamic;
class AActor;

namespace ExoLights
{
	// ------------------------------------------------------------------ rated power draw (W) — must equal the block defs
	constexpr float LampPowerW = 60.0f;
	constexpr float SpotlightPowerW = 400.0f;

	// ------------------------------------------------------------------ lamp: warm LED luminaire, omnidirectional point light (~2900 K)
	constexpr float LampIntensityCd = 450.0f;
	constexpr float LampAttenuationRadiusCm = 900.0f;
	constexpr float LampSourceRadiusCm = 16.0f;
	constexpr float LampVolumetricScattering = 0.35f;

	// ------------------------------------------------------------------ spotlight: floodlight, spot along block-local +X (~5400 K)
	constexpr float SpotIntensityCd = 9000.0f;
	constexpr float SpotAttenuationRadiusCm = 3500.0f;
	constexpr float SpotInnerConeDeg = 14.0f;
	constexpr float SpotOuterConeDeg = 30.0f;
	constexpr float SpotSourceRadiusCm = 4.0f;
	constexpr float SpotVolumetricScattering = 0.6f;

	// ------------------------------------------------------------------ pool / culling
	constexpr int32 DefaultMaxActiveLights = 12;
	constexpr int32 HardMaxActiveLights = 32;
	constexpr float DefaultMaxActiveDistanceCm = 6500.0f;
	constexpr float RefreshIntervalSeconds = 0.2f; // 5 Hz candidate scan

	// ------------------------------------------------------------------ block-local geometry (cm; mesh authored at 100 cm, scale 1)
	// Lamp: ceiling-mounted square luminaire in the top of its cell (housing Z 68..96). Light below the diffuser.
	constexpr float LampLightOffsetCm[3] = { 50.0f, 50.0f, 60.0f };
	constexpr float LampGlowOffsetCm[3] = { 50.0f, 50.0f, 70.5f };
	constexpr float LampGlowHalfExtentsCm[3] = { 36.0f, 36.0f, 5.0f }; // ellipsoid radii (glow overlay)
	// Spotlight: floodlight on a yoke bracket, lens at X ~84..88, emits along +X. Light just in front of the lens.
	constexpr float SpotLightOffsetCm[3] = { 90.0f, 50.0f, 53.0f };
	constexpr float SpotGlowOffsetCm[3] = { 85.0f, 50.0f, 53.0f };
	constexpr float SpotGlowHalfExtentsCm[3] = { 4.0f, 16.5f, 15.5f };

	// ------------------------------------------------------------------ asset paths
	const TCHAR* const LightEmissiveMaterialPath = TEXT("/Game/Construction/Materials/M_Con_LightEmissive.M_Con_LightEmissive");
	const TCHAR* const LightGlowMeshPath = TEXT("/Game/Construction/Meshes/SM_Con_light_glow.SM_Con_light_glow");

	EXOWORLD_API FLinearColor LampColor();   // warm white (1.0, 0.745, 0.47)
	EXOWORLD_API FLinearColor SpotColor();   // cool white (1.0, 0.95, 0.86)

	/** True for light-block definitions (Family == Light). */
	EXOWORLD_API bool IsLightDef(const FExoBlockDef& Def);
	/** True for the spotlight def id (the lamp is the only other light def). */
	EXOWORLD_API bool IsSpotlightDef(FName DefId);
	/** True for the flashlight item id ("flashlight"). */
	EXOWORLD_API bool IsFlashlightItem(FName ItemId);

	/**
	 * Power / brightness factor 0..1: clamp(SuppliedW / RatedW, 0, 1); 0 when RatedW <= 0, SuppliedW <= 0 or any
	 * non-finite input. This is the single formula shared by the server power snapshot (InPowerW) and the client
	 * light intensity (intensity = MaxCd * factor).
	 */
	EXOWORLD_API float PowerFraction(float SuppliedW, float RatedW);

	/** Point-light intensity (candelas) for a lamp at the given power fraction: LampIntensityCd * clamp(frac, 0, 1). */
	EXOWORLD_API float LampIntensityFor(float PowerFraction, float MaxCd);
	/** Spot-light intensity (candelas) for a spotlight at the given power fraction: SpotIntensityCd * clamp(frac, 0, 1). */
	EXOWORLD_API float SpotIntensityFor(float PowerFraction, float MaxCd);
	/** Emissive glow-overlay strength (multiplier on the material's EmissiveStrength scalar): Base * clamp(frac, 0, 1). */
	EXOWORLD_API float GlowStrengthFor(float PowerFraction, float MaxStrength);

	/** One light block considered by the pool. WorldPos = block centre (cell min corner + half block) in world cm. */
	struct FLightCandidate
	{
		int32 StructureId = 0;
		int32 BlockIndex = INDEX_NONE;
		FName DefId;
		bool bSpotlight = false;
		float PowerFraction = 0.0f; // 0..1 (0 = unpowered / disabled -> never selected)
		FVector WorldPos = FVector::ZeroVector;
	};

	struct FLightSelection
	{
		/** Indices into the candidate array, nearest powered light first. */
		TArray<int32> CandidateIndices;
		/** Powered candidates within MaxDistCm (before the MaxCount cap). */
		int32 PoweredInRange = 0;
		/** Powered candidates overall (any distance). */
		int32 PoweredTotal = 0;
	};

	/**
	 * Pool selection (pure): only powered candidates (PowerFraction > 0) within MaxDistCm (inclusive, squared distance)
	 * of ViewPos are eligible; they are ordered by distance ascending (ties: StructureId, then BlockIndex) and the
	 * nearest min(MaxCount, eligible) are returned. MaxCount <= 0 or MaxDistCm <= 0 -> empty selection.
	 */
	EXOWORLD_API void SelectActiveLights(const TArray<FLightCandidate>& Candidates, const FVector& ViewPos, int32 MaxCount, float MaxDistCm, FLightSelection& Out);

	/** Cell edge in cm for a grid kind: 0 = Big (100 cm), 1 = Small (25 cm). */
	EXOWORLD_API float CellSizeCmForGrid(int32 GridKind);

	/** Structure-local transform of a block: translation = Cell * CellSizeCm, rotation = LocalRot, scale 1. */
	EXOWORLD_API FTransform BlockLocalTransform(const FIntVector& Cell, const FQuat& LocalRot, int32 GridKind);
	/** World transform of a block = StructureXf * BlockLocalTransform. */
	EXOWORLD_API FTransform BlockWorldTransform(const FTransform& StructureXf, const FIntVector& Cell, const FQuat& LocalRot, int32 GridKind);
	/** Block-local offset rotated/translated by a block world transform (scale ignored). */
	EXOWORLD_API FVector LocalOffsetToWorld(const FTransform& BlockWorldXf, const float OffsetCm[3]);

	/**
	 * Spotlight shadow policy: CvarOverride -1 = auto (enabled on High (2) / Ultra (3) presets only), 0 = always off,
	 * 1 = always on. Lamp point lights never cast shadows.
	 */
	EXOWORLD_API bool SpotlightShadowsEnabled(int32 PresetIndex, int32 CvarOverride);

	/** Debug line for logs / QA: "lights: N active (lamp L, spot S) of M powered in range". */
	EXOWORLD_API FString DescribePoolState(int32 ActiveLamps, int32 ActiveSpots, int32 PoweredInRange, int32 PoweredTotal);

	/** Self-tests: registry, recipes, power accounting (ExoPower::TickStructure with real lamp/spotlight blocks), pool math. */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}

/**
 * Pooled dynamic lights for powered lamp / spotlight blocks of every structure in the world.
 * Local-only visual subsystem (no-op on dedicated servers and in non-game worlds).
 */
UCLASS()
class EXOWORLD_API UExoStructureLightsSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	// ------------------------------------------------------------------ UWorldSubsystem / UTickableWorldSubsystem
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	virtual bool IsTickable() const override;

	static UExoStructureLightsSubsystem* Get(const UObject* WorldContextObject);

	// ------------------------------------------------------------------ QA / diagnostics
	int32 GetActiveLightCount() const { return ActiveLamps + ActiveSpots; }
	int32 GetActiveLampCount() const { return ActiveLamps; }
	int32 GetActiveSpotCount() const { return ActiveSpots; }
	int32 GetPoolSlotCount() const { return Slots.Num(); }
	int32 GetLastPoweredInRange() const { return LastPoweredInRange; }
	int32 GetLastPoweredTotal() const { return LastPoweredTotal; }
	bool IsSlotActive(int32 SlotIndex) const { return Slots.IsValidIndex(SlotIndex) && Slots[SlotIndex].bActive; }
	bool IsSlotSpotlight(int32 SlotIndex) const { return Slots.IsValidIndex(SlotIndex) && Slots[SlotIndex].bActive && Slots[SlotIndex].bSpotlight; }
	float GetSlotPowerFraction(int32 SlotIndex) const { return Slots.IsValidIndex(SlotIndex) ? Slots[SlotIndex].PowerFraction : 0.0f; }
	int32 GetSlotStructureId(int32 SlotIndex) const { return Slots.IsValidIndex(SlotIndex) ? Slots[SlotIndex].StructureId : 0; }
	int32 GetSlotBlockIndex(int32 SlotIndex) const { return Slots.IsValidIndex(SlotIndex) ? Slots[SlotIndex].BlockIndex : INDEX_NONE; }
	/** World location of the slot's light origin (block offset applied); zero when the slot is inactive / invalid. */
	FVector GetSlotLightLocation(int32 SlotIndex) const;
	/** World rotation of the slot's light (beam direction = rotation * +X); identity when inactive. */
	FQuat GetSlotLightRotation(int32 SlotIndex) const;
	float GetSlotIntensityCd(int32 SlotIndex) const;
	/** Forces an immediate 5 Hz candidate refresh (e.g. QA). */
	void ForceRefreshNow();

private:
	struct FPoolSlot
	{
		TObjectPtr<UPointLightComponent> Point = nullptr;
		TObjectPtr<USpotLightComponent> Spot = nullptr;
		TObjectPtr<UStaticMeshComponent> Glow = nullptr;
		TObjectPtr<UMaterialInstanceDynamic> GlowMID = nullptr;
		bool bActive = false;
		bool bSpotlight = false;
		bool bShadowWanted = false;
		bool bShadowApplied = false;
		float PowerFraction = 0.0f;
		int32 StructureId = 0;
		int32 BlockIndex = INDEX_NONE;
		FIntVector Cell = FIntVector::ZeroValue;
		FQuat LocalRot = FQuat::Identity;
		int32 GridKind = 0;
		/** Snapshot transform used when the structure actor is missing (e.g. headless / just-created structure). */
		FTransform SnapshotStructureXf = FTransform::Identity;
		TWeakObjectPtr<AActor> StructureActor;
	};

	void EnsurePool(int32 RequiredSlots);
	void DeactivateSlot(int32 SlotIndex);
	/** Applies the slot's active state (type visibility, shadow flags, transform, intensity, glow). */
	void ApplySlotVisuals(int32 SlotIndex);
	void RefreshCandidates();
	FTransform ComputeSlotBlockXf(const FPoolSlot& Slot) const;
	AActor* EnsurePoolActor();

	/** Pool actor owning every light / glow component (kept alive by this reference). */
	UPROPERTY(Transient)
	TObjectPtr<AActor> PoolActor;

	/** Dynamic glow material instances (kept alive for GC; the components are owned by PoolActor). */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UObject>> PoolKeepAlive;

	TArray<FPoolSlot> Slots;
	int32 ActiveLamps = 0;
	int32 ActiveSpots = 0;
	int32 LastPoweredInRange = 0;
	int32 LastPoweredTotal = 0;
	bool bWorldBegun = false;
	double RefreshAccum = 0.0;
};
