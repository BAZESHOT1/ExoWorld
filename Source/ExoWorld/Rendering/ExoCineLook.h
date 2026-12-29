#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "ExoCineLook.generated.h"

class UCameraComponent;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class UStaticMesh;
class UStaticMeshComponent;
class APostProcessVolume;
class AExoHDRBackdrop;
class AExoWorldEnvironment;
class AExoPlayerCharacter;

/**
 * Stage 5.8 VISUAL (Agent VISUAL-CINE) - cinematic look: HDR cubemap backdrop, lens post-process (fisheye + edge
 * chromatic aberration), a composed filmic grade layered on top of AExoWorldEnvironment's post-process volume and a
 * purely visual first-person camera feel (strafe lean / sprint FOV kick / step bob / landing dip).
 *
 * Everything is local-only (never replicated, nothing on dedicated servers) and purely visual: movement math,
 * collision, physics and the environment rig are untouched.
 *
 * Pieces:
 *   AExoHDRBackdrop    /Game/Exo/Cine/M_ExoCineSky on an inverted sphere (radius 20 km, 2 000 000 cm) that follows
 *                      the local camera. Unlit opaque material sampling TWO real HDR cubemaps (TextureCube):
 *                      /Game/Exo/Cine/T_ExoHDRDay (Poly Haven "kloppenheim_06_puresky", CC0) and
 *                      /Game/Exo/Cine/T_ExoHDRSunset ("venice_sunset", CC0). Follows the UE HDRIBackdrop technique
 *                      (inverted sphere + unlit cubemap) but with our own modulation: SunsetBlend, Brightness, Tint
 *                      and Saturation driven from the clock (AExoWorldEnvironment public getters, <= 5 Hz, quantised
 *                      MID writes). Depth: 20 km < r.SetFarClipPlane 30 km (asserted), beyond clouds (<= 5.45 km), the
 *                      star dome (7.5 km), the moon disc (9 km) and far terrain (3.6 km), so all of them draw in
 *                      front. bVisibleInRealTimeSkyCaptures=false: the Stage 5.6 sky-light capture still sees
 *                      SkyAtmosphere (ambient / interior lighting unchanged).
 *   UExoCineSubsystem  World subsystem (Game/PIE, not dedicated server):
 *                      - owns an unbound APostProcessVolume (Priority 2 > env Priority 1) and RE-READS the live
 *                        environment volume settings every 0.2 s, composing on top: Vignette = max(env, cine),
 *                        Saturation *= grade, Contrast *= grade, Bloom *= BloomScale, FilmGrain += grain,
 *                        WhiteTemp += golden/night delta, ColorGainMidtones = golden/night tint. Underwater, QA
 *                        exposure tests, interior exposure caps and day/night baselines therefore compose
 *                        (no scalar is ever replaced by a constant);
 *                      - attaches /Game/Exo/Cine/PP_ExoCineLens as a WeightedBlendable on the local player camera
 *                        (PostProcessBlendWeight = 1 with an otherwise empty camera PP struct) ONLY while
 *                        FisheyeK or ChromaK > 0 -> zero cost on Low / Минимум and when `Exo.Cine.Fisheye 0`;
 *                      - drives the camera feel through UCameraComponent::AdditiveOffset / AdditiveFOVOffset /
 *                        bUseAdditiveOffset (the additive view offset evaluated inside UCameraComponent::GetCameraView
 *                        AFTER bUsePawnControlRotation), so no character camera transform is modified.
 *
 * Console variables (all polled live at the 5 Hz refresh; negative = AUTO by quality preset, UExoWorldSettings::Quality):
 *   Exo.Cine.Enable              1     master switch (0 = everything off, env look untouched)
 *   Exo.Cine.Backdrop            -1    0 off / 1 on (auto: Low 0, Medium/High/Ultra 1)
 *   Exo.Cine.BackdropBrightnessDay    4000   HDRI radiance multiplier at day (raw upper mean ~0.78 -> ~3.1k nits, EV ~14-15)
 *   Exo.Cine.BackdropBrightnessSunset 1200   multiplier at golden hour (~830 nits mean, 2-3k horizon glow)
 *   Exo.Cine.BackdropBrightnessNight  18.0   multiplier at deep night (~5 nits mean navy, stars/moon stay in front)
 *   Exo.Cine.BackdropTintDay          "1,1,1"
 *   Exo.Cine.BackdropTintSunset       "1.0,0.90,0.80"
 *   Exo.Cine.BackdropTintNight        "0.20,0.32,0.78"
 *   Exo.Cine.BackdropSaturation       1.05
 *   Exo.Cine.BackdropRotationDeg      0      sky yaw rotation (degrees)
 *   Exo.Cine.BackdropPitchDeg         0      sky pitch rotation (degrees)
 *   Exo.Cine.Fisheye             -1    0..1 lens strength (K = Strength * 0.06; auto: Low 0, Medium .50, High .60, Ultra .70)
 *   Exo.Cine.Chroma              -1    0..1 edge chromatic aberration (auto: Low 0, Medium .35, High .50, Ultra .60)
 *   Exo.Cine.Vignette            -1    0..1 cinematic vignette floor (auto: Low 0, Medium .26, High .28, Ultra .30)
 *   Exo.Cine.Grain               -1    0..1 film grain to add (auto: Low 0, Medium 0, High .10, Ultra .14)
 *   Exo.Cine.Grade               -1    grade amount (auto: Low 0, Medium 1.0, High 1.1, Ultra 1.2)
 *   Exo.Cine.BloomScale          -1    bloom multiplier (auto: Low 1, Medium 1.12, High 1.18, Ultra 1.22)
 *   Exo.Cine.CameraFeel          -1    0..1 camera feel (auto: Low 0, Medium/High/Ultra 1)
 *
 * Integrator: #include "Rendering/ExoCineLook.h" and call ExoCine::SelfTests(Pass, Fail) from ExoSelfTestCommandlet
 * (same pattern as ExoSky::SelfTests). Asset build: Scripts/cine/build_cine_assets.py (see Docs/STAGE_5_8_VISUAL.md).
 */
