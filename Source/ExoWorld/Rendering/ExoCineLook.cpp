// Stage 5.8 VISUAL (Agent VISUAL-CINE) - cinematic look: HDR cubemap backdrop, lens post-process, composed grade,
// camera feel. See Rendering/ExoCineLook.h for the full design overview and Docs/STAGE_5_8_VISUAL.md.

#include "Rendering/ExoCineLook.h"

#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Character/ExoPlayerCharacter.h"
#include "Components/StaticMeshComponent.h"
#include "Core/ExoLog.h"
#include "Core/ExoWorldSettings.h"
#include "Engine/PostProcessVolume.h"
#include "Engine/Scene.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Rendering/ExoTimeSubsystem.h"
#include "Rendering/ExoWorldEnvironment.h"

// ============================================================================
// Console variables (Stage 5.8 VISUAL)
// ============================================================================
static TAutoConsoleVariable<int32> CVarExoCineEnable(
	TEXT("Exo.Cine.Enable"),
	1,
	TEXT("Stage 5.8 cinematic look master switch: 1 = on (default), 0 = everything off (Stage 5.7 look untouched)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarExoCineBackdrop(
	TEXT("Exo.Cine.Backdrop"),
	-1,
	TEXT("HDR cubemap backdrop: -1 = auto by quality preset (default: Low 0, Medium/High/Ultra 1), 0 = off, 1 = on."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarExoCineBackdropDay(
	TEXT("Exo.Cine.BackdropBrightnessDay"), 4000.0f,
	TEXT("HDR backdrop radiance multiplier at day (default 4000: raw HDRI upper-hemisphere mean ~0.78 -> ~3100 nits, matches the physical sky at EV ~14-15)."), ECVF_Default);

static TAutoConsoleVariable<float> CVarExoCineBackdropSunset(
	TEXT("Exo.Cine.BackdropBrightnessSunset"), 1200.0f,
	TEXT("HDR backdrop radiance multiplier at golden hour / sunset (default 1200: raw sunset upper mean ~0.69 -> ~830 nits, horizon glow ~2-3k nits)."), ECVF_Default);

static TAutoConsoleVariable<float> CVarExoCineBackdropNight(
	TEXT("Exo.Cine.BackdropBrightnessNight"), 18.0f,
	TEXT("HDR backdrop radiance multiplier at deep night (default 18: tinted navy ~5 nits mean / ~8 nits zenith blue, matches the Stage 5.6 moonlit atmosphere sky)."), ECVF_Default);

static TAutoConsoleVariable<FString> CVarExoCineBackdropTintDay(
	TEXT("Exo.Cine.BackdropTintDay"), TEXT("1.0,1.0,1.0"),
	TEXT("HDR backdrop tint at day, 'R,G,B' linear (default 1,1,1)."), ECVF_Default);

static TAutoConsoleVariable<FString> CVarExoCineBackdropTintSunset(
	TEXT("Exo.Cine.BackdropTintSunset"), TEXT("1.0,0.90,0.80"),
	TEXT("HDR backdrop tint at golden hour, 'R,G,B' linear (default 1.0,0.90,0.80 warm)."), ECVF_Default);

static TAutoConsoleVariable<FString> CVarExoCineBackdropTintNight(
	TEXT("Exo.Cine.BackdropTintNight"), TEXT("0.20,0.32,0.78"),
	TEXT("HDR backdrop tint at deep night, 'R,G,B' linear (default 0.20,0.32,0.78 dark blue)."), ECVF_Default);

static TAutoConsoleVariable<float> CVarExoCineBackdropSaturation(
	TEXT("Exo.Cine.BackdropSaturation"), 1.05f,
	TEXT("HDR backdrop saturation (default 1.05)."), ECVF_Default);

static TAutoConsoleVariable<float> CVarExoCineBackdropYaw(
	TEXT("Exo.Cine.BackdropRotationDeg"), 0.0f,
	TEXT("HDR backdrop sky yaw rotation in degrees (default 0)."), ECVF_Default);

static TAutoConsoleVariable<float> CVarExoCineBackdropPitch(
	TEXT("Exo.Cine.BackdropPitchDeg"), 0.0f,
	TEXT("HDR backdrop sky pitch rotation in degrees (default 0)."), ECVF_Default);

static TAutoConsoleVariable<float> CVarExoCineFisheye(
	TEXT("Exo.Cine.Fisheye"), -1.0f,
	TEXT("Fisheye / barrel lens strength 0..1: -1 = auto by preset (Low 0, Medium 0.50, High 0.60, Ultra 0.70), 0 = off (PP pass removed)."), ECVF_Default);

static TAutoConsoleVariable<float> CVarExoCineChroma(
	TEXT("Exo.Cine.Chroma"), -1.0f,
	TEXT("Edge chromatic aberration 0..1: -1 = auto by preset (Low 0, Medium 0.35, High 0.50, Ultra 0.60), 0 = off."), ECVF_Default);

static TAutoConsoleVariable<float> CVarExoCineVignette(
	TEXT("Exo.Cine.Vignette"), -1.0f,
	TEXT("Cinematic vignette floor 0..1 (Vignette = max(env, cine)): -1 = auto by preset (Low 0, Medium 0.26, High 0.28, Ultra 0.30)."), ECVF_Default);

static TAutoConsoleVariable<float> CVarExoCineGrain(
	TEXT("Exo.Cine.Grain"), -1.0f,
	TEXT("Film grain added on top of the env value 0..1: -1 = auto by preset (Low 0, Medium 0, High 0.10, Ultra 0.14)."), ECVF_Default);

static TAutoConsoleVariable<float> CVarExoCineGrade(
	TEXT("Exo.Cine.Grade"), -1.0f,
	TEXT("Cinematic grade amount: -1 = auto by preset (Low 0, Medium 1.0, High 1.1, Ultra 1.2), 0 = neutral grade."), ECVF_Default);

static TAutoConsoleVariable<float> CVarExoCineBloomScale(
	TEXT("Exo.Cine.BloomScale"), -1.0f,
	TEXT("Bloom multiplier on the env bloom: -1 = auto by preset (Low 1.0, Medium 1.12, High 1.18, Ultra 1.22)."), ECVF_Default);

static TAutoConsoleVariable<float> CVarExoCineCameraFeel(
	TEXT("Exo.Cine.CameraFeel"), -1.0f,
	TEXT("First-person camera feel strength 0..1 (strafe lean, sprint FOV kick, step bob, landing dip): -1 = auto (Low 0, Medium/High/Ultra 1), 0 = off."), ECVF_Default);

namespace
{
	const float GBackdropAuto[4] = { 0.0f, 1.0f, 1.0f, 1.0f };

	float AutoAt(const float AutoTable[4])
	{
		return AutoTable[FMath::Clamp(ExoCine::GetQualityPresetIndex(), 0, 3)];
	}

	FLinearColor ParseTint(const FString& Text, const FLinearColor& Fallback)
	{
		TArray<FString> Parts;
		Text.ParseIntoArray(Parts, TEXT(","), true);
		if (Parts.Num() < 3)
		{
			return Fallback;
		}
		FLinearColor C(
			FCString::Atof(*Parts[0].TrimStartAndEnd()),
			FCString::Atof(*Parts[1].TrimStartAndEnd()),
			FCString::Atof(*Parts[2].TrimStartAndEnd()),
			1.0f);
		if (!FMath::IsFinite(C.R) || !FMath::IsFinite(C.G) || !FMath::IsFinite(C.B))
		{
			return Fallback;
		}
		C.R = FMath::Clamp(C.R, 0.0f, 4.0f);
		C.G = FMath::Clamp(C.G, 0.0f, 4.0f);
		C.B = FMath::Clamp(C.B, 0.0f, 4.0f);
		return C;
	}

	float Quantize(float V, float Step)
	{
		return FMath::RoundToFloat(V / Step) * Step;
	}

	bool SameColor(const FLinearColor& A, const FLinearColor& B, float Eps)
	{
		return FMath::Abs(A.R - B.R) <= Eps && FMath::Abs(A.G - B.G) <= Eps && FMath::Abs(A.B - B.B) <= Eps;
	}

	AExoWorldEnvironment* FindEnv(UWorld* World, TWeakObjectPtr<AExoWorldEnvironment>& Cache)
	{
		AExoWorldEnvironment* Env = Cache.Get();
		if (!Env && World)
		{
			for (TActorIterator<AExoWorldEnvironment> It(World); It; ++It)
			{
				Env = *It;
				break;
			}
			Cache = Env;
		}
		return Env;
	}

	FActorSpawnParameters MakeCineSpawnParams()
	{
		FActorSpawnParameters P;
		P.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		P.ObjectFlags |= RF_Transient;
		return P;
	}
}

// ============================================================================
// ExoCine pure helpers
// ============================================================================
namespace ExoCine
{
	const FPreset& GetPreset(int32 PresetIndex)
	{
		// Auto values per preset (0 Low, 1 Medium, 2 High, 3 Ultra). Low = everything off: Stage 5.7 look untouched.
		static const FPreset Table[4] = {
			/* Low    */ { 0.0f, 0.00f, 0.00f, 0.00f, 0.00f, 0.0f, 1.00f, 0.0f },
			/* Medium */ { 1.0f, 0.50f, 0.35f, 0.26f, 0.00f, 1.0f, 1.12f, 1.0f },
			/* High   */ { 1.0f, 0.60f, 0.50f, 0.28f, 0.10f, 1.1f, 1.18f, 1.0f },
			/* Ultra  */ { 1.0f, 0.70f, 0.60f, 0.30f, 0.14f, 1.2f, 1.22f, 1.0f },
		};
		return Table[FMath::Clamp(PresetIndex, 0, 3)];
	}

	int32 GetQualityPresetIndex()
	{
		if (const UExoWorldSettings* Settings = UExoWorldSettings::Get())
		{
			return FMath::Clamp(static_cast<int32>(Settings->Quality), 0, 3);
		}
		return 1;
	}

	float ResolveAuto(float RawValue, const float AutoTable[4])
	{
		return RawValue >= 0.0f ? RawValue : AutoTable[FMath::Clamp(GetQualityPresetIndex(), 0, 3)];
	}

	float FisheyeKForStrength(float Strength)
	{
		return FMath::Clamp(Strength, 0.0f, 1.0f) * FisheyeMaxK;
	}

	float ChromaKForStrength(float Strength)
	{
		return FMath::Clamp(Strength, 0.0f, 1.0f) * ChromaMaxK;
	}

	float LensRadiusSq(const FVector2D& UV, float Aspect)
	{
		const float A = FMath::Clamp(Aspect, 0.1f, 8.0f);
		const float Cx = UV.X - 0.5f;
		const float Cy = UV.Y - 0.5f;
		const float Px = Cx * A;
		const float Denom = 0.25f * (A * A + 1.0f);
		return FMath::Clamp((Px * Px + Cy * Cy) / FMath::Max(Denom, 1e-4f), 0.0f, 1.0f);
	}

	FVector2D MapLensUV(const FVector2D& UV, float Aspect, float K, float ChannelOffset)
	{
		const float A = FMath::Clamp(Aspect, 0.1f, 8.0f);
		const float Kc = FMath::Clamp(K, 0.0f, 0.25f);
		const float Co = FMath::Clamp(ChannelOffset, -0.05f, 0.05f);
		const float R2 = LensRadiusSq(UV, A);
		const float S = (1.0f + (Kc + Co) * R2) / (1.0f + Kc);
		const FVector2D Out(0.5f + (UV.X - 0.5f) * S, 0.5f + (UV.Y - 0.5f) * S);
		return FVector2D(FMath::Clamp(Out.X, 0.0f, 1.0f), FMath::Clamp(Out.Y, 0.0f, 1.0f));
	}

	float GoldenAmountFromElevation(float SunElevationDeg)
	{
		// Same curve as AExoWorldEnvironment::ComputeTimeLook: peaks at sun elevation 2 deg, zero beyond ~13 deg / below -9 deg.
		return 1.0f - FMath::SmoothStep(0.0f, 11.0f, FMath::Abs(SunElevationDeg - 2.0f));
	}

	FBackdropState EvalBackdrop(float SunElevationDeg, float NightAmt, float GoldenAmt, const FBackdropParams& P)
	{
		(void)SunElevationDeg;
		FBackdropState Out;
		const float Night = FMath::Clamp(NightAmt, 0.0f, 1.0f);
		const float Golden = FMath::Clamp(GoldenAmt, 0.0f, 1.0f);
		// NightBlend ramps in as the night amount passes 0.15..0.95 (sun ~1 deg below the horizon -> ~8 deg below);
		// the sunset-cubemap blend fades out with it.
		Out.NightBlend = FMath::SmoothStep(0.15f, 0.95f, Night);
		Out.SunsetBlend = FMath::Clamp(Golden * (1.0f - Out.NightBlend), 0.0f, 1.0f);

		const float DayB = FMath::Clamp(P.DayBrightness, 0.0f, 1.0e6f);
		const float SunB = FMath::Clamp(P.SunsetBrightness, 0.0f, 1.0e6f);
		const float NightB = FMath::Clamp(P.NightBrightness, 0.0f, 1.0e6f);
		// Day -> sunset is a linear blend (both are bright). Sunset -> night is a GEOMETRIC (log-space) blend: the sky
		// dims by a constant ratio through twilight instead of collapsing to night brightness in the last few percent.
		const float DayToSunset = FMath::Lerp(DayB, SunB, Out.SunsetBlend);
		// Exact endpoints (no log/exp round-trip at pure day / pure night: exp(log(4000)) can drift by >0.001 in float).
		if (Out.NightBlend <= 0.0f)
		{
			Out.Brightness = DayToSunset;
		}
		else if (Out.NightBlend >= 1.0f)
		{
			Out.Brightness = NightB;
		}
		else
		{
			const float LogDay = FMath::Loge(FMath::Max(DayToSunset, 1.0e-3f));
			const float LogNight = FMath::Loge(FMath::Max(NightB, 1.0e-3f));
			Out.Brightness = FMath::Max(FMath::Exp(FMath::Lerp(LogDay, LogNight, Out.NightBlend)), 0.0f);
		}

		const FLinearColor DayT = P.DayTint.GetClamped(0.0f, 4.0f);
		const FLinearColor SunsetT = P.SunsetTint.GetClamped(0.0f, 4.0f);
		const FLinearColor NightT = P.NightTint.GetClamped(0.0f, 4.0f);
		Out.Tint = FMath::Lerp(FMath::Lerp(DayT, SunsetT, Out.SunsetBlend), NightT, Out.NightBlend);
		Out.Tint.A = 1.0f;
		Out.Saturation = FMath::Clamp(P.Saturation, 0.0f, 2.0f);
		return Out;
	}

	FGradeState EvalGrade(float GoldenAmt, float NightAmt, float GradeAmount)
	{
		const float Amount = FMath::Clamp(GradeAmount, 0.0f, 2.0f);
		const float Golden = FMath::Clamp(GoldenAmt, 0.0f, 1.0f);
		const float Night = FMath::Clamp(NightAmt, 0.0f, 1.0f);

		// Day: gentle filmic saturation + contrast lift. Golden hour: warmer white balance, slightly richer saturation.
		// Night: cooler white balance, a touch less saturation, cool midtones (composes with the env blue split-tone).
		float Sat = FMath::Lerp(1.035f, 1.050f, Golden);
		Sat = FMath::Lerp(Sat, 0.985f, Night);
		float Con = FMath::Lerp(1.030f, 1.045f, Golden);
		Con = FMath::Lerp(Con, 1.020f, Night);
		const float TempDelta = FMath::Lerp(0.0f, -320.0f, Golden) + 320.0f * Night;

		const FLinearColor MidDay(1.0f, 1.0f, 1.0f, 1.0f);
		const FLinearColor MidGolden(1.025f, 1.005f, 0.975f, 1.0f);
		const FLinearColor MidNight(0.965f, 0.990f, 1.035f, 1.0f);
		FLinearColor Mid = FMath::Lerp(MidDay, MidGolden, Golden);
		Mid = FMath::Lerp(Mid, MidNight, Night);

		FGradeState Out;
		Out.SaturationMul = 1.0f + (Sat - 1.0f) * Amount;
		Out.ContrastMul = 1.0f + (Con - 1.0f) * Amount;
		Out.WhiteTempDelta = TempDelta * Amount;
		Out.MidtoneGain = FMath::Lerp(MidDay, Mid, Amount);
		Out.MidtoneGain.A = 1.0f;
		return Out;
	}

	FComposedPost ComposePost(const FComposedPost& Base, const FGradeState& Grade, float VignetteCine, float BloomScale, float GrainCine)
	{
		FComposedPost Out;
		Out.Saturation = FMath::Clamp(Base.Saturation * Grade.SaturationMul, 0.0f, 3.0f);
		Out.Contrast = FMath::Clamp(Base.Contrast * Grade.ContrastMul, 0.0f, 3.0f);
		// Vignette only ever raises the environment's value: underwater / pressure tunnel vision (0.48+) always wins.
		Out.Vignette = FMath::Clamp(FMath::Max(Base.Vignette, VignetteCine), 0.0f, 1.0f);
		Out.Bloom = FMath::Clamp(Base.Bloom * FMath::Clamp(BloomScale, 0.0f, 3.0f), 0.0f, 2.0f);
		Out.Grain = FMath::Clamp(Base.Grain + FMath::Clamp(GrainCine, 0.0f, 1.0f), 0.0f, 1.0f);
		Out.WhiteTemp = FMath::Clamp(Base.WhiteTemp + FMath::Clamp(Grade.WhiteTempDelta, -2500.0f, 2500.0f), 1500.0f, 15000.0f);
		Out.MidtoneGain = FLinearColor(
			FMath::Clamp(Grade.MidtoneGain.R, 0.5f, 1.5f),
			FMath::Clamp(Grade.MidtoneGain.G, 0.5f, 1.5f),
			FMath::Clamp(Grade.MidtoneGain.B, 0.5f, 1.5f),
			1.0f);
		return Out;
	}

	void ResetCameraFeel(FCameraFeelState& State)
	{
		State = FCameraFeelState();
	}

	void UpdateCameraFeel(FCameraFeelState& S, const FCameraFeelInput& In)
	{
		const float Dt = FMath::Clamp(In.DeltaSeconds, 0.0f, 0.1f);
		if (Dt <= 0.0f)
		{
			return;
		}
		const bool bOn = In.bActive;
		const float Walk = FMath::Max(In.MaxWalkSpeed, 1.0f);

		// --- Landing impulse: track the fall speed while airborne, kick the dip spring on the air -> ground edge.
		if (bOn && !In.bSwimming)
		{
			if (!In.bGrounded)
			{
				S.AirFallSpeedCmS = FMath::Max(S.AirFallSpeedCmS, FMath::Max(In.FallSpeed, 0.0f));
			}
			else
			{
				if (!S.bWasGrounded)
				{
					const float Impulse = FMath::Clamp(S.AirFallSpeedCmS * 0.55f, 0.0f, 110.0f); // cm/s downward
					if (Impulse > 20.0f)
					{
						S.DipVelCmS -= Impulse;
					}
				}
				S.AirFallSpeedCmS = 0.0f;
			}
			S.bWasGrounded = In.bGrounded;
		}
		else
		{
			S.AirFallSpeedCmS = 0.0f;
			S.bWasGrounded = true;
		}

		// --- Damped spring for the landing dip (omega ~ 14.8 rad/s, zeta ~ 0.57).
		{
			const float K = 220.0f;
			const float C = 17.0f;
			const float Acc = -K * S.DipCm - C * S.DipVelCmS;
			S.DipVelCmS += Acc * Dt;
			S.DipCm = FMath::Clamp(S.DipCm + S.DipVelCmS * Dt, -FeelMaxDipCm, 3.0f);
			if (FMath::Abs(S.DipCm) < 0.004f && FMath::Abs(S.DipVelCmS) < 0.05f)
			{
				S.DipCm = 0.0f;
				S.DipVelCmS = 0.0f;
			}
		}

		// --- Targets.
		float TargetRoll = 0.0f;
		float TargetFov = 0.0f;
		float TargetBobAmp = 0.0f;
		if (bOn)
		{
			// Strafe lean: strafing right rolls the view clockwise (leans into the strafe), bounded to +/- FeelMaxRollDeg.
			TargetRoll = FMath::Clamp(In.LateralSpeed / Walk, -1.0f, 1.0f) * FeelMaxRollDeg;
			if (In.bSprinting && !In.bSwimming)
			{
				TargetFov = FeelSprintFovKickDeg;
			}
			if (In.bGrounded && !In.bSwimming)
			{
				const float Speed = FMath::Sqrt(In.LateralSpeed * In.LateralSpeed + In.ForwardSpeed * In.ForwardSpeed);
				TargetBobAmp = FeelBobAmpCm * FMath::Clamp(Speed / Walk, 0.0f, 1.35f) * (In.bSprinting ? 1.35f : 1.0f);
			}
		}

		S.RollDeg = FMath::FInterpTo(S.RollDeg, TargetRoll, Dt, 6.0f);
		S.FovOffsetDeg = FMath::FInterpTo(S.FovOffsetDeg, TargetFov, Dt, 4.5f);
		S.BobAmpCm = FMath::FInterpTo(S.BobAmpCm, TargetBobAmp, Dt, 8.0f);

		if (bOn && In.bGrounded && !In.bSwimming)
		{
			const float Speed = FMath::Sqrt(In.LateralSpeed * In.LateralSpeed + In.ForwardSpeed * In.ForwardSpeed);
			if (Speed > 30.0f)
			{
				S.BobPhase += Dt * 2.0f * PI * FeelBobHz * FMath::Clamp(Speed / Walk, 0.35f, 1.5f);
			}
		}
		if (S.BobPhase > 2.0f * PI * 512.0f)
		{
			S.BobPhase = FMath::Fmod(S.BobPhase, 2.0f * PI);
		}

		// Two dips per stride cycle, starting downward.
		const float Bob = -FMath::Sin(S.BobPhase * 2.0f) * S.BobAmpCm;
		S.OffsetZCm = FMath::Clamp(Bob + S.DipCm, -FeelOffsetZClampCm, FeelMaxBobCm);

		// Hard safety clamps.
		S.RollDeg = FMath::Clamp(S.RollDeg, -FeelMaxRollDeg, FeelMaxRollDeg);
		S.FovOffsetDeg = FMath::Clamp(S.FovOffsetDeg, -1.0f, FeelSprintFovKickDeg);
	}

	// ------------------------------------------------------------------ Self-tests
	void SelfTests(TArray<FString>& OutPass, TArray<FString>& OutFail)
	{
		int32 PassCount = 0;
		int32 FailCount = 0;
		auto Check = [&OutPass, &OutFail, &PassCount, &FailCount](bool bOk, const TCHAR* Label)
		{
			if (bOk) { ++PassCount; OutPass.Add(FString::Printf(TEXT("Cine: %s"), Label)); }
			else { ++FailCount; OutFail.Add(FString::Printf(TEXT("Cine: %s"), Label)); }
		};
		auto Near = [](float A, float B, float Eps) { return FMath::Abs(A - B) <= Eps; };

		// 1-5: lens mapping.
		{
			const float Aspect = 16.0f / 9.0f;
			const float K = FisheyeKForStrength(0.5f);
			const FVector2D Centre = MapFisheyeUV(FVector2D(0.5, 0.5), Aspect, K);
			Check(Near(Centre.X, 0.5f, 1e-6f) && Near(Centre.Y, 0.5f, 1e-6f), TEXT("fisheye centre maps to centre (unchanged)"));
			Check(Near(FisheyeKForStrength(0.0f), 0.0f, 1e-7f) && Near(FisheyeKForStrength(1.0f), FisheyeMaxK, 1e-6f) && K > 0.0f, TEXT("fisheye strength -> K linear, 0 at strength 0"));
			Check(Near(LensRadiusSq(FVector2D(0.0, 0.0), Aspect), 1.0f, 1e-4f) && Near(LensRadiusSq(FVector2D(1.0, 1.0), Aspect), 1.0f, 1e-4f)
				&& Near(LensRadiusSq(FVector2D(0.5, 0.5), Aspect), 0.0f, 1e-6f), TEXT("lens radius^2 is 0 at centre and 1 at corners (any aspect)"));
			const FVector2D Corners[4] = { FVector2D(0, 0), FVector2D(1, 0), FVector2D(0, 1), FVector2D(1, 1) };
			bool bCornersPinned = true;
			for (const FVector2D& C : Corners)
			{
				const FVector2D M = MapFisheyeUV(C, Aspect, FisheyeKForStrength(1.0f));
				bCornersPinned &= Near(M.X, C.X, 1e-4f) && Near(M.Y, C.Y, 1e-4f);
			}
			Check(bCornersPinned, TEXT("fisheye corners stay pinned (no out-of-screen sampling)"));
			const FVector2D Edge = MapFisheyeUV(FVector2D(0.9, 0.5), Aspect, K);
			const float EdgeShift = 0.9f - Edge.X;
			Check(Edge.X < 0.9f && Edge.X > 0.5f && EdgeShift > 0.002f && EdgeShift < 0.02f, TEXT("fisheye distorts edges inward (barrel) at mid strength"));
			// Relative squeeze s = mapped distance / source distance: 1/(1+K) at the centre, (1+K*r2)/(1+K) further out.
			// The extra squeeze (s - s_centre) grows with r2 -> the distortion is strongest at the screen edges and ~0 near the centre.
			const float MidX = MapFisheyeUV(FVector2D(0.6, 0.5), Aspect, K).X;
			const float SCentre = 1.0f / (1.0f + K);
			const float SMid = (MidX - 0.5f) / 0.1f;
			const float SEdge = (Edge.X - 0.5f) / 0.4f;
			Check(SEdge > SMid && SMid > SCentre && (SEdge - SCentre) > 0.01f && (SMid - SCentre) < (SEdge - SCentre) * 0.2f && MidX < 0.6f && MidX > 0.5f,
				TEXT("fisheye is strongest at the edges and nearly zero near the centre"));
		}

		// Monotonic radial mapping + finite values over the whole screen.
		{
			bool bMonotonic = true;
			bool bFinite = true;
			bool bInside = true;
			for (float Aspect : { 4.0f / 3.0f, 16.0f / 9.0f, 21.0f / 9.0f })
			{
				for (float K : { 0.0f, 0.03f, 0.06f, 0.12f })
				{
					float PrevR = -1.0f;
					for (int32 i = 0; i <= 40; ++i)
					{
						const float T = i / 40.0f;
						const FVector2D UV(0.5f + 0.5f * T, 0.5f + 0.5f * T * 0.6f);
						const FVector2D M = MapFisheyeUV(UV, Aspect, K);
						bFinite &= FMath::IsFinite(M.X) && FMath::IsFinite(M.Y);
						bInside &= M.X >= 0.0f && M.X <= 1.0f && M.Y >= 0.0f && M.Y <= 1.0f;
						const float R = FVector2D::Distance(M, FVector2D(0.5, 0.5));
						if (i > 0)
						{
							bMonotonic &= R > PrevR;
						}
						PrevR = R;
					}
				}
			}
			Check(bMonotonic && bFinite && bInside, TEXT("fisheye mapping is monotonic, bounded in [0,1] and finite"));
		}

		// Chromatic aberration: zero at centre, splits R/B symmetrically at the edge.
		{
			const float Aspect = 16.0f / 9.0f;
			const float K = FisheyeKForStrength(0.5f);
			const float C = ChromaKForStrength(0.5f);
			const FVector2D Uv(0.95, 0.55);
			const FVector2D R = MapLensUV(Uv, Aspect, K, +C);
			const FVector2D G = MapLensUV(Uv, Aspect, K, 0.0f);
			const FVector2D B = MapLensUV(Uv, Aspect, K, -C);
			const float DR = FVector2D::Distance(R, FVector2D(0.5, 0.5));
			const float DG = FVector2D::Distance(G, FVector2D(0.5, 0.5));
			const float DB = FVector2D::Distance(B, FVector2D(0.5, 0.5));
			const FVector2D Ce = MapLensUV(FVector2D(0.5, 0.5), Aspect, K, C);
			Check(DR > DG && DG > DB && Near(Ce.X, 0.5f, 1e-6f) && Near(Ce.Y, 0.5f, 1e-6f) && ChromaKForStrength(0.0f) == 0.0f,
				TEXT("chroma splits R/G/B radially at edges, zero at centre"));
		}

		// 6-7: preset table + ResolveAuto.
		{
			const FPreset& Low = GetPreset(0);
			Check(Low.Backdrop == 0.0f && Low.Fisheye == 0.0f && Low.Chroma == 0.0f && Low.Vignette == 0.0f && Low.Grain == 0.0f
				&& Low.Grade == 0.0f && Low.BloomScale == 1.0f && Low.CameraFeel == 0.0f, TEXT("Low preset disables every cinematic extra"));
			bool bMono = true;
			for (int32 i = 1; i <= 3; ++i)
			{
				const FPreset& P = GetPreset(i);
				bMono &= P.Backdrop == 1.0f && P.CameraFeel == 1.0f && P.Fisheye > 0.0f && P.Grade > 0.0f && P.BloomScale >= 1.0f && P.Vignette > 0.0f;
				if (i > 1)
				{
					const FPreset& Q = GetPreset(i - 1);
					bMono &= P.Fisheye >= Q.Fisheye && P.Chroma >= Q.Chroma && P.Grain >= Q.Grain && P.Grade >= Q.Grade && P.BloomScale >= Q.BloomScale;
				}
			}
			Check(bMono, TEXT("Medium/High/Ultra presets enable backdrop + lens, strengths monotonic"));
			Check(GetPreset(2).Grain > 0.0f && GetPreset(1).Grain == 0.0f, TEXT("film grain only from High preset (Medium keeps the clarity contract)"));
			Check(GetPreset(-5).Fisheye == Low.Fisheye && GetPreset(99).Fisheye == GetPreset(3).Fisheye, TEXT("preset index clamped to 0..3"));
			{
				const float Tbl[4] = { 0.0f, 0.5f, 0.6f, 0.7f };
				Check(Near(ResolveAuto(0.25f, Tbl), 0.25f, 1e-6f) && Near(ResolveAuto(0.0f, Tbl), 0.0f, 1e-6f), TEXT("ResolveAuto: explicit value wins (incl. 0 = off)"));
				const float R = ResolveAuto(-1.0f, Tbl);
				Check(R == Tbl[GetQualityPresetIndex()] && R >= 0.0f, TEXT("ResolveAuto: negative = auto by active quality preset"));
			}
		}

		// 8-9: golden curve + backdrop states.
		{
			Check(Near(GoldenAmountFromElevation(2.0f), 1.0f, 1e-5f) && GoldenAmountFromElevation(45.0f) == 0.0f
				&& GoldenAmountFromElevation(-30.0f) == 0.0f && GoldenAmountFromElevation(7.5f) > 0.0f && GoldenAmountFromElevation(7.5f) < 1.0f,
				TEXT("golden amount peaks at 2 deg sun elevation and is 0 far from it"));
			FBackdropParams P;
			const FBackdropState Day = EvalBackdrop(45.0f, 0.0f, 0.0f, P);
			Check(Day.SunsetBlend == 0.0f && Day.NightBlend == 0.0f && Near(Day.Brightness, P.DayBrightness, 1e-3f) && SameColor(Day.Tint, P.DayTint, 1e-4f),
				TEXT("backdrop day: day cubemap, day brightness, day tint"));
			const FBackdropState Sunset = EvalBackdrop(2.0f, 0.0f, 1.0f, P);
			Check(Near(Sunset.SunsetBlend, 1.0f, 1e-4f) && Sunset.NightBlend == 0.0f && Near(Sunset.Brightness, P.SunsetBrightness, 1e-3f) && SameColor(Sunset.Tint, P.SunsetTint, 1e-4f),
				TEXT("backdrop sunset: sunset cubemap, sunset brightness, warm tint"));
			const FBackdropState Night = EvalBackdrop(-30.0f, 1.0f, 0.0f, P);
			Check(Near(Night.NightBlend, 1.0f, 1e-4f) && Night.SunsetBlend == 0.0f && Near(Night.Brightness, P.NightBrightness, 1e-3f) && SameColor(Night.Tint, P.NightTint, 1e-4f),
				TEXT("backdrop night: night brightness, navy tint, no sunset cubemap"));
		}

		// Backdrop continuity across a full 24 h cycle (1-minute steps).
		{
			FBackdropParams P;
			const int32 Steps = 24 * 60;
			float PrevB = 0.0f;
			FLinearColor PrevT(0, 0, 0, 1);
			float MaxRelB = 0.0f;
			float MaxTintDelta = 0.0f;
			float MaxHour = -1.0f;
			float MaxPrevB = 0.0f, MaxCurB = 0.0f;
			bool bOk = true;
			for (int32 i = 0; i <= Steps; ++i)
			{
				const float H = FMath::Fmod(i / 60.0f, 24.0f);
				const float Elev = ExoTime::GetSunElevationDegrees(H);
				const float NightAmt = 1.0f - FMath::SmoothStep(-10.0f, 2.0f, Elev);
				const float Golden = GoldenAmountFromElevation(Elev);
				const FBackdropState S = EvalBackdrop(Elev, NightAmt, Golden, P);
				bOk &= FMath::IsFinite(S.Brightness) && S.Brightness >= 0.0f && S.SunsetBlend >= 0.0f && S.SunsetBlend <= 1.0f
					&& S.NightBlend >= 0.0f && S.NightBlend <= 1.0f && S.Tint.R >= 0.0f && S.Tint.B <= 4.0f;
				// Night <= day brightness, sunset between.
				bOk &= S.Brightness <= P.DayBrightness + 1e-3f && S.Brightness >= P.NightBrightness - 1e-3f;
				if (i > 0)
				{
					const float RelB = FMath::Abs(S.Brightness - PrevB) / FMath::Max(FMath::Max(S.Brightness, PrevB), 1.0f);
					if (RelB > MaxRelB) { MaxRelB = RelB; MaxHour = H; MaxPrevB = PrevB; MaxCurB = S.Brightness; }
					MaxTintDelta = FMath::Max(MaxTintDelta, FMath::Max3(FMath::Abs(S.Tint.R - PrevT.R), FMath::Abs(S.Tint.G - PrevT.G), FMath::Abs(S.Tint.B - PrevT.B)));
				}
				PrevB = S.Brightness;
				PrevT = S.Tint;
			}
			// 1 game minute = 50 real seconds at the default 20-minute day: a <= 45 % brightness ratio / <= 0.12 tint step
			// per game minute is a smooth twilight fade (log-space brightness ramp over the 0.15..0.95 night blend).
			(void)MaxHour; (void)MaxPrevB; (void)MaxCurB;
			Check(bOk && MaxRelB < 0.45f && MaxTintDelta < 0.12f, TEXT("backdrop modulation is continuous, clamped and in range over 24 h"));
		}

		// 10-12: grade + composed post.
		{
			const FGradeState Zero = EvalGrade(0.0f, 0.0f, 0.0f);
			Check(Near(Zero.SaturationMul, 1.0f, 1e-6f) && Near(Zero.ContrastMul, 1.0f, 1e-6f) && Near(Zero.WhiteTempDelta, 0.0f, 1e-6f) && SameColor(Zero.MidtoneGain, FLinearColor::White, 1e-6f),
				TEXT("grade amount 0 is exactly neutral"));
			const FGradeState Gold = EvalGrade(1.0f, 0.0f, 1.0f);
			const FGradeState Night = EvalGrade(0.0f, 1.0f, 1.0f);
			const FGradeState DayG = EvalGrade(0.0f, 0.0f, 1.0f);
			Check(Gold.WhiteTempDelta < -100.0f && Night.WhiteTempDelta > 100.0f && Near(DayG.WhiteTempDelta, 0.0f, 1e-3f)
				&& DayG.SaturationMul > 1.02f && DayG.SaturationMul < 1.06f && DayG.ContrastMul > 1.01f && DayG.ContrastMul < 1.06f,
				TEXT("grade: subtle day lift, warmer golden hour, cooler night"));
			Check(Gold.MidtoneGain.R > Gold.MidtoneGain.B && Night.MidtoneGain.B > Night.MidtoneGain.R, TEXT("grade: midtone tint warm at golden hour, cool at night"));
			// Compose on top of an UNDERWATER environment state: env values must survive.
			FComposedPost Under;
			Under.Saturation = 0.72f;
			Under.Contrast = 0.86f;
			Under.Vignette = 0.48f;
			Under.Bloom = 0.10f;
			Under.Grain = 0.0f;
			Under.WhiteTemp = 6300.0f;
			const FComposedPost Out = ComposePost(Under, Zero, 0.26f, 1.12f, 0.0f);
			Check(Near(Out.Saturation, 0.72f, 1e-5f) && Near(Out.Contrast, 0.86f, 1e-5f) && Near(Out.Vignette, 0.48f, 1e-5f) && Near(Out.Bloom, 0.112f, 1e-4f),
				TEXT("compose: underwater saturation/contrast/vignette preserved, bloom scaled"));
			FComposedPost DayBase;
			DayBase.Saturation = 1.04f; DayBase.Contrast = 1.10f; DayBase.Vignette = 0.12f; DayBase.Bloom = 0.15f; DayBase.WhiteTemp = 6300.0f;
			const FComposedPost DayOut = ComposePost(DayBase, DayG, 0.26f, 1.12f, 0.0f);
			Check(Near(DayOut.Vignette, 0.26f, 1e-5f) && DayOut.Saturation > 1.07f && DayOut.Saturation < 1.09f && DayOut.Bloom > 0.16f && DayOut.Bloom < 0.18f && DayOut.Grain == 0.0f,
				TEXT("compose: day vignette floor, mild saturation/contrast/bloom lift"));
			const FComposedPost GrainOut = ComposePost(DayBase, DayG, 0.26f, 1.12f, 0.14f);
			FComposedPost ExtremeBase = DayBase;
			ExtremeBase.Bloom = 1.9f; ExtremeBase.Grain = 0.95f; ExtremeBase.WhiteTemp = 14900.0f;
			const FGradeState ExtremeGrade = EvalGrade(1.0f, 0.0f, 2.0f);
			const FComposedPost Ex = ComposePost(ExtremeBase, ExtremeGrade, 5.0f, 9.0f, 5.0f);
			Check(Near(GrainOut.Grain, 0.14f, 1e-5f) && Ex.Vignette >= 0.0f && Ex.Vignette <= 1.0f && Ex.Grain <= 1.0f && Ex.Bloom <= 2.0f
				&& Ex.WhiteTemp >= 1500.0f && Ex.WhiteTemp <= 15000.0f && FMath::IsFinite(Ex.Saturation) && FMath::IsFinite(Ex.Contrast),
				TEXT("compose: grain adds to env value, all outputs clamped & finite"));
		}

		// 13-18: camera feel integrator.
		{
			// Rest state.
			{
				FCameraFeelState S;
				ResetCameraFeel(S);
				FCameraFeelInput In;
				In.DeltaSeconds = 1.0f / 60.0f;
				In.bActive = false;
				for (int32 i = 0; i < 90; ++i) { UpdateCameraFeel(S, In); }
				Check(Near(S.RollDeg, 0.0f, 1e-4f) && Near(S.OffsetZCm, 0.0f, 1e-4f) && Near(S.FovOffsetDeg, 0.0f, 1e-4f), TEXT("camera feel: inactive input rests at zero"));
			}
			// Strafe lean direction + bound.
			{
				FCameraFeelState S;
				ResetCameraFeel(S);
				FCameraFeelInput In;
				In.DeltaSeconds = 1.0f / 60.0f;
				In.bGrounded = true;
				In.MaxWalkSpeed = 600.0f;
				In.LateralSpeed = 300.0f;
				for (int32 i = 0; i < 120; ++i) { UpdateCameraFeel(S, In); }
				const float RollRight = S.RollDeg;
				In.LateralSpeed = -300.0f;
				for (int32 i = 0; i < 240; ++i) { UpdateCameraFeel(S, In); }
				const float RollLeft = S.RollDeg;
				Check(RollRight > 0.5f && RollRight <= FeelMaxRollDeg + 1e-4f && RollLeft < -0.5f && RollLeft >= -FeelMaxRollDeg - 1e-4f,
					TEXT("camera feel: strafe lean follows strafe direction and stays within bound"));
			}
			// Sprint FOV kick + bounds + smoothness over a long mixed run.
			{
				FCameraFeelState S;
				ResetCameraFeel(S);
				FCameraFeelInput In;
				In.DeltaSeconds = 1.0f / 60.0f;
				In.MaxWalkSpeed = 900.0f;
				In.bGrounded = true;
				In.bSprinting = true;
				In.ForwardSpeed = 880.0f;
				In.LateralSpeed = 250.0f;
				for (int32 i = 0; i < 120; ++i) { UpdateCameraFeel(S, In); }
				const float Fov = S.FovOffsetDeg;
				Check(Fov > 3.0f && Fov <= FeelSprintFovKickDeg + 1e-4f, TEXT("camera feel: sprint kicks FOV within [3..4] deg"));
			}
			{
				FCameraFeelState S;
				ResetCameraFeel(S);
				FCameraFeelInput In;
				In.MaxWalkSpeed = 600.0f;
				In.bActive = true;
				float PrevRoll = 0.0f, PrevZ = 0.0f, PrevFov = 0.0f;
				float MaxRoll = 0.0f, MaxAbsZ = 0.0f, MaxFov = 0.0f;
				float MaxDRoll = 0.0f, MaxDZ = 0.0f, MaxDFov = 0.0f;
				bool bFinite = true;
				FRandomStream Rng(58123);
				for (int32 i = 0; i < 1200; ++i)
				{
					const float T = i / 60.0f;
					In.DeltaSeconds = (i == 500) ? 0.5f : (1.0f / 60.0f);
					In.bGrounded = !(T > 8.0f && T < 8.6f);
					In.FallSpeed = In.bGrounded ? 0.0f : 1400.0f;
					In.bSprinting = T > 2.0f && T < 10.0f;
					In.bSwimming = T > 12.0f && T < 13.0f;
					In.LateralSpeed = 600.0f * FMath::Sin(T * 2.1f) + Rng.FRandRange(-40.0f, 40.0f);
					In.ForwardSpeed = 600.0f * (0.5f + 0.5f * FMath::Cos(T * 1.3f));
					In.bActive = !(T > 15.0f && T < 16.0f);
					UpdateCameraFeel(S, In);
					bFinite &= FMath::IsFinite(S.RollDeg) && FMath::IsFinite(S.OffsetZCm) && FMath::IsFinite(S.FovOffsetDeg) && FMath::IsFinite(S.BobPhase);
					MaxRoll = FMath::Max(MaxRoll, FMath::Abs(S.RollDeg));
					MaxAbsZ = FMath::Max(MaxAbsZ, FMath::Abs(S.OffsetZCm));
					MaxFov = FMath::Max(MaxFov, FMath::Abs(S.FovOffsetDeg));
					MaxDRoll = FMath::Max(MaxDRoll, FMath::Abs(S.RollDeg - PrevRoll));
					MaxDZ = FMath::Max(MaxDZ, FMath::Abs(S.OffsetZCm - PrevZ));
					MaxDFov = FMath::Max(MaxDFov, FMath::Abs(S.FovOffsetDeg - PrevFov));
					PrevRoll = S.RollDeg; PrevZ = S.OffsetZCm; PrevFov = S.FovOffsetDeg;
				}
				Check(bFinite && MaxRoll <= FeelMaxRollDeg + 1e-3f && MaxAbsZ <= FeelOffsetZClampCm + 1e-3f && MaxFov <= FeelSprintFovKickDeg + 1e-3f,
					TEXT("camera feel: roll / Z / FOV offsets stay bounded and finite over a mixed 20 s run"));
				Check(MaxDRoll < 0.25f && MaxDZ < 1.5f && MaxDFov < 0.35f, TEXT("camera feel: per-frame steps are smooth (no pops, 0.5 s hitch clamped)"));
			}
			// Landing dip + recovery.
			{
				FCameraFeelState S;
				ResetCameraFeel(S);
				FCameraFeelInput In;
				In.DeltaSeconds = 1.0f / 60.0f;
				In.bActive = true;
				In.bGrounded = false;
				In.FallSpeed = 1200.0f;
				for (int32 i = 0; i < 30; ++i) { UpdateCameraFeel(S, In); }
				In.bGrounded = true;
				In.FallSpeed = 0.0f;
				float MinZ = 0.0f;
				for (int32 i = 0; i < 30; ++i) { UpdateCameraFeel(S, In); MinZ = FMath::Min(MinZ, S.OffsetZCm); }
				for (int32 i = 0; i < 180; ++i) { UpdateCameraFeel(S, In); }
				Check(MinZ < -1.0f && MinZ >= -FeelOffsetZClampCm - 1e-3f && FMath::Abs(S.OffsetZCm) < 0.05f && FMath::Abs(S.DipCm) < 0.02f,
					TEXT("camera feel: landing dips the view then springs back to rest"));
			}
			// Gentle walk (no sprint) keeps offsets tiny.
			{
				FCameraFeelState S;
				ResetCameraFeel(S);
				FCameraFeelInput In;
				In.DeltaSeconds = 1.0f / 60.0f;
				In.bActive = true;
				In.bGrounded = true;
				In.MaxWalkSpeed = 420.0f;
				In.ForwardSpeed = 420.0f;
				float MaxZ = 0.0f;
				for (int32 i = 0; i < 240; ++i) { UpdateCameraFeel(S, In); MaxZ = FMath::Max(MaxZ, FMath::Abs(S.OffsetZCm)); }
				Check(MaxZ > 0.1f && MaxZ < 1.8f && Near(S.FovOffsetDeg, 0.0f, 1e-4f) && Near(S.RollDeg, 0.0f, 1e-4f),
					TEXT("camera feel: walking gives a subtle step bob without FOV/roll"));
			}
		}

		OutPass.Add(FString::Printf(TEXT("Cine: %d checks passed"), PassCount));
		(void)FailCount;
	}
}

// QA helper: run the pure Stage 5.8 ExoCine self-tests from the console (`Exo.Cine.SelfTest`), e.g. headless via
// unreal.SystemLibrary.execute_console_command(None, "Exo.Cine.SelfTest"). The canonical run is still the integrator's
// ExoSelfTest commandlet calling ExoCine::SelfTests(Pass, Fail).
static FAutoConsoleCommand GCmdExoCineSelfTest(
	TEXT("Exo.Cine.SelfTest"),
	TEXT("Runs the Stage 5.8 ExoCine pure self-tests (lens mapping, presets, backdrop/grade curves, camera feel) and logs pass/fail."),
	FConsoleCommandDelegate::CreateLambda([]()
	{
		TArray<FString> CinePass, CineFail;
		ExoCine::SelfTests(CinePass, CineFail);
		for (const FString& L : CinePass)
		{
			UE_LOG(LogExoRender, Display, TEXT("[ExoCineSelfTest] PASS %s"), *L);
		}
		for (const FString& L : CineFail)
		{
			UE_LOG(LogExoRender, Error, TEXT("[ExoCineSelfTest] FAIL %s"), *L);
		}
		UE_LOG(LogExoRender, Display, TEXT("[ExoCineSelfTest] DONE pass=%d fail=%d"), CinePass.Num(), CineFail.Num());
	}));

// ============================================================================
// AExoHDRBackdrop
// ============================================================================
AExoHDRBackdrop::AExoHDRBackdrop()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.bStartWithTickEnabled = true;
	PrimaryActorTick.TickGroup = TG_PostUpdateWork;
	SphereComponent = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("BackdropSphere"));
	SetRootComponent(SphereComponent);
	SphereComponent->SetMobility(EComponentMobility::Movable);
	SphereComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	SphereComponent->SetGenerateOverlapEvents(false);
	SphereComponent->SetCastShadow(false);
	SphereComponent->bAffectDistanceFieldLighting = false;
	SphereComponent->bAffectDynamicIndirectLighting = false;
	SphereComponent->bReceivesDecals = false;
	SphereComponent->bUseAsOccluder = false;
	SphereComponent->SetCanEverAffectNavigation(false);
	SphereComponent->SetVisibleInRayTracing(false);
	SphereComponent->bVisibleInRealTimeSkyCaptures = false;
	SphereComponent->bVisibleInReflectionCaptures = false;
	SphereComponent->SetRenderCustomDepth(false);
	SphereComponent->SetVisibility(false);
}

AExoHDRBackdrop* AExoHDRBackdrop::EnsureForWorld(UWorld* World)
{
	if (!World || World->IsNetMode(NM_DedicatedServer))
	{
		return nullptr;
	}
	for (TActorIterator<AExoHDRBackdrop> It(World); It; ++It)
	{
		It->InitBackdrop();
		return *It;
	}
	AExoHDRBackdrop* Backdrop = World->SpawnActor<AExoHDRBackdrop>(AExoHDRBackdrop::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, MakeCineSpawnParams());
	if (Backdrop)
	{
		Backdrop->InitBackdrop();
	}
	return Backdrop;
}

void AExoHDRBackdrop::InitBackdrop()
{
	if (bInitialized)
	{
		return;
	}
	bInitialized = true;
	UWorld* World = GetWorld();
	if (!World || World->IsNetMode(NM_DedicatedServer))
	{
		return;
	}
	// Same far-clip guard as AExoStarDome: 30 km, so the 20 km sphere (and the 7.5 km star dome / 9 km moon in front of it) stay inside the frustum.
	if (IConsoleVariable* FarClip = IConsoleManager::Get().FindConsoleVariable(TEXT("r.SetFarClipPlane")))
	{
		if (FarClip->GetFloat() < 3000000.0f)
		{
			FarClip->Set(3000000.0f, ECVF_SetByConsole);
		}
	}
	SphereMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Game/Sky/SM_SkyDome.SM_SkyDome"));
	SkyMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Exo/Cine/M_ExoCineSky.M_ExoCineSky"));
	if (!SphereMesh || !SkyMaterial)
	{
		UE_LOG(LogExoRender, Warning, TEXT("ExoCine: HDR backdrop disabled, missing assets (mesh %s, material %s). Run Scripts/cine/build_cine_assets.py."),
			SphereMesh ? TEXT("ok") : TEXT("MISSING"), SkyMaterial ? TEXT("ok") : TEXT("MISSING"));
		return;
	}
	SphereComponent->SetStaticMesh(SphereMesh);
	SkyMID = UMaterialInstanceDynamic::Create(SkyMaterial, this);
	SphereComponent->SetMaterial(0, SkyMID);
	// SM_SkyDome is a UV sphere of radius 100 cm -> scale 20000 = 20 km radius.
	const float Scale = RadiusCm / 100.0f;
	SphereComponent->SetRelativeScale3D(FVector(Scale));
	SphereComponent->SetBoundsScale(1.5f);
	// Main pass only: no depth pre-pass / dynamic shadows / velocity (the sky does not move in screen space).
	SphereComponent->SetVisibility(false);
	SphereComponent->bUseAsOccluder = false;
	bShown = false;

	UE_LOG(LogExoRender, Log, TEXT("ExoCine: HDR backdrop initialized (sphere radius %.1f km, material /Game/Exo/Cine/M_ExoCineSky, cubes T_ExoHDRDay + T_ExoHDRSunset)."),
		RadiusCm * 0.00001f);
	RefreshBackdrop(true);
}

void AExoHDRBackdrop::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (!bInitialized)
	{
		InitBackdrop();
	}
	UWorld* World = GetWorld();
	if (!World || !SkyMID || !SphereComponent)
	{
		return;
	}

	// Follow the active camera exactly (the sphere is 20 km in radius, so the view is always from its centre).
	FVector CamLoc = FVector::ZeroVector;
	bool bHasCam = false;
	if (APlayerController* PC = World->GetFirstPlayerController())
	{
		if (PC->PlayerCameraManager)
		{
			CamLoc = PC->PlayerCameraManager->GetCameraLocation();
			bHasCam = true;
		}
		else if (PC->GetPawn())
		{
			CamLoc = PC->GetPawn()->GetActorLocation();
			bHasCam = true;
		}
	}
	if (!bHasCam)
	{
		if (bShown)
		{
			bShown = false;
			SphereComponent->SetVisibility(false);
		}
		return;
	}
	if (FVector::DistSquared(CamLoc, LastCamLoc) > 1.0)
	{
		LastCamLoc = CamLoc;
		SetActorLocation(CamLoc, false, nullptr, ETeleportType::TeleportPhysics);
	}

	RefreshTimer += DeltaSeconds;
	if (RefreshTimer >= 0.2f)
	{
		RefreshTimer = 0.0f;
		RefreshBackdrop(false);
	}
}

