// ExoWorld Stage 5.8 (Agent LIGHTS) — handheld flashlight tool subsystem (local player, no energy draw).
#include "Character/ExoFlashlight.h"

#include "Character/ExoPlayerCharacter.h"
#include "Character/ExoPlayerController.h"
#include "Construction/ExoBlockRegistry.h"
#include "Construction/ExoIndustryRegistry.h"
#include "Construction/ExoStructureLights.h"
#include "Stage4/ExoInventoryComponent.h"
#include "Stage4/ExoItemRegistry.h"
#include "Rendering/ExoQualitySubsystem.h"

#include "Camera/CameraComponent.h"
#include "Components/SpotLightComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"

static TAutoConsoleVariable<int32> CVarExoFlashlightShadows(
	TEXT("Exo.Light.FlashlightShadows"), -1,
	TEXT("Shadow casting for the handheld flashlight tool: -1 = auto (on for Medium/High/Ultra, off for Low), 0 = never, 1 = always."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoFlashlightIntensity(
	TEXT("Exo.Light.FlashlightIntensityCd"), ExoFlash::BaseIntensityCd,
	TEXT("Handheld flashlight beam intensity, candelas."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoFlashlightRadius(
	TEXT("Exo.Light.FlashlightRadiusCm"), ExoFlash::AttenuationRadiusCm,
	TEXT("Handheld flashlight beam attenuation radius, cm."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarExoFlashlightEnabled(
	TEXT("Exo.Light.Flashlight"), 1,
	TEXT("Handheld flashlight tool light: 1 = active while the item is held and switched on, 0 = disables the light."),
	ECVF_Default);

namespace ExoFlash
{
	const TCHAR* ToggleKeyLabel()
	{
		return TEXT("T");
	}

	bool NextOnState(bool bWasHolding, bool bNowHolding, bool bWasOn, bool bTogglePressed)
	{
		if (!bNowHolding)
		{
			return false;
		}
		if (!bWasHolding)
		{
			return true; // first selected -> ON immediately (works without an extra key press)
		}
		if (bTogglePressed)
		{
			return !bWasOn;
		}
		return bWasOn;
	}

	float IntensityFor(bool bHolding, bool bOn, float BaseCd)
	{
		const float Base = (FMath::IsFinite(BaseCd) && BaseCd > 0.0f) ? BaseCd : 0.0f;
		return (bHolding && bOn) ? Base : 0.0f;
	}

	bool ShadowsEnabled(int32 PresetIndex, int32 CvarOverride)
	{
		if (CvarOverride == 0)
		{
			return false;
		}
		if (CvarOverride > 0)
		{
			return true;
		}
		return PresetIndex >= static_cast<int32>(EExoQualityPreset::Medium);
	}

	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		int32 PassCount = 0;
		int32 FailCount = 0;
		auto Check = [&OutPass, &OutFail, &PassCount, &FailCount](bool bOk, const FString& Line)
		{
			if (bOk) { ++PassCount; OutPass.Add(FString::Printf(TEXT("Flashlight: %s"), *Line)); }
			else { ++FailCount; OutFail.Add(FString::Printf(TEXT("Flashlight: %s"), *Line)); }
		};
		auto Near = [](float A, float B, float Eps) { return FMath::Abs(A - B) <= Eps; };

		// ---- ON/OFF state machine
		{
			const bool bEquip = NextOnState(false, true, false, false) == true;          // first selected -> ON
			const bool bStayOn = NextOnState(true, true, true, false) == true;          // holding, no toggle -> unchanged
			const bool bToggleOff = NextOnState(true, true, true, true) == false;       // [T] -> OFF
			const bool bToggleOn = NextOnState(true, true, false, true) == true;        // [T] -> ON
			const bool bSwitchAway = NextOnState(true, false, true, true) == false;     // switched to another item -> OFF
			const bool bStayOff = NextOnState(false, false, true, false) == false;      // not holding -> OFF
			const bool bReEquip = NextOnState(false, true, false, false) == true;       // re-selecting after switching away -> ON again
			Check(bEquip && bStayOn && bToggleOff && bToggleOn && bSwitchAway && bStayOff && bReEquip,
				TEXT("state machine — selecting the flashlight turns it ON, [T] toggles ON<->OFF, holding keeps state, switching to any other item turns it OFF and re-selecting turns it ON again"));
			const bool bIntensity = Near(IntensityFor(true, true, BaseIntensityCd), 14000.0f, 0.01f) && IntensityFor(true, false, BaseIntensityCd) == 0.0f
				&& IntensityFor(false, true, BaseIntensityCd) == 0.0f && IntensityFor(false, false, BaseIntensityCd) == 0.0f
				&& IntensityFor(true, true, -5.0f) == 0.0f;
			Check(bIntensity, TEXT("intensity — 14000 cd while held and ON, 0 cd when OFF / not held / invalid base"));
			const bool bShadows = !ShadowsEnabled(0, -1) && ShadowsEnabled(1, -1) && ShadowsEnabled(2, -1) && ShadowsEnabled(3, -1)
				&& !ShadowsEnabled(3, 0) && ShadowsEnabled(0, 1);
			Check(bShadows, TEXT("shadows — auto ON for Medium/High/Ultra and OFF for Low; cvar 0 forces off, 1 forces on (single shadowed spot light = bounded cost)"));
		}

		// ---- item / recipe / no energy
		{
			const FExoItemDef* Def = ExoItems::Find(FName(TEXT("flashlight")));
			const FExoCraftRecipe* Rec = ExoItems::FindRecipe(FName(TEXT("flashlight")));
			const bool bTool = Def && Def->Category == EExoItemCategory::Tool && Def->MaxStack == 1 && Def->IconId == FName(TEXT("flashlight"))
				&& ExoLights::IsFlashlightItem(Def->Id) && !ExoLights::IsFlashlightItem(FName(TEXT("tool_borer")));
			// "No energy": the flashlight has no block definition (so it never enters any structure power network or
			// demand list), no machine recipe, and its description states that it does not consume energy.
			const bool bNoEnergy = Def && Def->Description.Contains(TEXT("не расходует энергию"))
				&& ExoBlocks::Find(FName(TEXT("flashlight"))) == nullptr
				&& ExoIndustry::FindRecipe(FName(TEXT("flashlight"))) == nullptr
				&& Rec && Rec->ResultItemId == FName(TEXT("flashlight"));
			Check(bTool && bNoEnergy,
				TEXT("item — flashlight is a Tool (stack 1, icon flashlight), not a block / power consumer, no machine recipe, and its description states that it consumes no energy"));
			Check(FString(ToggleKeyLabel()) == TEXT("T"), TEXT("toggle key — T (free key; L is the built-in headlamp, R axe mode, Q cycle tool, F interact)"));
		}

		UE_LOG(LogTemp, Display, TEXT("ExoFlash::SelfTests: %d passed, %d failed"), PassCount, FailCount);
	}
}

// =================================================================================================== subsystem
bool UExoFlashlightSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

UExoFlashlightSubsystem* UExoFlashlightSubsystem::Get(const UObject* WorldContextObject)
{
	UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
	return World ? World->GetSubsystem<UExoFlashlightSubsystem>() : nullptr;
}

void UExoFlashlightSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	bWorldBegun = false;
	bHolding = false;
	bOn = false;
	bShadowWanted = false;
	bShadowApplied = false;
}

void UExoFlashlightSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);
	if (InWorld.IsNetMode(NM_DedicatedServer))
	{
		return; // local player visual only
	}
	bWorldBegun = true;
}

void UExoFlashlightSubsystem::Deinitialize()
{
	DestroyLight();
	bWorldBegun = false;
	bHolding = false;
	bOn = false;
	Super::Deinitialize();
}

TStatId UExoFlashlightSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoFlashlightSubsystem, STATGROUP_Tickables);
}