namespace ExoCine
{
	// ------------------------------------------------------------------ Preset table (0 Low, 1 Medium, 2 High, 3 Ultra)
	struct FPreset
	{
		float Backdrop = 1.0f;
		float Fisheye = 0.5f;
		float Chroma = 0.35f;
		float Vignette = 0.26f;
		float Grain = 0.0f;
		float Grade = 1.0f;
		float BloomScale = 1.12f;
		float CameraFeel = 1.0f;
	};

	/** Auto values per preset (Low = everything 0 = the Stage 5.7 look untouched). */
	EXOWORLD_API const FPreset& GetPreset(int32 PresetIndex);

	/** Active quality preset index 0..3 from UExoWorldSettings::Quality (CDO; 1 = Medium fallback, same as ExoVegPerf). */
	EXOWORLD_API int32 GetQualityPresetIndex();

	/** Raw cvar value >= 0 wins, negative = auto -> AutoTable[preset]. */
	EXOWORLD_API float ResolveAuto(float RawValue, const float AutoTable[4]);

	// ------------------------------------------------------------------ Lens mapping (pure)
	/** Fisheye strength 1.0 -> material K. K = 0.06 keeps the centre ~94 % unchanged and compresses the edges mildly. */
	inline constexpr float FisheyeMaxK = 0.06f;
	/** Edge chromatic aberration strength 1.0 -> per-channel radial offset (fraction of K units). */
	inline constexpr float ChromaMaxK = 0.006f;

	EXOWORLD_API float FisheyeKForStrength(float Strength);
	EXOWORLD_API float ChromaKForStrength(float Strength);

	/** Aspect-corrected radial coordinate: 0 at screen centre, 1 at the 4 corners (UV in 0..1, Aspect = W/H). */
	EXOWORLD_API float LensRadiusSq(const FVector2D& UV, float Aspect);

	/**
	 * One channel of the lens remap: uv' = 0.5 + (uv - 0.5) * (1 + (K + ChannelOffset) * r2) / (1 + K).
	 * Centre stays at the centre, corners stay pinned (no out-of-screen sampling), mid radii sample closer to the
	 * centre -> edge content is compressed towards the frame border (barrel / fisheye).
	 */
	EXOWORLD_API FVector2D MapLensUV(const FVector2D& UV, float Aspect, float K, float ChannelOffset);

	/** Convenience: green (reference) channel mapping. */
	inline FVector2D MapFisheyeUV(const FVector2D& UV, float Aspect, float K) { return MapLensUV(UV, Aspect, K, 0.0f); }

	// ------------------------------------------------------------------ Time-of-day curves (pure)
	/** Golden-hour amount: identical formula to AExoWorldEnvironment::ComputeTimeLook (peaks at sun elevation 2 deg). */
	EXOWORLD_API float GoldenAmountFromElevation(float SunElevationDeg);