void AExoHDRBackdrop::RefreshBackdrop(bool bForce)
{
	if (!bInitialized)
	{
		return;
	}
	if (!SkyMID || !SphereComponent)
	{
		return;
	}
	const int32 PresetIdx = ExoCine::GetQualityPresetIndex();
	const ExoCine::FPreset& Preset = ExoCine::GetPreset(PresetIdx);
	(void)Preset;
	const float BackdropOn = ExoCine::ResolveAuto(static_cast<float>(CVarExoCineBackdrop.GetValueOnGameThread()), GBackdropAuto);
	const float MasterOn = CVarExoCineEnable.GetValueOnGameThread() != 0 ? 1.0f : 0.0f;
	const bool bWant = BackdropOn > 0.5f && MasterOn > 0.5f;
	if (bWant != bShown || bForce)
	{
		bShown = bWant;
		SphereComponent->SetVisibility(bShown);
	}
	if (!bWant)
	{
		return;
	}

	// Clock state from the environment rig (public getters, no edits to AExoWorldEnvironment). Fallback = neutral day.
	float Elev = 45.0f;
	float NightAmt = 0.0f;
	float GoldenAmt = 0.0f;
	if (AExoWorldEnvironment* Env = FindEnv(GetWorld(), EnvPtr))
	{
		Elev = Env->GetSunElevationDegrees();
		NightAmt = Env->GetNightAmount01();
		GoldenAmt = ExoCine::GoldenAmountFromElevation(Elev);
	}

	ExoCine::FBackdropParams P;
	P.DayBrightness = FMath::Clamp(CVarExoCineBackdropDay.GetValueOnGameThread(), 0.0f, 1.0e6f);
	P.SunsetBrightness = FMath::Clamp(CVarExoCineBackdropSunset.GetValueOnGameThread(), 0.0f, 1.0e6f);
	P.NightBrightness = FMath::Clamp(CVarExoCineBackdropNight.GetValueOnGameThread(), 0.0f, 1.0e6f);
	P.DayTint = ParseTint(CVarExoCineBackdropTintDay.GetValueOnGameThread(), P.DayTint);
	P.SunsetTint = ParseTint(CVarExoCineBackdropTintSunset.GetValueOnGameThread(), P.SunsetTint);
	P.NightTint = ParseTint(CVarExoCineBackdropTintNight.GetValueOnGameThread(), P.NightTint);
	P.Saturation = FMath::Clamp(CVarExoCineBackdropSaturation.GetValueOnGameThread(), 0.0f, 2.0f);

	ExoCine::FBackdropState St = ExoCine::EvalBackdrop(Elev, NightAmt, GoldenAmt, P);

	// Quantised push: skip MID writes unless a value actually changed.
	const float QBright = St.Brightness >= 100.0f ? Quantize(St.Brightness, 1.0f) : Quantize(St.Brightness, 0.01f);
	const float QSunset = Quantize(St.SunsetBlend, 0.01f);
	const float QNight = Quantize(St.NightBlend, 0.01f);
	const float QSat = Quantize(St.Saturation, 0.01f);
	const float QYaw = Quantize(CVarExoCineBackdropYaw.GetValueOnGameThread(), 0.25f);
	const float QPitch = Quantize(CVarExoCineBackdropPitch.GetValueOnGameThread(), 0.25f);
	const FLinearColor QTint(Quantize(St.Tint.R, 0.005f), Quantize(St.Tint.G, 0.005f), Quantize(St.Tint.B, 0.005f), 1.0f);

	if (bForce || !FMath::IsNearlyEqual(QBright, LastBrightness, 1e-4f))
	{
		SkyMID->SetScalarParameterValue(TEXT("Brightness"), QBright);
		LastBrightness = QBright;
	}
	if (bForce || !FMath::IsNearlyEqual(QSunset, LastSunsetBlend, 1e-4f))
	{
		SkyMID->SetScalarParameterValue(TEXT("SunsetBlend"), QSunset);
		LastSunsetBlend = QSunset;
	}
	if (bForce || !FMath::IsNearlyEqual(QSat, LastSaturation, 1e-4f))
	{
		SkyMID->SetScalarParameterValue(TEXT("Saturation"), QSat);
		LastSaturation = QSat;
	}
	if (bForce || !FMath::IsNearlyEqual(QYaw, LastYaw, 1e-4f))
	{
		SkyMID->SetScalarParameterValue(TEXT("YawDeg"), QYaw);
		LastYaw = QYaw;
	}
	if (bForce || !FMath::IsNearlyEqual(QPitch, LastPitch, 1e-4f))
	{
		SkyMID->SetScalarParameterValue(TEXT("PitchDeg"), QPitch);
		LastPitch = QPitch;
	}
	if (bForce || !SameColor(QTint, LastTint, 1e-4f))
	{
		SkyMID->SetVectorParameterValue(TEXT("Tint"), QTint);
		LastTint = QTint;
	}
	LastNightBlend = QNight; // diagnostic only (folded into Brightness / Tint).
}

