#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "ExoWindSubsystem.generated.h"

/** Single source of truth for wind parameters across all vegetation. */
struct FExoWindState
{
	/** Unit direction in world XY the wind blows TOWARDS (Z = 0). */
	FVector Direction = FVector(1.0, 0.0, 0.0);
	/** Base strength 0..1 (steady component, never zero in calm weather). */
	float Strength = 0.35f;
	/** Current gust envelope 0..1 (slowly changing, used for added sway/flutter). */
	float Gust = 0.2f;
	/** Effective 0..1.5 amplitude = Strength + Gust * GustBoost, exposed to materials. */
	float EffectiveStrength = 0.45f;
	/** Elapsed world time driving wind and material phases, seconds. */
	float TimeSeconds = 0.0f;
	/** Direction in degrees in world XY (0 = +X, 90 = +Y). */
	float DirectionDegrees = 0.0f;
	/** Approximate wind speed in m/s for HUD/debug (EffectiveStrength * 14). */
	float SpeedMetersPerSecond = 5.0f;
};

/**
 * Deterministic, world-wide wind field. Smoothly varies direction/strength over time from the World
 * Seed (slow gusts layered on a steady breeze), supports debug overrides, and writes the shared
 * Material Parameter Collection (MPC_ExoWind) every tick. All tree/grass materials read the same
 * parameters; per-instance phase comes from the instance origin / vertex masks (identical across LODs). See WIND_ANIMATION.md.
 */
UCLASS()
class EXOWORLD_API UExoWindSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual bool IsTickable() const override;
	virtual TStatId GetStatId() const override;
	virtual void Tick(float DeltaTime) override;

	static UExoWindSubsystem* Get(const UObject* WorldContextObject);

	/** (Re)starts the wind clock for a world seed. Called by the world manager on init/regenerate. */
	void InitializeForWorld(uint32 InSeed);

	const FExoWindState& GetWindState() const { return State; }
	FVector GetWindDirection() const { return State.Direction; }
	/** 0..1.5 effective amplitude. */
	float GetWindStrength() const { return State.EffectiveStrength; }

	/** Debug override: direction in world degrees (0=+X, 90=+Y), strength 0..1.5. Strength < 0 clears. */
	void SetWindOverride(float InDirectionDegrees, float InStrength);
	void ClearWindOverride();
	bool HasOverride() const { return bHasOverride; }

	/**
	 * Stage 4 (Agent LF): registers a dynamic material instance of the Light Foliage derived grass /
	 * shrub materials (pack master M_Master_Foliage). The subsystem modulates the pack's WindPower /
	 * WindSpeed scalar parameters around the calm per-material base values driven by the wind state.
	 * Weak-referenced: destroyed MIDs are pruned automatically.
	 */
	void RegisterFoliageMID(class UMaterialInstanceDynamic* MID, float BaseWindPower, float BaseWindSpeed);