bool UExoFlashlightSubsystem::IsTickable() const
{
	return bWorldBegun && !IsTemplate();
}

void UExoFlashlightSubsystem::DestroyLight()
{
	if (Light)
	{
		Light->SetVisibility(false);
		Light->SetIntensity(0.0f);
		Light->DestroyComponent();
		Light = nullptr;
	}
	LightOwner = nullptr;
	bShadowApplied = false;
}

void UExoFlashlightSubsystem::EnsureLight(AExoPlayerCharacter* Char)
{
	if (!Char)
	{
		return;
	}
	// Reuse the component while the same pawn owns it; recreate when the pawn changed (respawn / new world pawn).
	if (Light && LightOwner.Get() == Char && Light->IsValidLowLevel())
	{
		return;
	}
	DestroyLight();
	UCameraComponent* Cam = Char->GetCamera();
	if (!Cam)
	{
		return;
	}
	USpotLightComponent* NewLight = NewObject<USpotLightComponent>(Char, TEXT("ExoFlashlightLight"), RF_Transient);
	if (!NewLight)
	{
		return;
	}
	NewLight->SetMobility(EComponentMobility::Movable);
	NewLight->SetupAttachment(Cam);
	NewLight->SetIntensityUnits(ELightUnits::Candelas);
	NewLight->SetIntensity(0.0f);
	NewLight->SetAttenuationRadius(ExoFlash::AttenuationRadiusCm);
	NewLight->SetInnerConeAngle(ExoFlash::InnerConeDeg);
	NewLight->SetOuterConeAngle(ExoFlash::OuterConeDeg);
	NewLight->SetLightColor(FLinearColor(1.0f, 0.96f, 0.88f));
	NewLight->SetCastShadows(false);
	NewLight->SetSourceRadius(ExoFlash::SourceRadiusCm);
	NewLight->SetVolumetricScatteringIntensity(ExoFlash::VolumetricScattering);
	NewLight->SetSpecularScale(0.9f);
	NewLight->SetVisibility(false);
	NewLight->RegisterComponent();
	NewLight->SetRelativeLocation(FVector(ExoFlash::CameraOffsetCm[0], ExoFlash::CameraOffsetCm[1], ExoFlash::CameraOffsetCm[2]));
	NewLight->SetRelativeRotation(FRotator::ZeroRotator);
	Light = NewLight;
	LightOwner = Char;
	bShadowApplied = false;
}