// ============================================================================
// UExoCineSubsystem
// ============================================================================
bool UExoCineSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

UExoCineSubsystem* UExoCineSubsystem::Get(const UObject* WorldContextObject)
{
	UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
	return World ? World->GetSubsystem<UExoCineSubsystem>() : nullptr;
}

void UExoCineSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	bWorldBegun = false;
}

void UExoCineSubsystem::OnWorldBeginPlay(UWorld& InWorld)
{
	Super::OnWorldBeginPlay(InWorld);
	if (InWorld.IsNetMode(NM_DedicatedServer))
	{
		return; // dedicated servers render nothing
	}
	bWorldBegun = true;
	BackdropPtr = AExoHDRBackdrop::EnsureForWorld(&InWorld);
	RefreshAll(true);
	UE_LOG(LogExoRender, Log, TEXT("ExoCine: subsystem active (preset %d, backdrop %s, lens material %s)."),
		ExoCine::GetQualityPresetIndex(), BackdropPtr.IsValid() ? TEXT("spawned") : TEXT("missing"),
		LensMaterial ? TEXT("ready") : TEXT("lazy"));
}

void UExoCineSubsystem::Deinitialize()
{
	DetachLens();
	ClearFeelCamera();
	CineVolume = nullptr;
	LensMID = nullptr;
	LensMaterial = nullptr;
	EnvPtr = nullptr;
	EnvVolumePtr = nullptr;
	BackdropPtr = nullptr;
	bWorldBegun = false;
	Super::Deinitialize();
}