private:
	void ComputeState(float DeltaSeconds);
	void PushToMaterialParameterCollection();
	/** Stage 4: drives Light Foliage (SpeedTree directional wind source + WindPower/WindSpeed MIDs). */
	void PushToLightFoliageWind();
	/** Spawns (lazily, once) the hidden AWindDirectionalSource that feeds the engine SpeedTree wind global. */
	void EnsureWindDirectionalSource();
	/** Loads MPC_ExoWind (quietly) when missing, throttled to one attempt every ~2 s. Returns true if usable. */
	bool TryResolveWindCollection();
	/** Loads the Frostscape pack's /Game/Frostscape/WorldSettings/MPC_GlobalWind (optional asset). */
	bool TryResolveFrostscapeWindCollection();
	/** Drives Frostscape Pivot Painter 2.0 materials from the same wind state (optional). Round 4: frozen
	 *  (Wind Strength 0, Wind Speed 0.02..0.05) - the pack's PP2 hierarchy wind twitched too fast (trunk
	 *  included); WPO is also disabled per component on Frostscape-native meshes in AExoVegetationWorldActor. */
	void PushToFrostscapeWindCollection();

	FExoWindState State;
	uint32 Seed = 12346;
	double ElapsedSeconds = 0.0;
	bool bInitializedForWorld = false;
	bool bHasOverride = false;
	float OverrideDirectionDegrees = 0.0f;
	float OverrideStrength = 0.0f;

	UPROPERTY(Transient)
	TObjectPtr<class UMaterialParameterCollection> WindCollection;

	/** Optional Frostscape pack collection (Pivot Painter 2.0 wind on hemlock / bushes / ferns / grass). */
	UPROPERTY(Transient)
	TObjectPtr<class UMaterialParameterCollection> FrostscapeWindCollection;

	UPROPERTY(Transient)
	TObjectPtr<class UMaterialParameterCollection> FrostscapeSeasonCollection;

	FVector LastPlayerPosition = FVector::ZeroVector;
	bool bHasPlayerPosition = false;

	/** MPC diagnostics: missing asset is warned once, missing/mistyped parameters are warned once per loaded collection. */
	bool bLoggedMissingCollection = false;
	bool bLoggedMissingParameters = false;
	bool bParametersVerified = false;
	double NextCollectionLookupRealTime = 0.0;
	double NextParameterCheckRealTime = 0.0;

	/** Frostscape bridge state (no warnings when the optional pack is absent). */
	bool bLoggedFrostscapeCollection = false;
	bool bFrostscapeLoggedOnce = false;
	bool bFrostscapeSeasonZeroed = false;
	double NextFrostscapeLookupRealTime = 0.0;

	// ------------------------------------------------------------------ Stage 5.7 OPT-VEG MPC push dedup
	/**
	 * Last values written to MPC_ExoWind. PushToMaterialParameterCollection() skips the parameter writes (and the
	 * per-tick player lookup is already reduced to a few cheap pointer reads before that point) when every value
	 * the materials read is unchanged — e.g. while wind is frozen ("Animations" off) and the player stands still.
	 * While wind is disabled the material WindTime clock is held at the last pushed value so a frozen forest costs
	 * zero MPC updates until the player moves or wind is re-enabled.
	 */
	bool bHasLastMPCPush = false;
	FLinearColor LastPushedWindDir = FLinearColor::Black;
	FLinearColor LastPushedPlayerPos = FLinearColor::Black;
	float LastPushedWindStrength = -1.0f;
	float LastPushedGust = -1.0f;
	float LastPushedWindTime = -1.0f;
	/** Stage 5.7 OPT-VEG: Frostscape MPC bridge throttle (the pack wind is pinned constant: push at most every 0.5 s, only on change). */
	double NextFrostscapePushRealTime = 0.0;
	bool bHasLastFrostscapePush = false;
	float LastFrostscapeDir = -1.0f;
	float LastFrostscapeSpeed = -1.0f;

	// ------------------------------------------------------------------ Stage 4 Light Foliage wind bridge
	struct FFoliageWindMID
	{
		TWeakObjectPtr<class UMaterialInstanceDynamic> MID;
		float BasePower = 0.10f;
		float BaseSpeed = 0.35f;
	};
	TArray<FFoliageWindMID> FoliageMIDs;
	/** Hidden directional wind source feeding the engine's SpeedTree wind uniform buffer (pack SpeedTree nodes). */
	UPROPERTY(Transient)
	TObjectPtr<class AWindDirectionalSource> WindSourceActor;
	double NextFoliageMIDUpdateRealTime = 0.0;
	double NextWindSourceLookupRealTime = 0.0;
	float LastWindSourceYawDegrees = -99999.0f;
	float LastWindSourceSpeed = -1.0f;
	float LastWindSourceStrength = -1.0f;
	float LastWindSourceMinGust = -1.0f;
	float LastWindSourceMaxGust = -1.0f;
	bool bLoggedWindSource = false;
};
