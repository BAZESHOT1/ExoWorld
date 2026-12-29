// ExoWorld Stage 5.8 (Agent LIGHTS) — handheld "flashlight" tool: a strong spot light attached to the local player's
// camera while the flashlight item is the selected hotbar item and switched ON.
//
//  * Item: "flashlight" (Фонарик / Flashlight), Tool category, stack 1, 0.4 kg, crafted from glass + wire + energy_cell.
//  * Energy: NONE. The flashlight is hand-powered and never draws from the base power network, a battery block or an
//    inventory energy cell (no power consumer entry, no charge, no drain anywhere).
//  * Controls: selecting the flashlight in the hotbar turns it ON automatically; [T] toggles it ON/OFF while held
//    (polled on the local player controller — no controller / character file is modified); selecting any other item
//    (or an empty slot) turns it OFF.
//  * Visual: one pooled USpotLightComponent attached to the local player camera (camera-space offset right/below,
//    forward along the view direction), cool white, 14000 cd, 4500 cm, 12 deg / 26 deg cones. Shadows: cast by
//    default on Medium / High / Ultra (cvar Exo.Light.FlashlightShadows: -1 auto, 0 off, 1 on; Low = off).
//  * Local-only visual: nothing is replicated (other players do not see the beam; the item itself is normal replicated
//    inventory data). Dedicated servers skip the subsystem.
#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "ExoFlashlight.generated.h"

class AExoPlayerCharacter;
class USpotLightComponent;

namespace ExoFlash
{
	constexpr float BaseIntensityCd = 14000.0f;
	constexpr float AttenuationRadiusCm = 4500.0f;
	constexpr float InnerConeDeg = 12.0f;
	constexpr float OuterConeDeg = 26.0f;
	constexpr float SourceRadiusCm = 3.0f;
	constexpr float VolumetricScattering = 0.25f;
	/** Camera-space offset (cm): X forward, Y right, Z up -> right hand, slightly below the eye (headlamp sits at 20/15/-10). */
	constexpr float CameraOffsetCm[3] = { 26.0f, 13.0f, -11.0f };

	/** Key that toggles the flashlight while it is held (free key: L is the built-in headlamp, R = axe mode, Q = cycle tool). */
	EXOWORLD_API const TCHAR* ToggleKeyLabel();

	/**
	 * Flashlight ON/OFF state machine (pure):
	 *   - not holding the flashlight -> OFF (switching away forgets the state);
	 *   - just selected the flashlight (was not holding, now holding) -> ON (works immediately);
	 *   - holding and toggle pressed -> inverted;
	 *   - holding otherwise -> previous state.
	 */
	EXOWORLD_API bool NextOnState(bool bWasHolding, bool bNowHolding, bool bWasOn, bool bTogglePressed);

	/** Emitted intensity (candelas): BaseCd while holding and ON, 0 otherwise. */
	EXOWORLD_API float IntensityFor(bool bHolding, bool bOn, float BaseCd);

	/**
	 * Flashlight shadow policy: CvarOverride -1 = auto (ON on Medium / High / Ultra presets, OFF on Low),
	 * 0 = always off, 1 = always on.
	 */
	EXOWORLD_API bool ShadowsEnabled(int32 PresetIndex, int32 CvarOverride);

	/** Self-tests (state machine, shadow policy, item/recipe checks); wired into ExoSelfTestCommandlet. */
	EXOWORLD_API void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail);
}

UCLASS()
class EXOWORLD_API UExoFlashlightSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void OnWorldBeginPlay(UWorld& InWorld) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	virtual bool IsTickable() const override;

	static UExoFlashlightSubsystem* Get(const UObject* WorldContextObject);

	/** True while the selected hotbar item is the flashlight. */
	bool IsFlashlightEquipped() const { return bHolding; }
	/** True while equipped and switched ON (the light component is visible and emits light). */
	bool IsFlashlightOn() const { return bHolding && bOn; }
	bool IsLightShadowsEnabled() const { return bShadowWanted; }
	USpotLightComponent* GetLightComponent() const { return Light; }
	/** QA / scripted toggle (same effect as pressing [T] while holding the flashlight). */
	void ToggleFlashlight() { if (bHolding) { bOn = !bOn; } }

private:
	void EnsureLight(AExoPlayerCharacter* Char);
	void DestroyLight();

	TWeakObjectPtr<AExoPlayerCharacter> LightOwner;
	UPROPERTY(Transient)
	TObjectPtr<USpotLightComponent> Light;

	bool bWorldBegun = false;
	bool bHolding = false;
	bool bOn = false;
	bool bShadowWanted = false;
	bool bShadowApplied = false;
};