TStatId UExoCineSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UExoCineSubsystem, STATGROUP_Tickables);
}

bool UExoCineSubsystem::IsTickable() const
{
	return bWorldBegun && !IsTemplate();
}

void UExoCineSubsystem::RefreshNow()
{
	RefreshAll(true);
}

void UExoCineSubsystem::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
	UWorld* World = GetWorld();
	if (!bWorldBegun || !World || World->IsNetMode(NM_DedicatedServer))
	{
		return;
	}
	// Camera feel: pure view-space additive offset, per-frame but trivial (a handful of floats).
	ApplyCameraFeel(DeltaTime);
	// Everything else (cvars, PP grade, lens MID, backdrop): <= 5 Hz.
	RefreshAccum += FMath::Clamp(DeltaTime, 0.0f, 0.25f);
	if (RefreshAccum >= 0.2f)
	{
		RefreshAccum = 0.0f;
		RefreshAll(false);
	}
}

void UExoCineSubsystem::RefreshAll(bool bForce)
{
	RefreshPostVolume(bForce);
	RefreshLens(bForce);
	if (!BackdropPtr.IsValid())
	{
		if (UWorld* World = GetWorld())
		{
			BackdropPtr = AExoHDRBackdrop::EnsureForWorld(World);
		}
	}
	if (AExoHDRBackdrop* Backdrop = BackdropPtr.Get())
	{
		Backdrop->RefreshBackdrop(bForce);
	}
}