	struct FBackdropParams
	{
		float DayBrightness = 4000.0f;
		float SunsetBrightness = 1200.0f;
		float NightBrightness = 18.0f;
		FLinearColor DayTint = FLinearColor(1.0f, 1.0f, 1.0f, 1.0f);
		FLinearColor SunsetTint = FLinearColor(1.0f, 0.90f, 0.80f, 1.0f);
		FLinearColor NightTint = FLinearColor(0.20f, 0.32f, 0.78f, 1.0f);
		float Saturation = 1.05f;
	};

	struct FBackdropState
	{
		float SunsetBlend = 0.0f;
		float NightBlend = 0.0f;
		float Brightness = 4000.0f;
		FLinearColor Tint = FLinearColor::White;
		float Saturation = 1.0f;
	};

	/** Clock -> backdrop modulation (continuous in elevation / night / golden amounts, all outputs clamped). */
	EXOWORLD_API FBackdropState EvalBackdrop(float SunElevationDeg, float NightAmt, float GoldenAmt, const FBackdropParams& P);

	struct FGradeState
	{
		float SaturationMul = 1.0f;
		float ContrastMul = 1.0f;
		float WhiteTempDelta = 0.0f;
		FLinearColor MidtoneGain = FLinearColor::White;
	};

	/** Golden/night grade multipliers, scaled by GradeAmount (0 = identity). */
	EXOWORLD_API FGradeState EvalGrade(float GoldenAmt, float NightAmt, float GradeAmount);

	/** Scalar post-process state: the live environment volume values (Base) and the composed result. */
	struct FComposedPost
	{
		float Saturation = 1.0f;
		float Contrast = 1.0f;
		float Vignette = 0.0f;
		float Bloom = 0.15f;
		float Grain = 0.0f;
		float WhiteTemp = 6500.0f;
		FLinearColor MidtoneGain = FLinearColor::White;
	};

	/**
	 * Composes the cinematic layer on top of the environment's current (day/night/underwater/interior) values:
	 * Vignette = max(Base, VignetteCine); Saturation *= grade; Contrast *= grade; Bloom *= BloomScale;
	 * Grain = Base + GrainCine; WhiteTemp = Base + delta (clamped); MidtoneGain from the grade.
	 */
	EXOWORLD_API FComposedPost ComposePost(const FComposedPost& Base, const FGradeState& Grade, float VignetteCine, float BloomScale, float GrainCine);

	// ------------------------------------------------------------------ Camera feel (pure integrator)
	struct FCameraFeelInput
	{
		float DeltaSeconds = 0.0f;
		float LateralSpeed = 0.0f;   // cm/s, + = strafing right
		float ForwardSpeed = 0.0f;   // cm/s
		float MaxWalkSpeed = 600.0f; // cm/s (current move speed cap)
		float FallSpeed = 0.0f;      // cm/s downward while airborne (0 when grounded)
		bool bGrounded = false;
		bool bSprinting = false;
		bool bSwimming = false;
		bool bActive = true;         // false -> dead / seated / no pawn: everything decays to rest
	};

	struct FCameraFeelState
	{
		float RollDeg = 0.0f;        // +/- MaxRollDeg
		float OffsetZCm = 0.0f;      // bob + landing dip, [-MaxDipCm .. +MaxBobCm]
		float FovOffsetDeg = 0.0f;   // 0 .. SprintFovKickDeg
		float BobPhase = 0.0f;       // radians
		float BobAmpCm = 0.0f;
		float DipCm = 0.0f;          // spring displacement (negative = view dips down)
		float DipVelCmS = 0.0f;
		float AirFallSpeedCmS = 0.0f;
		bool bWasGrounded = true;
	};

	inline constexpr float FeelMaxRollDeg = 2.2f;
	inline constexpr float FeelSprintFovKickDeg = 4.0f;
	inline constexpr float FeelBobAmpCm = 1.15f;
	inline constexpr float FeelBobHz = 1.85f;
	inline constexpr float FeelMaxDipCm = 7.0f;
	inline constexpr float FeelMaxBobCm = 3.5f;
	inline constexpr float FeelOffsetZClampCm = 9.0f;

	EXOWORLD_API void ResetCameraFeel(FCameraFeelState& State);
	/** Advances the camera-feel integrator by In.DeltaSeconds (clamped to 0.1 s). Outputs stay bounded (see constants). */
	EXOWORLD_API void UpdateCameraFeel(FCameraFeelState& State, const FCameraFeelInput& In);

	/** Pure self-tests (labels prefixed "Cine:"). */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}

// ============================================================================
// AExoHDRBackdrop - HDR cubemap sky dome actor (HDRIBackdrop technique)
// ============================================================================
UCLASS()
class EXOWORLD_API AExoHDRBackdrop : public AActor
{
	GENERATED_BODY()

public:
	AExoHDRBackdrop();