void UExoFlashlightSubsystem::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
	if (!bWorldBegun)
	{
		return;
	}
	UWorld* World = GetWorld();
	if (!World || World->IsNetMode(NM_DedicatedServer))
	{
		return;
	}
	AExoPlayerController* PC = Cast<AExoPlayerController>(World->GetFirstPlayerController());
	if (!PC || !PC->IsLocalController())
	{
		if (Light && Light->IsVisible())
		{
			Light->SetVisibility(false);
			Light->SetIntensity(0.0f);
		}
		bHolding = false;
		bOn = false;
		return;
	}

	AExoPlayerCharacter* Char = Cast<AExoPlayerCharacter>(PC->GetPawn());
	const UExoInventoryComponent* Inv = PC->GetInventory();
	bool bNowHolding = false;
	if (Char && Inv)
	{
		const FExoItemStack Selected = Inv->GetSelectedHotbarStack();
		bNowHolding = !Selected.IsEmpty() && ExoLights::IsFlashlightItem(Selected.ItemId);
	}

	// [T] toggles the flashlight while it is held (only when the flashlight is actually in hand, so the key stays free otherwise).
	const bool bTogglePressed = bNowHolding && PC->WasInputKeyJustPressed(EKeys::T);
	const bool bWasOn = bOn;
	bOn = ExoFlash::NextOnState(bHolding, bNowHolding, bOn, bTogglePressed);
	bHolding = bNowHolding;
	if (bOn != bWasOn)
	{
		UE_LOG(LogTemp, Log, TEXT("ExoFlashlight: flashlight %s (%s)"), bOn ? TEXT("ON") : TEXT("OFF"), ExoFlash::ToggleKeyLabel());
	}

	const bool bUseLight = bHolding && Char && !Char->IsDeadState() && CVarExoFlashlightEnabled.GetValueOnGameThread() != 0;
	if (!bUseLight)
	{
		if (Light)
		{
			if (Light->IsVisible())
			{
				Light->SetVisibility(false);
			}
			Light->SetIntensity(0.0f);
		}
		return;
	}

	EnsureLight(Char);
	if (!Light)
	{
		return;
	}

	// Shadow policy: one shadowed spot light at most; auto = Medium/High/Ultra.
	int32 PresetIndex = static_cast<int32>(EExoQualityPreset::Medium);
	if (const UExoQualitySubsystem* Quality = UExoQualitySubsystem::Get(World))
	{
		PresetIndex = static_cast<int32>(Quality->GetPreset());
	}
	const bool bWantShadow = ExoFlash::ShadowsEnabled(PresetIndex, CVarExoFlashlightShadows.GetValueOnGameThread());
	if (bWantShadow != bShadowApplied)
	{
		Light->SetCastShadows(bWantShadow);
		Light->MarkRenderStateDirty();
		bShadowApplied = bWantShadow;
	}
	bShadowWanted = bWantShadow;

	const bool bActive = bOn;
	if (Light->IsVisible() != bActive)
	{
		Light->SetVisibility(bActive);
	}
	const float BaseCd = FMath::Max(0.0f, CVarExoFlashlightIntensity.GetValueOnGameThread());
	Light->SetIntensity(ExoFlash::IntensityFor(bHolding, bOn, BaseCd));
	Light->SetAttenuationRadius(FMath::Max(50.0f, CVarExoFlashlightRadius.GetValueOnGameThread()));
}