void UExoCineSubsystem::RefreshPostVolume(bool bForce)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	if (!CineVolume)
	{
		CineVolume = World->SpawnActor<APostProcessVolume>(APostProcessVolume::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, MakeCineSpawnParams());
		if (!CineVolume)
		{
			return;
		}
		CineVolume->bEnabled = false;
		CineVolume->bUnbound = true;
		CineVolume->BlendWeight = 1.0f;
		// Priority 2 > environment volume (Priority 1): our overridden fields win, every other field still comes from the env volume.
		CineVolume->Priority = 2.0f;
	}

	const bool bMasterOn = CVarExoCineEnable.GetValueOnGameThread() != 0;
	const ExoCine::FPreset& P0 = ExoCine::GetPreset(0);
	const ExoCine::FPreset& P1 = ExoCine::GetPreset(1);
	const ExoCine::FPreset& P2 = ExoCine::GetPreset(2);
	const ExoCine::FPreset& P3 = ExoCine::GetPreset(3);
	const float AutoVignette[4] = { P0.Vignette, P1.Vignette, P2.Vignette, P3.Vignette };
	const float AutoGrain[4] = { P0.Grain, P1.Grain, P2.Grain, P3.Grain };
	const float AutoGrade[4] = { P0.Grade, P1.Grade, P2.Grade, P3.Grade };
	const float AutoBloom[4] = { P0.BloomScale, P1.BloomScale, P2.BloomScale, P3.BloomScale };

	const float VignetteCine = FMath::Clamp(ExoCine::ResolveAuto(CVarExoCineVignette.GetValueOnGameThread(), AutoVignette), 0.0f, 1.0f);
	const float GrainCine = FMath::Clamp(ExoCine::ResolveAuto(CVarExoCineGrain.GetValueOnGameThread(), AutoGrain), 0.0f, 1.0f);
	const float GradeAmt = FMath::Clamp(ExoCine::ResolveAuto(CVarExoCineGrade.GetValueOnGameThread(), AutoGrade), 0.0f, 2.0f);
	const float BloomScale = FMath::Clamp(ExoCine::ResolveAuto(CVarExoCineBloomScale.GetValueOnGameThread(), AutoBloom), 0.0f, 2.0f);
	EffectiveVignette = VignetteCine;

	const bool bActive = bMasterOn && (VignetteCine > 0.001f || GrainCine > 0.001f || GradeAmt > 0.001f || FMath::Abs(BloomScale - 1.0f) > 0.001f);
	if (!bActive)
	{
		if (CineVolume->bEnabled)
		{
			CineVolume->bEnabled = false;
		}
		bCineActive = false;
		bPostValid = false;
		return;
	}
	if (!CineVolume->bEnabled)
	{
		CineVolume->bEnabled = true;
	}
	bCineActive = true;

	// Compose on top of the environment's LIVE post-process values (day/night, underwater, pressure, interior caps).
	AExoWorldEnvironment* Env = FindEnv(World, EnvPtr);
	APostProcessVolume* EnvPP = Env ? Env->GetPostProcess() : nullptr;
	if (!EnvPP)
	{
		EnvVolumePtr = nullptr;
		return; // rig not built yet; keep the last pushed state (or none)
	}
	EnvVolumePtr = EnvPP;
	const FPostProcessSettings& E = EnvPP->Settings;

	ExoCine::FComposedPost Base;
	Base.Saturation = E.ColorSaturation.X > 0.01 ? E.ColorSaturation.X : 1.0f;
	Base.Contrast = E.ColorContrast.X > 0.01 ? E.ColorContrast.X : 1.0f;
	Base.Vignette = FMath::Max(E.VignetteIntensity, 0.0f);
	Base.Bloom = FMath::Max(E.BloomIntensity, 0.0f);
	Base.Grain = FMath::Max(E.FilmGrainIntensity, 0.0f);
	Base.WhiteTemp = E.WhiteTemp > 100.0f ? E.WhiteTemp : 6500.0f;

	const float Elev = Env->GetSunElevationDegrees();
	const float NightAmt = Env->GetNightAmount01();
	const float GoldenAmt = ExoCine::GoldenAmountFromElevation(Elev);
	const ExoCine::FGradeState Grade = ExoCine::EvalGrade(GoldenAmt, NightAmt, GradeAmt);
	const ExoCine::FComposedPost Out = ExoCine::ComposePost(Base, Grade, VignetteCine, BloomScale, GrainCine);

	// Quantise so tiny env changes do not cause per-tick writes.
	ExoCine::FComposedPost Q;
	Q.Saturation = Quantize(Out.Saturation, 0.002f);
	Q.Contrast = Quantize(Out.Contrast, 0.002f);
	Q.Vignette = Quantize(Out.Vignette, 0.002f);
	Q.Bloom = Quantize(Out.Bloom, 0.002f);
	Q.Grain = Quantize(Out.Grain, 0.002f);
	Q.WhiteTemp = Quantize(Out.WhiteTemp, 5.0f);
	Q.MidtoneGain = FLinearColor(Quantize(Out.MidtoneGain.R, 0.002f), Quantize(Out.MidtoneGain.G, 0.002f), Quantize(Out.MidtoneGain.B, 0.002f), 1.0f);

	const bool bSame = bPostValid && !bForce
		&& FMath::IsNearlyEqual(Q.Saturation, LastPost.Saturation, 1e-4f)
		&& FMath::IsNearlyEqual(Q.Contrast, LastPost.Contrast, 1e-4f)
		&& FMath::IsNearlyEqual(Q.Vignette, LastPost.Vignette, 1e-4f)
		&& FMath::IsNearlyEqual(Q.Bloom, LastPost.Bloom, 1e-4f)
		&& FMath::IsNearlyEqual(Q.Grain, LastPost.Grain, 1e-4f)
		&& FMath::IsNearlyEqual(Q.WhiteTemp, LastPost.WhiteTemp, 1e-4f)
		&& SameColor(Q.MidtoneGain, LastPost.MidtoneGain, 1e-4f);
	if (bSame)
	{
		return;
	}
	LastPost = Q;
	bPostValid = true;

	FPostProcessSettings& S = CineVolume->Settings;
	S.bOverride_ColorSaturation = true;
	S.ColorSaturation = FVector4(Q.Saturation, Q.Saturation, Q.Saturation, 1.0);
	S.bOverride_ColorContrast = true;
	S.ColorContrast = FVector4(Q.Contrast, Q.Contrast, Q.Contrast, 1.0);
	S.bOverride_VignetteIntensity = true;
	S.VignetteIntensity = Q.Vignette;
	S.bOverride_BloomIntensity = true;
	S.BloomIntensity = Q.Bloom;
	S.bOverride_FilmGrainIntensity = true;
	S.FilmGrainIntensity = Q.Grain;
	S.bOverride_WhiteTemp = true;
	S.WhiteTemp = Q.WhiteTemp;
	S.bOverride_ColorGainMidtones = true;
	S.ColorGainMidtones = FVector4(Q.MidtoneGain.R, Q.MidtoneGain.G, Q.MidtoneGain.B, 1.0);

	if (!bLoggedFirstPush)
	{
		bLoggedFirstPush = true;
		UE_LOG(LogExoRender, Log, TEXT("ExoCine: PP layer active (vignette %.2f, sat x%.3f, contrast x%.3f, bloom x%.2f, grain +%.2f, whiteTemp %+.0f K; env base vig %.2f sat %.2f con %.2f)."),
			VignetteCine, Grade.SaturationMul, Grade.ContrastMul, BloomScale, GrainCine, Grade.WhiteTempDelta, Base.Vignette, Base.Saturation, Base.Contrast);
	}
}