	virtual void Tick(float DeltaSeconds) override;

	/** Finds or spawns the local-only HDR backdrop actor. Returns null on dedicated servers / null worlds. */
	static AExoHDRBackdrop* EnsureForWorld(UWorld* World);

	/** Radius of the backdrop sphere (cm): 20 km, beyond clouds / stars (7.5 km) / moon (9 km), inside the 30 km far clip. */
	static constexpr float RadiusCm = 2000000.0f;

	/** Re-evaluates cvars + clock and pushes quantised MID parameters (called at <= 5 Hz and forced when settings change). */
	void RefreshBackdrop(bool bForce);

	bool IsBackdropShown() const { return bShown; }
	float GetLastBrightness() const { return LastBrightness; }
	float GetLastSunsetBlend() const { return LastSunsetBlend; }
	float GetLastNightBlend() const { return LastNightBlend; }
	const TCHAR* GetLastStatus() const { return bShown ? TEXT("on") : TEXT("off"); }

private:
	void InitBackdrop();

	UPROPERTY(Transient)
	TObjectPtr<UStaticMeshComponent> SphereComponent;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> SkyMID;

	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> SphereMesh;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> SkyMaterial;

	TWeakObjectPtr<AExoWorldEnvironment> EnvPtr;

	bool bInitialized = false;
	bool bShown = false;
	float RefreshTimer = 0.0f;
	FVector LastCamLoc = FVector(1.0e9, 0.0, 0.0);

	// Last pushed (quantised) MID values: skip redundant SetScalar/SetVector calls.
	float LastBrightness = -1.0f;
	float LastSunsetBlend = -1.0f;
	float LastNightBlend = -1.0f;
	float LastSaturation = -1.0f;
	float LastYaw = 1.0e9f;
	float LastPitch = 1.0e9f;
	FLinearColor LastTint = FLinearColor(-1.0f, -1.0f, -1.0f, 1.0f);
};

// ============================================================================
// UExoCineSubsystem - local-only director (PP grade, lens blendable, camera feel, backdrop)
// ============================================================================
UCLASS()
class EXOWORLD_API UExoCineSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	// ------------------------------------------------------------------ UWorldSubsystem
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;
	virtual void Deinitialize() override;

	// ------------------------------------------------------------------ FTickableGameObject (via UTickableWorldSubsystem)
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	virtual bool IsTickable() const override;

	static UExoCineSubsystem* Get(const UObject* WorldContextObject);

	/** Force an immediate 5 Hz refresh (cvars, backdrop, PP grade, lens blendable). */
	void RefreshNow();

	/** Effective (resolved) values for logs / QA. */
	float GetEffectiveFisheye() const { return EffectiveFisheye; }
	float GetEffectiveVignette() const { return EffectiveVignette; }
	bool IsCineActive() const { return bCineActive; }

private:
	void RefreshAll(bool bForce);
	void RefreshPostVolume(bool bForce);
	void RefreshLens(bool bForce);
	void ApplyCameraFeel(float DeltaSeconds);
	void DetachLens();
	void ClearFeelCamera();

	UPROPERTY(Transient)
	TObjectPtr<APostProcessVolume> CineVolume;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> LensMaterial;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> LensMID;

	TWeakObjectPtr<AExoWorldEnvironment> EnvPtr;
	TWeakObjectPtr<AExoHDRBackdrop> BackdropPtr;
	TWeakObjectPtr<UCameraComponent> LensCam;
	TWeakObjectPtr<UCameraComponent> FeelCam;
	TWeakObjectPtr<AExoPlayerCharacter> FeelPawn;
	TWeakObjectPtr<APostProcessVolume> EnvVolumePtr;

	ExoCine::FCameraFeelState FeelState;

	// Cached "last pushed" PP values (quantised).
	ExoCine::FComposedPost LastPost;
	bool bPostValid = false;
	bool bCineActive = false;
	bool bLoggedFirstPush = false;

	// Lens state.
	float LastLensK = -1.0f;
	float LastLensChroma = -1.0f;
	float LastLensAspect = -1.0f;
	float EffectiveFisheye = 0.0f;
	float EffectiveVignette = 0.0f;
	float EffectiveChroma = 0.0f;

	// Camera feel last applied values (skip redundant AdditiveOffset writes).
	float AppliedRoll = 0.0f;
	float AppliedOffsetZ = 0.0f;
	float AppliedFov = 0.0f;
	bool bFeelApplied = false;

	float RefreshAccum = 0.0f;
	bool bWorldBegun = false;
};