void UExoCineSubsystem::DetachLens()
{
	if (UCameraComponent* Old = LensCam.Get())
	{
		Old->PostProcessSettings.WeightedBlendables.Array.RemoveAll([this](const FWeightedBlendable& B)
		{
			return B.Object == LensMID;
		});
		Old->PostProcessBlendWeight = 0.0f;
	}
	LensCam = nullptr;
}

void UExoCineSubsystem::RefreshLens(bool bForce)
{
	UWorld* World = GetWorld();
	APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	APawn* Pawn = PC ? PC->GetPawn() : nullptr;
	UCameraComponent* Cam = Pawn ? Pawn->FindComponentByClass<UCameraComponent>() : nullptr;

	const bool bMasterOn = CVarExoCineEnable.GetValueOnGameThread() != 0;
	const float AutoFisheye[4] = { ExoCine::GetPreset(0).Fisheye, ExoCine::GetPreset(1).Fisheye, ExoCine::GetPreset(2).Fisheye, ExoCine::GetPreset(3).Fisheye };
	const float AutoChroma[4] = { ExoCine::GetPreset(0).Chroma, ExoCine::GetPreset(1).Chroma, ExoCine::GetPreset(2).Chroma, ExoCine::GetPreset(3).Chroma };
	const float Fisheye = FMath::Clamp(ExoCine::ResolveAuto(CVarExoCineFisheye.GetValueOnGameThread(), AutoFisheye), 0.0f, 1.0f);
	const float Chroma = FMath::Clamp(ExoCine::ResolveAuto(CVarExoCineChroma.GetValueOnGameThread(), AutoChroma), 0.0f, 1.0f);
	const float K = ExoCine::FisheyeKForStrength(Fisheye);
	const float C = ExoCine::ChromaKForStrength(Chroma);
	EffectiveFisheye = Fisheye;
	EffectiveChroma = Chroma;

	if (!bMasterOn || !Cam || (K <= 1e-5f && C <= 1e-5f))
	{
		DetachLens();
		return;
	}
	if (!LensMaterial)
	{
		LensMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Exo/Cine/PP_ExoCineLens.PP_ExoCineLens"));
		if (!LensMaterial)
		{
			UE_LOG(LogExoRender, Warning, TEXT("ExoCine: /Game/Exo/Cine/PP_ExoCineLens missing - lens post-process disabled. Run Scripts/cine/build_cine_assets.py."));
			DetachLens();
			return;
		}
	}
	if (!LensMID)
	{
		LensMID = UMaterialInstanceDynamic::Create(LensMaterial, this);
		if (!LensMID)
		{
			return;
		}
	}

	int32 SX = 0, SY = 0;
	if (PC)
	{
		PC->GetViewportSize(SX, SY);
	}
	const float Aspect = FMath::Clamp((SX > 0 && SY > 0) ? static_cast<float>(SX) / static_cast<float>(SY) : (16.0f / 9.0f), 0.5f, 4.0f);
	const float QK = Quantize(K, 0.00002f);
	const float QC = Quantize(C, 0.00002f);
	const float QAspect = Quantize(Aspect, 0.001f);

	if (bForce || !FMath::IsNearlyEqual(QK, LastLensK, 1e-6f))
	{
		LensMID->SetScalarParameterValue(TEXT("FisheyeK"), QK);
		LastLensK = QK;
	}
	if (bForce || !FMath::IsNearlyEqual(QC, LastLensChroma, 1e-6f))
	{
		LensMID->SetScalarParameterValue(TEXT("ChromaK"), QC);
		LastLensChroma = QC;
	}
	if (bForce || !FMath::IsNearlyEqual(QAspect, LastLensAspect, 1e-5f))
	{
		LensMID->SetScalarParameterValue(TEXT("Aspect"), QAspect);
		LastLensAspect = QAspect;
	}

	const bool bAttached = Cam->PostProcessSettings.WeightedBlendables.Array.ContainsByPredicate([this](const FWeightedBlendable& B)
	{
		return B.Object == LensMID;
	});
	if (LensCam.Get() != Cam || !bAttached)
	{
		if (LensCam.Get() != Cam)
		{
			DetachLens();
		}
		LensCam = Cam;
		if (!bAttached)
		{
			Cam->PostProcessSettings.WeightedBlendables.Array.Add(FWeightedBlendable(1.0f, LensMID));
		}
		// Camera PP struct has no field overrides, so weight 1 only enables our blendable on top of the PP volumes.
		Cam->PostProcessBlendWeight = 1.0f;
	}
}

void UExoCineSubsystem::ClearFeelCamera()
{
	if (UCameraComponent* Old = FeelCam.Get())
	{
		Old->ClearAdditiveOffset();
	}
	FeelCam = nullptr;
	FeelPawn = nullptr;
	bFeelApplied = false;
	AppliedRoll = 0.0f;
	AppliedOffsetZ = 0.0f;
	AppliedFov = 0.0f;
}

void UExoCineSubsystem::ApplyCameraFeel(float DeltaSeconds)
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const bool bMasterOn = CVarExoCineEnable.GetValueOnGameThread() != 0;
	const float AutoFeel[4] = { ExoCine::GetPreset(0).CameraFeel, ExoCine::GetPreset(1).CameraFeel, ExoCine::GetPreset(2).CameraFeel, ExoCine::GetPreset(3).CameraFeel };
	const float FeelScale = FMath::Clamp(ExoCine::ResolveAuto(CVarExoCineCameraFeel.GetValueOnGameThread(), AutoFeel), 0.0f, 1.0f);

	APlayerController* PC = World->GetFirstPlayerController();
	AExoPlayerCharacter* Char = PC ? Cast<AExoPlayerCharacter>(PC->GetPawn()) : nullptr;
	UCameraComponent* Cam = Char ? Char->GetCamera() : nullptr;
	if (!bMasterOn || FeelScale <= 0.001f || !Char || !Cam)
	{
		if (bFeelApplied || FeelCam.IsValid())
		{
			ClearFeelCamera();
		}
		ExoCine::ResetCameraFeel(FeelState);
		return;
	}
	if (FeelCam.Get() != Cam)
	{
		ClearFeelCamera();
		FeelCam = Cam;
		FeelPawn = Char;
		ExoCine::ResetCameraFeel(FeelState);
	}

	const UCharacterMovementComponent* Move = Char->GetCharacterMovement();
	const FVector Vel = Char->GetVelocity();
	const FRotationMatrix YawMat(FRotator(0.0f, PC->GetControlRotation().Yaw, 0.0f));
	const FVector Right = YawMat.GetUnitAxis(EAxis::Y);
	const FVector Forward = YawMat.GetUnitAxis(EAxis::X);

	ExoCine::FCameraFeelInput In;
	In.DeltaSeconds = FMath::Clamp(DeltaSeconds, 0.0f, 0.1f);
	In.LateralSpeed = FVector::DotProduct(Vel, Right);
	In.ForwardSpeed = FVector::DotProduct(Vel, Forward);
	In.bGrounded = Move ? Move->IsMovingOnGround() : true;
	In.MaxWalkSpeed = Move ? FMath::Max(Move->MaxWalkSpeed, 1.0f) : 600.0f;
	In.FallSpeed = In.bGrounded ? 0.0f : FMath::Max(0.0f, -Vel.Z);
	In.bSprinting = Char->IsSprinting();
	In.bSwimming = Char->IsSwimming();
	In.bActive = !Char->IsDeadState() && !Char->IsSeatedState();

	ExoCine::UpdateCameraFeel(FeelState, In);

	const float Roll = FeelState.RollDeg * FeelScale;
	const float OffZ = FeelState.OffsetZCm * FeelScale;
	const float Fov = FeelState.FovOffsetDeg * FeelScale;
	if (!bFeelApplied
		|| FMath::Abs(Roll - AppliedRoll) > 0.01f
		|| FMath::Abs(OffZ - AppliedOffsetZ) > 0.02f
		|| FMath::Abs(Fov - AppliedFov) > 0.01f)
	{
		AppliedRoll = Roll;
		AppliedOffsetZ = OffZ;
		AppliedFov = Fov;
		// Additive view offset (camera-local): evaluated inside UCameraComponent::GetCameraView after the control rotation.
		Cam->ClearAdditiveOffset();
		Cam->AddAdditiveOffset(FTransform(FRotator(0.0f, 0.0f, Roll), FVector(0.0, 0.0, OffZ)), Fov);
		bFeelApplied = true;
	}
}
